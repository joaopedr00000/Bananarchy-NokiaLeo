/*
 * liblapse - Tier-2C v4 Wire-Compatible Fixed-Point Neural RX Engine (50 Hz)
 * 100% Integer C99 (zero float/double, zero malloc, .bss == 0 B)
 */

#include "lapse_t2c_model.h"
#include <string.h>

#if !defined(LAPSE_NO_SIMD) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
#include <arm_neon.h>
#define T2C_HAVE_NEON 1
#elif !defined(LAPSE_NO_SIMD) && defined(__AVX2__)
#include <immintrin.h>
#define T2C_HAVE_AVX2 1
#endif

static inline int16_t t2c_clamp16_range(int32_t x, int32_t lo, int32_t hi)
{
    if (x < lo) return (int16_t)lo;
    if (x > hi) return (int16_t)hi;
    return (int16_t)x;
}

static inline int32_t t2c_clamp32_range(int32_t x, int32_t lo, int32_t hi)
{
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

static inline int32_t t2c_round_shift12(int32_t x)
{
    return (x >= 0) ? ((x + 2048) >> 12) : -((-x + 2048) >> 12);
}

static inline int16_t t2c_ola_v_q15(int n)
{
    return (n < 80) ? g_lapse_ola_v_half_q15[n] : g_lapse_ola_v_half_q15[159 - n];
}

static inline int16_t t2c_ola_n_q15(int n)
{
    return (n < 80) ? g_lapse_ola_n_half_q15[n] : g_lapse_ola_n_half_q15[159 - n];
}

static inline int16_t t2c_ola16_v_q15(int n)
{
    return (n < 160) ? g_lapse_t2c_ola16_v_half_q15[n] : g_lapse_t2c_ola16_v_half_q15[319 - n];
}

static inline int16_t t2c_ola16_n_q15(int n)
{
    return (n < 160) ? g_lapse_t2c_ola16_n_half_q15[n] : g_lapse_t2c_ola16_n_half_q15[319 - n];
}

static inline int16_t t2c_eval_lut_q12(const int16_t lut[257], int32_t x_q12)
{
    if (x_q12 <= -32768) return lut[0];
    if (x_q12 >=  32767) return lut[256];
    uint32_t u = (uint32_t)(x_q12 + 32768);
    uint32_t idx = u >> 8;
    int32_t frac = (int32_t)(u & 255U);
    int32_t y0 = (int32_t)lut[idx];
    int32_t y1 = (int32_t)lut[idx + 1U];
    return (int16_t)(y0 + (((y1 - y0) * frac + 128) >> 8));
}

static inline int t2c_popcount4(uint8_t m)
{
    static const uint8_t k_pc[16] = {
        0U, 1U, 1U, 2U, 1U, 2U, 2U, 3U,
        1U, 2U, 2U, 3U, 2U, 3U, 3U, 4U
    };
    return (int)k_pc[m & 15U];
}

static uint32_t t2c_bitrev9(uint32_t x)
{
    uint32_t r = 0U;
    for (uint32_t i = 0U; i < 9U; i++) {
        r = (r << 1) | (x & 1U);
        x >>= 1;
    }
    return r;
}

/*
 * Fixed-point 512-point radix-2 FFT / IFFT using shared 1024-entry g_lapse_sin_q15 LUT.
 * Matches lapse_fft256_q15: >> 1 per butterfly stage (total 1/512 scaling).
 */
static void t2c_fft512_q15(int32_t re[512], int32_t im[512], int inverse)
{
    for (uint32_t i = 0U; i < 512U; i++) {
        uint32_t j = t2c_bitrev9(i);
        if (i < j) {
            int32_t tr = re[i]; re[i] = re[j]; re[j] = tr;
            int32_t ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    for (uint32_t len = 2U; len <= 512U; len <<= 1) {
        uint32_t half = len >> 1;
        uint32_t step = 1024U / len;
        for (uint32_t i = 0U; i < 512U; i += len) {
            for (uint32_t j = 0U; j < half; j++) {
                uint32_t ang = (j * step) & 1023U;
                int32_t wr = (int32_t)g_lapse_sin_q15[(ang + 256U) & 1023U];
                int32_t wi = (int32_t)g_lapse_sin_q15[ang];
                if (!inverse) wi = -wi;

                int32_t u_r = re[i + j];
                int32_t u_i = im[i + j];
                int32_t v_r = re[i + j + half];
                int32_t v_i = im[i + j + half];

                int32_t tr = (int32_t)(((int64_t)v_r * (int64_t)wr - (int64_t)v_i * (int64_t)wi) >> 15);
                int32_t ti = (int32_t)(((int64_t)v_r * (int64_t)wi + (int64_t)v_i * (int64_t)wr) >> 15);

                re[i + j]        = (u_r + tr) >> 1;
                im[i + j]        = (u_i + ti) >> 1;
                re[i + j + half] = (u_r - tr) >> 1;
                im[i + j + half] = (u_i - ti) >> 1;
            }
        }
    }
}

static void t2c_reset_hb_prior(lapse_t2c_t *t2c)
{
    for (int k = 0; k < (int)LAPSE_T2C_HB_BANDS; k++) {
        t2c->prev_hb_q5[k] = (int16_t)(-192 - k * 24);
    }
}

static void t2c_decay_and_clear_ctx(lapse_t2c_t *t2c, int shift_decay)
{
    if (shift_decay == 2) {
        for (int i = 0; i < (int)LAPSE_T2C_HID_DIM; i++) {
            t2c->gru_h_q12[i] = (int16_t)((t2c->gru_h_q12[i] * 3) >> 2);
        }
    } else if (shift_decay == 3) {
        for (int i = 0; i < (int)LAPSE_T2C_HID_DIM; i++) {
            t2c->gru_h_q12[i] = (int16_t)((t2c->gru_h_q12[i] * 7) >> 3);
        }
    }
    memset(t2c->prev_in_dct_q5, 0, sizeof(t2c->prev_in_dct_q5));
    memset(t2c->prev_dd_q5, 0, sizeof(t2c->prev_dd_q5));
    t2c_reset_hb_prior(t2c);
    memset(t2c->prev_bv5_q15, 0, sizeof(t2c->prev_bv5_q15));
    t2c->prev_in_r2    = 0U;
    t2c->prev_c7_q4    = 0U;
    t2c->vib_phase_q10 = 0U;
    t2c->prev_in_v     = 0U;
    t2c->prev_in_c7    = 0U;
    t2c->voiced_run    = 0U;
}

void lapse_t2c_init(lapse_t2c_t *t2c)
{
    memset(t2c, 0, sizeof(*t2c));
    t2c->ema_l2r_q8 = 2048U;
    t2c_reset_hb_prior(t2c);
    t2c->enabled = 1U;
}

void lapse_t2c_reset(lapse_t2c_t *t2c)
{
    uint8_t en = t2c->enabled;
    memset(t2c, 0, sizeof(*t2c));
    t2c->ema_l2r_q8 = 2048U;
    t2c_reset_hb_prior(t2c);
    t2c->enabled = en;
}

void lapse_t2c_set_enabled(lapse_t2c_t *t2c, uint8_t enabled)
{
    t2c->enabled = (enabled != 0U) ? 1U : 0U;
}

void lapse_t2c_upsample_8k_to_16k_20ms(
    int16_t hist15[15],
    const int16_t in_8k[LAPSE_FRAME_SAMPLES],
    int16_t out_16k[LAPSE_T2C_WB_FRAME_SAMPLES])
{
    static const int16_t k_hb_odd_q15[8] = {
        -302, 1558, -5006, 20134, 20134, -5006, 1558, -302
    };
    int16_t buf[167];
    memcpy(buf, hist15, 7U * sizeof(int16_t));
    memcpy(&buf[7], in_8k, (size_t)LAPSE_FRAME_SAMPLES * sizeof(int16_t));

    for (int n = 0; n < (int)LAPSE_FRAME_SAMPLES; n++) {
        out_16k[2 * n] = buf[n + 3];
        int32_t acc = 0;
        for (int k = 0; k < 8; k++) {
            acc += (int32_t)k_hb_odd_q15[k] * (int32_t)buf[n + k];
        }
        int32_t odd = (acc >= 0) ? ((acc + 16384) >> 15) : -((-acc + 16384) >> 15);
        out_16k[2 * n + 1] = lapse_sat16(odd);
    }

    memcpy(hist15, &in_8k[LAPSE_FRAME_SAMPLES - 7U], 7U * sizeof(int16_t));
}

int32_t lapse_t2c_dot_i8_i16_scalar(const int8_t *w, const int16_t *x, int n)
{
    int32_t acc = 0;
    for (int i = 0; i < n; i++) {
        acc += (int32_t)w[i] * (int32_t)x[i];
    }
    return acc;
}

int32_t lapse_t2c_dot_i8_i16(const int8_t *w, const int16_t *x, int n)
{
#ifdef T2C_HAVE_NEON
    int32x4_t acc = vdupq_n_s32(0);
    int i = 0;
    for (; i + 7 < n; i += 8) {
        int8x8_t w8 = vld1_s8(w + i);
        int16x8_t w16 = vmovl_s8(w8);
        int16x8_t x16 = vld1q_s16(x + i);
        acc = vmlal_s16(acc, vget_low_s16(w16), vget_low_s16(x16));
        acc = vmlal_s16(acc, vget_high_s16(w16), vget_high_s16(x16));
    }
    int32x2_t s2 = vadd_s32(vget_low_s32(acc), vget_high_s32(acc));
    int32_t sum = vget_lane_s32(vpadd_s32(s2, s2), 0);
    for (; i < n; i++) {
        sum += (int32_t)w[i] * (int32_t)x[i];
    }
    return sum;
#elif defined(T2C_HAVE_AVX2)
    __m256i acc = _mm256_setzero_si256();
    int i = 0;
    for (; i + 15 < n; i += 16) {
        __m128i w8 = _mm_loadu_si128((const __m128i *)(const void *)(w + i));
        __m256i w16 = _mm256_cvtepi8_epi16(w8);
        __m256i x16 = _mm256_loadu_si256((const __m256i *)(const void *)(x + i));
        __m256i prod32 = _mm256_madd_epi16(w16, x16);
        acc = _mm256_add_epi32(acc, prod32);
    }
    __m128i lo = _mm256_castsi256_si128(acc);
    __m128i hi = _mm256_extracti128_si256(acc, 1);
    __m128i s = _mm_add_epi32(lo, hi);
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, _MM_SHUFFLE(1, 0, 3, 2)));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, _MM_SHUFFLE(0, 1, 0, 1)));
    int32_t sum = _mm_cvtsi128_si32(s);
    for (; i < n; i++) {
        sum += (int32_t)w[i] * (int32_t)x[i];
    }
    return sum;
#else
    return lapse_t2c_dot_i8_i16_scalar(w, x, n);
#endif
}

static inline int32_t t2c_linear_row_q12(
    const int8_t *w_row,
    uint16_t scale_q18,
    int16_t bias_q12,
    const int16_t *x_q12,
    int n)
{
    int32_t dot = lapse_t2c_dot_i8_i16(w_row, x_q12, n);
    int64_t p = (int64_t)dot * (int64_t)scale_q18;
    int32_t q12 = (int32_t)((p >= 0LL) ? ((p + 131072LL) >> 18) : -((-p + 131072LL) >> 18));
    q12 += (int32_t)bias_q12;
    if (q12 < -32768) q12 = -32768;
    if (q12 >  32767) q12 =  32767;
    return q12;
}

static inline int32_t t2c_log2_rms_q8(uint16_t rms)
{
    return (rms > 0U) ? lapse_mbe_log2_u64_q8((uint64_t)rms + 1ULL) : 0;
}

int32_t lapse_t2c_base_c7_q4(
    uint8_t voiced_run,
    uint16_t prev_c7_q4,
    const lapse_voc_20ms_t *frame,
    uint8_t gear,
    const lapse_rx_voc_item_t *lookahead,
    uint8_t n_lookahead)
{
    int32_t c7_q4 = (int32_t)frame->lag_code7 << 4;
    if ((frame->band_v & 1U) == 0U || gear != LAPSE_GEAR_1) {
        return c7_q4;
    }
    int has_la1 = (lookahead != NULL && n_lookahead >= 1U && !lookahead[0].is_plc);
    int has_prev_p = (voiced_run > 0U && lapse_abs32(c7_q4 - (int32_t)prev_c7_q4) <= 160);
    int has_next_p = (has_la1 && ((lookahead[0].voc.band_v & 1U) != 0U) &&
                      lapse_abs32((int32_t)lookahead[0].voc.lag_code7 - (int32_t)frame->lag_code7) <= 10);
    if (has_prev_p && has_next_p) {
        c7_q4 = ((int32_t)prev_c7_q4 + 6 * c7_q4 + ((int32_t)lookahead[0].voc.lag_code7 << 4) + 4) >> 3;
    }
    return t2c_clamp32_range(c7_q4, 0, 127 * 16);
}

void lapse_t2c_build_frame_features_q12(
    const lapse_t2c_t *t2c,
    const lapse_voc_20ms_t *frame,
    uint8_t gear,
    const lapse_rx_voc_item_t *lookahead,
    uint8_t n_lookahead,
    int16_t feat_q12[LAPSE_T2C_IN_DIM])
{
    int has_la1 = (lookahead != NULL && n_lookahead >= 1U && !lookahead[0].is_plc);
    int has_la2 = (has_la1 && n_lookahead >= 2U && !lookahead[1].is_plc);
    int cur_v   = ((frame->band_v & 1U) != 0U) ? 1 : 0;

    /* [0..19]: Decoded 20D DCT (* 4 -> Q12) */
    for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
        feat_q12[d] = t2c_clamp16_range((int32_t)frame->u.dct_q5[d] * 4, -16384, 16384);
    }

    /* [20..39]: Backward 20 ms DCT delta */
    for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
        if (t2c->nn_initialized) {
            int32_t diff = (int32_t)frame->u.dct_q5[d] - (int32_t)t2c->prev_in_dct_q5[d];
            feat_q12[20 + d] = t2c_clamp16_range(diff * 4, -16384, 16384);
        } else {
            feat_q12[20 + d] = 0;
        }
    }

    /* [40..59]: Forward +20 ms lookahead DCT delta */
    for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
        if (has_la1) {
            int32_t diff = (int32_t)lookahead[0].voc.u.dct_q5[d] - (int32_t)frame->u.dct_q5[d];
            feat_q12[40 + d] = t2c_clamp16_range(diff * 4, -16384, 16384);
        } else {
            feat_q12[40 + d] = 0;
        }
    }

    /* [60..63]: Forward +40 ms lookahead coarse 4D DCT delta */
    for (int d = 0; d < 4; d++) {
        if (has_la2) {
            int32_t diff = (int32_t)lookahead[1].voc.u.dct_q5[d] - (int32_t)frame->u.dct_q5[d];
            feat_q12[60 + d] = t2c_clamp16_range(diff * 4, -16384, 16384);
        } else {
            feat_q12[60 + d] = 0;
        }
    }

    /* [64..65]: Backward and +20 ms lookahead pitch velocity context (Q12) */
    feat_q12[64] = (cur_v && t2c->nn_initialized && t2c->prev_in_v)
                   ? t2c_clamp16_range(((int32_t)frame->lag_code7 - (int32_t)t2c->prev_in_c7) * 256, -16384, 16384)
                   : 0;
    feat_q12[65] = (cur_v && has_la1 && ((lookahead[0].voc.band_v & 1U) != 0U))
                   ? t2c_clamp16_range(((int32_t)lookahead[0].voc.lag_code7 - (int32_t)frame->lag_code7) * 256, -16384, 16384)
                   : 0;

    /* [66]: Lookahead availability indicator */
    feat_q12[66] = has_la2 ? 4096 : (has_la1 ? 2048 : 0);

    /* [67..71]: Level-normalized 10 ms Log2-RMS trajectory relative to causal EMA */
    int32_t l2_r1  = t2c_log2_rms_q8(frame->rms_10ms[0]);
    int32_t l2_r2  = t2c_log2_rms_q8(frame->rms_10ms[1]);
    int32_t l2_ref = (t2c->ema_l2r_q8 > 0U) ? (int32_t)t2c->ema_l2r_q8 : 2048;
    feat_q12[67] = t2c_clamp16_range((l2_r1 - l2_ref) << 1, -4096, 4096);
    feat_q12[68] = t2c_clamp16_range((l2_r2 - l2_ref) << 1, -4096, 4096);
    feat_q12[69] = t2c->nn_initialized
                   ? t2c_clamp16_range((l2_r1 - t2c_log2_rms_q8(t2c->prev_in_r2)) << 2, -16384, 16384)
                   : 0;
    feat_q12[70] = t2c_clamp16_range((l2_r2 - l2_r1) << 2, -16384, 16384);
    feat_q12[71] = has_la1
                   ? t2c_clamp16_range((t2c_log2_rms_q8(lookahead[0].voc.rms_10ms[0]) - l2_r2) << 2, -16384, 16384)
                   : 0;

    /* [72..76]: Voicing context, pitch, HF band voicing fraction */
    feat_q12[72] = cur_v ? 4096 : -4096;
    feat_q12[73] = t2c->nn_initialized ? (t2c->prev_in_v ? 4096 : -4096) : (cur_v ? 4096 : -4096);
    feat_q12[74] = has_la1 ? (((lookahead[0].voc.band_v & 1U) != 0U) ? 4096 : -4096) : 0;
    feat_q12[75] = cur_v ? (int16_t)(((int32_t)(frame->lag_code7 & 127U) - 64) * 64) : 0;
    feat_q12[76] = (int16_t)(t2c_popcount4((uint8_t)((frame->band_v >> 1) & 15U)) * 1024);

    /* [77..79]: Gear one-hot [G1, G2, G2P] */
    feat_q12[77] = (gear == LAPSE_GEAR_1)  ? 4096 : 0;
    feat_q12[78] = (gear == LAPSE_GEAR_2)  ? 4096 : 0;
    feat_q12[79] = (gear == LAPSE_GEAR_2P) ? 4096 : 0;

    /* [80..95]: Multi-horizon zero-latency intra-superframe lookahead (+40/+80/+120 ms) */
    uint8_t n_valid_la = 0U;
    if (lookahead != NULL) {
        while (n_valid_la < n_lookahead && n_valid_la < 11U && !lookahead[n_valid_la].is_plc) {
            n_valid_la++;
        }
    }
    for (int d = 4; d < 12; d++) {
        feat_q12[80 + (d - 4)] = (n_valid_la >= 2U)
            ? t2c_clamp16_range(((int32_t)lookahead[1].voc.u.dct_q5[d] - (int32_t)frame->u.dct_q5[d]) * 4, -16384, 16384)
            : 0;
    }
    for (int d = 0; d < 4; d++) {
        feat_q12[88 + d] = (n_valid_la >= 4U)
            ? t2c_clamp16_range(((int32_t)lookahead[3].voc.u.dct_q5[d] - (int32_t)frame->u.dct_q5[d]) * 4, -16384, 16384)
            : 0;
    }
    feat_q12[92] = (n_valid_la >= 2U)
        ? t2c_clamp16_range((t2c_log2_rms_q8(lookahead[1].voc.rms_10ms[1]) - l2_r2) << 2, -16384, 16384)
        : 0;
    feat_q12[93] = (n_valid_la >= 4U)
        ? t2c_clamp16_range((t2c_log2_rms_q8(lookahead[3].voc.rms_10ms[1]) - l2_r2) << 2, -16384, 16384)
        : 0;
    feat_q12[94] = (n_valid_la >= 2U) ? (((lookahead[1].voc.band_v & 1U) != 0U) ? 4096 : -4096) : 0;
    feat_q12[95] = (int16_t)(((int32_t)n_valid_la * 4096 + 5) / 11);
}

void lapse_t2c_step_nn_q12(
    lapse_t2c_t *t2c,
    const int16_t feat_q12[LAPSE_T2C_IN_DIM],
    int16_t out_q12[LAPSE_T2C_OUT_DIM])
{
    /* 1. Dense(96 -> 128, tanh_q12) */
    int16_t x1[LAPSE_T2C_HID_DIM];
    for (int i = 0; i < (int)LAPSE_T2C_HID_DIM; i++) {
        int32_t z = t2c_linear_row_q12(
            g_lapse_t2c_fc_in_w[i], g_lapse_t2c_fc_in_s[i], g_lapse_t2c_fc_in_b[i],
            feat_q12, (int)LAPSE_T2C_IN_DIM);
        x1[i] = t2c_eval_lut_q12(g_lapse_t2c_tanh_q12, z);
    }

    /* 2. Causal GRU(128 -> 128, Q12) with standard PyTorch gate ordering (r, z, n) */
    int16_t h_new[LAPSE_T2C_HID_DIM];
    for (int i = 0; i < (int)LAPSE_T2C_HID_DIM; i++) {
        int r_row = i;
        int z_row = 128 + i;
        int n_row = 256 + i;

        int32_t ih_r = t2c_linear_row_q12(g_lapse_t2c_gru_ih_w[r_row], g_lapse_t2c_gru_ih_s[r_row],
                                          g_lapse_t2c_gru_ih_b[r_row], x1, (int)LAPSE_T2C_HID_DIM);
        int32_t hh_r = t2c_linear_row_q12(g_lapse_t2c_gru_hh_w[r_row], g_lapse_t2c_gru_hh_s[r_row],
                                          g_lapse_t2c_gru_hh_b[r_row], t2c->gru_h_q12, (int)LAPSE_T2C_HID_DIM);
        int16_t r_q12 = t2c_eval_lut_q12(g_lapse_t2c_sig_q12, ih_r + hh_r);

        int32_t ih_z = t2c_linear_row_q12(g_lapse_t2c_gru_ih_w[z_row], g_lapse_t2c_gru_ih_s[z_row],
                                          g_lapse_t2c_gru_ih_b[z_row], x1, (int)LAPSE_T2C_HID_DIM);
        int32_t hh_z = t2c_linear_row_q12(g_lapse_t2c_gru_hh_w[z_row], g_lapse_t2c_gru_hh_s[z_row],
                                          g_lapse_t2c_gru_hh_b[z_row], t2c->gru_h_q12, (int)LAPSE_T2C_HID_DIM);
        int16_t z_q12 = t2c_eval_lut_q12(g_lapse_t2c_sig_q12, ih_z + hh_z);

        int32_t ih_n = t2c_linear_row_q12(g_lapse_t2c_gru_ih_w[n_row], g_lapse_t2c_gru_ih_s[n_row],
                                          g_lapse_t2c_gru_ih_b[n_row], x1, (int)LAPSE_T2C_HID_DIM);
        int32_t hh_n = t2c_linear_row_q12(g_lapse_t2c_gru_hh_w[n_row], g_lapse_t2c_gru_hh_s[n_row],
                                          g_lapse_t2c_gru_hh_b[n_row], t2c->gru_h_q12, (int)LAPSE_T2C_HID_DIM);
        int32_t rn = t2c_round_shift12((int32_t)r_q12 * hh_n);
        int16_t n_q12 = t2c_eval_lut_q12(g_lapse_t2c_tanh_q12, ih_n + rn);

        int32_t dh = (int32_t)t2c->gru_h_q12[i] - (int32_t)n_q12;
        int32_t zd = t2c_round_shift12((int32_t)z_q12 * dh);
        h_new[i] = t2c_clamp16_range((int32_t)n_q12 + zd, -4096, 4096);
    }
    memcpy(t2c->gru_h_q12, h_new, sizeof(h_new));

    /* 3. Skip-Dense([x1, gru_h] = 256 -> 128, tanh_q12) */
    int16_t cat[LAPSE_T2C_HID_DIM * 2U];
    memcpy(cat, x1, sizeof(x1));
    memcpy(cat + LAPSE_T2C_HID_DIM, t2c->gru_h_q12, sizeof(t2c->gru_h_q12));

    int16_t x3[LAPSE_T2C_HID_DIM];
    for (int i = 0; i < (int)LAPSE_T2C_HID_DIM; i++) {
        int32_t z = t2c_linear_row_q12(
            g_lapse_t2c_fc_skip_w[i], g_lapse_t2c_fc_skip_s[i], g_lapse_t2c_fc_skip_b[i],
            cat, (int)(LAPSE_T2C_HID_DIM * 2U));
        x3[i] = t2c_eval_lut_q12(g_lapse_t2c_tanh_q12, z);
    }

    /* 4. MultiHead-Dense(128 -> 36): dedicated fc_out_g1 for Gear 1 */
    int is_g1 = (feat_q12[77] > 2048);
    for (int i = 0; i < (int)LAPSE_T2C_OUT_DIM; i++) {
        out_q12[i] = (int16_t)t2c_linear_row_q12(
            is_g1 ? g_lapse_t2c_fc_out_g1_w[i] : g_lapse_t2c_fc_out_w[i],
            is_g1 ? g_lapse_t2c_fc_out_g1_s[i] : g_lapse_t2c_fc_out_s[i],
            is_g1 ? g_lapse_t2c_fc_out_g1_b[i] : g_lapse_t2c_fc_out_b[i],
            x3, (int)LAPSE_T2C_HID_DIM);
    }
}

/* Integer 2^((delta_q8)/256) scaling for hop RMS refinement */
static uint32_t t2c_scale_rms_q8(uint32_t sr, int32_t dlog2_q8)
{
    if (sr < 1U) return 0U;
    if (dlog2_q8 < -256) dlog2_q8 = -256;
    if (dlog2_q8 >  256) dlog2_q8 =  256;
    int32_t sh = (12 << 8) + dlog2_q8;
    int e = sh >> 8;
    int f6 = (sh >> 2) & 63;
    uint32_t m_q12 = g_lapse_exp2_frac_q12[f6];
    uint64_t scaled;
    if (e >= 12) {
        scaled = (uint64_t)sr * ((uint64_t)m_q12 << (e - 12));
    } else {
        scaled = (uint64_t)sr * ((uint64_t)m_q12 >> (12 - e));
    }
    uint32_t res = (uint32_t)((scaled + 2048ULL) >> 12);
    if (res < 1U) res = 1U;
    return (res > 32767U) ? 32767U : res;
}

static uint16_t t2c_interp_lag_q4(int32_t c7_q4)
{
    c7_q4 = t2c_clamp32_range(c7_q4, 0, 127 * 16);
    int idx = c7_q4 >> 4;
    int frac = c7_q4 & 15;
    if (idx >= 127) {
        return g_lapse_mbe_lag128_q4[127];
    }
    int32_t l0 = (int32_t)g_lapse_mbe_lag128_q4[idx];
    int32_t l1 = (int32_t)g_lapse_mbe_lag128_q4[idx + 1];
    return (uint16_t)(l0 + (((l1 - l0) * frac + 8) >> 4));
}

typedef struct {
    lapse_voc_20ms_t enh;
    int32_t bv5_q15[5];
    int32_t hb_rel_q5[LAPSE_T2C_HB_BANDS];
    uint16_t lag_q4;
    int has_la1;
    int la_v_run;
} t2c_enh_params_t;

static void t2c_prepare_enhanced_params(
    lapse_t2c_t *t2c,
    const lapse_voc_20ms_t *frame,
    uint8_t gear,
    const lapse_rx_voc_item_t *lookahead,
    uint8_t n_lookahead,
    t2c_enh_params_t *out)
{
    uint16_t r1 = frame->rms_10ms[0];
    uint16_t r2 = frame->rms_10ms[1];

    int16_t feat_q12[LAPSE_T2C_IN_DIM];
    lapse_t2c_build_frame_features_q12(t2c, frame, gear, lookahead, n_lookahead, feat_q12);

    int16_t out_q12[LAPSE_T2C_OUT_DIM];
    lapse_t2c_step_nn_q12(t2c, feat_q12, out_q12);

    /* Causal active-speech EMA update after building features (zero silence drift) */
    if (r1 >= 64U && r2 >= 64U) {
        int32_t l2_cur = (t2c_log2_rms_q8(r1) + t2c_log2_rms_q8(r2) + 1) >> 1;
        int32_t cur_ema = (t2c->ema_l2r_q8 > 0U) ? (int32_t)t2c->ema_l2r_q8 : 2048;
        int32_t new_ema = (31 * cur_ema + l2_cur + 16) >> 5;
        t2c->ema_l2r_q8 = (uint16_t)t2c_clamp32_range(new_ema, 1024, 3840);
    }

    int has_la1 = (lookahead != NULL && n_lookahead >= 1U && !lookahead[0].is_plc);
    int cur_v   = ((frame->band_v & 1U) != 0U) ? 1 : 0;
    int prev_v  = (t2c->nn_initialized && t2c->prev_in_v) ? 1 : 0;
    int next_v  = (has_la1 && ((lookahead[0].voc.band_v & 1U) != 0U)) ? 1 : 0;

    int la_v_run = 0;
    if (lookahead != NULL) {
        uint8_t max_la = (n_lookahead <= 6U) ? n_lookahead : 6U;
        for (uint8_t i = 0U; i < max_la; i++) {
            if (lookahead[i].is_plc || ((lookahead[i].voc.band_v & 1U) == 0U)) break;
            la_v_run++;
        }
    }

    /* 1. Zero-bias balanced DCT residual enhancement + steady-nucleus coarticulation smoothing */
    static const int16_t k_cap_dct_q5[3][LAPSE_MBE_DCT_DIM] = {
        { 64, 64, 80, 80, 80, 80, 80, 80, 80, 80, 56, 56, 56, 56, 56, 56, 56, 56, 112, 112 },
        { 16, 16, 36, 36, 36, 36, 36, 36, 32, 32, 32, 32, 32, 32, 32, 32, 32, 32,  64,  64 },
        { 12, 12, 24, 24, 24, 24, 24, 24, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22,  22,  22 }
    };
    int gi = (gear == LAPSE_GEAR_1) ? 0 : ((gear == LAPSE_GEAR_2) ? 1 : 2);
    int32_t flux_bwd = 0;
    for (int d = 1; d < 13; d++) {
        flux_bwd += lapse_abs32((int32_t)frame->u.dct_q5[d] - (int32_t)t2c->prev_in_dct_q5[d]);
    }
    int steady_dct = (cur_v && prev_v && flux_bwd < 448);

    out->enh = *frame;
    for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
        int32_t cap_d = (int32_t)k_cap_dct_q5[gi][d];
        int32_t t = (int32_t)t2c_eval_lut_q12(g_lapse_t2c_tanh_q12, out_q12[d]);
        int32_t dd_raw = t2c_round_shift12(t * cap_d);
        int32_t dd = dd_raw;
        if (steady_dct) {
            if (gear == LAPSE_GEAR_1) {
                dd = (3 * dd_raw + (int32_t)t2c->prev_dd_q5[d] + 2) >> 2;
            } else {
                dd = (dd_raw + (int32_t)t2c->prev_dd_q5[d] + 1) >> 1;
            }
        }
        out->enh.u.dct_q5[d] = lapse_sat16((int32_t)frame->u.dct_q5[d] + dd);
        t2c->prev_dd_q5[d] = (int16_t)dd;
    }

    /* 2. Energy-decomposed gain + transient tilt enhancement */
    int32_t cap_gain_q8 = (gear == LAPSE_GEAR_1) ? 56 : ((gear == LAPSE_GEAR_2) ? 32 : 14);
    int32_t cap_tilt_q8 = (gear == LAPSE_GEAR_1) ? 88 : ((gear == LAPSE_GEAR_2) ? 44 : 18);
    int32_t d_gain = t2c_round_shift12((int32_t)t2c_eval_lut_q12(g_lapse_t2c_tanh_q12, out_q12[20]) * cap_gain_q8);
    int32_t d_tilt = t2c_round_shift12((int32_t)t2c_eval_lut_q12(g_lapse_t2c_tanh_q12, out_q12[21]) * cap_tilt_q8);
    int steady_rms = (cur_v && prev_v && (!has_la1 || next_v) &&
                      lapse_abs32((int32_t)feat_q12[69]) < 2048 &&
                      lapse_abs32((int32_t)feat_q12[71]) < 2048);
    if (steady_rms) {
        d_tilt = (gear == LAPSE_GEAR_1) ? (d_tilt / 2) : 0;
    }
    int32_t dl2[2] = { d_gain - d_tilt, d_gain + d_tilt };
    for (int sf = 0; sf < 2; sf++) {
        if (frame->rms_10ms[sf] >= 1U) {
            out->enh.rms_10ms[sf] = (uint16_t)t2c_scale_rms_q8((uint32_t)frame->rms_10ms[sf], dl2[sf]);
        }
    }
    out->enh.rms_target = (uint16_t)(((uint32_t)out->enh.rms_10ms[0] + (uint32_t)out->enh.rms_10ms[1]) >> 1);

    /* 3. Continuous neural 5-band HNR prediction (out[22..26]) + Gear-1 V<->UV rescue */
    memset(out->bv5_q15, 0, sizeof(out->bv5_q15));
    int eff_v = 0;
    int rescued_uv2v = 0;
    uint8_t rescued_c7 = 0U;
    static const int32_t k_scale_q15[5] = { 31456, 30144, 27192, 21952, 15072 };

    if (gear == LAPSE_GEAR_1) {
        static const int32_t k_cap_g1[5] = { 31949, 31130, 29164, 24904, 16384 };
        int32_t p_v0_q15 = ((int32_t)t2c_eval_lut_q12(g_lapse_t2c_sig_q12, out_q12[22])) << 3;
        if (cur_v) {
            if ((prev_v && next_v) || p_v0_q15 >= 4588) {
                eff_v = 1;
                out->bv5_q15[0] = k_cap_g1[0];
                for (int b = 1; b < 5; b++) {
                    int32_t p_b = ((int32_t)t2c_eval_lut_q12(g_lapse_t2c_sig_q12, out_q12[22 + b])) << 3;
                    int32_t norm_p = t2c_clamp32_range((int32_t)(((int64_t)p_b << 15) / (int64_t)k_scale_q15[b]), 0, 32768);
                    int32_t hw;
                    if (b == 1) {
                        hw = 19661 + ((2 * norm_p) / 5);
                    } else if (b == 2) {
                        hw = 15729 + ((13 * norm_p) / 25);
                    } else if (b == 3) {
                        hw = 11469 + ((13 * norm_p) / 20);
                    } else {
                        hw = (norm_p > 6554) ? t2c_clamp32_range(((norm_p - 6554) * 5) >> 2, 0, 32768) : 0;
                    }
                    out->bv5_q15[b] = (int32_t)(((int64_t)k_cap_g1[b] * (int64_t)hw) >> 15);
                }
            }
        } else if (prev_v && next_v && p_v0_q15 >= 27853 && (r1 >= 40U || r2 >= 40U)) {
            eff_v = 1;
            rescued_uv2v = 1;
            rescued_c7 = (uint8_t)(((uint32_t)t2c->prev_in_c7 + (uint32_t)lookahead[0].voc.lag_code7 + 1U) >> 1);
            out->bv5_q15[0] = 29491;
            for (int b = 1; b <= 3; b++) {
                int32_t p_b = ((int32_t)t2c_eval_lut_q12(g_lapse_t2c_sig_q12, out_q12[22 + b])) << 3;
                out->bv5_q15[b] = (int32_t)(((int64_t)k_cap_g1[b] * (int64_t)p_b) >> 15);
            }
        }
    } else if (cur_v) {
        static const int32_t k_cap_g2[5]  = { 31785, 30802, 28836, 24904, 18022 };
        static const int32_t k_cap_g2p[5] = { 31949, 31130, 29164, 25559, 19005 };
        const int32_t *bv_caps = (gear == LAPSE_GEAR_2) ? k_cap_g2 : k_cap_g2p;
        eff_v = 1;
        for (int b = 0; b < 5; b++) {
            int32_t p_b = ((int32_t)t2c_eval_lut_q12(g_lapse_t2c_sig_q12, out_q12[22 + b])) << 3;
            int32_t norm_p = t2c_clamp32_range((int32_t)(((int64_t)p_b << 15) / (int64_t)k_scale_q15[b]), 0, 32768);
            if (((frame->band_v >> b) & 1U) != 0U) {
                int32_t hw2 = 11469 + ((13 * norm_p) / 20); /* [0.35, 1.00] in Q15 */
                out->bv5_q15[b] = (b == 0) ? bv_caps[0]
                                           : (int32_t)(((int64_t)bv_caps[b] * (int64_t)hw2) >> 15);
            } else if (gear == LAPSE_GEAR_2 && (b == 1 || b == 2) && norm_p > 22938) {
                out->bv5_q15[b] = (int32_t)(((int64_t)bv_caps[b] * (int64_t)(norm_p - 22938)) >> 15);
            }
        }
    }

    if (eff_v) {
        uint8_t bvm = 1U;
        for (int b = 1; b < 5; b++) {
            if (out->bv5_q15[b] > 8192) bvm |= (uint8_t)(1U << b);
        }
        out->enh.band_v = bvm;
        out->enh.vmode  = (uint8_t)(1U | (frame->vmode & 2U));
    } else {
        out->enh.band_v = 0U;
        out->enh.vmode  = 0U;
    }

    /* 4. Un-smoothed G2/G2P + Non-Recursive G1 Lookahead Pitch & Neural Prosody (out[27]) */
    uint16_t lag_q4 = 960U;
    if (eff_v) {
        int32_t base_c7_q4 = rescued_uv2v
            ? ((int32_t)rescued_c7 << 4)
            : lapse_t2c_base_c7_q4(t2c->voiced_run, t2c->prev_c7_q4,
                                    frame, gear, lookahead, n_lookahead);
        int32_t cap_lag_q4 = (gear == LAPSE_GEAR_1) ? 20 : 0;
        int32_t dlag_q4 = t2c_round_shift12((int32_t)t2c_eval_lut_q12(g_lapse_t2c_tanh_q12, out_q12[27]) * cap_lag_q4);
        int32_t c7_q4 = t2c_clamp32_range(base_c7_q4 + dlag_q4, 0, 127 * 16);
        lag_q4 = t2c_interp_lag_q4(c7_q4);
        out->enh.lag_code7 = (uint8_t)((c7_q4 + 8) >> 4);
        t2c->vib_phase_q10 = 0U;
        t2c->prev_c7_q4 = (uint16_t)(rescued_uv2v ? ((uint32_t)rescued_c7 << 4) : ((uint32_t)frame->lag_code7 << 4));
        t2c->voiced_run = (t2c->voiced_run < 255U) ? (uint8_t)(t2c->voiced_run + 1U) : 255U;
    } else {
        t2c->vib_phase_q10 = 0U;
        t2c->voiced_run    = 0U;
    }

    /* 5. Wideband High-Band Subband Relative dB (out[28..35] -> -40..+16 dB Q5) */
    for (int k = 0; k < (int)LAPSE_T2C_HB_BANDS; k++) {
        int32_t t_hb = (int32_t)t2c_eval_lut_q12(g_lapse_t2c_tanh_q12, out_q12[28 + k]);
        int32_t hb_q5 = -384 + t2c_round_shift12(t_hb * 896);
        if (t2c->nn_initialized && cur_v == (int)t2c->prev_in_v) {
            hb_q5 = (hb_q5 + (int32_t)t2c->prev_hb_q5[k] + 1) >> 1;
        }
        out->hb_rel_q5[k]  = hb_q5;
        t2c->prev_hb_q5[k] = (int16_t)hb_q5;
    }

    memcpy(t2c->prev_in_dct_q5, frame->u.dct_q5, sizeof(t2c->prev_in_dct_q5));
    t2c->prev_in_r2     = r2;
    t2c->prev_in_v      = (uint8_t)cur_v;
    t2c->prev_in_c7     = frame->lag_code7;
    t2c->nn_initialized = 1U;

    out->lag_q4     = lag_q4;
    out->has_la1    = has_la1;
    out->la_v_run   = la_v_run;
}

static uint32_t t2c_compute_sf_env_129(
    const lapse_voc_dec_t *dec,
    const lapse_voc_20ms_t *frame,
    int sf,
    uint16_t r1,
    uint16_t r2,
    uint16_t prev_rms,
    int fj,
    int vt,
    int cur_v,
    uint8_t gear,
    int wb_mode,
    int32_t mag129[129])
{
    int16_t dct_use[LAPSE_MBE_DCT_DIM];
    uint32_t sr;

    if (sf == 0 && !fj && !vt) {
        for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
            dct_use[d] = (int16_t)(((int32_t)dec->prev_dct_q5[d] + (int32_t)frame->u.dct_q5[d]) >> 1);
        }
        sr = lapse_isqrt32((uint32_t)prev_rms * (uint32_t)r1);
    } else {
        memcpy(dct_use, frame->u.dct_q5, sizeof(dct_use));
        sr = (sf == 0) ? (uint32_t)r1 : (uint32_t)r2;
    }

    if (sr < 1U) {
        return 0U;
    }
    if (gear == LAPSE_GEAR_1) {
        sr = ((sr * 276U) + 128U) >> 8;
    }

    int32_t c_fac = (gear == LAPSE_GEAR_1) ? (cur_v ? 1065 : 1085) : (cur_v ? 1034 : 1055);
    for (int d = 2; d < (int)LAPSE_MBE_DCT_DIM; d++) {
        int32_t v = (int32_t)dct_use[d] * c_fac;
        v = (v >= 0) ? ((v + 512) >> 10) : -((-v + 512) >> 10);
        dct_use[d] = lapse_sat16(v);
    }

    int32_t band_db[LAPSE_MBE_BANDS];
    for (int k = 0; k < (int)LAPSE_MBE_BANDS; k++) {
        int64_t acc = 0LL;
        for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
            acc += (int64_t)g_lapse_mbe_idct_q14[k][d] * (int64_t)dct_use[d];
        }
        band_db[k] = (int32_t)((acc + 8192LL) >> 14);
    }

    if (gear == LAPSE_GEAR_1) {
        int32_t raw_db[LAPSE_MBE_BANDS];
        memcpy(raw_db, band_db, sizeof(raw_db));
        for (int k = 0; k < (int)LAPSE_MBE_BANDS; k++) {
            int km2 = (k >= 2) ? (k - 2) : 0;
            int km1 = (k >= 1) ? (k - 1) : 0;
            int kp1 = (k + 1 < (int)LAPSE_MBE_BANDS) ? (k + 1) : ((int)LAPSE_MBE_BANDS - 1);
            int kp2 = (k + 2 < (int)LAPSE_MBE_BANDS) ? (k + 2) : ((int)LAPSE_MBE_BANDS - 1);
            int32_t s8  = raw_db[km2] + 2 * raw_db[km1] + 2 * raw_db[k] + 2 * raw_db[kp1] + raw_db[kp2];
            int32_t sm  = (s8 >= 0) ? ((s8 + 4) / 8) : -((-s8 + 4) / 8);
            int32_t det = raw_db[k] - sm;
            if (det > 0) {
                band_db[k] = raw_db[k] + ((det * 3) >> 5);
            } else if (cur_v) {
                int32_t cut = (det * 4) / 32;
                if (cut < -64) cut = -64;
                band_db[k] = raw_db[k] + cut;
            }
            if (!cur_v && k >= 14) {
                band_db[k] += (k >= 17 && k <= 25) ? 14 : 7;
            }
        }
    }

    mag129[0] = 0;
    mag129[128] = 0;
    int32_t v_air  = (gear == LAPSE_GEAR_3) ? 12 : 16;
    int32_t uv_top = (gear == LAPSE_GEAR_3) ? 38 : 46;
    for (int b = 1; b < 128; b++) {
        uint16_t b_q8 = (uint16_t)(b << 8);
        int32_t db_val;
        if (b_q8 <= g_lapse_mbe_band_bin_q8[0]) {
            db_val = band_db[0];
        } else if (b_q8 >= g_lapse_mbe_band_bin_q8[LAPSE_MBE_BANDS - 1U]) {
            db_val = band_db[LAPSE_MBE_BANDS - 1U];
        } else {
            int idx = 0;
            while (idx < (int)LAPSE_MBE_BANDS - 2 && b_q8 > g_lapse_mbe_band_bin_q8[idx + 1]) {
                idx++;
            }
            int32_t x0 = (int32_t)g_lapse_mbe_band_bin_q8[idx];
            int32_t x1 = (int32_t)g_lapse_mbe_band_bin_q8[idx + 1];
            int32_t dx = x1 - x0;
            if (dx <= 0) {
                db_val = band_db[idx];
            } else {
                db_val = band_db[idx] + (((band_db[idx + 1] - band_db[idx]) * ((int32_t)b_q8 - x0)) / dx);
            }
        }
        int32_t tilt_q5;
        if (cur_v) {
            if (b <= 16)       tilt_q5 = 12 - ((12 * (b - 1)) / 16);
            else if (b <= 64)  tilt_q5 = 0;
            else if (b <= 114) tilt_q5 = ((b - 64) * v_air) / 50;
            else               tilt_q5 = wb_mode ? (v_air - (b - 114) * 3) : (v_air - (b - 114));
        } else {
            if (b <= 10)       tilt_q5 = -30 + b * 3;
            else if (b <= 48)  tilt_q5 = 0;
            else if (b <= 96)  tilt_q5 = ((b - 48) * uv_top) / 48;
            else if (b <= 118) tilt_q5 = uv_top;
            else               tilt_q5 = wb_mode ? (uv_top - (b - 118) * 3)
                                                 : (uv_top - ((b - 118) * (uv_top / 2)) / 9);
        }
        mag129[b] = lapse_mbe_db_q5_to_mag_q12(db_val + tilt_q5);
    }

    /* Warm H1 chest fundamental anchor + sub-100 Hz HPF calibration */
    mag129[1] = (mag129[1] * 4915) >> 15;
    mag129[2] = (mag129[2] * (cur_v ? ((gear == LAPSE_GEAR_1) ? 25395 : 31130) : 19661)) >> 15;
    int32_t pk = 0;
    for (int b = 1; b < 128; b++) {
        if (mag129[b] > pk) pk = mag129[b];
    }
    if (pk < 1) {
        return 0U;
    }
    for (int b = 1; b < 128; b++) {
        mag129[b] = (int32_t)(((int64_t)mag129[b] << 12) / (int64_t)pk);
    }

    return sr;
}

static void t2c_compute_v_bins_129(
    const lapse_t2c_t *t2c,
    int sf,
    int prev_v,
    int fj,
    int next_is_uv,
    int coh_i,
    const int32_t bv5_q15_in[5],
    const int32_t mag129[129],
    int32_t v_bin_q15[129],
    int32_t nv_bin_q15[129],
    uint64_t *e_v_tgt_out,
    uint64_t *e_n_tgt_out)
{
    int32_t bv5[5];
    for (int k = 0; k < 5; k++) {
        if (sf == 0 && prev_v && !fj) {
            bv5[k] = ((int32_t)t2c->prev_bv5_q15[k] + bv5_q15_in[k] + 1) >> 1;
        } else {
            bv5[k] = bv5_q15_in[k];
        }
    }

    uint64_t e_lo_m = 1ULL;
    uint64_t e_hi_m = 1ULL;
    for (int b = 3; b < 33; b++) {
        e_lo_m += (uint64_t)((int64_t)mag129[b] * (int64_t)mag129[b]);
    }
    for (int b = 64; b < 120; b++) {
        e_hi_m += (uint64_t)((int64_t)mag129[b] * (int64_t)mag129[b]);
    }
    if (e_hi_m * 20ULL > e_lo_m * 7ULL) {
        bv5[0] = (bv5[0] * 30147) >> 15;
        bv5[1] = (bv5[1] * 21299) >> 15;
        bv5[2] = (bv5[2] *  6554) >> 15;
        bv5[3] = 0;
        bv5[4] = 0;
    } else if (e_hi_m * 50ULL > e_lo_m * 7ULL) {
        bv5[1] = (bv5[1] * 29491) >> 15;
        bv5[2] = (bv5[2] * 19661) >> 15;
        bv5[3] = (bv5[3] *  9830) >> 15;
        bv5[4] = 0;
    }

    if ((sf == 0 && !prev_v) || (sf == 1 && next_is_uv)) {
        bv5[0] = (bv5[0] * 30147) >> 15;
        bv5[1] = (bv5[1] * 26214) >> 15;
        bv5[2] >>= 1;
        bv5[3] >>= 2;
        bv5[4] = 0;
    }

    int32_t v_raw[129];
    v_raw[0] = 0;
    v_raw[128] = 0;
    for (int b = 1; b < 128; b++) {
        if (b <= 16)      v_raw[b] = bv5[0];
        else if (b <= 32) v_raw[b] = bv5[1];
        else if (b <= 64) v_raw[b] = bv5[2];
        else if (b <= 96) v_raw[b] = bv5[3];
        else              v_raw[b] = bv5[4];
    }

    v_bin_q15[0] = 0;   nv_bin_q15[0] = 32768;
    v_bin_q15[128] = 0; nv_bin_q15[128] = 32768;
    uint64_t e_v = 0ULL;
    uint64_t e_n = 0ULL;
    for (int b = 1; b < 128; b++) {
        int32_t s5 = 0;
        int lo = (b > 2) ? (b - 2) : 1;
        int hi = (b < 126) ? (b + 2) : 127;
        for (int j = lo; j <= hi; j++) {
            s5 += v_raw[j];
        }
        int32_t vb = t2c_clamp32_range(s5 / (hi - lo + 1), 0, 32768);
        if (b > 24) {
            vb = (int32_t)(((int64_t)vb * (int64_t)g_lapse_mbe_coh_q15[coh_i][b] + 16384LL) >> 15);
        }
        v_bin_q15[b] = vb;
        uint32_t rem2 = (vb >= 32768) ? 0U : (uint32_t)(1073741824ULL - (uint64_t)vb * (uint64_t)vb);
        int32_t nvb = (int32_t)lapse_isqrt32(rem2);
        nv_bin_q15[b] = nvb;

        int64_t mv = ((int64_t)mag129[b] * (int64_t)vb) >> 15;
        int64_t mn = ((int64_t)mag129[b] * (int64_t)nvb) >> 15;
        e_v += (uint64_t)(mv * mv);
        e_n += (uint64_t)(mn * mn);
    }
    *e_v_tgt_out = e_v;
    *e_n_tgt_out = e_n;
}

static int t2c_setup_dec_frame(
    lapse_voc_dec_t *dec,
    lapse_t2c_t *t2c,
    const lapse_voc_20ms_t *frame,
    const lapse_rx_voc_item_t *la0,
    int has_la1,
    int wb_mode,
    uint16_t *prev_rms_out,
    int *cur_v_out,
    int *prev_v_out,
    int *next_is_uv_out,
    int *fj_out,
    int *vt_out)
{
    uint16_t r1 = frame->rms_10ms[0];
    uint16_t r2 = frame->rms_10ms[1];
    if (!dec->initialized) {
        memset(dec->ola_tail, 0, sizeof(dec->ola_tail));
        memset(t2c->ola16_tail, 0, sizeof(t2c->ola16_tail));
        memcpy(dec->prev_dct_q5, frame->u.dct_q5, sizeof(dec->prev_dct_q5));
        dec->prev_rms2     = r1;
        dec->prev_rms      = r1;
        dec->prev_band_v   = frame->band_v;
        dec->prev_w0_q16   = 0;
        dec->f0_phase_q16  = 0U;
        dec->last_was_mbe  = frame->is_mbe;
        dec->initialized   = 1U;
        t2c->wb_active     = wb_mode ? 1U : 0U;
    }

    uint16_t prev_rms = dec->prev_rms2;
    if (r1 < 1U && r2 < 1U && prev_rms < 1U) {
        return 0;
    }

    uint8_t bv         = frame->band_v;
    int     cur_v      = ((bv & 1U) != 0U) ? 1 : 0;
    int     prev_v     = ((dec->prev_band_v & 1U) != 0U) ? 1 : 0;
    int     next_is_uv = ((frame->vmode & 2U) != 0U) ? 1 : 0;
    if (has_la1 && ((la0->voc.band_v & 1U) == 0U)) {
        next_is_uv = 1;
    }

    *prev_rms_out   = prev_rms;
    *cur_v_out      = cur_v;
    *prev_v_out     = prev_v;
    *next_is_uv_out = next_is_uv;
    *fj_out = ((uint32_t)r1 * 2U > (uint32_t)prev_rms * 5U) ||
              (prev_rms < 20U) ||
              ((uint32_t)r1 * 5U < (uint32_t)prev_rms * 2U);
    *vt_out = (cur_v != prev_v);
    return 1;
}

static void t2c_commit_dec_frame(
    lapse_voc_dec_t *dec,
    const lapse_voc_20ms_t *frame,
    uint32_t prng)
{
    dec->prng_state = prng;
    memcpy(dec->prev_dct_q5, frame->u.dct_q5, sizeof(dec->prev_dct_q5));
    dec->prev_rms2      = frame->rms_10ms[1];
    dec->prev_rms       = frame->rms_10ms[1];
    dec->prev_band_v    = frame->band_v;
    dec->prev_lag_code7 = frame->lag_code7;
    dec->last_was_mbe   = frame->is_mbe;
    dec->plc_frames     = 0U;
}

/*
 * Tier-2C v4 Narrowband 8 kHz MBE Synthesizer (k <= 6 coherent lock + low-crest dispersion)
 */
static void t2c_synth_mbe_hd_20ms(
    lapse_voc_dec_t *dec,
    lapse_t2c_t *t2c,
    const t2c_enh_params_t *p,
    uint8_t gear,
    const lapse_rx_voc_item_t *la0,
    int16_t pcm[LAPSE_FRAME_SAMPLES])
{
    const lapse_voc_20ms_t *frame = &p->enh;
    uint16_t r1 = frame->rms_10ms[0];
    uint16_t r2 = frame->rms_10ms[1];
    int coh_i  = (frame->is_mbe >= 2U) ? 1 : 0;

    uint16_t prev_rms = 0U;
    int cur_v = 0, prev_v = 0, next_is_uv = 0, fj = 0, vt = 0;
    if (!t2c_setup_dec_frame(dec, t2c, frame, la0, p->has_la1, 0,
                             &prev_rms, &cur_v, &prev_v, &next_is_uv, &fj, &vt)) {
        for (int n = 0; n < 80; n++) {
            pcm[n] = dec->ola_tail[n];
            dec->ola_tail[n] = 0;
        }
        memset(&pcm[80], 0, 80U * sizeof(int16_t));
        dec->prev_rms2 = 0U; dec->prev_rms = 0U; dec->prev_w0_q16 = 0;
        dec->prev_band_v = 0U; dec->plc_frames = 0U;
        return;
    }

    int32_t out_buf[240];
    for (int n = 0; n < 80; n++) out_buf[n] = (int32_t)dec->ola_tail[n];
    memset(&out_buf[80], 0, 160U * sizeof(int32_t));

    int32_t w0_tgt   = cur_v ? (int32_t)((1024ULL << 20) / (uint64_t)p->lag_q4) : 0;
    int32_t w0_start = w0_tgt;
    if (cur_v && dec->prev_w0_q16 > 0 && lapse_abs32(w0_tgt - dec->prev_w0_q16) < ((w0_tgt * 3) >> 3)) {
        w0_start = dec->prev_w0_q16;
    }
    int32_t w0_mid = (w0_start + w0_tgt) >> 1;

    uint32_t prng = dec->prng_state;
    for (int sf = 0; sf < 2; sf++) {
        int pos = sf * 80;
        int32_t mag129[129];
        uint32_t sr = t2c_compute_sf_env_129(dec, frame, sf, r1, r2, prev_rms, fj, vt,
                                             cur_v, gear, 0, mag129);
        if (sr < 1U) {
            if (!cur_v) dec->prev_w0_q16 = 0;
            continue;
        }

        if (cur_v) {
            int32_t v_bin_q15[129], nv_bin_q15[129];
            uint64_t e_v_tgt = 0ULL, e_n_tgt = 0ULL;
            t2c_compute_v_bins_129(t2c, sf, prev_v, fj, next_is_uv, coh_i, p->bv5_q15,
                                   mag129, v_bin_q15, nv_bin_q15, &e_v_tgt, &e_n_tgt);

            int32_t w0s = (sf == 0) ? w0_start : w0_mid;
            int32_t w0e = (sf == 0) ? w0_mid : w0_tgt;
            prng = prng * 1664525UL + 1013904223UL;
            int32_t j_q15 = ((int32_t)((prng >> 16) & 0xFFFFU) - 32768) / 400;
            w0e += (int32_t)(((int64_t)w0e * (int64_t)j_q15) >> 15);
            int32_t w_avg = (w0s + w0e) >> 1;
            if (w_avg < 1) w_avg = 1;

            int64_t dw_chirp = (int64_t)(w0e - w0s);
            uint32_t phi_n[160];
            for (int n = 0; n < 160; n++) {
                int32_t d80  = n - 80;
                int64_t quad = (dw_chirp * (int64_t)(d80 * d80 - 1600)) / 320LL;
                int64_t p64  = (int64_t)dec->f0_phase_q16 + (int64_t)w_avg * (int64_t)(n - 40) + quad;
                phi_n[n] = (uint32_t)p64 & 0x03FFFFFFU;
            }
            dec->f0_phase_q16 = (dec->f0_phase_q16 + 80U * (uint32_t)w_avg) & 0x03FFFFFFU;
            dec->prev_w0_q16  = w0e;

            uint32_t lag_eff_q4 = (uint32_t)((1024ULL << 20) / (uint64_t)w_avg);
            if (lag_eff_q4 < 320U)  lag_eff_q4 = 320U;
            if (lag_eff_q4 > 2352U) lag_eff_q4 = 2352U;
            int K = (int)((49U * lag_eff_q4) / 1600U);
            if (K < 1)  K = 1;
            if (K > 70) K = 70;

            int32_t yv_coh[160];
            memset(yv_coh, 0, sizeof(yv_coh));

            for (int k = 1; k <= K; k++) {
                uint32_t bin_q8 = (uint32_t)(((uint64_t)k << 20) / (uint64_t)lag_eff_q4);
                uint32_t b0     = bin_q8 >> 8;
                uint32_t frac   = bin_q8 & 255U;
                if (b0 >= 127U) break;

                int32_t Ak = (int32_t)(((uint64_t)(256U - frac) * (uint64_t)mag129[b0] +
                                        (uint64_t)frac * (uint64_t)mag129[b0 + 1U]) >> 8);
                int32_t vk = (int32_t)(((uint32_t)(256U - frac) * (uint32_t)v_bin_q15[b0] +
                                        (uint32_t)frac * (uint32_t)v_bin_q15[b0 + 1U]) >> 8);
                if (vk < 1638 || Ak < 1) continue;

                int32_t ac = (int32_t)(((int64_t)Ak * (int64_t)vk) >> 15);
                if (ac >= 1) {
                    uint32_t ph_off = g_lapse_ola_disp_q16[k];
                    for (int n = 0; n < 160; n++) {
                        uint32_t ang = (((uint32_t)k * phi_n[n] + ph_off) >> 16) + 256U;
                        yv_coh[n] += (int32_t)(((int64_t)ac * (int64_t)g_lapse_sin_q15[ang & 1023U]) >> 15);
                    }
                }
            }

            int32_t yn[160];
            memset(yn, 0, sizeof(yn));
            if (e_n_tgt > 0ULL) {
                int32_t mn_peak = 1;
                for (int m = 1; m < 128; m++) {
                    int32_t mn = (int32_t)(((int64_t)mag129[m] * (int64_t)nv_bin_q15[m]) >> 15);
                    if (mn > mn_peak) mn_peak = mn;
                }
                int32_t re_n[256], im_n[256];
                re_n[0] = 0; im_n[0] = 0; re_n[128] = 0; im_n[128] = 0;
                for (int m = 1; m < 128; m++) {
                    int32_t mn = (int32_t)(((int64_t)mag129[m] * (int64_t)nv_bin_q15[m]) >> 15);
                    if (mn <= 0) {
                        re_n[m] = 0; im_n[m] = 0; re_n[256 - m] = 0; im_n[256 - m] = 0;
                        continue;
                    }
                    int32_t am = (int32_t)(((int64_t)mn * 131072LL) / (int64_t)mn_peak);
                    prng = prng * 1664525UL + 1013904223UL;
                    uint32_t ang = (prng >> 22) & 1023U;
                    int32_t xr = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[(ang + 256U) & 1023U]) >> 15);
                    int32_t xi = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[ang]) >> 15);
                    re_n[m] = xr; im_n[m] = xi; re_n[256 - m] = xr; im_n[256 - m] = -xi;
                }
                lapse_fft256_q15(re_n, im_n, 1);
                for (int n = 0; n < 160; n++) {
                    int32_t c0 = (int32_t)g_lapse_sin_q15[((phi_n[n] >> 16) + 256U) & 1023U];
                    int32_t env_q15 = 32268 + (int32_t)(((int64_t)8067 * (int64_t)c0) >> 15);
                    yn[n] = (int32_t)(((int64_t)re_n[n] * (int64_t)env_q15) >> 15);
                }
            }

            uint64_t pv = 0ULL, pn = 0ULL;
            for (int n = 0; n < 160; n++) {
                int64_t sv = (int64_t)yv_coh[n];
                pv += (uint64_t)(sv * sv);
                pn += (uint64_t)((int64_t)yn[n] * (int64_t)yn[n]);
            }
            uint32_t rv  = lapse_isqrt64(pv / 160ULL);
            uint32_t rn  = lapse_isqrt64(pn / 160ULL);
            uint32_t tv  = lapse_isqrt64(e_v_tgt);
            uint32_t tn  = lapse_isqrt64(e_n_tgt);
            uint32_t tot = lapse_isqrt64(e_v_tgt + e_n_tgt);
            if (tot < 1U) tot = 1U;

            int64_t cv_q15 = (rv > 0U && tv > 0U) ? (int64_t)(((uint64_t)tv << 15) / (uint64_t)tot) : 0LL;
            int64_t cn_q15 = (rn > 0U && tn > 0U) ? (int64_t)(((uint64_t)tn << 15) / (uint64_t)tot) : 0LL;
            for (int n = 0; n < 160; n++) {
                int64_t vc_u = (cv_q15 > 0LL) ? (((int64_t)yv_coh[n] * cv_q15) / (int64_t)rv) : 0LL;
                int64_t vn_u = (cn_q15 > 0LL) ? (((int64_t)yn[n]     * cn_q15) / (int64_t)rn) : 0LL;
                int64_t w_comb = (vc_u * (int64_t)t2c_ola_v_q15(n) + vn_u * (int64_t)t2c_ola_n_q15(n)) >> 15;
                out_buf[pos + n] += (int32_t)((w_comb * (int64_t)sr) >> 15);
            }
        } else {
            dec->prev_w0_q16 = 0;
            int32_t re_n[256], im_n[256];
            re_n[0] = 0; im_n[0] = 0; re_n[128] = 0; im_n[128] = 0;
            for (int m = 1; m < 128; m++) {
                int32_t am = mag129[m] * 32;
                prng = prng * 1664525UL + 1013904223UL;
                uint32_t ang = (prng >> 22) & 1023U;
                int32_t xr = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[(ang + 256U) & 1023U]) >> 15);
                int32_t xi = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[ang]) >> 15);
                re_n[m] = xr; im_n[m] = xi; re_n[256 - m] = xr; im_n[256 - m] = -xi;
            }
            lapse_fft256_q15(re_n, im_n, 1);

            uint64_t en = 0ULL;
            for (int n = 0; n < 160; n++) en += (uint64_t)((int64_t)re_n[n] * (int64_t)re_n[n]);
            uint32_t rn = lapse_isqrt64(en / 160ULL);
            if (rn < 1U) rn = 1U;
            int32_t sr_uv = (int32_t)(((int64_t)sr * 282LL) >> 8);
            for (int n = 0; n < 160; n++) {
                int64_t s = ((int64_t)re_n[n] * (int64_t)t2c_ola_n_q15(n)) >> 15;
                out_buf[pos + n] += (int32_t)((s * (int64_t)sr_uv) / (int64_t)rn);
            }
        }
    }

    for (int n = 0; n < 160; n++) pcm[n] = lapse_sat16(out_buf[n]);
    for (int n = 0; n < 80; n++)  dec->ola_tail[n] = lapse_sat16(out_buf[160 + n]);
    t2c_commit_dec_frame(dec, frame, prng);
}

/* Extend 0..4 kHz mag129 into 16 kHz 257-bin spectrum (3.94..7.62 kHz neural BWE) */
static void t2c_extend_mag_wb257(
    const int32_t mag129[129],
    const int32_t hb_rel_q5[LAPSE_T2C_HB_BANDS],
    int cur_v,
    uint8_t gear,
    uint32_t sr,
    int32_t mag257[257])
{
    static const int k_hb_centers[8] = { 133, 148, 163, 178, 193, 208, 223, 238 };
    for (int b = 0; b < 128; b++) {
        mag257[b] = mag129[b];
    }
    for (int b = 128; b <= 256; b++) {
        mag257[b] = 0;
    }

    uint64_t e_anc = 0ULL;
    for (int b = 84; b <= 118; b++) {
        e_anc += (uint64_t)((int64_t)mag129[b] * (int64_t)mag129[b]);
    }
    int32_t anc_rms = (int32_t)lapse_isqrt64(e_anc / 35ULL);
    if (!cur_v) {
        uint64_t e_mid = 0ULL;
        for (int b = 56; b <= 83; b++) {
            e_mid += (uint64_t)((int64_t)mag129[b] * (int64_t)mag129[b]);
        }
        int32_t mid_anc = (int32_t)(((uint64_t)lapse_isqrt64(e_mid / 28ULL) * 70ULL) / 100ULL);
        if (mid_anc > anc_rms) anc_rms = mid_anc;
    }
    if (anc_rms < 16) anc_rms = 16;

    int32_t hb_use[LAPSE_T2C_HB_BANDS];
    for (int k = 0; k < (int)LAPSE_T2C_HB_BANDS; k++) {
        int32_t off_q5 = cur_v ? ((gear == LAPSE_GEAR_1) ? -20 : -8) : 0;
        int32_t hi = cur_v
            ? (((gear == LAPSE_GEAR_1) ? -176 : -148) - k * 24)
            : (((gear == LAPSE_GEAR_1) ? 24 : 48) - k * 14);
        int32_t lo = cur_v ? -1280 : -1152;
        if (!cur_v && sr < 160U) {
            off_q5 -= 64;
            hi -= 160;
        }
        hb_use[k] = t2c_clamp32_range(hb_rel_q5[k] + off_q5, lo, hi);
    }

    int32_t hb_max = cur_v ? 2560 : 9216;
    for (int b = 116; b <= 245; b++) {
        int32_t db_val;
        if (b <= k_hb_centers[0]) {
            db_val = hb_use[0];
        } else if (b >= k_hb_centers[7]) {
            db_val = hb_use[7] - (b - k_hb_centers[7]) * 48;
        } else {
            int idx = (b - k_hb_centers[0]) / 15;
            if (idx < 0) idx = 0;
            if (idx > 6) idx = 6;
            int x0 = k_hb_centers[idx];
            int x1 = k_hb_centers[idx + 1];
            db_val = hb_use[idx] + (((hb_use[idx + 1] - hb_use[idx]) * (b - x0)) / (x1 - x0));
        }
        int32_t m_hb = (int32_t)(((int64_t)anc_rms * (int64_t)lapse_mbe_db_q5_to_mag_q12(db_val)) >> 12);
        if (b >= 239) {
            int32_t tap = 246 - b; /* linear 7/7 -> 1/7 taper cleanly into 7.69 kHz stopband */
            m_hb = (m_hb * tap) / 8;
        }
        if (m_hb > hb_max) m_hb = hb_max;
        if (b < 134) {
            int32_t w_hb = b - 115; /* 1..18 / 19 blend across 3.62..4.16 kHz */
            int32_t m_lo = (b < 128) ? mag129[b] : ((mag129[127] * (134 - b)) / 6);
            mag257[b] = (m_lo * (19 - w_hb) + m_hb * w_hb) / 19;
        } else {
            mag257[b] = m_hb;
        }
    }
}

/*
 * Tier-2C v4 Wideband 16 kHz MBE Synthesizer (50-7,600 Hz, 320-sample 10 ms-hop COLA)
 */
static void t2c_synth_mbe_wb16_20ms(
    lapse_voc_dec_t *dec,
    lapse_t2c_t *t2c,
    const t2c_enh_params_t *p,
    uint8_t gear,
    const lapse_rx_voc_item_t *la0,
    int16_t pcm[LAPSE_T2C_WB_FRAME_SAMPLES])
{
    const lapse_voc_20ms_t *frame = &p->enh;
    uint16_t r1 = frame->rms_10ms[0];
    uint16_t r2 = frame->rms_10ms[1];
    int coh_i  = (frame->is_mbe >= 2U) ? 1 : 0;

    uint16_t prev_rms = 0U;
    int cur_v = 0, prev_v = 0, next_is_uv = 0, fj = 0, vt = 0;
    if (!t2c_setup_dec_frame(dec, t2c, frame, la0, p->has_la1, 1,
                             &prev_rms, &cur_v, &prev_v, &next_is_uv, &fj, &vt)) {
        for (int n = 0; n < (int)LAPSE_T2C_WB_HALF_SAMPLES; n++) {
            pcm[n] = t2c->ola16_tail[n];
            t2c->ola16_tail[n] = 0;
        }
        memset(&pcm[LAPSE_T2C_WB_HALF_SAMPLES], 0, (size_t)LAPSE_T2C_WB_HALF_SAMPLES * sizeof(int16_t));
        memset(dec->ola_tail, 0, sizeof(dec->ola_tail));
        dec->prev_rms2 = 0U; dec->prev_rms = 0U; dec->prev_w0_q16 = 0;
        dec->prev_band_v = 0U; dec->plc_frames = 0U;
        return;
    }

    int32_t out_buf[480];
    for (int n = 0; n < 160; n++) out_buf[n] = (int32_t)t2c->ola16_tail[n];
    memset(&out_buf[160], 0, 320U * sizeof(int32_t));

    int32_t w0_tgt   = cur_v ? (int32_t)(((1024ULL << 20) / (uint64_t)p->lag_q4) >> 1) : 0;
    int32_t w0_start = w0_tgt;
    if (cur_v && dec->prev_w0_q16 > 0 && lapse_abs32(w0_tgt - dec->prev_w0_q16) < ((w0_tgt * 3) >> 3)) {
        w0_start = dec->prev_w0_q16;
    }
    int32_t w0_mid = (w0_start + w0_tgt) >> 1;

    uint32_t prng = dec->prng_state;
    for (int sf = 0; sf < 2; sf++) {
        int pos = sf * 160;
        int32_t mag129[129];
        uint32_t sr = t2c_compute_sf_env_129(dec, frame, sf, r1, r2, prev_rms, fj, vt,
                                             cur_v, gear, 1, mag129);
        if (sr < 1U) {
            if (!cur_v) dec->prev_w0_q16 = 0;
            continue;
        }

        int32_t mag257[257];
        t2c_extend_mag_wb257(mag129, p->hb_rel_q5, cur_v, gear, sr, mag257);

        if (cur_v) {
            int32_t v_bin129[129], nv_bin129[129];
            uint64_t e_v_tgt = 0ULL, e_n_bb = 0ULL;
            t2c_compute_v_bins_129(t2c, sf, prev_v, fj, next_is_uv, coh_i, p->bv5_q15,
                                   mag129, v_bin129, nv_bin129, &e_v_tgt, &e_n_bb);

            int32_t v_bin257[257], nv_bin257[257];
            uint64_t e_n_hb = 0ULL;
            for (int b = 0; b < 128; b++) {
                v_bin257[b]  = v_bin129[b];
                nv_bin257[b] = nv_bin129[b];
            }
            for (int b = 128; b <= 256; b++) {
                v_bin257[b]  = 0;
                nv_bin257[b] = 32768;
                if (b <= 245) {
                    int64_t mn = (int64_t)mag257[b];
                    e_n_hb += (uint64_t)(mn * mn);
                }
            }

            int32_t w0s = (sf == 0) ? w0_start : w0_mid;
            int32_t w0e = (sf == 0) ? w0_mid : w0_tgt;
            prng = prng * 1664525UL + 1013904223UL;
            int32_t j_q15 = ((int32_t)((prng >> 16) & 0xFFFFU) - 32768) / 400;
            w0e += (int32_t)(((int64_t)w0e * (int64_t)j_q15) >> 15);
            int32_t w_avg = (w0s + w0e) >> 1;
            if (w_avg < 1) w_avg = 1;

            int64_t dw_chirp = (int64_t)(w0e - w0s);
            uint32_t phi_n[320];
            for (int n = 0; n < 320; n++) {
                int32_t d160 = n - 160;
                int64_t quad = (dw_chirp * (int64_t)(d160 * d160 - 6400)) / 640LL;
                int64_t p64  = (int64_t)dec->f0_phase_q16 + (int64_t)w_avg * (int64_t)(n - 80) + quad;
                phi_n[n] = (uint32_t)p64 & 0x03FFFFFFU;
            }
            dec->f0_phase_q16 = (dec->f0_phase_q16 + 160U * (uint32_t)w_avg) & 0x03FFFFFFU;
            dec->prev_w0_q16  = w0e;

            uint32_t lag16_q4 = (uint32_t)((1024ULL << 20) / (uint64_t)w_avg);
            if (lag16_q4 < 640U)  lag16_q4 = 640U;
            if (lag16_q4 > 4704U) lag16_q4 = 4704U;
            int K = (int)((49U * lag16_q4) / 3200U);
            if (K < 1)  K = 1;
            if (K > 71) K = 71;

            int32_t yv_coh[320];
            memset(yv_coh, 0, sizeof(yv_coh));

            for (int k = 1; k <= K; k++) {
                uint32_t bin_q8 = (uint32_t)(((uint64_t)k << 21) / (uint64_t)lag16_q4);
                uint32_t b0     = bin_q8 >> 8;
                uint32_t frac   = bin_q8 & 255U;
                if (b0 >= 127U) break;

                int32_t Ak = (int32_t)(((uint64_t)(256U - frac) * (uint64_t)mag257[b0] +
                                        (uint64_t)frac * (uint64_t)mag257[b0 + 1U]) >> 8);
                int32_t vk = (int32_t)(((uint32_t)(256U - frac) * (uint32_t)v_bin257[b0] +
                                        (uint32_t)frac * (uint32_t)v_bin257[b0 + 1U]) >> 8);
                if (vk < 1638 || Ak < 1) continue;

                int32_t ac = (int32_t)(((int64_t)Ak * (int64_t)vk) >> 15);
                if (ac >= 1) {
                    uint32_t ph_off = g_lapse_ola_disp_q16[k];
                    for (int n = 0; n < 320; n++) {
                        uint32_t ang = (((uint32_t)k * phi_n[n] + ph_off) >> 16) + 256U;
                        yv_coh[n] += (int32_t)(((int64_t)ac * (int64_t)g_lapse_sin_q15[ang & 1023U]) >> 15);
                    }
                }
            }

            int32_t yn[320];
            memset(yn, 0, sizeof(yn));
            uint64_t e_n_tot = e_n_bb + e_n_hb;
            if (e_n_tot > 0ULL) {
                int32_t mn_peak = 1;
                for (int m = 1; m <= 245; m++) {
                    int32_t mn = (int32_t)(((int64_t)mag257[m] * (int64_t)nv_bin257[m]) >> 15);
                    if (mn > mn_peak) mn_peak = mn;
                }
                int32_t re_n[512], im_n[512];
                memset(re_n, 0, sizeof(re_n));
                memset(im_n, 0, sizeof(im_n));
                for (int m = 1; m <= 245; m++) {
                    int32_t mn = (int32_t)(((int64_t)mag257[m] * (int64_t)nv_bin257[m]) >> 15);
                    if (mn <= 0) continue;
                    int32_t am = (int32_t)(((int64_t)mn * 131072LL) / (int64_t)mn_peak);
                    prng = prng * 1664525UL + 1013904223UL;
                    uint32_t ang = (prng >> 22) & 1023U;
                    int32_t xr = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[(ang + 256U) & 1023U]) >> 15);
                    int32_t xi = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[ang]) >> 15);
                    re_n[m] = xr; im_n[m] = xi; re_n[512 - m] = xr; im_n[512 - m] = -xi;
                }
                t2c_fft512_q15(re_n, im_n, 1);
                for (int n = 0; n < 320; n++) {
                    int32_t c0 = (int32_t)g_lapse_sin_q15[((phi_n[n] >> 16) + 256U) & 1023U];
                    int32_t env_q15 = 32268 + (int32_t)(((int64_t)8067 * (int64_t)c0) >> 15);
                    yn[n] = (int32_t)(((int64_t)re_n[n] * (int64_t)env_q15) >> 15);
                }
            }

            uint64_t pv = 0ULL, pn = 0ULL;
            for (int n = 0; n < 320; n++) {
                int64_t sv = (int64_t)yv_coh[n];
                pv += (uint64_t)(sv * sv);
                pn += (uint64_t)((int64_t)yn[n] * (int64_t)yn[n]);
            }
            uint32_t rv     = lapse_isqrt64(pv / 320ULL);
            uint32_t rn     = lapse_isqrt64(pn / 320ULL);
            uint32_t tv     = lapse_isqrt64(e_v_tgt);
            uint32_t tn_tot = lapse_isqrt64(e_n_tot);
            uint32_t tot_bb = lapse_isqrt64(e_v_tgt + e_n_bb);
            if (tot_bb < 1U) tot_bb = 1U;

            int64_t cv_q15 = (rv > 0U && tv > 0U)     ? (int64_t)(((uint64_t)tv     << 15) / (uint64_t)tot_bb) : 0LL;
            int64_t cn_q15 = (rn > 0U && tn_tot > 0U) ? (int64_t)(((uint64_t)tn_tot << 15) / (uint64_t)tot_bb) : 0LL;
            for (int n = 0; n < 320; n++) {
                int64_t vc_u = (cv_q15 > 0LL) ? (((int64_t)yv_coh[n] * cv_q15) / (int64_t)rv) : 0LL;
                int64_t vn_u = (cn_q15 > 0LL) ? (((int64_t)yn[n]     * cn_q15) / (int64_t)rn) : 0LL;
                int64_t w_comb = (vc_u * (int64_t)t2c_ola16_v_q15(n) + vn_u * (int64_t)t2c_ola16_n_q15(n)) >> 15;
                out_buf[pos + n] += (int32_t)((w_comb * (int64_t)sr) >> 15);
            }
        } else {
            dec->prev_w0_q16 = 0;
            uint64_t e_bb = 1ULL, e_wb = 0ULL;
            for (int m = 1; m <= 127; m++) e_bb += (uint64_t)((int64_t)mag257[m] * (int64_t)mag257[m]);
            e_wb = e_bb;
            for (int m = 128; m <= 245; m++) e_wb += (uint64_t)((int64_t)mag257[m] * (int64_t)mag257[m]);

            int32_t re_n[512], im_n[512];
            memset(re_n, 0, sizeof(re_n));
            memset(im_n, 0, sizeof(im_n));
            for (int m = 1; m <= 245; m++) {
                int32_t am = mag257[m] * 32;
                if (am <= 0) continue;
                prng = prng * 1664525UL + 1013904223UL;
                uint32_t ang = (prng >> 22) & 1023U;
                int32_t xr = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[(ang + 256U) & 1023U]) >> 15);
                int32_t xi = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[ang]) >> 15);
                re_n[m] = xr; im_n[m] = xi; re_n[512 - m] = xr; im_n[512 - m] = -xi;
            }
            t2c_fft512_q15(re_n, im_n, 1);

            uint64_t en = 0ULL;
            for (int n = 0; n < 320; n++) en += (uint64_t)((int64_t)re_n[n] * (int64_t)re_n[n]);
            uint32_t rn = lapse_isqrt64(en / 320ULL);
            if (rn < 1U) rn = 1U;
            uint32_t base_uv_q8 = (gear == LAPSE_GEAR_1) ? 282U : 256U;
            uint32_t wb_ratio_q8 = (uint32_t)(((uint64_t)base_uv_q8 * (uint64_t)lapse_isqrt64((e_wb << 16) / e_bb)) >> 8);
            uint32_t max_uv_q8 = (gear == LAPSE_GEAR_1) ? 352U : 320U;
            if (wb_ratio_q8 > max_uv_q8) wb_ratio_q8 = max_uv_q8;
            int32_t sr_uv = (int32_t)(((int64_t)sr * (int64_t)wb_ratio_q8) >> 8);
            for (int n = 0; n < 320; n++) {
                int64_t s = ((int64_t)re_n[n] * (int64_t)t2c_ola16_n_q15(n)) >> 15;
                out_buf[pos + n] += (int32_t)((s * (int64_t)sr_uv) / (int64_t)rn);
            }
        }
    }

    for (int n = 0; n < 320; n++) pcm[n] = lapse_sat16(out_buf[n]);
    for (int n = 0; n < 160; n++) t2c->ola16_tail[n] = lapse_sat16(out_buf[320 + n]);
    t2c_commit_dec_frame(dec, frame, prng);
}

void lapse_t2c_synth_20ms(
    lapse_voc_dec_t *dec,
    lapse_t2c_t *t2c,
    const lapse_voc_20ms_t *frame,
    uint8_t gear,
    const lapse_rx_voc_item_t *lookahead,
    uint8_t n_lookahead,
    int16_t pcm[LAPSE_FRAME_SAMPLES])
{
    if (t2c == NULL || !t2c->enabled) {
        lapse_voc_synth_20ms(dec, frame, pcm);
        return;
    }

    uint16_t r1 = frame->rms_10ms[0];
    uint16_t r2 = frame->rms_10ms[1];
    if (r1 < 1U && r2 < 1U) {
        if (t2c->silent_frames < 20U) t2c->silent_frames++;
        t2c_decay_and_clear_ctx(t2c, (t2c->silent_frames >= 2U) ? 2 : 0);
        lapse_voc_synth_20ms(dec, frame, pcm);
        return;
    }
    t2c->silent_frames = 0U;

    t2c_enh_params_t p;
    t2c_prepare_enhanced_params(t2c, frame, gear, lookahead, n_lookahead, &p);
    t2c_synth_mbe_hd_20ms(dec, t2c, &p, gear, p.has_la1 ? &lookahead[0] : NULL, pcm);
    for (int b = 0; b < 5; b++) t2c->prev_bv5_q15[b] = (int16_t)p.bv5_q15[b];
}

static void t2c_fallback_8k_to_wb16(
    lapse_t2c_t *t2c,
    const int16_t pcm8[LAPSE_FRAME_SAMPLES],
    int16_t spk_wb_pcm[LAPSE_T2C_WB_FRAME_SAMPLES])
{
    if (t2c != NULL) {
        lapse_t2c_upsample_8k_to_16k_20ms(t2c->up8_hist, pcm8, spk_wb_pcm);
        for (int n = 0; n < (int)LAPSE_T2C_WB_HALF_SAMPLES; n++) {
            spk_wb_pcm[n] = lapse_sat16((int32_t)spk_wb_pcm[n] + (int32_t)t2c->ola16_tail[n]);
            t2c->ola16_tail[n] = 0;
        }
    } else {
        for (int n = 0; n < (int)LAPSE_FRAME_SAMPLES; n++) {
            spk_wb_pcm[2 * n]     = pcm8[n];
            spk_wb_pcm[2 * n + 1] = pcm8[n];
        }
    }
}

static void t2c_plc_wb16_20ms(
    lapse_voc_dec_t *dec,
    lapse_t2c_t *t2c,
    int16_t pcm[LAPSE_T2C_WB_FRAME_SAMPLES])
{
    uint8_t next_plc = (dec->plc_frames < 20U) ? (uint8_t)(dec->plc_frames + 1U) : 20U;
    uint16_t decayed_rms = (uint16_t)(((uint32_t)dec->prev_rms * 200U) >> 8);

    for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
        dec->prev_dct_q5[d] = (int16_t)(dec->prev_dct_q5[d] - (dec->prev_dct_q5[d] >> 3));
    }
    if (next_plc > 10U || decayed_rms < 16U) {
        decayed_rms = 0U;
        memset(dec->prev_dct_q5, 0, sizeof(dec->prev_dct_q5));
    }
    dec->g1_prev_ph_v = 0U;
    memset(dec->g1_prev_dct_q5, 0, sizeof(dec->g1_prev_dct_q5));
    memset(dec->ar2_prev_dct_q5, 0, sizeof(dec->ar2_prev_dct_q5));

    t2c_enh_params_t p;
    memset(&p, 0, sizeof(p));
    p.enh.is_mbe      = (dec->last_was_mbe != 0U) ? dec->last_was_mbe : 1U;
    memcpy(p.enh.u.dct_q5, dec->prev_dct_q5, sizeof(p.enh.u.dct_q5));
    p.enh.rms_10ms[0] = decayed_rms;
    p.enh.rms_10ms[1] = decayed_rms;
    p.enh.rms_target  = decayed_rms;
    p.enh.band_v      = (next_plc <= 3U && (dec->prev_band_v & 1U)) ? dec->prev_band_v : 0U;
    p.enh.vmode       = (p.enh.band_v & 1U) ? 1U : 0U;
    p.enh.lag_code7   = (dec->prev_lag_code7 < 128U) ? dec->prev_lag_code7 : 64U;
    p.lag_q4          = g_lapse_mbe_lag128_q4[p.enh.lag_code7];
    for (int b = 0; b < 5; b++) {
        int32_t bv = (int32_t)t2c->prev_bv5_q15[b];
        p.bv5_q15[b] = (p.enh.band_v & (1U << b)) ? ((bv > 16384) ? bv : 32768) : 0;
    }
    for (int k = 0; k < (int)LAPSE_T2C_HB_BANDS; k++) {
        p.hb_rel_q5[k] = t2c->prev_hb_q5[k];
    }

    uint8_t gear = (dec->last_was_mbe == 3U)
                   ? LAPSE_GEAR_1
                   : ((dec->last_was_mbe == 2U) ? LAPSE_GEAR_3 : LAPSE_GEAR_2);
    t2c_synth_mbe_wb16_20ms(dec, t2c, &p, gear, NULL, pcm);
    dec->plc_frames = next_plc;
}

static void t2c_drain_wb16_silence(
    lapse_voc_dec_t *dec,
    lapse_t2c_t *t2c,
    int16_t spk_wb_pcm[LAPSE_T2C_WB_FRAME_SAMPLES])
{
    if (t2c != NULL) {
        for (int n = 0; n < (int)LAPSE_T2C_WB_HALF_SAMPLES; n++) {
            spk_wb_pcm[n] = t2c->ola16_tail[n];
            t2c->ola16_tail[n] = 0;
        }
        memset(&spk_wb_pcm[LAPSE_T2C_WB_HALF_SAMPLES], 0,
               (size_t)LAPSE_T2C_WB_HALF_SAMPLES * sizeof(int16_t));
        memset(t2c->up8_hist, 0, sizeof(t2c->up8_hist));
    } else {
        memset(spk_wb_pcm, 0, (size_t)LAPSE_T2C_WB_FRAME_SAMPLES * sizeof(int16_t));
    }
    memset(dec->ola_tail, 0, sizeof(dec->ola_tail));
    dec->prev_rms    = 0U;
    dec->prev_rms2   = 0U;
    dec->prev_vmode  = 0U;
    dec->prev_band_v = 0U;
    dec->prev_w0_q16 = 0;
}

void lapse_t2c_synth_wb_20ms(
    lapse_voc_dec_t *dec,
    lapse_t2c_t *t2c,
    const lapse_voc_20ms_t *frame,
    uint8_t gear,
    const lapse_rx_voc_item_t *lookahead,
    uint8_t n_lookahead,
    int16_t pcm[LAPSE_T2C_WB_FRAME_SAMPLES])
{
    if (t2c == NULL || !t2c->enabled) {
        int16_t pcm8[LAPSE_FRAME_SAMPLES];
        lapse_voc_synth_20ms(dec, frame, pcm8);
        t2c_fallback_8k_to_wb16(t2c, pcm8, pcm);
        return;
    }

    uint16_t r1 = frame->rms_10ms[0];
    uint16_t r2 = frame->rms_10ms[1];
    if (r1 < 1U && r2 < 1U) {
        if (t2c->silent_frames < 20U) t2c->silent_frames++;
        t2c_decay_and_clear_ctx(t2c, (t2c->silent_frames >= 2U) ? 2 : 0);
        memset(t2c->up8_hist, 0, sizeof(t2c->up8_hist));
        t2c_enh_params_t p;
        memset(&p, 0, sizeof(p));
        p.enh        = *frame;
        p.enh.band_v = 0U;
        p.enh.vmode  = 0U;
        p.lag_q4     = 960U;
        t2c_synth_mbe_wb16_20ms(dec, t2c, &p, gear, NULL, pcm);
        return;
    }
    t2c->silent_frames = 0U;

    t2c_enh_params_t p;
    t2c_prepare_enhanced_params(t2c, frame, gear, lookahead, n_lookahead, &p);
    t2c_synth_mbe_wb16_20ms(dec, t2c, &p, gear, p.has_la1 ? &lookahead[0] : NULL, pcm);
    for (int b = 0; b < 5; b++) t2c->prev_bv5_q15[b] = (int16_t)p.bv5_q15[b];
}

void lapse_t2c_rx_process_20ms(
    lapse_session_t *sess,
    lapse_t2c_t *t2c,
    const int16_t line_rx_pcm[LAPSE_FRAME_SAMPLES],
    int16_t spk_pcm[LAPSE_FRAME_SAMPLES])
{
    lapse_rx_ingest_20ms(sess, line_rx_pcm);

    lapse_rx_voc_item_t it;
    lapse_rx_voc_item_t lookahead[11];
    uint8_t n_items = lapse_rx_pop_voc_20ms(sess, &it, lookahead, 11U);
    if (n_items != 0U) {
        if (it.is_plc) {
            if (t2c != NULL && t2c->enabled) {
                t2c_decay_and_clear_ctx(t2c, 3);
            }
            lapse_voc_plc_20ms(&sess->voc_dec, spk_pcm);
        } else if (t2c != NULL && t2c->enabled) {
            lapse_t2c_synth_20ms(&sess->voc_dec, t2c, &it.voc, it.gear,
                                  lookahead, (uint8_t)(n_items - 1U), spk_pcm);
        } else {
            lapse_voc_synth_20ms(&sess->voc_dec, &it.voc, spk_pcm);
        }
    } else {
        if (sess->link.state == LAPSE_STATE_ESTABLISHED &&
            sess->link.consec_mac_fail < 2U &&
            sess->voc_dec.prev_rms > 16U &&
            sess->voc_dec.plc_frames < 6U) {
            if (t2c != NULL && t2c->enabled) {
                t2c_decay_and_clear_ctx(t2c, 3);
            }
            lapse_voc_plc_20ms(&sess->voc_dec, spk_pcm);
        } else {
            if (t2c != NULL && t2c->enabled && sess->voc_dec.prev_rms == 0U && sess->voc_dec.prev_rms2 == 0U) {
                t2c_decay_and_clear_ctx(t2c, 2);
            }
            lapse_voc_dec_drain_silence(&sess->voc_dec, spk_pcm);
        }
    }
}

void lapse_t2c_rx_process_wb_20ms(
    lapse_session_t *sess,
    lapse_t2c_t *t2c,
    const int16_t line_rx_pcm[LAPSE_FRAME_SAMPLES],
    int16_t spk_wb_pcm[LAPSE_T2C_WB_FRAME_SAMPLES])
{
    int want_wb = (t2c != NULL && t2c->enabled) ? 1 : 0;
    if (t2c != NULL && (int)t2c->wb_active != want_wb) {
        memset(t2c->up8_hist, 0, sizeof(t2c->up8_hist));
        if (want_wb) {
            if (sess->voc_dec.prev_w0_q16 > 0) {
                sess->voc_dec.prev_w0_q16 >>= 1;
            }
            for (int n = 0; n < 80; n++) {
                int16_t s0 = sess->voc_dec.ola_tail[n];
                int16_t s1 = (n + 1 < 80) ? sess->voc_dec.ola_tail[n + 1] : 0;
                t2c->ola16_tail[2 * n]     = s0;
                t2c->ola16_tail[2 * n + 1] = (int16_t)(((int32_t)s0 + (int32_t)s1) >> 1);
            }
            memset(sess->voc_dec.ola_tail, 0, sizeof(sess->voc_dec.ola_tail));
            t2c->wb_active = 1U;
        } else {
            if (sess->voc_dec.prev_w0_q16 > 0) {
                sess->voc_dec.prev_w0_q16 <<= 1;
            }
            for (int n = 0; n < 80; n++) {
                sess->voc_dec.ola_tail[n] = t2c->ola16_tail[2 * n];
            }
            memset(t2c->ola16_tail, 0, sizeof(t2c->ola16_tail));
            t2c->wb_active = 0U;
        }
    }

    lapse_rx_ingest_20ms(sess, line_rx_pcm);

    lapse_rx_voc_item_t it;
    lapse_rx_voc_item_t lookahead[11];
    uint8_t n_items = lapse_rx_pop_voc_20ms(sess, &it, lookahead, 11U);
    int16_t pcm8[LAPSE_FRAME_SAMPLES];
    if (n_items != 0U) {
        if (it.is_plc) {
            if (t2c != NULL && t2c->enabled) {
                t2c_decay_and_clear_ctx(t2c, 3);
                t2c_plc_wb16_20ms(&sess->voc_dec, t2c, spk_wb_pcm);
            } else {
                lapse_voc_plc_20ms(&sess->voc_dec, pcm8);
                t2c_fallback_8k_to_wb16(t2c, pcm8, spk_wb_pcm);
            }
        } else if (t2c != NULL && t2c->enabled) {
            lapse_t2c_synth_wb_20ms(&sess->voc_dec, t2c, &it.voc, it.gear,
                                     lookahead, (uint8_t)(n_items - 1U), spk_wb_pcm);
        } else {
            lapse_voc_synth_20ms(&sess->voc_dec, &it.voc, pcm8);
            t2c_fallback_8k_to_wb16(t2c, pcm8, spk_wb_pcm);
        }
    } else {
        if (sess->link.state == LAPSE_STATE_ESTABLISHED &&
            sess->link.consec_mac_fail < 2U &&
            sess->voc_dec.prev_rms > 16U &&
            sess->voc_dec.plc_frames < 6U) {
            if (t2c != NULL && t2c->enabled) {
                t2c_decay_and_clear_ctx(t2c, 3);
                t2c_plc_wb16_20ms(&sess->voc_dec, t2c, spk_wb_pcm);
            } else {
                lapse_voc_plc_20ms(&sess->voc_dec, pcm8);
                t2c_fallback_8k_to_wb16(t2c, pcm8, spk_wb_pcm);
            }
        } else {
            if (t2c != NULL && t2c->enabled) {
                if (sess->voc_dec.prev_rms == 0U && sess->voc_dec.prev_rms2 == 0U) {
                    t2c_decay_and_clear_ctx(t2c, 2);
                }
                t2c_drain_wb16_silence(&sess->voc_dec, t2c, spk_wb_pcm);
            } else {
                lapse_voc_dec_drain_silence(&sess->voc_dec, pcm8);
                t2c_fallback_8k_to_wb16(t2c, pcm8, spk_wb_pcm);
            }
        }
    }
}
