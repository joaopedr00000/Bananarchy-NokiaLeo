/*
 * liblapse - Fixed-Point Speech Vocoders (Unified Mel-28 MBE, 100% Integer C99, Zero malloc, No FPU):
 *   - Gear 3 / 2P (1200 bps, 36 B/SF): High-Resolution Mel-28 Perceptually-Weighted HD MBE
 *     (20D DCT, 6-stage M=4 trellis closed-loop freq-dep AR-1 Beam-8 MSVQ with
 *     pitch-donated Stages 4-5, 4-state 5-band voicing, voiced-only re-anchoring
 *     half-sample pitch, Viterbi 10 ms sub-frame RMS, zero-tilt formant contrast).
 *   - Gear 2 (500 bps, 15 B/SF): High-Resolution Mel-28 Perceptually-Weighted MBE
 *     (18D DCT, 8-stage M=4 trellis Beam-16->8 exact-Q5 self-healing AR-2
 *     with silent-pair +20b donation, 28-band Mel peak-band reranking, 2-tier HF
 *     voicing, voiced-only re-anchoring pair pitch, Viterbi base-6 RMS).
 *   - Gear 1 (266.7 bps, 8 B/SF): 18D Pure-Voicing Trajectory Mel-28 PhMBE
 *     (7/12/15b Nested [16,32] Half-SF Peak+Drop RMS, 8b vuv256 + 0/2b
 *     pure-run split, 0/6/9b lin/curve/island pitch, 38..57b M=2 closed-loop
 *     AR-1/Abs 18D MSVQ + center-to-center trajectory).
 */

#include "lapse_vocoder.h"
#include <string.h>

/* Minimum LSP separation in Q15: 180 (~22 Hz) in F1/F2 band, 300 (~37 Hz) above 2.5 kHz */
#define VOC_LSP_MIN_SEP     180
#define VOC_LSP_MIN_SEP_HI  300
#define VOC_LSP_MIN_VAL     280
#define VOC_LSP_MAX_VAL     31800

/* ---------------- Bitstream Helpers (LSB-First) ---------------- */

static void put_bits_lsb(uint8_t *buf, uint32_t *bit_pos, uint32_t val, uint8_t nbits)
{
    uint32_t bp = *bit_pos;
    for (uint8_t i = 0U; i < nbits; i++) {
        if ((val >> i) & 1UL) {
            buf[bp >> 3] |= (uint8_t)(1U << (bp & 7U));
        }
        bp++;
    }
    *bit_pos = bp;
}

static uint32_t get_bits_lsb(const uint8_t *buf, uint32_t *bit_pos, uint8_t nbits)
{
    uint32_t bp = *bit_pos;
    uint32_t val = 0UL;
    for (uint8_t i = 0U; i < nbits; i++) {
        if ((buf[bp >> 3] >> (bp & 7U)) & 1U) {
            val |= (1UL << i);
        }
        bp++;
    }
    *bit_pos = bp;
    return val;
}

/* ---------------- Overflow-Free Q14 Biquad & PRNG Helpers ---------------- */

static inline int16_t biquad_q14_step(
    int16_t x,
    int32_t z[2],
    int32_t b0, int32_t b1, int32_t b2,
    int32_t a1, int32_t a2)
{
    /* State z[0], z[1] in Q12; Q4 feedback + trunc-to-zero eliminates high-Q DC limit cycles,
     * and saturating only the returned int16_t prevents feedback ringing on 0 dBFS peaks. */
    int64_t num  = ((int64_t)b0 * (int64_t)x) + ((int64_t)z[0] << 2);
    int64_t y_q4 = num / 1024LL;
    if (y_q4 >  2097152LL) y_q4 =  2097152LL;
    if (y_q4 < -2097152LL) y_q4 = -2097152LL;
    int64_t nz0 = (((int64_t)b1 * (int64_t)x * 16LL - (int64_t)a1 * y_q4) / 64LL) + (int64_t)z[1];
    int64_t nz1 = (((int64_t)b2 * (int64_t)x * 16LL - (int64_t)a2 * y_q4) / 64LL);
    z[0] = (int32_t)nz0;
    z[1] = (int32_t)nz1;
    int32_t yi = (int32_t)(y_q4 / 16LL);
    return lapse_sat16(yi);
}

/* ---------------- Cosine, Chebyshev LSP & Levinson-Durbin ---------------- */

static int16_t cos_from_ang_q15(int32_t ang_q15)
{
    if (ang_q15 < 0) ang_q15 = 0;
    if (ang_q15 > 32768) ang_q15 = 32768;
    uint32_t idx0 = ((uint32_t)ang_q15 >> 6);
    uint32_t frac = ((uint32_t)ang_q15 & 63U);
    uint32_t c0 = (idx0 + LAPSE_LUT_QUARTER) & LAPSE_LUT_MASK;
    uint32_t c1 = (c0 + 1U) & LAPSE_LUT_MASK;
    int32_t v0 = g_lapse_sin_q15[c0];
    int32_t v1 = g_lapse_sin_q15[c1];
    return (int16_t)(v0 + (((v1 - v0) * (int32_t)frac) >> 6));
}

static int32_t eval_cheb5(const int32_t f[6], int16_t x_q15)
{
    int64_t x  = (int64_t)x_q15;
    int64_t b5 = f[0];
    int64_t b4 = ((x * b5) >> 14) + f[1];
    int64_t b3 = ((x * b4) >> 14) - b5 + f[2];
    int64_t b2 = ((x * b3) >> 14) - b4 + f[3];
    int64_t b1 = ((x * b2) >> 14) - b3 + f[4];
    int64_t c  = ((x * b1) >> 15) - b2 + (f[5] >> 1);
    if (c > 2147483647LL) c = 2147483647LL;
    if (c < -2147483647LL) c = -2147483647LL;
    return (int32_t)c;
}

static void enforce_lsp_stability(int16_t lsp[LAPSE_LPC_ORDER])
{
    if (lsp[0] < VOC_LSP_MIN_VAL) lsp[0] = VOC_LSP_MIN_VAL;
    for (int i = 1; i < (int)LAPSE_LPC_ORDER; i++) {
        int16_t sep = (i >= 6) ? VOC_LSP_MIN_SEP_HI : VOC_LSP_MIN_SEP;
        if (lsp[i] < lsp[i - 1] + sep) {
            lsp[i] = (int16_t)(lsp[i - 1] + sep);
        }
    }
    if (lsp[LAPSE_LPC_ORDER - 1] > VOC_LSP_MAX_VAL) {
        lsp[LAPSE_LPC_ORDER - 1] = VOC_LSP_MAX_VAL;
        for (int i = (int)LAPSE_LPC_ORDER - 2; i >= 0; i--) {
            int16_t sep = (i + 1 >= 6) ? VOC_LSP_MIN_SEP_HI : VOC_LSP_MIN_SEP;
            if (lsp[i] > lsp[i + 1] - sep) {
                lsp[i] = (int16_t)(lsp[i + 1] - sep);
            }
        }
    }
}

int lapse_lpc_to_lsp_q15(const int16_t a_q12[LAPSE_LPC_ORDER + 1], int16_t lsp_q15[LAPSE_LPC_ORDER])
{
    int32_t f1[6];
    int32_t f2[6];

    f1[0] = 1 << 16;
    f2[0] = 1 << 16;
    for (int i = 1; i <= 5; i++) {
        int32_t ai  = (int32_t)a_q12[i] << 4;
        int32_t a11 = (int32_t)a_q12[11 - i] << 4;
        f1[i] = ai + a11 - f1[i - 1];
        f2[i] = ai - a11 + f2[i - 1];
    }

    int n_roots = 0;
    int poly = 0;
    const int32_t *cur_f = f1;
    int32_t prev_val = eval_cheb5(cur_f, g_lapse_cheb_cos_q15[0]);

    for (int m = 1; m <= 128 && n_roots < (int)LAPSE_LPC_ORDER; m++) {
        int32_t val = eval_cheb5(cur_f, g_lapse_cheb_cos_q15[m]);

        if ((prev_val > 0 && val <= 0) || (prev_val < 0 && val >= 0) || val == 0) {
            int32_t ang_lo = (m - 1) << 8;
            int32_t ang_hi = m << 8;
            int32_t v_lo = prev_val;
            for (int it = 0; it < 4; it++) {
                int32_t ang_mid = (ang_lo + ang_hi) >> 1;
                int32_t v_mid = eval_cheb5(cur_f, cos_from_ang_q15(ang_mid));
                if ((v_lo > 0 && v_mid <= 0) || (v_lo < 0 && v_mid >= 0)) {
                    ang_hi = ang_mid;
                } else {
                    ang_lo = ang_mid;
                    v_lo = v_mid;
                }
            }
            int32_t root = (ang_lo + ang_hi) >> 1;
            if (root < VOC_LSP_MIN_VAL) root = VOC_LSP_MIN_VAL;
            if (root > VOC_LSP_MAX_VAL) root = VOC_LSP_MAX_VAL;
            lsp_q15[n_roots++] = (int16_t)root;

            poly ^= 1;
            cur_f = (poly == 0) ? f1 : f2;
            prev_val = eval_cheb5(cur_f, g_lapse_cheb_cos_q15[m]);

            if (n_roots < (int)LAPSE_LPC_ORDER) {
                int32_t v_at_root = eval_cheb5(cur_f, cos_from_ang_q15(root));
                if ((v_at_root > 0 && prev_val <= 0) || (v_at_root < 0 && prev_val >= 0)) {
                    int32_t a_lo = root;
                    int32_t a_hi = m << 8;
                    int32_t vl = v_at_root;
                    for (int it = 0; it < 4; it++) {
                        int32_t a_mid = (a_lo + a_hi) >> 1;
                        int32_t vm = eval_cheb5(cur_f, cos_from_ang_q15(a_mid));
                        if ((vl > 0 && vm <= 0) || (vl < 0 && vm >= 0)) {
                            a_hi = a_mid;
                        } else {
                            a_lo = a_mid;
                            vl = vm;
                        }
                    }
                    int32_t r2 = (a_lo + a_hi) >> 1;
                    if (r2 < VOC_LSP_MIN_VAL) r2 = VOC_LSP_MIN_VAL;
                    if (r2 > VOC_LSP_MAX_VAL) r2 = VOC_LSP_MAX_VAL;
                    lsp_q15[n_roots++] = (int16_t)r2;
                    poly ^= 1;
                    cur_f = (poly == 0) ? f1 : f2;
                    prev_val = eval_cheb5(cur_f, g_lapse_cheb_cos_q15[m]);
                }
            }
        } else {
            prev_val = val;
        }
    }

    if (n_roots != (int)LAPSE_LPC_ORDER) {
        return 0;
    }
    enforce_lsp_stability(lsp_q15);
    return 1;
}

void lapse_lsp_to_lpc_q12(const int16_t lsp_q15[LAPSE_LPC_ORDER], int16_t a_q12[LAPSE_LPC_ORDER + 1])
{
    int64_t p[11];
    int64_t q[11];
    memset(p, 0, sizeof(p));
    memset(q, 0, sizeof(q));
    p[0] = 1LL << 24;
    q[0] = 1LL << 24;

    for (int k = 0; k < 5; k++) {
        int64_t b1 = -2LL * (int64_t)cos_from_ang_q15(lsp_q15[2 * k]);
        int64_t b2 = -2LL * (int64_t)cos_from_ang_q15(lsp_q15[2 * k + 1]);
        int deg = 2 * (k + 1);
        for (int j = deg; j >= 1; j--) {
            int64_t p_m2 = (j >= 2) ? p[j - 2] : 0;
            int64_t q_m2 = (j >= 2) ? q[j - 2] : 0;
            p[j] = p[j] + ((b1 * p[j - 1]) >> 15) + p_m2;
            q[j] = q[j] + ((b2 * q[j - 1]) >> 15) + q_m2;
        }
    }

    a_q12[0] = 4096;
    for (int i = 1; i <= (int)LAPSE_LPC_ORDER; i++) {
        int64_t pi = p[i] + p[i - 1];
        int64_t qi = q[i] - q[i - 1];
        int64_t ai_q24 = (pi + qi) >> 1;
        int64_t ai_q12 = (ai_q24 >= 0) ? ((ai_q24 + (1LL << 11)) >> 12)
                                       : -((-ai_q24 + (1LL << 11)) >> 12);
        a_q12[i] = lapse_sat16((int32_t)ai_q12);
    }
}

/* ---------------- Shared OLA Windows & 256-pt Integer FFT ---------------- */

static inline int16_t ola_v_q15(int n)
{
    return (n < 80) ? g_lapse_ola_v_half_q15[n] : g_lapse_ola_v_half_q15[159 - n];
}

static inline int16_t ola_n_q15(int n)
{
    return (n < 80) ? g_lapse_ola_n_half_q15[n] : g_lapse_ola_n_half_q15[159 - n];
}

static inline uint32_t bitrev8(uint32_t x)
{
    x = ((x & 0x55U) << 1) | ((x & 0xAAU) >> 1);
    x = ((x & 0x33U) << 2) | ((x & 0xCCU) >> 2);
    return ((x & 0x0FU) << 4) | ((x & 0xF0U) >> 4);
}

/*
 * 100% Fixed-Point 256-Point Radix-2 Complex FFT / IFFT
 * Uses g_lapse_sin_q15[1024] with >> 1 per butterfly stage (total 1/256 scaling).
 */
void lapse_fft256_q15(int32_t re[256], int32_t im[256], int inverse)
{
    for (uint32_t i = 0U; i < 256U; i++) {
        uint32_t j = bitrev8(i);
        if (i < j) {
            int32_t tr = re[i]; re[i] = re[j]; re[j] = tr;
            int32_t ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    for (uint32_t len = 2U; len <= 256U; len <<= 1) {
        uint32_t half = len >> 1;
        uint32_t step = 1024U / len;
        for (uint32_t i = 0U; i < 256U; i += len) {
            for (uint32_t j = 0U; j < half; j++) {
                uint32_t ang = (j * step) & LAPSE_LUT_MASK;
                int32_t wr = (int32_t)g_lapse_sin_q15[(ang + LAPSE_LUT_QUARTER) & LAPSE_LUT_MASK];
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

static int g1_rms_to_q2_exact(uint16_t rms)
{
    if (rms <= 1U) {
        return 0;
    }
    if ((int32_t)rms >= (int32_t)g_lapse_rms_lut[31]) {
        return 124;
    }
    if ((int32_t)rms <= (int32_t)g_lapse_rms_lut[1]) {
        return (int)(((int32_t)rms * 4 + ((int32_t)g_lapse_rms_lut[1] >> 1)) /
                     (int32_t)g_lapse_rms_lut[1]);
    }
    int lo = 1;
    while (lo < 30 && (int32_t)g_lapse_rms_lut[lo + 1] <= (int32_t)rms) {
        lo++;
    }
    int32_t r0 = (int32_t)g_lapse_rms_lut[lo];
    int32_t r1 = (int32_t)g_lapse_rms_lut[lo + 1];
    int32_t span = (r1 > r0) ? (r1 - r0) : 1;
    int32_t frac = (((int32_t)rms - r0) * 4 + (span >> 1)) / span;
    if (frac < 0) frac = 0;
    if (frac > 4) frac = 4;
    int v = lo * 4 + (int)frac;
    return (v > 124) ? 124 : v;
}

static uint16_t g1_rms_from_q2idx(int v_q2)
{
    if (v_q2 <= 2) {
        return 0U;
    }
    if (v_q2 >= 124) {
        return (uint16_t)g_lapse_rms_lut[31];
    }
    int idx = v_q2 >> 2;
    int rem = v_q2 & 3;
    int32_t r0 = (idx == 0) ? 0 : (int32_t)g_lapse_rms_lut[idx];
    int32_t r1 = (int32_t)g_lapse_rms_lut[idx + 1];
    return (uint16_t)((r0 * (4 - rem) + r1 * rem + 2) >> 2);
}

void lapse_voc_enc_init(lapse_voc_enc_t *enc)
{
    memset(enc, 0, sizeof(*enc));
    enc->mbe_prev_lag = 60U;
}

void lapse_voc_dec_init(lapse_voc_dec_t *dec)
{
    memset(dec, 0, sizeof(*dec));
    dec->prng_state     = 0x12345678UL;
    dec->prev_lag_code7 = 64U;
    dec->last_was_mbe   = 1U;
}

/* ---------------- High-Resolution Mel-28 MBE Fixed-Point Helpers ---------------- */

int32_t lapse_mbe_log2_u64_q8(uint64_t x)
{
    if (x <= 1ULL) {
        return 0;
    }
    int msb = 0;
    uint64_t t = x;
    if (t >= (1ULL << 32)) { t >>= 32; msb += 32; }
    if (t >= (1ULL << 16)) { t >>= 16; msb += 16; }
    if (t >= (1ULL <<  8)) { t >>=  8; msb +=  8; }
    if (t >= (1ULL <<  4)) { t >>=  4; msb +=  4; }
    if (t >= (1ULL <<  2)) { t >>=  2; msb +=  2; }
    if (t >= (1ULL <<  1)) { msb += 1; }

    uint32_t frac6;
    if (msb >= 6) {
        frac6 = (uint32_t)((x >> (msb - 6)) & 63ULL);
    } else {
        frac6 = (uint32_t)((x << (6 - msb)) & 63ULL);
    }
    return ((int32_t)msb << 8) + (int32_t)g_lapse_log2_q8[frac6];
}

/* Convert power (x > 0) to 10*log10(x) in Q5 dB (1/32 dB resolution) */
int32_t lapse_mbe_pow_to_db_q5(uint64_t x)
{
    int32_t l2_q8 = lapse_mbe_log2_u64_q8(x);
    return (int32_t)(((int64_t)l2_q8 * 98641LL + 131072LL) >> 18);
}

/* Convert relative dB (Q5) to linear magnitude in Q12 (0 dB -> 4096) */
int32_t lapse_mbe_db_q5_to_mag_q12(int32_t db_q5)
{
    if (db_q5 < -1280) db_q5 = -1280;
    if (db_q5 >  1280) db_q5 =  1280;
    int32_t l2_q8 = (db_q5 * 1361 + ((db_q5 >= 0) ? 512 : -512)) / 1024;
    int32_t sh = l2_q8 + (12 << 8);
    if (sh < 0) sh = 0;
    if (sh > (18 << 8)) sh = (18 << 8);
    int e = sh >> 8;
    int f6 = (sh >> 2) & 63;
    uint32_t m_q12 = g_lapse_exp2_frac_q12[f6];
    if (e >= 12) {
        return (int32_t)(m_q12 << (e - 12));
    }
    return (int32_t)(m_q12 >> (12 - e));
}

static uint8_t mbe_rms_to_idx64(uint16_t rms)
{
    if (rms < 20U) {
        return 0U;
    }
    uint8_t best_i = 1U;
    int32_t best_d = 1000000;
    for (uint8_t i = 1U; i < 64U; i++) {
        int32_t d = (int32_t)rms - (int32_t)g_lapse_mbe_rms64[i];
        if (d < 0) d = -d;
        if (d < best_d) {
            best_d = d;
            best_i = i;
        }
    }
    return best_i;
}

static uint8_t mbe_lag_q4_to_code7(uint16_t lag_q4)
{
    uint8_t best_i = 0U;
    int32_t best_d = 1000000;
    for (uint8_t i = 0U; i < 128U; i++) {
        int32_t d = (int32_t)lag_q4 - (int32_t)g_lapse_mbe_lag128_q4[i];
        if (d < 0) d = -d;
        if (d < best_d) {
            best_d = d;
            best_i = i;
        }
    }
    return best_i;
}

/* Balanced perceptual formant dimension weights (Q8, 256 = 1.0x) */
static const uint16_t g_mbe_w20_q8[LAPSE_MBE_DCT_DIM] = {
    256U, 264U, 276U, 300U, 333U, 358U, 372U, 376U, 376U, 368U,
    358U, 348U, 338U, 328U, 316U, 304U, 294U, 284U, 274U, 266U
};

/* Deterministic descending RMS index sort (ties broken by lower frame/pair index) */
static void sort_desc_rms_idx(const uint16_t *rms, int n, int *order)
{
    for (int i = 0; i < n; i++) {
        order[i] = i;
    }
    for (int i = 0; i < n - 1; i++) {
        for (int j = i + 1; j < n; j++) {
            if (rms[order[j]] > rms[order[i]] ||
                (rms[order[j]] == rms[order[i]] && order[j] < order[i])) {
                int t = order[i];
                order[i] = order[j];
                order[j] = t;
            }
        }
    }
}

/* Normalized lag autocorrelation in Q14 (-16384..+16384) over arbitrary length buffer */
static int32_t mbe_norm_corr_len_q14(const int16_t *x, int len, int lag)
{
    if (lag >= len) return 0;
    int64_t dot = 0LL;
    uint64_t ea = 1ULL;
    uint64_t eb = 1ULL;
    for (int n = lag; n < len; n++) {
        int64_t a = (int64_t)x[n];
        int64_t b = (int64_t)x[n - lag];
        dot += a * b;
        ea  += (uint64_t)(a * a);
        eb  += (uint64_t)(b * b);
    }
    uint64_t den = (uint64_t)lapse_isqrt64(ea) * (uint64_t)lapse_isqrt64(eb);
    if (den == 0ULL) return 0;
    int64_t r = (dot * 16384LL) / (int64_t)den;
    if (r >  16384LL) r =  16384LL;
    if (r < -16384LL) r = -16384LL;
    return (int32_t)r;
}

static int32_t mbe_norm_corr_q14(const int16_t x[240], int lag)
{
    return mbe_norm_corr_len_q14(x, 240, lag);
}

static void mbe_analyze_20ms_from_hpf(
    lapse_voc_enc_t *enc,
    const int16_t xh_full[320],
    uint8_t frame_idx_in_sf,
    int do_dct,
    lapse_voc_sf_in_t *sf_in)
{
    /* 1. Filter current 160 HPF samples into 5 MELPe subbands (8 biquad sections) */
    int16_t sb240[5][240];
    for (int b = 0; b < 5; b++) {
        memcpy(sb240[b], enc->band_hist[b], 80U * sizeof(int16_t));
    }

    for (int n = 0; n < (int)LAPSE_FRAME_SAMPLES; n++) {
        int16_t x = xh_full[160 + n];
        const int32_t *c;
        /* Band 0: 0..500 Hz (1 section) */
        c = g_lapse_mbe_biquad_q14[0];
        int16_t b0 = biquad_q14_step(x, enc->band_z[0], c[0], c[1], c[2], c[3], c[4]);
        /* Band 1: 500..1000 Hz (2 sections) */
        c = g_lapse_mbe_biquad_q14[1];
        int16_t t1 = biquad_q14_step(x, enc->band_z[1], c[0], c[1], c[2], c[3], c[4]);
        c = g_lapse_mbe_biquad_q14[2];
        int16_t b1 = biquad_q14_step(t1, enc->band_z[2], c[0], c[1], c[2], c[3], c[4]);
        /* Band 2: 1000..2000 Hz (2 sections) */
        c = g_lapse_mbe_biquad_q14[3];
        int16_t t2 = biquad_q14_step(x, enc->band_z[3], c[0], c[1], c[2], c[3], c[4]);
        c = g_lapse_mbe_biquad_q14[4];
        int16_t b2 = biquad_q14_step(t2, enc->band_z[4], c[0], c[1], c[2], c[3], c[4]);
        /* Band 3: 2000..3000 Hz (2 sections) */
        c = g_lapse_mbe_biquad_q14[5];
        int16_t t3 = biquad_q14_step(x, enc->band_z[5], c[0], c[1], c[2], c[3], c[4]);
        c = g_lapse_mbe_biquad_q14[6];
        int16_t b3 = biquad_q14_step(t3, enc->band_z[6], c[0], c[1], c[2], c[3], c[4]);
        /* Band 4: 3000..4000 Hz (1 section) */
        c = g_lapse_mbe_biquad_q14[7];
        int16_t b4 = biquad_q14_step(x, enc->band_z[7], c[0], c[1], c[2], c[3], c[4]);

        sb240[0][80 + n] = b0;
        sb240[1][80 + n] = b1;
        sb240[2][80 + n] = b2;
        sb240[3][80 + n] = b3;
        sb240[4][80 + n] = b4;
    }

    for (int b = 0; b < 5; b++) {
        memcpy(enc->band_hist[b], &sb240[b][160], 80U * sizeof(int16_t));
    }

    /* 2. Centered 240-sample segment (&xh_full[80]) + 2 x 10 ms sub-frame RMS & core consonant gate */
    const int16_t *seg240 = &xh_full[80];
    uint64_t e1 = 0ULL, e2 = 0ULL;
    for (int n = 40; n < 200; n++) {
        uint64_t sq = (uint64_t)((int64_t)seg240[n] * (int64_t)seg240[n]);
        if (n < 120) e1 += sq;
        else         e2 += sq;
    }
    uint32_t r1       = lapse_isqrt64(e1 / 80ULL);
    uint32_t r2       = lapse_isqrt64(e2 / 80ULL);
    uint32_t rms_core = lapse_isqrt64((e1 + e2) / 160ULL);
    if (r1 > 32767U) r1 = 32767U;
    if (r2 > 32767U) r2 = 32767U;
    sf_in->mbe_rms_10ms[frame_idx_in_sf][0] = (uint16_t)r1;
    sf_in->mbe_rms_10ms[frame_idx_in_sf][1] = (uint16_t)r2;

    int zc = 0;
    for (int n = 41; n < 200; n++) {
        if ((seg240[n] >= 0) != (seg240[n - 1] >= 0)) {
            zc++;
        }
    }
    uint64_t eb[5];
    for (int b = 0; b < 5; b++) {
        uint64_t sum_b = 0ULL;
        for (int n = 40; n < 200; n++) {
            int64_t v = (int64_t)sb240[b][n];
            sum_b += (uint64_t)(v * v);
        }
        eb[b] = (sum_b / 160ULL) + 1ULL;
    }
    uint64_t e_lo  = eb[0] + eb[1];
    uint64_t e_hi  = eb[3] + eb[4];
    uint64_t e_tot = eb[0] + eb[1] + eb[2] + eb[3] + eb[4];

    int force_uv = (rms_core < 180U)
                || (zc > 72)
                || (zc > 56 && (e_hi * 5ULL > e_lo * 2ULL))
                || (e_hi * 5ULL > e_lo * 9ULL)
                || ((eb[0] * 20ULL < e_tot) && (eb[1] * 25ULL < e_tot * 3ULL));

    /* 3. Energy/consonant-gated pitch (0..1000 Hz) + parabolic refinement + MELP 5-band voicing */
    int best_lag = (enc->mbe_prev_lag >= 20U && enc->mbe_prev_lag <= 147U) ? (int)enc->mbe_prev_lag : 60;
    uint16_t lag_q4 = (uint16_t)(best_lag << 4);
    uint8_t band_v = 0U;

    if (!force_uv) {
        int16_t s_lp[240];
        for (int n = 0; n < 240; n++) {
            s_lp[n] = lapse_sat16((int32_t)sb240[0][n] + (int32_t)sb240[1][n]);
        }
        int32_t rs_q14[148];
        memset(rs_q14, 0, sizeof(rs_q14));
        int32_t best_sc = -1000000;
        for (int lag = 20; lag <= 147; lag++) {
            int32_t r = mbe_norm_corr_q14(s_lp, lag);
            rs_q14[lag] = r;
            int32_t sc = r - (((lag - 20) * 197) / 10);
            if (enc->mbe_prev_voiced && lapse_abs32(lag - (int)enc->mbe_prev_lag) <= 6) {
                sc += 1310;
            }
            if (sc > best_sc) {
                best_sc  = sc;
                best_lag = lag;
            }
        }
        if (best_lag >= 40 && rs_q14[best_lag >> 1] > ((rs_q14[best_lag] * 80) / 100)) {
            best_lag >>= 1;
        }
        if (best_lag >= 60 && rs_q14[best_lag / 3] > ((rs_q14[best_lag] * 80) / 100)) {
            best_lag /= 3;
        }
        lag_q4 = (uint16_t)(best_lag << 4);
        if (best_lag >= 21 && best_lag <= 146) {
            int32_t y0  = rs_q14[best_lag - 1];
            int32_t y1  = rs_q14[best_lag];
            int32_t y2  = rs_q14[best_lag + 1];
            int32_t den = y0 - 2 * y1 + y2;
            if (den < -16) {
                int32_t dq4 = (8 * (y0 - y2)) / den;
                if (dq4 >  9) dq4 =  9;
                if (dq4 < -9) dq4 = -9;
                int32_t lq = (int32_t)lag_q4 + dq4;
                if (lq < 320)  lq = 320;
                if (lq > 2352) lq = 2352;
                lag_q4 = (uint16_t)lq;
            }
        }

        int32_t r0_c = mbe_norm_corr_len_q14(&sb240[0][20], 200, best_lag);
        int32_t r0_f = (mbe_norm_corr_len_q14(sb240[0], 240, best_lag) * 92) / 100;
        int32_t r0   = (r0_c > r0_f) ? r0_c : r0_f;
        int32_t r1_b = -16384;
        for (int dl = -1; dl <= 1; dl++) {
            int l = best_lag + dl;
            if (l < 20)  l = 20;
            if (l > 147) l = 147;
            int32_t c1 = mbe_norm_corr_len_q14(sb240[1], 240, l);
            if (c1 > r1_b) r1_b = c1;
        }

        int is_v = (r0 > 7864) || (r0 > 6226 && r1_b > 8192 && (e_lo * 2ULL > e_hi * 5ULL));
        if (is_v) {
            static const int32_t k_bv_th[4] = { 8192, 8847, 9503, 10650 };
            band_v = 1U;
            for (int b = 1; b <= 4; b++) {
                int32_t wr = (b == 1) ? r1_b : -16384;
                if (b > 1) {
                    for (int dl = -1; dl <= 1; dl++) {
                        int l = best_lag + dl;
                        if (l < 20)  l = 20;
                        if (l > 147) l = 147;
                        int32_t cb = mbe_norm_corr_len_q14(sb240[b], 240, l);
                        if (cb > wr) wr = cb;
                    }
                }
                int32_t env_q4[240];
                int64_t env_sum = 0LL;
                int32_t y1 = lapse_abs32((int32_t)sb240[b][0]) << 4;
                int32_t y2 = y1;
                for (int n = 0; n < 240; n++) {
                    int32_t ax = lapse_abs32((int32_t)sb240[b][n]) << 4;
                    y1 += (ax - y1) >> 2;
                    y2 += (y1 - y2) >> 2;
                    env_q4[n] = y2 >> 4;
                    env_sum  += (int64_t)env_q4[n];
                }
                int32_t env_mean = (int32_t)(env_sum / 240LL);
                int16_t env16[240];
                for (int n = 0; n < 240; n++) {
                    env16[n] = lapse_sat16(env_q4[n] - env_mean);
                }
                int32_t er = mbe_norm_corr_len_q14(env16, 240, best_lag);
                int32_t bv_sc = (wr > er) ? wr : er;
                if (bv_sc > k_bv_th[b - 1]) {
                    band_v |= (uint8_t)(1U << b);
                }
            }
            if ((e_hi * 4ULL > e_lo) || (zc > 38) || (best_lag < 28) || (rms_core < 1200U)) {
                band_v |= 0x40U; /* encoder-internal isolated voiced-glitch suspect flag */
            }
            enc->mbe_prev_voiced = 1U;
            enc->mbe_prev_lag    = (uint8_t)best_lag;
        } else {
            enc->mbe_prev_voiced = 0U;
        }
    } else {
        enc->mbe_prev_voiced = 0U;
    }

    sf_in->mbe_band_v[frame_idx_in_sf]    = band_v;
    sf_in->mbe_lag_code7[frame_idx_in_sf] = mbe_lag_q4_to_code7(lag_q4);

    if (!do_dct) {
        return;
    }

    /* 4. 28-Band Mel Log-Spectrum -> 20D Orthonormal DCT (Q5 dB, full-precision FFT)
     *    Use tight 160-sample (20 ms) centered Hann on unvoiced consonants to avoid vowel bleed. */
    int use_uv160 = ((band_v & 1U) == 0U);
    int32_t peak = 0;
    if (use_uv160) {
        for (int n = 40; n < 200; n++) {
            int32_t a = lapse_abs32((int32_t)seg240[n]);
            if (a > peak) peak = a;
        }
    } else {
        for (int n = 0; n < 240; n++) {
            int32_t a = lapse_abs32((int32_t)seg240[n]);
            if (a > peak) peak = a;
        }
    }
    if (peak < 16) {
        memset(sf_in->mbe_dct_q5[frame_idx_in_sf], 0, LAPSE_MBE_DCT_DIM * sizeof(int16_t));
        return;
    }

    int norm_shift = 0;
    while (peak < 16384 && norm_shift < 10) {
        peak <<= 1;
        norm_shift++;
    }

    int32_t re[256];
    int32_t im[256];
    memset(re, 0, sizeof(re));
    memset(im, 0, sizeof(im));
    if (use_uv160) {
        for (int n = 0; n < 160; n++) {
            int32_t w = (int32_t)ola_v_q15(n);
            int32_t s = ((int32_t)seg240[40 + n] << norm_shift);
            re[n] = (int32_t)(((int64_t)s * (int64_t)w) >> 7);
        }
    } else {
        for (int n = 0; n < 240; n++) {
            int32_t w = (n < 120) ? (int32_t)g_lapse_mbe_win240_half_q15[n]
                                  : (int32_t)g_lapse_mbe_win240_half_q15[239 - n];
            int32_t s = ((int32_t)seg240[n] << norm_shift);
            /* Pre-scale << 8 before lapse_fft256_q15 (>> 8 internally) to prevent low-bin zero truncation */
            re[n] = (int32_t)(((int64_t)s * (int64_t)w) >> 7);
        }
    }
    lapse_fft256_q15(re, im, 0);

    uint64_t pow_bin[128];
    pow_bin[0] = 0ULL;
    for (int b = 1; b < 128; b++) {
        int64_t xr = (int64_t)re[b];
        int64_t xi = (int64_t)im[b];
        pow_bin[b] = (uint64_t)(xr * xr + xi * xi) + 1ULL;
    }

    int32_t band_db_q5[LAPSE_MBE_BANDS];
    int32_t mean_acc = 0;
    for (int k = 0; k < (int)LAPSE_MBE_BANDS; k++) {
        uint8_t  st  = g_lapse_mbe_fb_start[k];
        uint8_t  len = g_lapse_mbe_fb_len[k];
        uint16_t off = g_lapse_mbe_fb_off[k];
        uint64_t acc = 0ULL;
        for (uint8_t j = 0U; j < len; j++) {
            uint64_t w = (uint64_t)g_lapse_mbe_fb_w_q15[off + j];
            acc += pow_bin[st + j] * w;
        }
        band_db_q5[k] = lapse_mbe_pow_to_db_q5(acc + 1ULL);
        mean_acc += band_db_q5[k];
    }
    int32_t mean_db = mean_acc / (int32_t)LAPSE_MBE_BANDS;
    for (int k = 0; k < (int)LAPSE_MBE_BANDS; k++) {
        band_db_q5[k] -= mean_db;
    }

    for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
        int64_t acc = 0LL;
        for (int k = 0; k < (int)LAPSE_MBE_BANDS; k++) {
            acc += (int64_t)g_lapse_mbe_dct_q14[d][k] * (int64_t)band_db_q5[k];
        }
        sf_in->mbe_dct_q5[frame_idx_in_sf][d] = lapse_sat16((int32_t)((acc + 8192LL) >> 14));
    }
}

void lapse_voc_analyze_20ms_gear(
    lapse_voc_enc_t *enc,
    const int16_t pcm[LAPSE_FRAME_SAMPLES],
    uint8_t frame_idx_in_sf,
    uint8_t gear,
    lapse_voc_sf_in_t *sf_in)
{
    (void)gear;
    if (frame_idx_in_sf >= LAPSE_VOC_G2_SUBFRAMES_PER_SF) {
        return;
    }

    int16_t xh_full[320];
    memcpy(xh_full, enc->hpf_hist, 160 * sizeof(int16_t));

    for (int n = 0; n < (int)LAPSE_FRAME_SAMPLES; n++) {
        xh_full[160 + n] = biquad_q14_step(pcm[n], enc->hpf_z, 15629, -31257, 15629, -31222, 14908);
    }
    memcpy(enc->hpf_hist, &xh_full[160], 160 * sizeof(int16_t));

    /* Unified Mel-28 MBE analysis across all gears (Gear 1, Gear 2, Gear 2P) */
    mbe_analyze_20ms_from_hpf(enc, xh_full, frame_idx_in_sf, 1, sf_in);
}

void lapse_voc_analyze_20ms(
    lapse_voc_enc_t *enc,
    const int16_t pcm[LAPSE_FRAME_SAMPLES],
    uint8_t frame_idx_in_sf,
    lapse_voc_sf_in_t *sf_in)
{
    lapse_voc_analyze_20ms_gear(enc, pcm, frame_idx_in_sf, 0U, sf_in);
}

/* Shared Viterbi ACT/STOP/ATTACK RMS and differential pitch/voicing tables for Mel-28 MBE (Gears 2 & 2P) */
static const uint8_t g_mbe_atk8[8]   = {  0U, 12U, 22U, 31U, 39U, 46U, 52U, 58U };
static const int8_t  g_mbe_step8[8]  = {  0, -18,  -9,  -4,   0,   3,   8,  16 };
static const uint8_t g_mbe_atk6[6]   = {  0U, 15U, 27U, 38U, 47U, 56U };
static const int8_t  g_mbe_step6[6]  = {  0, -16,  -6,   0,   4,  13 };
static const int8_t  g_mbe_s2_tbl[4] = { -9,  -2,   0,   7 };
static const int8_t  g_mbe_ld3_128[8] = { -8, -4, -1, 0, 1, 3, 6, 12 };
static const int8_t  g_mbe_ld3_64[8]  = { -7, -4, -2, -1, 0, 1, 3, 6 };

/* 4 canonical 5-band MELP voicing bitmasks (2 bits/frame on Gear 2P -> frees 12b for spectrum) */
static const uint8_t g_mbe_bv4[4] = {
    0x00U, 0x01U, 0x07U, 0x1FU
};

static int mbe_rms_next_state(int prev_st, int sy, int radix)
{
    if (prev_st <= 20) {
        return (radix == 8) ? (int)g_mbe_atk8[sy] : (int)g_mbe_atk6[sy];
    }
    if (sy == 0) {
        return 0;
    }
    int step = (radix == 8) ? (int)g_mbe_step8[sy] : (int)g_mbe_step6[sy];
    int ns = prev_st + step;
    if (ns < 1)  ns = 1;
    if (ns > 63) ns = 63;
    return ns;
}

/* 12-Frame 64-State Integer Viterbi ACT/STOP/ATTACK RMS Quantizer (radix=8 G2P, radix=6 G2) */
static void mbe_viterbi_rms(
    const uint8_t dm12[12],
    int radix,
    int f0_bits,
    uint8_t *q0_out,
    uint8_t sym_out[11])
{
    const int32_t INF = 1000000000;
    int32_t dp[12][64];
    uint8_t bk_st[12][64];
    uint8_t bk_sy[12][64];

    for (int s = 0; s < 64; s++) {
        dp[0][s] = INF;
        bk_st[0][s] = 0U;
        bk_sy[0][s] = 0U;
    }
    int n_q0 = 1 << f0_bits;
    for (int q0 = 0; q0 < n_q0; q0++) {
        int st = (f0_bits == 5) ? ((q0 == 0) ? 0 : (q0 * 2 + 1)) : q0;
        int32_t d = st - (int32_t)dm12[0];
        int32_t c = d * d;
        if (st == 0 && dm12[0] > 0U) c += 900;
        if (dm12[0] == 0U && st > 0) c += 8;
        if (c < dp[0][st]) {
            dp[0][st] = c;
        }
    }

    for (int k = 1; k < 12; k++) {
        for (int s = 0; s < 64; s++) {
            dp[k][s] = INF;
            bk_st[k][s] = 0U;
            bk_sy[k][s] = 0U;
        }
        int32_t tk = (int32_t)dm12[k];
        for (int ps = 0; ps < 64; ps++) {
            int32_t base = dp[k - 1][ps];
            if (base >= INF) continue;
            for (int sy = 0; sy < radix; sy++) {
                int ns = mbe_rms_next_state(ps, sy, radix);
                int32_t d = ns - tk;
                int32_t c = base + d * d;
                if (ns == 0 && tk > 0) c += 900;
                if (tk == 0 && ns > 0) c += 8;
                if (c < dp[k][ns]) {
                    dp[k][ns] = c;
                    bk_st[k][ns] = (uint8_t)ps;
                    bk_sy[k][ns] = (uint8_t)sy;
                }
            }
        }
    }

    int best_s = 0;
    int32_t best_c = dp[11][0];
    for (int s = 1; s < 64; s++) {
        if (dp[11][s] < best_c) {
            best_c = dp[11][s];
            best_s = s;
        }
    }
    int cur = best_s;
    for (int k = 11; k >= 1; k--) {
        sym_out[k - 1] = bk_sy[k][cur];
        cur = (int)bk_st[k][cur];
    }
    *q0_out = (f0_bits == 5) ? ((cur == 0) ? 0U : (uint8_t)((cur - 1) >> 1)) : (uint8_t)cur;
}

static uint8_t popcount5(uint8_t x)
{
    uint8_t c = 0U;
    for (int i = 0; i < 5; i++) {
        c = (uint8_t)(c + ((x >> i) & 1U));
    }
    return c;
}

/* Suppress isolated 1-frame voiced glitches flagged by encoder consonant heuristics */
static void mbe_filter_isolated_glitches(
    uint8_t bv_loc[12],
    const uint8_t raw_bv[12],
    uint8_t prev_sf_v)
{
    for (int k = 0; k < 12; k++) {
        bv_loc[k] = raw_bv[k];
    }
    for (int k = 0; k < 11; k++) {
        uint8_t pv = (k == 0) ? prev_sf_v : (uint8_t)(bv_loc[k - 1] & 1U);
        uint8_t nv = (uint8_t)(bv_loc[k + 1] & 1U);
        if ((bv_loc[k] & 1U) && (bv_loc[k] & 0x40U) && !pv && !nv) {
            bv_loc[k] = 0U;
        }
    }
    for (int k = 0; k < 12; k++) {
        bv_loc[k] &= 0x1FU;
    }
}

/* 3-voiced-frame median octave-jump cleaner across 240 ms superframe (code7 0..127) */
static void mbe_smooth_sf_pitch(
    const uint8_t bv_loc[12],
    const uint8_t raw_c7[12],
    uint8_t out_c7[12])
{
    int v_pos[12];
    int nv = 0;
    for (int k = 0; k < 12; k++) {
        out_c7[k] = raw_c7[k];
        if (bv_loc[k] & 1U) {
            v_pos[nv++] = k;
        }
    }
    for (int p = 1; p < nv - 1; p++) {
        int ka = v_pos[p - 1];
        int kb = v_pos[p];
        int kc = v_pos[p + 1];
        if (kc - ka <= 3) {
            int a = (int)out_c7[ka];
            int b = (int)out_c7[kb];
            int c = (int)out_c7[kc];
            int med = (a > b) ? ((b > c) ? b : ((a > c) ? c : a))
                              : ((a > c) ? a : ((b > c) ? c : b));
            if (lapse_abs32(a - c) <= 14 && lapse_abs32(b - med) > 20) {
                out_c7[kb] = (uint8_t)med;
            }
        }
    }
}

/*
 * Gear 3 / 2P (1200 bps = 288 bits = 36 bytes / 240 ms) High-Resolution Mel-28 HD MBE Layout:
 *   [24b 4-State 5-Band Voicing (12x2b) |
 *    38..62b Viterbi ACT/STOP/ATTACK 10 ms Sub-Frame RMS (5b q0 + 11x3b + 2b tilt) |
 *    0..44b Voiced-Only Re-Anchoring code7 Pitch (7b first voiced + 7b re-anchor on gap>=2 / 3b delta) |
 *    Remainder (to 288b): 6-Stage M=4 Trellis Mel-28 20D MSVQ (f0 ABS + 11x AR-1)]
 */
/* Full-beam (BEAM=16 -> top-8) 6-stage MSVQ + Mel-28 Peak-Band Reranker for Gear 2P */
static int mbe_msvq_search6_b16_top8(
    const int16_t *tgt, int dim, const uint16_t *w_q8,
    const int16_t *cb0, int n0, const int16_t *cb1, int n1,
    const int16_t *cb2, int n2, const int16_t *cb3, int n3,
    const int16_t *cb4, int n4, const int16_t *cb5, int n5,
    uint8_t out_idx[][6], int16_t out_q[][40], uint64_t out_err[])
{
    const int BEAM = 16;
    const int16_t *cbs[4] = { cb0, cb1, cb2, cb3 };
    int ns[4] = { n0, n1, n2, n3 };
    uint8_t b_i[16][6];
    int16_t b_q[16][40];
    uint64_t b_e[16];
    int nb = 1;
    memset(b_i, 0, sizeof(b_i));
    memset(b_q, 0, sizeof(b_q));
    b_e[0] = 0ULL;

    for (int st = 0; st < 4; st++) {
        if (ns[st] <= 0) {
            break;
        }
        uint8_t n_i[16][6];
        int16_t n_q[16][40];
        uint64_t n_e[16];
        for (int z = 0; z < 16; z++) {
            n_e[z] = ~0ULL;
        }
        memset(n_i, 0, sizeof(n_i));
        memset(n_q, 0, sizeof(n_q));
        int last_active = (st == 3) || (ns[st + 1] <= 0);
        int want = (last_active && n4 <= 0) ? 8 : BEAM;
        for (int b = 0; b < nb; b++) {
            int32_t rem[40];
            for (int d = 0; d < dim; d++) {
                rem[d] = (int32_t)tgt[d] - (int32_t)b_q[b][d];
            }
            for (int k = 0; k < ns[st]; k++) {
                const int16_t *c = &cbs[st][k * dim];
                uint64_t err = 0ULL;
                for (int d = 0; d < dim; d++) {
                    int64_t df = (int64_t)rem[d] - (int64_t)c[d];
                    err += (uint64_t)(df * df) * (uint64_t)w_q8[d];
                }
                if (err < n_e[want - 1]) {
                    int p = want - 1;
                    while (p > 0 && err < n_e[p - 1]) {
                        n_e[p] = n_e[p - 1];
                        memcpy(n_i[p], n_i[p - 1], 6U);
                        memcpy(n_q[p], n_q[p - 1], (size_t)dim * sizeof(int16_t));
                        p--;
                    }
                    n_e[p] = err;
                    memcpy(n_i[p], b_i[b], 6U);
                    n_i[p][st] = (uint8_t)k;
                    for (int d = 0; d < dim; d++) {
                        n_q[p][d] = lapse_sat16((int32_t)b_q[b][d] + (int32_t)c[d]);
                    }
                }
            }
        }
        nb = 0;
        for (int z = 0; z < want; z++) {
            if (n_e[z] == ~0ULL) {
                break;
            }
            b_e[z] = n_e[z];
            memcpy(b_i[z], n_i[z], 6U);
            memcpy(b_q[z], n_q[z], (size_t)dim * sizeof(int16_t));
            nb++;
        }
    }

    const int16_t *ec[2] = { cb4, cb5 };
    int en[2] = { n4, n5 };
    for (int es = 0; es < 2; es++) {
        if (en[es] <= 0) {
            break;
        }
        uint8_t n_i[8][6];
        int16_t n_q[8][40];
        uint64_t n_e[8];
        for (int z = 0; z < 8; z++) {
            n_e[z] = ~0ULL;
        }
        memset(n_i, 0, sizeof(n_i));
        memset(n_q, 0, sizeof(n_q));
        for (int b = 0; b < nb; b++) {
            int32_t rem[40];
            for (int d = 0; d < dim; d++) {
                rem[d] = (int32_t)tgt[d] - (int32_t)b_q[b][d];
            }
            for (int k = 0; k < en[es]; k++) {
                const int16_t *c = &ec[es][k * dim];
                uint64_t err = 0ULL;
                for (int d = 0; d < dim; d++) {
                    int64_t df = (int64_t)rem[d] - (int64_t)c[d];
                    err += (uint64_t)(df * df) * (uint64_t)w_q8[d];
                }
                if (err < n_e[7]) {
                    int p = 7;
                    while (p > 0 && err < n_e[p - 1]) {
                        n_e[p] = n_e[p - 1];
                        memcpy(n_i[p], n_i[p - 1], 6U);
                        memcpy(n_q[p], n_q[p - 1], (size_t)dim * sizeof(int16_t));
                        p--;
                    }
                    n_e[p] = err;
                    memcpy(n_i[p], b_i[b], 6U);
                    n_i[p][4 + es] = (uint8_t)k;
                    for (int d = 0; d < dim; d++) {
                        n_q[p][d] = lapse_sat16((int32_t)b_q[b][d] + (int32_t)c[d]);
                    }
                }
            }
        }
        nb = 0;
        for (int z = 0; z < 8; z++) {
            if (n_e[z] == ~0ULL) {
                break;
            }
            b_e[z] = n_e[z];
            memcpy(b_i[z], n_i[z], 6U);
            memcpy(b_q[z], n_q[z], (size_t)dim * sizeof(int16_t));
            nb++;
        }
    }

    int out_c = (nb < 8) ? nb : 8;
    for (int z = 0; z < out_c; z++) {
        out_err[z] = b_e[z];
        memcpy(out_idx[z], b_i[z], 6U);
        memcpy(out_q[z], b_q[z], (size_t)dim * sizeof(int16_t));
    }
    return out_c;
}

static void mel28_compute_band_weights(
    const int16_t *dct_q5,
    int n_dct,
    uint32_t fwk,
    int is_voiced,
    int is_g3,
    uint32_t w_band[LAPSE_MBE_BANDS])
{
    static const uint32_t k_mel_imp_v[LAPSE_MBE_BANDS] = {
        4U, 5U, 5U, 5U, 5U, 5U, 5U, 5U, 5U, 5U, 5U, 5U, 5U, 5U,
        5U, 5U, 5U, 5U, 5U, 5U, 5U, 4U, 4U, 4U, 4U, 4U, 3U, 3U
    };
    static const uint32_t k_mel_imp_uv[LAPSE_MBE_BANDS] = {
        2U, 3U, 3U, 4U, 4U, 4U, 5U, 5U, 5U, 5U, 5U, 5U, 6U, 6U,
        6U, 6U, 6U, 6U, 6U, 6U, 6U, 6U, 6U, 6U, 5U, 5U, 5U, 5U
    };
    const uint32_t *k_mel_imp = is_voiced ? k_mel_imp_v : k_mel_imp_uv;
    for (int k = 0; k < (int)LAPSE_MBE_BANDS; k++) {
        int64_t acc = 0LL;
        for (int d = 0; d < n_dct; d++) {
            acc += (int64_t)g_lapse_mbe_idct_q14[k][d] * (int64_t)dct_q5[d];
        }
        int32_t bdb   = (int32_t)((acc + 8192LL) >> 14);
        int32_t bdb_t = is_voiced ? (bdb + (k * 3) - 24) : (bdb + (k * 8) - 64);
        uint32_t pw;
        if (is_g3) {
            pw = (bdb_t >= 64) ? 6U : ((bdb_t >= -32) ? 5U : ((bdb_t >= -160) ? 3U : 2U));
        } else {
            pw = (bdb_t >= 48) ? 5U : ((bdb_t >= -80) ? 4U : 3U);
        }
        w_band[k] = fwk * k_mel_imp[k] * pw;
    }
}

static uint64_t mbe_band_weighted_err(
    const int16_t *err_dct_q5,
    int n_dct,
    const uint32_t w_band[LAPSE_MBE_BANDS])
{
    uint64_t tot = 0ULL;
    for (int k = 0; k < (int)LAPSE_MBE_BANDS; k++) {
        int64_t acc = 0LL;
        for (int d = 0; d < n_dct; d++) {
            acc += (int64_t)g_lapse_mbe_idct_q14[k][d] * (int64_t)err_dct_q5[d];
        }
        int64_t edb = (acc + 8192LL) >> 14;
        tot += (uint64_t)(edb * edb) * (uint64_t)w_band[k];
    }
    return tot;
}

/* Distribute donated bits to Gear 3 (1200 bps) optional stages s2..s5 with consonant priority */
static void alloc_donated_g3(
    const uint16_t rms[12],
    const uint8_t vf[12],
    const uint8_t is_abs[12],
    int extra_bits,
    int s2_n[12],
    int s3_n[12],
    int s4_n[12],
    int s5_n[12])
{
    uint16_t prio[12];
    int ord[12];
    for (int i = 0; i < 12; i++) {
        uint32_t p = rms[i];
        if (p >= 64U && !vf[i]) {
            p = (p * 5U) >> 2;
            if (p > 65535U) p = 65535U;
        }
        prio[i] = (uint16_t)p;
    }
    sort_desc_rms_idx(prio, 12, ord);
    for (int i = 0; i < 12; i++) {
        s2_n[i] = 0;
        s3_n[i] = 0;
        s4_n[i] = 0;
        s5_n[i] = 0;
    }
    int *arrs[4];
    arrs[0] = s2_n;
    arrs[1] = s3_n;
    arrs[2] = s4_n;
    arrs[3] = s5_n;
    for (int st = 0; st < 4; st++) {
        for (int r = 0; r < 12; r++) {
            int k = ord[r];
            if (rms[k] == 0U) {
                continue;
            }
            int full_cap = (st == 0 && is_abs[k]) ? 32 : 16;
            int full_b   = (full_cap == 32) ? 5 : 4;
            int prev_cap = (st == 1 && is_abs[k]) ? 32 : 16;
            if (st > 0 && arrs[st - 1][k] < prev_cap) {
                continue;
            }
            if (extra_bits >= full_b) {
                arrs[st][k] = full_cap;
                extra_bits -= full_b;
            } else if (full_cap == 32 && extra_bits >= 4) {
                arrs[st][k] = 16;
                extra_bits -= 4;
            } else if (extra_bits >= 3) {
                arrs[st][k] = 8;
                extra_bits -= 3;
            }
        }
    }
}

static inline uint8_t msvq_bits_for_n(int n_entries)
{
    if (n_entries == 128) return 7U;
    if (n_entries == 64)  return 6U;
    if (n_entries == 32)  return 5U;
    if (n_entries == 16)  return 4U;
    if (n_entries == 8)   return 3U;
    return 0U;
}

void lapse_voc_pack_sf_g2p(
    lapse_voc_enc_t *enc,
    const lapse_voc_sf_in_t *sf_in,
    uint8_t out_bytes[36])
{
    memset(out_bytes, 0, 36U);
    uint32_t bp = 0U;

    /* 1. 4-State 5-Band MELP Voicing (24 bits: 12 x 2b, glitch-filtered) */
    uint8_t bv_loc[12];
    uint8_t vf[12];
    mbe_filter_isolated_glitches(bv_loc, sf_in->mbe_band_v,
                                 (enc != NULL) ? enc->mbe_prev_sf_last_v : 0U);
    if (enc != NULL) {
        enc->mbe_prev_sf_last_v = (uint8_t)(bv_loc[11] & 1U);
    }
    for (int k = 0; k < 12; k++) {
        uint8_t bv = bv_loc[k];
        vf[k] = (uint8_t)(bv & 1U);
        uint8_t code = 0U;
        if (vf[k] != 0U) {
            uint8_t best_c = 1U;
            uint8_t best_hd = 99U;
            uint8_t mask5 = (uint8_t)(bv & 0x1FU);
            for (uint8_t c = 1U; c < 4U; c++) {
                uint8_t hd = popcount5((uint8_t)(mask5 ^ g_mbe_bv4[c]));
                if (hd < best_hd) {
                    best_hd = hd;
                    best_c = c;
                }
            }
            code = best_c;
        }
        put_bits_lsb(out_bytes, &bp, code, 2U);
    }

    /* 2. Viterbi ACT/STOP/ATTACK 10 ms Sub-Frame RMS (38..62 bits: 2b sub-delta only when active) */
    uint16_t rm12[12];
    uint16_t q_rms12[12];
    uint8_t  dm12[12];
    for (int k = 0; k < 12; k++) {
        uint64_t r1 = (uint64_t)sf_in->mbe_rms_10ms[k][0];
        uint64_t r2 = (uint64_t)sf_in->mbe_rms_10ms[k][1];
        rm12[k] = (uint16_t)lapse_isqrt64((r1 * r1 + r2 * r2) >> 1);
        dm12[k] = mbe_rms_to_idx64(rm12[k]);
    }
    uint8_t q0_rms = 0U;
    uint8_t sym8[11];
    mbe_viterbi_rms(dm12, 8, 5, &q0_rms, sym8);
    int st_r = 0;
    for (int k = 0; k < 12; k++) {
        if (k == 0) {
            put_bits_lsb(out_bytes, &bp, (uint32_t)q0_rms, 5U);
            st_r = (q0_rms == 0U) ? 0 : ((int)q0_rms * 2 + 1);
        } else {
            put_bits_lsb(out_bytes, &bp, (uint32_t)sym8[k - 1], 3U);
            st_r = mbe_rms_next_state(st_r, (int)sym8[k - 1], 8);
        }
        if (st_r > 0) {
            int db1 = (int)mbe_rms_to_idx64(sf_in->mbe_rms_10ms[k][0]) - 63;
            int db2 = (int)mbe_rms_to_idx64(sf_in->mbe_rms_10ms[k][1]) - 63;
            int sd  = db2 - db1;
            int best_si = 2;
            int best_se = 10000;
            for (int si = 0; si < 4; si++) {
                int e = lapse_abs32((int)g_mbe_s2_tbl[si] - sd);
                if (e < best_se) {
                    best_se = e;
                    best_si = si;
                }
            }
            put_bits_lsb(out_bytes, &bp, (uint32_t)best_si, 2U);
            q_rms12[k] = g_lapse_mbe_rms64[st_r];
        } else {
            q_rms12[k] = 0U;
        }
    }

    /* 3. Voiced-Only Re-Anchoring Half-Sample Pitch (0..44 bits) */
    uint8_t c7_loc[12];
    mbe_smooth_sf_pitch(bv_loc, sf_in->mbe_lag_code7, c7_loc);
    int vp[12];
    int nv = 0;
    for (int k = 0; k < 12; k++) {
        if (vf[k]) {
            vp[nv++] = k;
        }
    }
    int pit_bits = 0;
    if (nv > 0) {
        int pl = (int)(c7_loc[vp[0]] & 127U);
        put_bits_lsb(out_bytes, &bp, (uint32_t)pl, 7U);
        pit_bits += 7;
        for (int i = 1; i < nv; i++) {
            int k  = vp[i];
            int li = (int)(c7_loc[k] & 127U);
            if (vp[i] - vp[i - 1] >= 2 && (pit_bits + 7 + 3 * (nv - 1 - i) <= 44)) {
                pl = li;
                put_bits_lsb(out_bytes, &bp, (uint32_t)pl, 7U);
                pit_bits += 7;
            } else {
                int best_di = 3;
                int best_e = 10000;
                for (int di = 0; di < 8; di++) {
                    int cand = pl + (int)g_mbe_ld3_128[di];
                    if (cand < 0) cand = 0;
                    if (cand > 127) cand = 127;
                    int e = lapse_abs32(cand - li);
                    if (e < best_e) {
                        best_e = e;
                        best_di = di;
                    }
                }
                put_bits_lsb(out_bytes, &bp, (uint32_t)best_di, 3U);
                pl += (int)g_mbe_ld3_128[best_di];
                if (pl < 0) pl = 0;
                if (pl > 127) pl = 127;
                pit_bits += 3;
            }
        }
    }

    /* 4. 288-bit Budgeted Mel-28 20D M=4 Trellis (12b ABS / 11b AR-1 base + donated s2..s5) */
    uint8_t is_abs[12];
    int has_prev = 0;
    int base_bits = 0;
    for (int k = 0; k < 12; k++) {
        if (q_rms12[k] == 0U) {
            is_abs[k] = 0U;
            has_prev = 0;
        } else if (!has_prev) {
            is_abs[k] = 1U;
            has_prev = 1;
            base_bits += 12;
        } else {
            is_abs[k] = 0U;
            base_bits += 11;
        }
    }
    int spec_total = 288 - (int)bp;
    int extra_bits = spec_total - base_bits;
    int s2_n[12], s3_n[12], s4_n[12], s5_n[12];
    alloc_donated_g3(q_rms12, vf, is_abs, extra_bits, s2_n, s3_n, s4_n, s5_n);

    uint64_t surv_err[4] = { 0ULL, ~0ULL, ~0ULL, ~0ULL };
    int16_t  surv_prev[4][LAPSE_MBE_DCT_DIM];
    uint8_t  path_idx[12][4][6];
    uint8_t  path_par[12][4];
    memset(surv_prev, 0, sizeof(surv_prev));
    memset(path_idx, 0, sizeof(path_idx));
    memset(path_par, 0, sizeof(path_par));
    int n_surv = 1;

    uint16_t w20[LAPSE_MBE_DCT_DIM];
    uint8_t  c_idx[8][6];
    int16_t  c_q[8][40];
    uint64_t c_err[8];

    for (int k = 0; k < 12; k++) {
        if (q_rms12[k] == 0U) {
            for (int m = 0; m < n_surv; m++) {
                memset(surv_prev[m], 0, LAPSE_MBE_DCT_DIM * sizeof(int16_t));
                path_par[k][m] = (uint8_t)m;
            }
            continue;
        }

        uint32_t fwk = (uint32_t)q_rms12[k] / 300U;
        if (fwk < 1U) fwk = 1U;
        if (fwk > 8U) fwk = 8U;
        if (!vf[k]) {
            fwk = (fwk < 2U) ? 2U : (fwk + (fwk >> 2));
            if (fwk > 9U) fwk = 9U;
        }
        for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
            w20[d] = (uint16_t)(fwk * (uint32_t)g_mbe_w20_q8[d]);
        }
        uint32_t wbk[LAPSE_MBE_BANDS];
        mel28_compute_band_weights(sf_in->mbe_dct_q5[k], (int)LAPSE_MBE_DCT_DIM, fwk, (int)vf[k], 1, wbk);

        uint64_t next_err[4] = { ~0ULL, ~0ULL, ~0ULL, ~0ULL };
        int16_t  next_prev[4][LAPSE_MBE_DCT_DIM];
        uint8_t  next_idx[4][6];
        uint8_t  next_par[4] = { 0U, 0U, 0U, 0U };
        memset(next_prev, 0, sizeof(next_prev));
        memset(next_idx, 0, sizeof(next_idx));

        for (int m = 0; m < n_surv; m++) {
            int16_t pred[LAPSE_MBE_DCT_DIM];
            int16_t res[LAPSE_MBE_DCT_DIM];
            int nc;
            if (is_abs[k]) {
                memset(pred, 0, sizeof(pred));
                memcpy(res, sf_in->mbe_dct_q5[k], sizeof(res));
                nc = mbe_msvq_search6_b16_top8(
                    res, (int)LAPSE_MBE_DCT_DIM, w20,
                    &g_lapse_mbe_abs_s0[0][0], 64,
                    &g_lapse_mbe_abs_s1[0][0], 64,
                    &g_lapse_mbe_abs_s2[0][0], s2_n[k],
                    &g_lapse_mbe_abs_s3[0][0], s3_n[k],
                    &g_lapse_mbe_abs_s4[0][0], s4_n[k],
                    &g_lapse_mbe_abs_s5[0][0], s5_n[k],
                    c_idx, c_q, c_err);
            } else {
                for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
                    int32_t a_q15 = (d < 6) ? 22282 : 17039;
                    pred[d] = (int16_t)(((int32_t)surv_prev[m][d] * a_q15) >> 15);
                    res[d]  = lapse_sat16((int32_t)sf_in->mbe_dct_q5[k][d] - (int32_t)pred[d]);
                }
                nc = mbe_msvq_search6_b16_top8(
                    res, (int)LAPSE_MBE_DCT_DIM, w20,
                    &g_lapse_mbe_ar1_s0[0][0], 64,
                    &g_lapse_mbe_ar1_s1[0][0], 32,
                    &g_lapse_mbe_ar1_s2[0][0], s2_n[k],
                    &g_lapse_mbe_ar1_s3[0][0], s3_n[k],
                    &g_lapse_mbe_ar1_s4[0][0], s4_n[k],
                    &g_lapse_mbe_ar1_s5[0][0], s5_n[k],
                    c_idx, c_q, c_err);
            }

            for (int ci = 0; ci < nc; ci++) {
                int16_t edk[LAPSE_MBE_DCT_DIM];
                for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
                    edk[d] = (int16_t)(res[d] - c_q[ci][d]);
                }
                uint64_t tot = surv_err[m] + mbe_band_weighted_err(edk, (int)LAPSE_MBE_DCT_DIM, wbk);
                if (tot < next_err[3]) {
                    int pos = 3;
                    while (pos > 0 && tot < next_err[pos - 1]) {
                        next_err[pos] = next_err[pos - 1];
                        next_par[pos] = next_par[pos - 1];
                        memcpy(next_idx[pos], next_idx[pos - 1], 6U);
                        memcpy(next_prev[pos], next_prev[pos - 1], LAPSE_MBE_DCT_DIM * sizeof(int16_t));
                        pos--;
                    }
                    next_err[pos] = tot;
                    next_par[pos] = (uint8_t)m;
                    memcpy(next_idx[pos], c_idx[ci], 6U);
                    for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
                        next_prev[pos][d] = lapse_sat16((int32_t)pred[d] + (int32_t)c_q[ci][d]);
                    }
                }
            }
        }

        int nn = 0;
        for (int m = 0; m < 4; m++) {
            if (next_err[m] == ~0ULL) {
                break;
            }
            surv_err[m] = next_err[m];
            path_par[k][m] = next_par[m];
            memcpy(path_idx[k][m], next_idx[m], 6U);
            memcpy(surv_prev[m], next_prev[m], LAPSE_MBE_DCT_DIM * sizeof(int16_t));
            nn++;
        }
        n_surv = nn;
    }

    uint8_t best_idx[12][6];
    memset(best_idx, 0, sizeof(best_idx));
    int cur_m = 0;
    for (int k = 11; k >= 0; k--) {
        memcpy(best_idx[k], path_idx[k][cur_m], 6U);
        cur_m = (int)path_par[k][cur_m];
    }

    for (int k = 0; k < 12; k++) {
        if (q_rms12[k] == 0U) {
            continue;
        }
        put_bits_lsb(out_bytes, &bp, best_idx[k][0], 6U);
        put_bits_lsb(out_bytes, &bp, best_idx[k][1], is_abs[k] ? 6U : 5U);
        uint8_t b2 = msvq_bits_for_n(s2_n[k]);
        uint8_t b3 = msvq_bits_for_n(s3_n[k]);
        uint8_t b4 = msvq_bits_for_n(s4_n[k]);
        uint8_t b5 = msvq_bits_for_n(s5_n[k]);
        if (b2 > 0U) put_bits_lsb(out_bytes, &bp, best_idx[k][2], b2);
        if (b3 > 0U) put_bits_lsb(out_bytes, &bp, best_idx[k][3], b3);
        if (b4 > 0U) put_bits_lsb(out_bytes, &bp, best_idx[k][4], b4);
        if (b5 > 0U) put_bits_lsb(out_bytes, &bp, best_idx[k][5], b5);
    }
    if (enc != NULL) {
        memcpy(enc->prev_bark_dct_q5, surv_prev[0], sizeof(enc->prev_bark_dct_q5));
        enc->g1_prev_ph_v = 0U;
        memset(enc->g1_prev_dct_q5, 0, sizeof(enc->g1_prev_dct_q5));
    }
    /* Total <= 288 bits = 36 bytes exact */
}

void lapse_voc_unpack_sf_g2p(
    lapse_voc_dec_t *dec,
    const uint8_t in_bytes[36],
    lapse_voc_20ms_t out_frames[LAPSE_VOC_G2_SUBFRAMES_PER_SF])
{
    memset(out_frames, 0, LAPSE_VOC_G2_SUBFRAMES_PER_SF * sizeof(lapse_voc_20ms_t));
    uint32_t bp = 0U;

    /* 1. 4-State 5-Band MELP Voicing (24 bits) */
    uint8_t vf[12];
    for (int k = 0; k < 12; k++) {
        uint8_t code = (uint8_t)(get_bits_lsb(in_bytes, &bp, 2U) & 3U);
        out_frames[k].is_mbe = 2U;
        if (code == 0U) {
            vf[k] = 0U;
            out_frames[k].vmode  = 0U;
            out_frames[k].band_v = 0U;
        } else {
            vf[k] = 1U;
            out_frames[k].vmode  = 1U;
            out_frames[k].band_v = g_mbe_bv4[code];
        }
    }
    for (int k = 0; k < 11; k++) {
        if (vf[k] && !vf[k + 1]) {
            out_frames[k].vmode |= 2U;
        }
    }

    /* 2. Viterbi ACT/STOP/ATTACK 10 ms Sub-Frame RMS (38..62 bits) */
    uint16_t q_rms12[12];
    int st = 0;
    for (int k = 0; k < 12; k++) {
        if (k == 0) {
            int q0 = (int)(get_bits_lsb(in_bytes, &bp, 5U) & 31U);
            st = (q0 == 0) ? 0 : (q0 * 2 + 1);
        } else {
            int di = (int)(get_bits_lsb(in_bytes, &bp, 3U) & 7U);
            st = mbe_rms_next_state(st, di, 8);
        }
        q_rms12[k] = (st == 0) ? 0U : g_lapse_mbe_rms64[st];
        if (st == 0) {
            out_frames[k].rms_10ms[0] = 0U;
            out_frames[k].rms_10ms[1] = 0U;
            out_frames[k].rms_target  = 0U;
        } else {
            int sd = (int)g_mbe_s2_tbl[get_bits_lsb(in_bytes, &bp, 2U) & 3U];
            int sd_half = sd / 2;
            int i_r1 = st - sd_half;
            int i_r2 = st + (sd - sd_half);
            if (i_r1 < 1) i_r1 = 1;
            if (i_r1 > 63) i_r1 = 63;
            if (i_r2 < 1) i_r2 = 1;
            if (i_r2 > 63) i_r2 = 63;
            out_frames[k].rms_10ms[0] = g_lapse_mbe_rms64[i_r1];
            out_frames[k].rms_10ms[1] = g_lapse_mbe_rms64[i_r2];
            out_frames[k].rms_target  = g_lapse_mbe_rms64[(i_r1 + i_r2) >> 1];
        }
    }

    /* 3. Voiced-Only Re-Anchoring Half-Sample Pitch (0..44 bits) */
    int vp[12];
    int nv = 0;
    for (int k = 0; k < 12; k++) {
        if (vf[k]) {
            vp[nv++] = k;
        }
    }
    int pit_bits = 0;
    if (nv > 0) {
        int pl = (int)(get_bits_lsb(in_bytes, &bp, 7U) & 127U);
        pit_bits += 7;
        out_frames[vp[0]].lag_code7 = (uint8_t)pl;
        out_frames[vp[0]].pitch_lag = (uint8_t)((g_lapse_mbe_lag128_q4[pl] + 8U) >> 4);
        for (int i = 1; i < nv; i++) {
            int k = vp[i];
            if (vp[i] - vp[i - 1] >= 2 && (pit_bits + 7 + 3 * (nv - 1 - i) <= 44)) {
                pl = (int)(get_bits_lsb(in_bytes, &bp, 7U) & 127U);
                pit_bits += 7;
            } else {
                uint8_t di = (uint8_t)(get_bits_lsb(in_bytes, &bp, 3U) & 7U);
                pl += (int)g_mbe_ld3_128[di];
                if (pl < 0) pl = 0;
                if (pl > 127) pl = 127;
                pit_bits += 3;
            }
            out_frames[k].lag_code7 = (uint8_t)pl;
            out_frames[k].pitch_lag = (uint8_t)((g_lapse_mbe_lag128_q4[pl] + 8U) >> 4);
        }
    }

    /* 4. Unpack 288-bit Mel-28 20D MSVQ */
    uint8_t is_abs[12];
    int has_prev = 0;
    int base_bits = 0;
    for (int k = 0; k < 12; k++) {
        if (q_rms12[k] == 0U) {
            is_abs[k] = 0U;
            has_prev = 0;
        } else if (!has_prev) {
            is_abs[k] = 1U;
            has_prev = 1;
            base_bits += 12;
        } else {
            is_abs[k] = 0U;
            base_bits += 11;
        }
    }
    int spec_total = 288 - (int)bp;
    int extra_bits = spec_total - base_bits;
    int s2_n[12], s3_n[12], s4_n[12], s5_n[12];
    alloc_donated_g3(q_rms12, vf, is_abs, extra_bits, s2_n, s3_n, s4_n, s5_n);

    int16_t prev[LAPSE_MBE_DCT_DIM];
    memset(prev, 0, sizeof(prev));
    for (int k = 0; k < 12; k++) {
        if (q_rms12[k] == 0U) {
            memset(prev, 0, sizeof(prev));
            continue;
        }
        uint8_t i0 = (uint8_t)(get_bits_lsb(in_bytes, &bp, 6U) & 63U);
        uint8_t b1 = is_abs[k] ? 6U : 5U;
        uint8_t i1 = (uint8_t)(get_bits_lsb(in_bytes, &bp, b1) & ((1U << b1) - 1U));
        uint8_t b2 = msvq_bits_for_n(s2_n[k]);
        uint8_t b3 = msvq_bits_for_n(s3_n[k]);
        uint8_t b4 = msvq_bits_for_n(s4_n[k]);
        uint8_t b5 = msvq_bits_for_n(s5_n[k]);
        uint8_t i2 = (b2 > 0U) ? (uint8_t)(get_bits_lsb(in_bytes, &bp, b2) & ((1U << b2) - 1U)) : 0U;
        uint8_t i3 = (b3 > 0U) ? (uint8_t)(get_bits_lsb(in_bytes, &bp, b3) & ((1U << b3) - 1U)) : 0U;
        uint8_t i4 = (b4 > 0U) ? (uint8_t)(get_bits_lsb(in_bytes, &bp, b4) & ((1U << b4) - 1U)) : 0U;
        uint8_t i5 = (b5 > 0U) ? (uint8_t)(get_bits_lsb(in_bytes, &bp, b5) & ((1U << b5) - 1U)) : 0U;

        if (is_abs[k]) {
            for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
                int32_t acc = (int32_t)g_lapse_mbe_abs_s0[i0][d] +
                              (int32_t)g_lapse_mbe_abs_s1[i1][d] +
                              ((b2 > 0U) ? (int32_t)g_lapse_mbe_abs_s2[i2][d] : 0) +
                              ((b3 > 0U) ? (int32_t)g_lapse_mbe_abs_s3[i3][d] : 0) +
                              ((b4 > 0U) ? (int32_t)g_lapse_mbe_abs_s4[i4][d] : 0) +
                              ((b5 > 0U) ? (int32_t)g_lapse_mbe_abs_s5[i5][d] : 0);
                prev[d] = lapse_sat16(acc);
                out_frames[k].u.dct_q5[d] = prev[d];
            }
        } else {
            for (int d = 0; d < (int)LAPSE_MBE_DCT_DIM; d++) {
                int32_t a_q15 = (d < 6) ? 22282 : 17039;
                int32_t pred  = ((int32_t)prev[d] * a_q15) >> 15;
                int32_t qres  = (int32_t)g_lapse_mbe_ar1_s0[i0][d] +
                                (int32_t)g_lapse_mbe_ar1_s1[i1][d] +
                                ((b2 > 0U) ? (int32_t)g_lapse_mbe_ar1_s2[i2][d] : 0) +
                                ((b3 > 0U) ? (int32_t)g_lapse_mbe_ar1_s3[i3][d] : 0) +
                                ((b4 > 0U) ? (int32_t)g_lapse_mbe_ar1_s4[i4][d] : 0) +
                                ((b5 > 0U) ? (int32_t)g_lapse_mbe_ar1_s5[i5][d] : 0);
                prev[d] = lapse_sat16(pred + qres);
                out_frames[k].u.dct_q5[d] = prev[d];
            }
        }
    }
    if (dec != NULL) {
        memcpy(dec->ar2_prev_dct_q5, prev, sizeof(dec->ar2_prev_dct_q5));
        dec->g1_prev_ph_v = 0U;
        memset(dec->g1_prev_dct_q5, 0, sizeof(dec->g1_prev_dct_q5));
    }
}

/*
 * Gear 2 (500 bps = 120 bits = 15 bytes / 240 ms) High-Resolution Mel-28 MBE Layout:
 *   [12..14b Conditional Voicing (12x1b V/UV + 0..2b half-SF 2-4 kHz HF mode) |
 *    34b Viterbi Base-6 ACT/STOP/ATTACK RMS (5b q0 + 29b mixed-radix 11x6) |
 *    0..21b Voiced-Only Re-Anchoring Pair Pitch (6b first voiced + 6b re-anchor on gap>=2 / 3b delta) |
 *    51+(73-hf_bits-pit_bits)b 6x Progressive 8-Stage M=4 Trellis Self-Healing AR-2 (36D) Mel-28 MSVQ]
 */
/* Distribute donated bits progressively across Stages 1..7 with consonant priority */
static void alloc_donated_g2_7st(
    const uint16_t rms[6],
    const uint8_t vf[12],
    int extra_bits,
    int st_n[6][8])
{
    uint16_t prio[6];
    int ord[12];
    for (int b = 0; b < 6; b++) {
        uint32_t p = rms[b];
        if (p >= 64U && !vf[2 * b] && !vf[2 * b + 1]) {
            p = (p * 5U) >> 2;
            if (p > 65535U) p = 65535U;
        }
        prio[b] = (uint16_t)p;
    }
    sort_desc_rms_idx(prio, 6, ord);
    for (int b = 0; b < 6; b++) {
        st_n[b][0] = (rms[b] > 0U) ? 128 : 0;
        for (int st = 1; st < 8; st++) {
            st_n[b][st] = 0;
        }
    }
    for (int st = 1; st < 8; st++) {
        int full_cap = (st == 1) ? 32 : 16;
        int full_b   = (full_cap == 32) ? 5 : 4;
        int prev_cap = (st == 2) ? 32 : 16;
        for (int r = 0; r < 6; r++) {
            int bi = ord[r];
            if (rms[bi] == 0U || (st > 1 && st_n[bi][st - 1] < prev_cap)) {
                continue;
            }
            if (extra_bits >= full_b) {
                st_n[bi][st] = full_cap;
                extra_bits -= full_b;
            } else if (full_cap == 32 && extra_bits >= 4) {
                st_n[bi][st] = 16;
                extra_bits -= 4;
            } else if (extra_bits >= 3) {
                st_n[bi][st] = 8;
                extra_bits -= 3;
            }
        }
    }
}

static void g2_mel28_w18(
    const int16_t dct18[LAPSE_MBE_G2_DCT_DIM],
    uint32_t fw,
    int is_voiced,
    uint32_t wb[LAPSE_MBE_BANDS])
{
    mel28_compute_band_weights(dct18, (int)LAPSE_MBE_G2_DCT_DIM, fw, is_voiced, 0, wb);
}

static uint64_t g2_mel28_err36(
    const int16_t tgt36[LAPSE_MBE_G2_DCT_DIM * 2U],
    const int16_t q36[LAPSE_MBE_G2_DCT_DIM * 2U],
    const uint32_t wb1[LAPSE_MBE_BANDS],
    const uint32_t wb2[LAPSE_MBE_BANDS])
{
    uint64_t tot = 0ULL;
    for (int k = 0; k < (int)LAPSE_MBE_BANDS; k++) {
        int64_t a1 = 0LL;
        int64_t a2 = 0LL;
        for (int d = 0; d < (int)LAPSE_MBE_G2_DCT_DIM; d++) {
            a1 += (int64_t)g_lapse_mbe_idct_q14[k][d] * ((int32_t)tgt36[d] - (int32_t)q36[d]);
            a2 += (int64_t)g_lapse_mbe_idct_q14[k][d] *
                  ((int32_t)tgt36[(int)LAPSE_MBE_G2_DCT_DIM + d] -
                   (int32_t)q36[(int)LAPSE_MBE_G2_DCT_DIM + d]);
        }
        int64_t e1 = (a1 + 8192LL) >> 14;
        int64_t e2 = (a2 + 8192LL) >> 14;
        tot += (uint64_t)(e1 * e1) * (uint64_t)wb1[k] + (uint64_t)(e2 * e2) * (uint64_t)wb2[k];
    }
    return tot;
}

/* Beam-16 -> Top-8 progressive 8-stage exact-Q5 MSVQ search under perceptual w36 metric */
static int g2_search8_q5_top8(
    const int16_t tgt[LAPSE_MBE_G2_DCT_DIM * 2U],
    const uint16_t w36[LAPSE_MBE_G2_DCT_DIM * 2U],
    const int ns[8],
    uint8_t out_i[8][8],
    int16_t out_q[8][LAPSE_MBE_G2_DCT_DIM * 2U],
    uint64_t out_e[8])
{
    const int16_t (*cbs[8])[36] = {
        g_lapse_mbe_ar2_s0, g_lapse_mbe_ar2_s1, g_lapse_mbe_ar2_s2, g_lapse_mbe_ar2_s3,
        g_lapse_mbe_ar2_s4, g_lapse_mbe_ar2_s5, g_lapse_mbe_ar2_s6, g_lapse_mbe_ar2_s7
    };

    uint8_t  b_i[16][8];
    int16_t  b_q[16][36];
    uint64_t b_e[16];
    int nb = 1;
    memset(b_i, 0, sizeof(b_i));
    memset(b_q, 0, sizeof(b_q));
    b_e[0] = 0ULL;
    for (int z = 1; z < 16; z++) {
        b_e[z] = ~0ULL;
    }

    for (int st = 0; st < 8; st++) {
        if (ns[st] <= 0) {
            break;
        }
        int last_active = (st == 7) || (ns[st + 1] <= 0);
        int want = last_active ? 8 : 16;
        uint8_t  n_i[16][8];
        int16_t  n_q[16][36];
        uint64_t n_e[16];
        for (int z = 0; z < 16; z++) {
            n_e[z] = ~0ULL;
        }
        memset(n_i, 0, sizeof(n_i));
        memset(n_q, 0, sizeof(n_q));

        for (int b = 0; b < nb; b++) {
            int32_t rem[36];
            for (int d = 0; d < 36; d++) {
                rem[d] = (int32_t)tgt[d] - (int32_t)b_q[b][d];
            }
            for (int k = 0; k < ns[st]; k++) {
                const int16_t *c = cbs[st][k];
                uint64_t err = 0ULL;
                for (int d = 0; d < 36; d++) {
                    int64_t df = (int64_t)rem[d] - (int64_t)c[d];
                    err += (uint64_t)(df * df) * (uint64_t)w36[d];
                }
                if (err < n_e[want - 1]) {
                    int p = want - 1;
                    while (p > 0 && err < n_e[p - 1]) {
                        n_e[p] = n_e[p - 1];
                        memcpy(n_i[p], n_i[p - 1], 8U);
                        memcpy(n_q[p], n_q[p - 1], 36U * sizeof(int16_t));
                        p--;
                    }
                    n_e[p] = err;
                    memcpy(n_i[p], b_i[b], 8U);
                    n_i[p][st] = (uint8_t)k;
                    for (int d = 0; d < 36; d++) {
                        n_q[p][d] = lapse_sat16((int32_t)b_q[b][d] + (int32_t)c[d]);
                    }
                }
            }
        }
        nb = 0;
        for (int z = 0; z < want && n_e[z] != ~0ULL; z++) {
            b_e[z] = n_e[z];
            memcpy(b_i[z], n_i[z], 8U);
            memcpy(b_q[z], n_q[z], 36U * sizeof(int16_t));
            nb++;
        }
    }

    int oc = (nb < 8) ? nb : 8;
    for (int z = 0; z < oc; z++) {
        out_e[z] = b_e[z];
        memcpy(out_i[z], b_i[z], 8U);
        memcpy(out_q[z], b_q[z], 36U * sizeof(int16_t));
    }
    return oc;
}

void lapse_voc_pack_sf_g2(
    lapse_voc_enc_t *enc,
    const lapse_voc_sf_in_t *sf_in,
    uint8_t out_bytes[15])
{
    memset(out_bytes, 0, 15U);
    uint32_t bp = 0U;

    /* 1. Multi-Band Voicing (12..14 bits: 12x1b V/UV + conditional half-SF 2-4 kHz HF mode) */
    uint8_t bv_loc[12];
    uint8_t vf[12];
    mbe_filter_isolated_glitches(bv_loc, sf_in->mbe_band_v,
                                 (enc != NULL) ? enc->mbe_prev_sf_last_v : 0U);
    if (enc != NULL) {
        enc->mbe_prev_sf_last_v = (uint8_t)(bv_loc[11] & 1U);
    }
    for (int k = 0; k < 12; k++) {
        vf[k] = (uint8_t)(bv_loc[k] & 1U);
        put_bits_lsb(out_bytes, &bp, vf[k], 1U);
    }
    for (int b = 0; b < 2; b++) {
        int vc = 0;
        int hc = 0;
        for (int j = 0; j < 6; j++) {
            uint8_t fbv = bv_loc[b * 6 + j];
            if (fbv & 1U) {
                vc++;
                if ((fbv & 8U) || (fbv & 16U)) {
                    hc++;
                }
            }
        }
        if (vc > 0) {
            uint8_t hf = (hc * 2 >= vc) ? 1U : 0U;
            put_bits_lsb(out_bytes, &bp, hf, 1U);
        }
    }

    /* 2. Viterbi Base-6 ACT/STOP/ATTACK RMS (34 bits: 5b q0 + 29b base-6 for frames 1..11) */
    uint16_t rm12[12];
    uint16_t q_rms12[12];
    uint8_t  dm12[12];
    for (int k = 0; k < 12; k++) {
        uint64_t r1 = (uint64_t)sf_in->mbe_rms_10ms[k][0];
        uint64_t r2 = (uint64_t)sf_in->mbe_rms_10ms[k][1];
        rm12[k] = (uint16_t)lapse_isqrt64((r1 * r1 + r2 * r2) >> 1);
        dm12[k] = mbe_rms_to_idx64(rm12[k]);
    }
    uint8_t q0_rms = 0U;
    uint8_t d6[11];
    mbe_viterbi_rms(dm12, 6, 5, &q0_rms, d6);
    put_bits_lsb(out_bytes, &bp, (uint32_t)q0_rms, 5U);
    uint32_t acc29 = 0U;
    for (int k = 10; k >= 0; k--) {
        acc29 = acc29 * 6U + (uint32_t)d6[k];
    }
    put_bits_lsb(out_bytes, &bp, acc29, 29U);
    int st_r = (q0_rms == 0U) ? 0 : ((int)q0_rms * 2 + 1);
    for (int k = 0; k < 12; k++) {
        if (k > 0) {
            st_r = mbe_rms_next_state(st_r, (int)d6[k - 1], 6);
        }
        q_rms12[k] = (st_r == 0) ? 0U : g_lapse_mbe_rms64[st_r];
    }

    /* 3. Voiced-Only Re-Anchoring Pair Pitch (0..21 bits; surplus donated progressive s1..s7) */
    uint8_t c7_loc[12];
    uint8_t pair_v[6];
    int     p_pair[6];
    int     v_pairs[6];
    int     nvp = 0;
    mbe_smooth_sf_pitch(bv_loc, sf_in->mbe_lag_code7, c7_loc);
    for (int b = 0; b < 6; b++) {
        int k0 = 2 * b;
        int k1 = 2 * b + 1;
        pair_v[b] = (vf[k0] || vf[k1]) ? 1U : 0U;
        if (pair_v[b]) {
            v_pairs[nvp++] = b;
        }
        if (vf[k1]) {
            p_pair[b] = ((int)c7_loc[k1] + 1) >> 1;
        } else {
            p_pair[b] = ((int)c7_loc[k0] + 1) >> 1;
        }
        if (p_pair[b] < 0) p_pair[b] = 0;
        if (p_pair[b] > 63) p_pair[b] = 63;
    }
    int pit_bits = 0;
    if (nvp > 0) {
        int pl = p_pair[v_pairs[0]];
        put_bits_lsb(out_bytes, &bp, (uint32_t)pl, 6U);
        pit_bits += 6;
        for (int i = 1; i < nvp; i++) {
            int b = v_pairs[i];
            if (v_pairs[i] - v_pairs[i - 1] >= 2 && (pit_bits + 6 + 3 * (nvp - 1 - i) <= 21)) {
                pl = p_pair[b];
                put_bits_lsb(out_bytes, &bp, (uint32_t)pl, 6U);
                pit_bits += 6;
            } else {
                int best_di = 4;
                int best_e = 10000;
                for (int di = 0; di < 8; di++) {
                    int cand = pl + (int)g_mbe_ld3_64[di];
                    if (cand < 0) cand = 0;
                    if (cand > 63) cand = 63;
                    int e = lapse_abs32(cand - p_pair[b]);
                    if (e < best_e) {
                        best_e = e;
                        best_di = di;
                    }
                }
                put_bits_lsb(out_bytes, &bp, (uint32_t)best_di, 3U);
                pl += (int)g_mbe_ld3_64[best_di];
                if (pl < 0) pl = 0;
                if (pl > 63) pl = 63;
                pit_bits += 3;
            }
        }
    }

    /* 4. Spectral: Progressive 8-Stage Exact-Q5 Self-Healing AR-2 (s0[128] + donated s1..s7) */
    uint16_t pr_rms[6];
    int n_act_p = 0;
    for (int b = 0; b < 6; b++) {
        pr_rms[b] = (q_rms12[2 * b] >= q_rms12[2 * b + 1]) ? q_rms12[2 * b] : q_rms12[2 * b + 1];
        if (pr_rms[b] > 0U) {
            n_act_p++;
        }
    }
    int spec_total = 120 - (int)bp;
    int extra_bits = spec_total - 7 * n_act_p;
    int st_n[6][8];
    alloc_donated_g2_7st(pr_rms, vf, extra_bits, st_n);

    uint64_t surv_err[4] = { 0ULL, ~0ULL, ~0ULL, ~0ULL };
    int16_t  surv_prev[4][LAPSE_MBE_G2_DCT_DIM];
    uint8_t  path_idx[6][4][8];
    uint8_t  path_par[6][4];
    memset(surv_prev, 0, sizeof(surv_prev));
    memset(path_idx, 0, sizeof(path_idx));
    memset(path_par, 0, sizeof(path_par));
    if (enc != NULL) {
        memcpy(surv_prev[0], enc->prev_bark_dct_q5, LAPSE_MBE_G2_DCT_DIM * sizeof(int16_t));
    }
    int n_surv = 1;

    for (int b = 0; b < 6; b++) {
        if (pr_rms[b] == 0U) {
            for (int m = 0; m < n_surv; m++) {
                memset(surv_prev[m], 0, LAPSE_MBE_G2_DCT_DIM * sizeof(int16_t));
                path_par[b][m] = (uint8_t)m;
            }
            continue;
        }
        int k1 = 2 * b;
        int k2 = 2 * b + 1;
        uint32_t fw1 = (uint32_t)q_rms12[k1] / 300U;
        if (fw1 < 1U) fw1 = 1U;
        if (fw1 > 8U) fw1 = 8U;
        if (!vf[k1]) {
            fw1 = (fw1 < 2U) ? 2U : (fw1 + (fw1 >> 2));
            if (fw1 > 9U) fw1 = 9U;
        }
        uint32_t fw2 = (uint32_t)q_rms12[k2] / 300U;
        if (fw2 < 1U) fw2 = 1U;
        if (fw2 > 8U) fw2 = 8U;
        if (!vf[k2]) {
            fw2 = (fw2 < 2U) ? 2U : (fw2 + (fw2 >> 2));
            if (fw2 > 9U) fw2 = 9U;
        }

        uint16_t w36[LAPSE_MBE_G2_DCT_DIM * 2U];
        for (int d = 0; d < (int)LAPSE_MBE_G2_DCT_DIM; d++) {
            w36[d] = (uint16_t)(fw1 * (uint32_t)g_mbe_w20_q8[d]);
            w36[(int)LAPSE_MBE_G2_DCT_DIM + d] = (uint16_t)(fw2 * (uint32_t)g_mbe_w20_q8[d]);
        }
        uint32_t wb1[LAPSE_MBE_BANDS];
        uint32_t wb2[LAPSE_MBE_BANDS];
        g2_mel28_w18(sf_in->mbe_dct_q5[k1], fw1, (int)vf[k1], wb1);
        g2_mel28_w18(sf_in->mbe_dct_q5[k2], fw2, (int)vf[k2], wb2);

        uint64_t next_err[4] = { ~0ULL, ~0ULL, ~0ULL, ~0ULL };
        int16_t  next_prev[4][LAPSE_MBE_G2_DCT_DIM];
        uint8_t  next_idx[4][8];
        uint8_t  next_par[4] = { 0U, 0U, 0U, 0U };
        memset(next_prev, 0, sizeof(next_prev));
        memset(next_idx, 0, sizeof(next_idx));

        for (int m = 0; m < n_surv; m++) {
            int16_t pred1[LAPSE_MBE_G2_DCT_DIM];
            int16_t pred2[LAPSE_MBE_G2_DCT_DIM];
            int16_t tgt36[LAPSE_MBE_G2_DCT_DIM * 2U];
            for (int d = 0; d < (int)LAPSE_MBE_G2_DCT_DIM; d++) {
                int32_t a1_q15 = (d < 6) ? 19005 : 14746;
                int32_t a2_q15 = (d < 6) ? 11023 :  6636;
                pred1[d] = (int16_t)(((int32_t)surv_prev[m][d] * a1_q15) >> 15);
                pred2[d] = (int16_t)(((int32_t)surv_prev[m][d] * a2_q15) >> 15);
                tgt36[d] = lapse_sat16((int32_t)sf_in->mbe_dct_q5[k1][d] - (int32_t)pred1[d]);
                tgt36[(int)LAPSE_MBE_G2_DCT_DIM + d] =
                    lapse_sat16((int32_t)sf_in->mbe_dct_q5[k2][d] - (int32_t)pred2[d]);
            }
            uint8_t  c_idx[8][8];
            int16_t  c_q[8][LAPSE_MBE_G2_DCT_DIM * 2U];
            uint64_t c_err[8];
            int nc = g2_search8_q5_top8(tgt36, w36, st_n[b], c_idx, c_q, c_err);
            (void)c_err;
            for (int ci = 0; ci < nc; ci++) {
                uint64_t step_e = g2_mel28_err36(tgt36, c_q[ci], wb1, wb2);
                uint64_t tot = surv_err[m] + step_e;
                if (tot < next_err[3]) {
                    int pos = 3;
                    while (pos > 0 && tot < next_err[pos - 1]) {
                        next_err[pos] = next_err[pos - 1];
                        next_par[pos] = next_par[pos - 1];
                        memcpy(next_idx[pos], next_idx[pos - 1], 8U);
                        memcpy(next_prev[pos], next_prev[pos - 1], LAPSE_MBE_G2_DCT_DIM * sizeof(int16_t));
                        pos--;
                    }
                    next_err[pos] = tot;
                    next_par[pos] = (uint8_t)m;
                    memcpy(next_idx[pos], c_idx[ci], 8U);
                    for (int d = 0; d < (int)LAPSE_MBE_G2_DCT_DIM; d++) {
                        next_prev[pos][d] =
                            lapse_sat16((int32_t)pred2[d] + (int32_t)c_q[ci][(int)LAPSE_MBE_G2_DCT_DIM + d]);
                    }
                }
            }
        }
        int nn = 0;
        for (int m = 0; m < 4; m++) {
            if (next_err[m] == ~0ULL) {
                break;
            }
            surv_err[m] = next_err[m];
            path_par[b][m] = next_par[m];
            memcpy(path_idx[b][m], next_idx[m], 8U);
            memcpy(surv_prev[m], next_prev[m], LAPSE_MBE_G2_DCT_DIM * sizeof(int16_t));
            nn++;
        }
        n_surv = nn;
    }

    if (enc != NULL) {
        memcpy(enc->prev_bark_dct_q5, surv_prev[0], sizeof(enc->prev_bark_dct_q5));
        enc->g1_prev_ph_v = 0U;
        memset(enc->g1_prev_dct_q5, 0, sizeof(enc->g1_prev_dct_q5));
    }
    uint8_t best_idx[6][8];
    memset(best_idx, 0, sizeof(best_idx));
    int cur_m = 0;
    for (int b = 5; b >= 0; b--) {
        memcpy(best_idx[b], path_idx[b][cur_m], 8U);
        cur_m = (int)path_par[b][cur_m];
    }
    for (int b = 0; b < 6; b++) {
        if (pr_rms[b] == 0U) {
            continue;
        }
        for (int st = 0; st < 8; st++) {
            uint8_t nb = msvq_bits_for_n(st_n[b][st]);
            if (nb > 0U) {
                put_bits_lsb(out_bytes, &bp, best_idx[b][st], nb);
            }
        }
    }
    /* Total <= 120 bits = 15 bytes exact */
}

void lapse_voc_unpack_sf_g2(
    lapse_voc_dec_t *dec,
    const uint8_t in_bytes[15],
    lapse_voc_20ms_t out_frames[LAPSE_VOC_G2_SUBFRAMES_PER_SF])
{
    memset(out_frames, 0, LAPSE_VOC_G2_SUBFRAMES_PER_SF * sizeof(lapse_voc_20ms_t));
    uint32_t bp = 0U;

    /* 1. Multi-Band Voicing (12..14 bits) */
    uint8_t vf[12];
    uint8_t hf[2] = { 0U, 0U };
    for (int k = 0; k < 12; k++) {
        vf[k] = (uint8_t)(get_bits_lsb(in_bytes, &bp, 1U) & 1U);
    }
    for (int b = 0; b < 2; b++) {
        int any_v = 0;
        for (int j = 0; j < 6; j++) {
            if (vf[b * 6 + j] != 0U) {
                any_v = 1;
                break;
            }
        }
        if (any_v) {
            hf[b] = (uint8_t)(get_bits_lsb(in_bytes, &bp, 1U) & 1U);
        }
    }
    for (int k = 0; k < 12; k++) {
        out_frames[k].is_mbe = 1U;
        if (vf[k]) {
            out_frames[k].vmode  = 1U;
            out_frames[k].band_v = hf[k / 6] ? 0x1FU : 0x07U;
        } else {
            out_frames[k].vmode  = 0U;
            out_frames[k].band_v = 0U;
        }
    }
    for (int k = 0; k < 11; k++) {
        if (vf[k] && !vf[k + 1]) {
            out_frames[k].vmode |= 2U; /* V -> UV edge lookahead */
        }
    }

    /* 2. Viterbi Base-6 ACT/STOP/ATTACK RMS (34 bits: 5b q0 + 29b base-6) */
    uint16_t q_rms12[12];
    int q0 = (int)(get_bits_lsb(in_bytes, &bp, 5U) & 31U);
    int st = (q0 == 0) ? 0 : (q0 * 2 + 1);
    uint32_t acc29 = get_bits_lsb(in_bytes, &bp, 29U);
    for (int k = 0; k < 12; k++) {
        if (k > 0) {
            int di = (int)(acc29 % 6U);
            acc29 /= 6U;
            st = mbe_rms_next_state(st, di, 6);
        }
        uint16_t r = (st == 0) ? 0U : g_lapse_mbe_rms64[st];
        q_rms12[k] = r;
        out_frames[k].rms_10ms[0] = r;
        out_frames[k].rms_10ms[1] = r;
        out_frames[k].rms_target  = r;
    }
    /* 1-tier energy-preserving 10 ms sub-frame attack/decay ramp reconstruction */
    for (int k = 0; k < 12; k++) {
        uint16_t r  = q_rms12[k];
        uint16_t rp = (k > 0)  ? q_rms12[k - 1] : dec->prev_rms;
        uint16_t rn = (k < 11) ? q_rms12[k + 1] : r;
        if (r > 0U && rp < (r >> 1) && rn >= r) {
            out_frames[k].rms_10ms[0] = (uint16_t)(((uint32_t)r * 200U) >> 8);
            out_frames[k].rms_10ms[1] = (uint16_t)(((uint32_t)r * 302U) >> 8);
        } else if (r > 0U && rn < (r >> 1) && rp >= r) {
            out_frames[k].rms_10ms[0] = (uint16_t)(((uint32_t)r * 302U) >> 8);
            out_frames[k].rms_10ms[1] = (uint16_t)(((uint32_t)r * 200U) >> 8);
        }
    }

    /* 3. Voiced-Only Re-Anchoring Pair Pitch (0..21 bits) with contiguous V-V midpoint smoothing */
    int v_pairs[6];
    int nvp = 0;
    int pair_p[6] = { 0, 0, 0, 0, 0, 0 };
    for (int b = 0; b < 6; b++) {
        if (vf[2 * b] || vf[2 * b + 1]) {
            v_pairs[nvp++] = b;
        }
    }
    int pit_bits = 0;
    if (nvp > 0) {
        int pl = (int)(get_bits_lsb(in_bytes, &bp, 6U) & 63U);
        pit_bits += 6;
        pair_p[v_pairs[0]] = pl;
        for (int i = 1; i < nvp; i++) {
            int b = v_pairs[i];
            if (v_pairs[i] - v_pairs[i - 1] >= 2 && (pit_bits + 6 + 3 * (nvp - 1 - i) <= 21)) {
                pl = (int)(get_bits_lsb(in_bytes, &bp, 6U) & 63U);
                pit_bits += 6;
            } else {
                uint8_t di = (uint8_t)(get_bits_lsb(in_bytes, &bp, 3U) & 7U);
                pl += (int)g_mbe_ld3_64[di];
                if (pl < 0) pl = 0;
                if (pl > 63) pl = 63;
                pit_bits += 3;
            }
            pair_p[b] = pl;
        }
    }
    for (int b = 0; b < 6; b++) {
        uint8_t c7 = (uint8_t)(pair_p[b] << 1);
        for (int j = 0; j < 2; j++) {
            int k = 2 * b + j;
            out_frames[k].lag_code7 = c7;
            out_frames[k].pitch_lag = vf[k] ? (uint8_t)((g_lapse_mbe_lag64_q4[pair_p[b] & 63U] + 8U) >> 4) : 0U;
        }
    }
    for (int b = 0; b < 6; b++) {
        int c_cur = pair_p[b] << 1;
        int c_prev = -1;
        if (b > 0 && vf[2 * b - 1] && vf[2 * b]) {
            c_prev = pair_p[b - 1] << 1;
        } else if (b == 0 && (dec->prev_band_v & 1U) && vf[0]) {
            c_prev = (int)dec->prev_lag_code7;
        }
        if (c_prev >= 0 && lapse_abs32(c_cur - c_prev) <= 28) {
            uint8_t cmid = (uint8_t)((c_prev + c_cur) >> 1);
            out_frames[2 * b].lag_code7 = cmid;
            out_frames[2 * b].pitch_lag = (uint8_t)((g_lapse_mbe_lag128_q4[cmid] + 8U) >> 4);
        }
    }

    /* 4. Spectral: Progressive 8-Stage Exact-Q5 Self-Healing AR-2 */
    uint16_t pr_rms[6];
    int n_act_p = 0;
    for (int b = 0; b < 6; b++) {
        pr_rms[b] = (q_rms12[2 * b] >= q_rms12[2 * b + 1]) ? q_rms12[2 * b] : q_rms12[2 * b + 1];
        if (pr_rms[b] > 0U) {
            n_act_p++;
        }
    }
    int spec_total = 120 - (int)bp;
    int extra_bits = spec_total - 7 * n_act_p;
    int st_n[6][8];
    alloc_donated_g2_7st(pr_rms, vf, extra_bits, st_n);

    const int16_t (*cbs[8])[LAPSE_MBE_G2_DCT_DIM * 2U] = {
        g_lapse_mbe_ar2_s0, g_lapse_mbe_ar2_s1, g_lapse_mbe_ar2_s2, g_lapse_mbe_ar2_s3,
        g_lapse_mbe_ar2_s4, g_lapse_mbe_ar2_s5, g_lapse_mbe_ar2_s6, g_lapse_mbe_ar2_s7
    };
    int16_t prev[LAPSE_MBE_G2_DCT_DIM];
    memcpy(prev, dec->ar2_prev_dct_q5, sizeof(prev));
    for (int b = 0; b < 6; b++) {
        if (pr_rms[b] == 0U) {
            memset(prev, 0, sizeof(prev));
            continue;
        }
        int k1 = 2 * b;
        int k2 = 2 * b + 1;
        uint8_t idx[8];
        for (int s = 0; s < 8; s++) {
            uint8_t nbits = msvq_bits_for_n(st_n[b][s]);
            idx[s] = (nbits > 0U)
                   ? (uint8_t)(get_bits_lsb(in_bytes, &bp, nbits) & ((1U << nbits) - 1U))
                   : 0U;
        }

        for (int d = 0; d < (int)LAPSE_MBE_G2_DCT_DIM; d++) {
            int32_t a1_q15 = (d < 6) ? 19005 : 14746;
            int32_t a2_q15 = (d < 6) ? 11023 :  6636;
            int32_t p1 = ((int32_t)prev[d] * a1_q15) >> 15;
            int32_t p2 = ((int32_t)prev[d] * a2_q15) >> 15;
            int32_t q1 = 0;
            int32_t q2 = 0;
            for (int s = 0; s < 8; s++) {
                if (st_n[b][s] > 0) {
                    q1 += (int32_t)cbs[s][idx[s]][d];
                    q2 += (int32_t)cbs[s][idx[s]][(int)LAPSE_MBE_G2_DCT_DIM + d];
                }
            }
            out_frames[k1].u.dct_q5[d] = lapse_sat16(p1 + q1);
            out_frames[k2].u.dct_q5[d] = lapse_sat16(p2 + q2);
            prev[d] = out_frames[k2].u.dct_q5[d];
        }
    }
    memcpy(dec->ar2_prev_dct_q5, prev, sizeof(dec->ar2_prev_dct_q5));
    dec->g1_prev_ph_v = 0U;
    memset(dec->g1_prev_dct_q5, 0, sizeof(dec->g1_prev_dct_q5));
}

/*
 * Gear 1 (266.7 bps = 64 bits = 8 bytes / 240 ms) 18D Pure-Voicing Trajectory Mel-28 HD MBE:
 *   [7/12/15b Adaptive Half-SF Peak+Drop RMS (4b p0 + 3b p1 + 4/5b sh0 + 4/5b sh1) |
 *    8b 256-entry Pure-Run 12-Frame V/UV Dictionary + (0/2b Pure-Run Sub-Split -> K<=4 pure segs) |
 *    0/6/9b Voiced Pitch Contour (6b flat/short or 5b base + 4b lin/curve/island) |
 *    30..49b Nested int8 UV/V_ABS/V_AR1 M=2 Closed-Loop 18D MSVQ + Center-to-Center Trajectory]
 */
static void g1_decode_half_rms(uint8_t pk, uint8_t sh, uint16_t out_rms6[6])
{
    const uint8_t *drop = g_lapse_g1_rms6_drop[sh & 31U];
    for (int i = 0; i < 6; i++) {
        int d = (int)drop[i];
        int q2 = (d >= 78 || (int)pk <= d) ? 0 : ((int)pk - d);
        if (q2 > 124) q2 = 124;
        out_rms6[i] = g1_rms_from_q2idx(q2);
    }
}

static int g1_extract_mask_runs(uint16_t mask12, int ra[4], int rb[4], uint8_t rv[4])
{
    int r = 0;
    int a = 0;
    uint8_t v0 = (uint8_t)(mask12 & 1U);
    for (int k = 1; k < 12; k++) {
        uint8_t vk = (uint8_t)((mask12 >> k) & 1U);
        if (vk != v0) {
            if (r < 4) {
                ra[r] = a;
                rb[r] = k - 1;
                rv[r] = v0;
                r++;
            }
            a = k;
            v0 = vk;
        }
    }
    if (r < 4) {
        ra[r] = a;
        rb[r] = 11;
        rv[r] = v0;
        r++;
    }
    return r;
}

/* Deterministic active-segment mask from decoded q_rms12 & segment bounds */
static int g1_compute_seg_act(
    int K,
    const int sa[4],
    const int sb[4],
    const uint16_t q_rms12[12],
    uint8_t s_act[4])
{
    int n_act = 0;
    uint16_t best_mx = 0U;
    int best_s = 0;
    for (int s = 0; s < K; s++) {
        uint16_t mx = 0U;
        for (int k = sa[s]; k <= sb[s]; k++) {
            if (q_rms12[k] > mx) {
                mx = q_rms12[k];
            }
        }
        if (mx > best_mx) {
            best_mx = mx;
            best_s = s;
        }
        s_act[s] = (mx >= 20U) ? 1U : 0U;
        n_act += (int)s_act[s];
    }
    if (n_act == 0 && best_mx > 0U) {
        s_act[best_s] = 1U;
        n_act = 1;
    }
    return n_act;
}

/* Build pure-voicing phoneme segments from v_idx (R<=4 runs) + sub_idx (0..3) */
static int g1_build_pure_segs(
    uint8_t v_idx,
    uint8_t sub_idx,
    const uint16_t q_rms12[12],
    int sa[4],
    int sb[4],
    uint8_t s_act[4],
    uint8_t seg_v[4],
    uint8_t q_vm[12],
    int vp[12],
    int *out_nv,
    int *out_R)
{
    uint16_t mask12 = g_lapse_g1_vuv256[v_idx];
    int ra[4], rb[4];
    uint8_t rv[4];
    int R = g1_extract_mask_runs(mask12, ra, rb, rv);
    *out_R = R;

    int K = R;
    for (int s = 0; s < R; s++) {
        sa[s] = ra[s];
        sb[s] = rb[s];
        seg_v[s] = rv[s];
    }

    if (R < 4) {
        int tgt_K = (sub_idx == 0U) ? ((R <= 2) ? 2 : 3) : ((sub_idx == 1U) ? 3 : 4);
        int bias = (sub_idx <= 1U) ? 0 : ((sub_idx == 2U) ? -1 : 1);
        int first = 1;
        while (K < tgt_K && K < 4) {
            int best_i = -1;
            int best_sc = -1;
            for (int i = 0; i < K; i++) {
                int len = sb[i] - sa[i] + 1;
                if (len < 2) continue;
                int has_a = 0;
                for (int k = sa[i]; k <= sb[i]; k++) {
                    if (q_rms12[k] >= 20U) {
                        has_a = 1;
                        break;
                    }
                }
                int sc = len * (has_a ? 3 : 1);
                if (sc > best_sc) {
                    best_sc = sc;
                    best_i = i;
                }
            }
            if (best_i < 0) break;

            int ra_b = sa[best_i];
            int rb_b = sb[best_i];
            uint8_t rv_b = seg_v[best_i];
            int len = rb_b - ra_b + 1;
            int mid;
            if (first && bias == -1) {
                int d = len / 3;
                if (d < 1) d = 1;
                mid = ra_b + d - 1;
            } else if (first && bias == 1) {
                int d = (2 * len + 1) / 3;
                if (d > len - 1) d = len - 1;
                mid = ra_b + d - 1;
            } else {
                mid = ra_b + (len / 2) - 1;
            }
            if (mid < ra_b) mid = ra_b;
            if (mid >= rb_b) mid = rb_b - 1;
            first = 0;

            for (int z = K; z > best_i + 1; z--) {
                sa[z] = sa[z - 1];
                sb[z] = sb[z - 1];
                seg_v[z] = seg_v[z - 1];
            }
            sb[best_i] = mid;
            sa[best_i + 1] = mid + 1;
            sb[best_i + 1] = rb_b;
            seg_v[best_i + 1] = rv_b;
            K++;
        }
    }

    (void)g1_compute_seg_act(K, sa, sb, q_rms12, s_act);
    for (int s = 0; s < K; s++) {
        if (!s_act[s]) {
            seg_v[s] = 0U;
        }
    }

    int nv = 0;
    memset(q_vm, 0, 12U);
    for (int s = 0; s < K; s++) {
        for (int k = sa[s]; k <= sb[s]; k++) {
            q_vm[k] = (seg_v[s] && q_rms12[k] >= 16U) ? 1U : 0U;
            if (q_vm[k]) {
                vp[nv++] = k;
            }
        }
    }
    *out_nv = nv;
    return K;
}

static int g1_eval_island_pitch(
    int k, int ka, int kb1, int brk, int kb, int c0, int d_isl)
{
    if (k < brk) {
        int den1 = (kb1 > ka) ? (kb1 - ka) : 1;
        int n1 = k - ka;
        if (n1 < 0) n1 = 0;
        if (n1 > den1) n1 = den1;
        return c0 + (n1 * (d_isl / 4)) / den1;
    }
    int den2 = (kb > brk) ? (kb - brk) : 1;
    int n2 = k - brk;
    if (n2 < 0) n2 = 0;
    if (n2 > den2) n2 = den2;
    int d_start = (3 * d_isl) / 4;
    return c0 + d_start + (n2 * (d_isl - d_start)) / den2;
}

/* Reconstruct 12-frame pitch code7 contour (0b / 6b / 9b linear+curved+island) */
static void g1_eval_pitch_contour(
    int pit_bits,
    uint8_t p0,
    uint8_t si,
    const int vp[12],
    int nv,
    uint8_t q_c7[12])
{
    memset(q_c7, 0, 12U);
    if (pit_bits == 0 || nv <= 0) {
        return;
    }
    if (pit_bits == 6) {
        uint8_t c0 = (uint8_t)((p0 & 63U) * 2U + 1U);
        for (int k = 0; k < 12; k++) {
            q_c7[k] = c0;
        }
        return;
    }

    static const int d8_lin[8]  = { -24, -14, -6, 0, 5, 11, 18, 28 };
    static const int d8_isl[8]  = { -28, -18, -9, 0, 7, 14, 22, 32 };
    static const int d4_lin[4]  = { -10, -3, 2, 9 };
    static const int d4_isl[4]  = { -14, -5, 4, 12 };
    static const int d4_isl2[4] = { -36, -22, 18, 38 };

    int ka = vp[0];
    int kb = vp[nv - 1];
    int den = (kb > ka) ? (kb - ka) : 1;
    int brk = -1;
    int bgap = 1;
    for (int i = 1; i < nv; i++) {
        if (vp[i] - vp[i - 1] > bgap) {
            bgap = vp[i] - vp[i - 1];
            brk = vp[i];
        }
    }
    int kb1 = ka;
    if (brk >= 0) {
        for (int i = 0; i < nv; i++) {
            if (vp[i] < brk) {
                kb1 = vp[i];
            }
        }
    }

    int s_idx = (int)(si & 15U);
    int c0;
    if (s_idx < 8) {
        c0 = (int)(p0 & 31U) * 4 + 1;
    } else if (s_idx < 12) {
        c0 = (int)(p0 & 31U) * 4 + 3;
    } else {
        c0 = (int)(p0 & 31U) * 4 + 2;
    }

    for (int k = 0; k < 12; k++) {
        int ck = c0;
        if (s_idx < 8) {
            ck = (brk < 0) ? (c0 + ((k - ka) * d8_lin[s_idx]) / den)
                           : g1_eval_island_pitch(k, ka, kb1, brk, kb, c0, d8_isl[s_idx]);
        } else if (s_idx < 12) {
            int sub = s_idx - 8;
            ck = (brk < 0) ? (c0 + ((k - ka) * d4_lin[sub]) / den)
                           : g1_eval_island_pitch(k, ka, kb1, brk, kb, c0, d4_isl[sub]);
        } else {
            int sub = s_idx - 12;
            if (brk >= 0) {
                ck = g1_eval_island_pitch(k, ka, kb1, brk, kb, c0, d4_isl2[sub]);
            } else {
                int num = k - ka;
                if (num < 0) num = 0;
                if (num > den) num = den;
                if (sub == 0) {
                    ck = c0 - (44 * num * (den - num)) / (den * den);
                } else if (sub == 1) {
                    ck = c0 + (44 * num * (den - num)) / (den * den);
                } else if (sub == 2) {
                    ck = c0 - (20 * num * num) / (den * den);
                } else {
                    ck = c0 + (22 * num * num) / (den * den);
                }
            }
        }
        if (ck < 0) ck = 0;
        if (ck > 127) ck = 127;
        q_c7[k] = (uint8_t)ck;
    }
}

/* Exact 4-stage bit allocation: returns st_b[s][0..3] for each segment s in 0..K-1 */
static void g1_alloc_ph_bits(
    int K,
    const int sa[4],
    const int sb[4],
    const uint16_t q_rms12[12],
    const uint8_t s_act[4],
    const uint8_t seg_v[4],
    int spec_bits,
    int st_b[4][4])
{
    memset(st_b, 0, 4 * 4 * sizeof(int));
    int sw[4] = { 0, 0, 0, 0 };
    int ord[4] = { 0, 1, 2, 3 };
    int n_act = 0;
    for (int s = 0; s < K; s++) {
        if (s_act[s]) {
            int max_q2 = 0;
            int sum_q2 = 0;
            int len = sb[s] - sa[s] + 1;
            for (int k = sa[s]; k <= sb[s]; k++) {
                int qk = g1_rms_to_q2_exact(q_rms12[k]);
                if (qk > max_q2) {
                    max_q2 = qk;
                }
                sum_q2 += qk;
            }
            sw[s] = (seg_v[s] ? 11 : 13) + max_q2 + (sum_q2 / (2 * len)) + 4 * len;
            ord[n_act++] = s;
        }
    }
    if (n_act == 0 || spec_bits < 6) {
        return;
    }
    for (int i = 0; i < n_act - 1; i++) {
        for (int j = i + 1; j < n_act; j++) {
            if (sw[ord[j]] > sw[ord[i]]) {
                int t = ord[i];
                ord[i] = ord[j];
                ord[j] = t;
            }
        }
    }

    int base0 = (spec_bits >= 8 * n_act) ? 8
              : ((spec_bits >= 7 * n_act) ? 7 : 6);
    int rem = spec_bits;
    for (int r = 0; r < n_act; r++) {
        int s = ord[r];
        if (rem >= base0) {
            st_b[s][0] = base0;
            rem -= base0;
        }
    }
    for (int target = base0 + 1; target <= 10 && rem > 0; target++) {
        for (int r = 0; r < n_act && rem > 0; r++) {
            int s = ord[r];
            if (st_b[s][0] == target - 1) {
                st_b[s][0] = target;
                rem--;
            }
        }
    }

    static const int max_st[4] = { 10, 5, 5, 4 };
    for (int st = 1; st <= 3; st++) {
        for (int r = 0; r < n_act; r++) {
            int s = ord[r];
            if (st_b[s][0] == 0) continue;
            if (st > 1 && st_b[s][st - 1] < 3) continue;
            if (rem >= 3) {
                st_b[s][st] = 3;
                rem -= 3;
            }
        }
        while (rem > 0) {
            int prog = 0;
            for (int r = 0; r < n_act && rem > 0; r++) {
                int s = ord[r];
                if (st_b[s][st] >= 3 && st_b[s][st] < max_st[st]) {
                    st_b[s][st]++;
                    rem--;
                    prog = 1;
                }
            }
            if (!prog) break;
        }
    }
    while (rem >= 2) {
        int placed = 0;
        for (int st = 1; st <= 3 && !placed; st++) {
            for (int r = 0; r < n_act && !placed; r++) {
                int s = ord[r];
                if (st_b[s][0] > 0 && st_b[s][st] == 0 && (st == 1 || st_b[s][st - 1] >= 2)) {
                    st_b[s][st] = 2;
                    rem -= 2;
                    placed = 1;
                }
            }
        }
        if (!placed) break;
    }
    if (rem == 1) {
        for (int st = 1; st <= 3 && rem > 0; st++) {
            for (int r = 0; r < n_act && rem > 0; r++) {
                int s = ord[r];
                if (st_b[s][st] >= 2 && st_b[s][st] < max_st[st]) {
                    st_b[s][st]++;
                    rem--;
                }
            }
        }
    }
}

/* Perceptual Mel-28 band weighting from 18D DCT */
static void g1_compute_mel28_w18(
    const int16_t dct18[LAPSE_MBE_G1_DCT_DIM],
    uint32_t fw,
    int is_voiced,
    uint32_t wb[LAPSE_MBE_BANDS])
{
    mel28_compute_band_weights(dct18, (int)LAPSE_MBE_G1_DCT_DIM, fw, is_voiced, 0, wb);
}

static uint64_t g1_mel28_dist18(
    const int16_t tgt[LAPSE_MBE_G1_DCT_DIM],
    const int16_t cand[LAPSE_MBE_G1_DCT_DIM],
    const uint32_t wb[LAPSE_MBE_BANDS])
{
    uint64_t tot = 0ULL;
    for (int k = 0; k < (int)LAPSE_MBE_BANDS; k++) {
        int64_t acc = 0LL;
        for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
            acc += (int64_t)g_lapse_mbe_idct_q14[k][d] * ((int32_t)tgt[d] - (int32_t)cand[d]);
        }
        int64_t e = (acc + 8192LL) >> 14;
        tot += (uint64_t)(e * e) * (uint64_t)wb[k];
    }
    return tot;
}

static void g1_dequant_seg(
    int cls,
    const int16_t pred[LAPSE_MBE_G1_DCT_DIM],
    const int st_b[4],
    const uint16_t idx[4],
    int16_t out[LAPSE_MBE_G1_DCT_DIM])
{
    const int8_t (*s0)[LAPSE_MBE_G1_DCT_DIM] = (cls == 0) ? g_lapse_g1_uv_s0
                                                             : ((cls == 1) ? g_lapse_g1_va_s0 : g_lapse_g1_vr_s0);
    const int8_t (*s1)[LAPSE_MBE_G1_DCT_DIM] = (cls == 0) ? g_lapse_g1_uv_s1
                                                             : ((cls == 1) ? g_lapse_g1_va_s1 : g_lapse_g1_vr_s1);
    const int8_t (*s2)[LAPSE_MBE_G1_DCT_DIM] = (cls == 0) ? g_lapse_g1_uv_s2
                                                             : ((cls == 1) ? g_lapse_g1_va_s2 : g_lapse_g1_vr_s2);
    const int8_t (*s3)[LAPSE_MBE_G1_DCT_DIM] = (cls == 0) ? g_lapse_g1_uv_s3
                                                             : ((cls == 1) ? g_lapse_g1_va_s3 : g_lapse_g1_vr_s3);
    const int16_t *sc0 = (cls == 0) ? g_lapse_g1_sc0_uv
                                    : ((cls == 1) ? g_lapse_g1_sc0_va : g_lapse_g1_sc0_vr);

    for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
        int32_t base = (cls == 0) ? (int32_t)g_lapse_g1_mu_uv[d]
                                  : ((cls == 1) ? (int32_t)g_lapse_g1_mu_va[d] : (int32_t)pred[d]);
        int32_t v = base + (int32_t)s0[idx[0]][d] * (int32_t)sc0[d];
        if (st_b[1] > 0) v += (int32_t)s1[idx[1]][d] * (int32_t)g_lapse_g1_sc1[d];
        if (st_b[2] > 0) v += (int32_t)s2[idx[2]][d] * (int32_t)g_lapse_g1_sc2[d];
        if (st_b[3] > 0) v += (int32_t)s3[idx[3]][d] * (int32_t)g_lapse_g1_sc3[d];
        out[d] = lapse_sat16(v);
    }
}

/* Beam-12 MSVQ search + 28-band Mel reranking returning top-2 survivors */
static int g1_search_seg_top2(
    int cls,
    const int16_t tgt[LAPSE_MBE_G1_DCT_DIM],
    const int16_t pred[LAPSE_MBE_G1_DCT_DIM],
    const int st_b[4],
    const uint32_t wb28[LAPSE_MBE_BANDS],
    uint16_t out_idx[2][4],
    int16_t out_q[2][LAPSE_MBE_G1_DCT_DIM],
    uint64_t out_mel_e[2])
{
    const int BEAM = 12;
    const int8_t (*s0)[LAPSE_MBE_G1_DCT_DIM] = (cls == 0) ? g_lapse_g1_uv_s0
                                                             : ((cls == 1) ? g_lapse_g1_va_s0 : g_lapse_g1_vr_s0);
    const int8_t (*s1)[LAPSE_MBE_G1_DCT_DIM] = (cls == 0) ? g_lapse_g1_uv_s1
                                                             : ((cls == 1) ? g_lapse_g1_va_s1 : g_lapse_g1_vr_s1);
    const int8_t (*s2)[LAPSE_MBE_G1_DCT_DIM] = (cls == 0) ? g_lapse_g1_uv_s2
                                                             : ((cls == 1) ? g_lapse_g1_va_s2 : g_lapse_g1_vr_s2);
    const int8_t (*s3)[LAPSE_MBE_G1_DCT_DIM] = (cls == 0) ? g_lapse_g1_uv_s3
                                                             : ((cls == 1) ? g_lapse_g1_va_s3 : g_lapse_g1_vr_s3);
    const int16_t *sc0 = (cls == 0) ? g_lapse_g1_sc0_uv
                                    : ((cls == 1) ? g_lapse_g1_sc0_va : g_lapse_g1_sc0_vr);

    int n0 = 1 << st_b[0];
    uint16_t b_i[12][4];
    int16_t  b_q[12][LAPSE_MBE_G1_DCT_DIM];
    uint64_t b_d[12];
    memset(b_i, 0, sizeof(b_i));
    memset(b_q, 0, sizeof(b_q));
    for (int z = 0; z < BEAM; z++) {
        b_d[z] = ~0ULL;
    }

    for (int k0 = 0; k0 < n0; k0++) {
        int16_t cq[LAPSE_MBE_G1_DCT_DIM];
        uint64_t de = 0ULL;
        for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
            int32_t base = (cls == 0) ? (int32_t)g_lapse_g1_mu_uv[d]
                                      : ((cls == 1) ? (int32_t)g_lapse_g1_mu_va[d] : (int32_t)pred[d]);
            cq[d] = lapse_sat16(base + (int32_t)s0[k0][d] * (int32_t)sc0[d]);
            int64_t df = (int64_t)tgt[d] - (int64_t)cq[d];
            de += (uint64_t)(df * df) * (uint64_t)g_lapse_g1_w18_q8[d];
        }
        if (de < b_d[BEAM - 1]) {
            int p = BEAM - 1;
            while (p > 0 && de < b_d[p - 1]) {
                b_d[p] = b_d[p - 1];
                memcpy(b_i[p], b_i[p - 1], sizeof(b_i[p]));
                memcpy(b_q[p], b_q[p - 1], sizeof(b_q[p]));
                p--;
            }
            b_d[p] = de;
            b_i[p][0] = (uint16_t)k0;
            memcpy(b_q[p], cq, sizeof(cq));
        }
    }
    int nb = 0;
    for (int z = 0; z < BEAM && b_d[z] != ~0ULL; z++) {
        nb++;
    }

    const int8_t (*sts[3])[LAPSE_MBE_G1_DCT_DIM] = { s1, s2, s3 };
    const int16_t *scs[3] = { g_lapse_g1_sc1, g_lapse_g1_sc2, g_lapse_g1_sc3 };
    for (int st = 1; st <= 3; st++) {
        if (st_b[st] <= 0) {
            break;
        }
        int ns = 1 << st_b[st];
        uint16_t n_i[12][4];
        int16_t  n_q[12][LAPSE_MBE_G1_DCT_DIM];
        uint64_t n_d[12];
        memset(n_i, 0, sizeof(n_i));
        memset(n_q, 0, sizeof(n_q));
        for (int z = 0; z < BEAM; z++) {
            n_d[z] = ~0ULL;
        }

        for (int b = 0; b < nb; b++) {
            for (int ks = 0; ks < ns; ks++) {
                int16_t cq[LAPSE_MBE_G1_DCT_DIM];
                uint64_t de = 0ULL;
                for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
                    cq[d] = lapse_sat16((int32_t)b_q[b][d] + (int32_t)sts[st - 1][ks][d] * (int32_t)scs[st - 1][d]);
                    int64_t df = (int64_t)tgt[d] - (int64_t)cq[d];
                    de += (uint64_t)(df * df) * (uint64_t)g_lapse_g1_w18_q8[d];
                }
                if (de < n_d[BEAM - 1]) {
                    int p = BEAM - 1;
                    while (p > 0 && de < n_d[p - 1]) {
                        n_d[p] = n_d[p - 1];
                        memcpy(n_i[p], n_i[p - 1], sizeof(n_i[p]));
                        memcpy(n_q[p], n_q[p - 1], sizeof(n_q[p]));
                        p--;
                    }
                    n_d[p] = de;
                    memcpy(n_i[p], b_i[b], sizeof(n_i[p]));
                    n_i[p][st] = (uint16_t)ks;
                    memcpy(n_q[p], cq, sizeof(cq));
                }
            }
        }
        nb = 0;
        for (int z = 0; z < BEAM && n_d[z] != ~0ULL; z++) {
            b_d[z] = n_d[z];
            memcpy(b_i[z], n_i[z], sizeof(b_i[z]));
            memcpy(b_q[z], n_q[z], sizeof(b_q[z]));
            nb++;
        }
    }

    out_mel_e[0] = ~0ULL;
    out_mel_e[1] = ~0ULL;
    int best_b[2] = { 0, 0 };
    for (int b = 0; b < nb; b++) {
        uint64_t me = g1_mel28_dist18(tgt, b_q[b], wb28);
        if (me < out_mel_e[1]) {
            if (me < out_mel_e[0]) {
                out_mel_e[1] = out_mel_e[0];
                best_b[1] = best_b[0];
                out_mel_e[0] = me;
                best_b[0] = b;
            } else {
                out_mel_e[1] = me;
                best_b[1] = b;
            }
        }
    }
    int cnt = (out_mel_e[1] != ~0ULL) ? 2 : ((out_mel_e[0] != ~0ULL) ? 1 : 0);
    for (int z = 0; z < cnt; z++) {
        memcpy(out_idx[z], b_i[best_b[z]], sizeof(out_idx[z]));
        memcpy(out_q[z], b_q[best_b[z]], sizeof(out_q[z]));
    }
    return cnt;
}

/* Reconstruct 12x18D trajectory: V-V center-to-center interpolation + 1/8 V<->UV locus coarticulation */
static void g1_expand_segs_to_frames(
    int K,
    const int sa[4],
    const int sb[4],
    const uint8_t s_act[4],
    const uint8_t seg_v[4],
    int16_t seg_q[4][LAPSE_MBE_G1_DCT_DIM],
    uint8_t prev_sf_end_v,
    const int16_t prev_sf_end_dct[LAPSE_MBE_G1_DCT_DIM],
    int16_t frame_dct[12][LAPSE_MBE_G1_DCT_DIM])
{
    for (int s = 0; s < K; s++) {
        for (int k = sa[s]; k <= sb[s]; k++) {
            memcpy(frame_dct[k], seg_q[s], (size_t)LAPSE_MBE_G1_DCT_DIM * sizeof(int16_t));
        }
    }

    int c2[4] = {0};
    for (int s = 0; s < K; s++) {
        c2[s] = sa[s] + sb[s];
    }

    if (K > 0 && prev_sf_end_v && seg_v[0] && sb[0] > 0) {
        int den = c2[0] + 2;
        for (int k = 0; k <= sb[0] && (2 * k) <= c2[0]; k++) {
            int num = 2 * k + 2;
            for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
                int32_t acc = (den - num) * (int32_t)prev_sf_end_dct[d] + num * (int32_t)seg_q[0][d];
                frame_dct[k][d] = (int16_t)((acc >= 0) ? ((acc + (den >> 1)) / den) : -((-acc + (den >> 1)) / den));
            }
        }
    }

    for (int s = 0; s < K - 1; s++) {
        if (seg_v[s] && seg_v[s + 1] && c2[s + 1] > c2[s]) {
            int den = c2[s + 1] - c2[s];
            for (int k = 0; k < 12; k++) {
                if (c2[s] < (2 * k) && (2 * k) < c2[s + 1]) {
                    int num = 2 * k - c2[s];
                    for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
                        int32_t acc = (den - num) * (int32_t)seg_q[s][d] + num * (int32_t)seg_q[s + 1][d];
                        frame_dct[k][d] = (int16_t)((acc >= 0) ? ((acc + (den >> 1)) / den) : -((-acc + (den >> 1)) / den));
                    }
                }
            }
        }
    }

    for (int s = 0; s < K - 1; s++) {
        if (!s_act[s] || !s_act[s + 1]) {
            continue;
        }
        if (seg_v[s] && !seg_v[s + 1] && sb[s] > sa[s]) {
            for (int d = 2; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
                int32_t acc = 7 * (int32_t)frame_dct[sb[s]][d] + (int32_t)seg_q[s + 1][d];
                frame_dct[sb[s]][d] = (int16_t)((acc >= 0) ? ((acc + 4) / 8) : -((-acc + 4) / 8));
            }
        } else if (!seg_v[s] && seg_v[s + 1] && sb[s + 1] > sa[s + 1]) {
            for (int d = 2; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
                int32_t acc = 7 * (int32_t)frame_dct[sa[s + 1]][d] + (int32_t)seg_q[s][d];
                frame_dct[sa[s + 1]][d] = (int16_t)((acc >= 0) ? ((acc + 4) / 8) : -((-acc + 4) / 8));
            }
        }
    }
}

void lapse_voc_pack_sf_g1(
    lapse_voc_enc_t *enc,
    const lapse_voc_sf_in_t *sf_in,
    uint8_t out_bytes[8])
{
    memset(out_bytes, 0, 8U);
    uint32_t bp = 0U;

    uint16_t r20[12];
    uint16_t q_rms12[12];
    int q2[12];
    uint8_t bv_loc[12];
    uint8_t c7_loc[12];
    uint8_t vf[12];
    uint16_t max_r20 = 0U;

    for (int k = 0; k < 12; k++) {
        uint64_t r0 = (uint64_t)sf_in->mbe_rms_10ms[k][0];
        uint64_t r1 = (uint64_t)sf_in->mbe_rms_10ms[k][1];
        r20[k] = (uint16_t)lapse_isqrt64((r0 * r0 + r1 * r1) >> 1);
        q2[k]  = g1_rms_to_q2_exact(r20[k]);
        if (r20[k] > max_r20) {
            max_r20 = r20[k];
        }
    }
    mbe_filter_isolated_glitches(bv_loc, sf_in->mbe_band_v,
                                 (enc != NULL) ? enc->mbe_prev_sf_last_v : 0U);
    if (enc != NULL) {
        enc->mbe_prev_sf_last_v = (uint8_t)(bv_loc[11] & 1U);
    }
    mbe_smooth_sf_pitch(bv_loc, sf_in->mbe_lag_code7, c7_loc);
    for (int k = 0; k < 12; k++) {
        vf[k] = (bv_loc[k] & 1U) ? 1U : 0U;
    }

    int tail_mute = (r20[8] < 20U && r20[9] < 20U && r20[10] < 20U && r20[11] < 20U);

    if (max_r20 < 16U) {
        put_bits_lsb(out_bytes, &bp, 0U, 4U);
        put_bits_lsb(out_bytes, &bp, 0U, 3U);
        if (enc != NULL) {
            enc->g1_prev_ph_v = 0U;
            memset(enc->g1_prev_dct_q5, 0, sizeof(enc->g1_prev_dct_q5));
            memset(enc->prev_bark_dct_q5, 0, sizeof(enc->prev_bark_dct_q5));
        }
        return;
    }

    /* 1. Nested [16, 32] Adaptive Half-SF Peak+Drop RMS (7 / 12 / 15 bits) */
    uint64_t e0_best4[16], e0_best5[16];
    uint8_t  sh0_best4[16], sh0_best5[16];
    for (int p0 = 0; p0 < 16; p0++) {
        if (p0 == 0) {
            uint64_t d0 = 0ULL;
            for (int i = 0; i < 6; i++) {
                int e = q2[i];
                uint64_t w = (e < 12) ? 1ULL : 2ULL;
                d0 += (uint64_t)(e * e) * w;
            }
            e0_best4[0] = d0; e0_best5[0] = d0;
            sh0_best4[0] = 0U; sh0_best5[0] = 0U;
        } else {
            uint8_t pk0 = g_lapse_g1_rms_p15[p0];
            uint64_t bd4 = ~0ULL, bd5 = ~0ULL;
            uint8_t bs4 = 0U, bs5 = 0U;
            for (int sh = 0; sh < 32; sh++) {
                uint64_t dist = 0ULL;
                for (int i = 0; i < 6; i++) {
                    int drop = (int)g_lapse_g1_rms6_drop[sh][i];
                    int vi = (drop >= 78 || (int)pk0 <= drop) ? 0 : ((int)pk0 - drop);
                    if (vi > 124) vi = 124;
                    int e = q2[i] - vi;
                    uint64_t w = (q2[i] < 12 && vi <= 16) ? 1ULL : 2ULL;
                    dist += (uint64_t)(e * e) * w;
                }
                if (sh < 16 && dist < bd4) {
                    bd4 = dist;
                    bs4 = (uint8_t)sh;
                }
                if (dist < bd5) {
                    bd5 = dist;
                    bs5 = (uint8_t)sh;
                }
            }
            e0_best4[p0] = bd4; sh0_best4[p0] = bs4;
            e0_best5[p0] = bd5; sh0_best5[p0] = bs5;
        }
    }

    uint64_t e1_zero = 0ULL;
    for (int i = 0; i < 6; i++) {
        int e = q2[6 + i];
        uint64_t w = (e < 12) ? 1ULL : 2ULL;
        e1_zero += (uint64_t)(e * e) * w;
    }

    uint64_t best_rd = ~0ULL;
    uint8_t bp0 = 1U;
    uint8_t bp1 = 0U;
    uint8_t bsh0 = 0U;
    uint8_t bsh1 = 0U;
    for (int p0 = 0; p0 < 16; p0++) {
        uint8_t pk0 = g_lapse_g1_rms_p15[p0];
        for (int p1 = 0; p1 < 8; p1++) {
            if (p0 == 0 && p1 == 0) {
                continue;
            }
            int sh_lim = (p0 > 0 && p1 > 0) ? 16 : 32;
            uint64_t e0 = (sh_lim == 16) ? e0_best4[p0] : e0_best5[p0];
            uint8_t sh0_cur = (sh_lim == 16) ? sh0_best4[p0] : sh0_best5[p0];
            uint64_t e1 = e1_zero;
            uint8_t sh1_b = 0U;
            if (p1 > 0) {
                int pk1_i = (p0 == 0) ? (int)g_lapse_g1_rms_p7[p1]
                                      : ((int)pk0 + (int)g_lapse_g1_rms_d7[p1]);
                if (pk1_i < 8) pk1_i = 8;
                if (pk1_i > 124) pk1_i = 124;
                uint64_t bd1 = ~0ULL;
                for (int sh = 0; sh < sh_lim; sh++) {
                    int drop5 = (int)g_lapse_g1_rms6_drop[sh][5];
                    int v5 = (drop5 >= 78 || pk1_i <= drop5) ? 0 : (pk1_i - drop5);
                    if (v5 > 124) v5 = 124;
                    if (tail_mute && v5 > 2) {
                        continue;
                    }
                    uint64_t dist = 0ULL;
                    for (int i = 0; i < 6; i++) {
                        int drop = (int)g_lapse_g1_rms6_drop[sh][i];
                        int vi = (drop >= 78 || pk1_i <= drop) ? 0 : (pk1_i - drop);
                        if (vi > 124) vi = 124;
                        int e = q2[6 + i] - vi;
                        uint64_t w = (q2[6 + i] < 12 && vi <= 16) ? 1ULL : 2ULL;
                        dist += (uint64_t)(e * e) * w;
                    }
                    if (dist < bd1) {
                        bd1 = dist;
                        sh1_b = (uint8_t)sh;
                    }
                }
                if (bd1 == ~0ULL) {
                    continue;
                }
                e1 = bd1;
            }
            uint64_t tot = e0 + e1 + ((p0 > 0) ? 12ULL : 0ULL) + ((p1 > 0) ? 12ULL : 0ULL);
            if (tot < best_rd) {
                best_rd = tot;
                bp0 = (uint8_t)p0;
                bp1 = (uint8_t)p1;
                bsh0 = sh0_cur;
                bsh1 = sh1_b;
            }
        }
    }

    put_bits_lsb(out_bytes, &bp, (uint32_t)bp0, 4U);
    put_bits_lsb(out_bytes, &bp, (uint32_t)bp1, 3U);
    uint8_t sh_bits = (bp0 > 0U && bp1 > 0U) ? 4U : 5U;
    if (bp0 > 0U) {
        put_bits_lsb(out_bytes, &bp, (uint32_t)bsh0, sh_bits);
    }
    if (bp1 > 0U) {
        put_bits_lsb(out_bytes, &bp, (uint32_t)bsh1, sh_bits);
    }

    uint8_t pk0_val = g_lapse_g1_rms_p15[bp0];
    if (bp0 > 0U) {
        g1_decode_half_rms(pk0_val, bsh0, &q_rms12[0]);
    } else {
        memset(&q_rms12[0], 0, 6U * sizeof(uint16_t));
    }
    if (bp1 > 0U) {
        int pk1_i = (bp0 == 0U) ? (int)g_lapse_g1_rms_p7[bp1]
                                : ((int)pk0_val + (int)g_lapse_g1_rms_d7[bp1]);
        if (pk1_i < 8) pk1_i = 8;
        if (pk1_i > 124) pk1_i = 124;
        g1_decode_half_rms((uint8_t)pk1_i, bsh1, &q_rms12[6]);
    } else {
        memset(&q_rms12[6], 0, 6U * sizeof(uint16_t));
    }

    /* 2. Consonant-boosted per-frame Mel-28 weights & Top-2 vuv256 x pure-run sub-split candidates */
    uint32_t frm_wb28[12][LAPSE_MBE_BANDS];
    for (int k = 0; k < 12; k++) {
        int q2k = g1_rms_to_q2_exact(q_rms12[k]);
        uint32_t fw = (q_rms12[k] < 20U) ? 0U
                                        : ((!vf[k]) ? (uint32_t)(22 + (q2k >> 1)) : (uint32_t)(18 + (q2k >> 2)));
        g1_compute_mel28_w18(sf_in->mbe_dct_q5[k], fw, (int)vf[k], frm_wb28[k]);
    }

    uint64_t best_vsc[2] = { ~0ULL, ~0ULL };
    uint8_t  top_v[2] = { 0U, 0U };
    for (int v = 0; v < 256; v++) {
        uint16_t m12 = g_lapse_g1_vuv256[v];
        int ra[4], rb[4];
        uint8_t rv[4];
        int R = g1_extract_mask_runs(m12, ra, rb, rv);
        uint64_t sc = (uint64_t)R;
        for (int k = 0; k < 12; k++) {
            uint8_t tgt_vk = (q_rms12[k] >= 16U) ? vf[k] : 0U;
            uint8_t mk = (uint8_t)((m12 >> k) & 1U);
            if (mk != tgt_vk) {
                uint64_t wv = (q_rms12[k] >= 20U)
                              ? ((uint64_t)(18 + (g1_rms_to_q2_exact(q_rms12[k]) >> 1)) * 4ULL)
                              : 4ULL;
                sc += wv;
            }
        }
        if (sc < best_vsc[1]) {
            if (sc < best_vsc[0]) {
                best_vsc[1] = best_vsc[0];
                top_v[1] = top_v[0];
                best_vsc[0] = sc;
                top_v[0] = (uint8_t)v;
            } else {
                best_vsc[1] = sc;
                top_v[1] = (uint8_t)v;
            }
        }
    }

    uint8_t cand_v[8];
    uint8_t cand_sub[8];
    int     cand_R[8];
    int     n_cand = 0;
    for (int t = 0; t < 2; t++) {
        uint8_t vi = top_v[t];
        int ra[4], rb[4];
        uint8_t rv[4];
        int Rt = g1_extract_mask_runs(g_lapse_g1_vuv256[vi], ra, rb, rv);
        if (Rt == 4) {
            cand_v[n_cand] = vi;
            cand_sub[n_cand] = 0U;
            cand_R[n_cand] = Rt;
            n_cand++;
        } else {
            int seen_K[4];
            int seen_sa[4][4];
            int seen_sb[4][4];
            int n_seen = 0;
            for (uint8_t sub = 0U; sub < 4U; sub++) {
                int sa[4], sb[4], vp[12], nv = 0, Rd = 0;
                uint8_t s_act[4], seg_v[4], q_vm[12];
                int K = g1_build_pure_segs(vi, sub, q_rms12, sa, sb, s_act, seg_v, q_vm, vp, &nv, &Rd);
                int dup = 0;
                for (int u = 0; u < n_seen; u++) {
                    if (seen_K[u] == K &&
                        memcmp(seen_sa[u], sa, (size_t)K * sizeof(int)) == 0 &&
                        memcmp(seen_sb[u], sb, (size_t)K * sizeof(int)) == 0) {
                        dup = 1;
                        break;
                    }
                }
                if (!dup) {
                    seen_K[n_seen] = K;
                    memcpy(seen_sa[n_seen], sa, (size_t)K * sizeof(int));
                    memcpy(seen_sb[n_seen], sb, (size_t)K * sizeof(int));
                    n_seen++;
                    cand_v[n_cand] = vi;
                    cand_sub[n_cand] = sub;
                    cand_R[n_cand] = Rt;
                    n_cand++;
                }
            }
        }
    }

    /* 3. Closed-loop joint R-D evaluation over <= 8 pure-voicing candidates (self-healing v_age) */
    uint8_t init_v_age = (enc != NULL) ? enc->g1_prev_ph_v : 0U;
    uint8_t prev_sf_end_v = (init_v_age == 1U) ? 1U : 0U;
    int16_t init_vec[LAPSE_MBE_G1_DCT_DIM];
    if (enc != NULL) {
        memcpy(init_vec, enc->g1_prev_dct_q5, sizeof(init_vec));
    } else {
        memset(init_vec, 0, sizeof(init_vec));
    }

    uint64_t best_rd_tot = ~0ULL;
    uint8_t  win_v_idx = cand_v[0];
    uint8_t  win_sub_idx = cand_sub[0];
    int      win_R = cand_R[0];
    int      win_K = 1;
    uint8_t  win_act[4] = { 0U, 0U, 0U, 0U };
    int      win_stb[4][4];
    uint16_t win_idx[4][4];
    uint8_t  win_end_v = 0U;
    int16_t  win_end_vec[LAPSE_MBE_G1_DCT_DIM];
    uint8_t  win_pit_b0 = 15U;
    uint8_t  win_pit_si = 3U;
    int      win_pit_bits = 0;
    memset(win_stb, 0, sizeof(win_stb));
    memset(win_idx, 0, sizeof(win_idx));
    memset(win_end_vec, 0, sizeof(win_end_vec));

    for (int ci = 0; ci < n_cand; ci++) {
        uint8_t vi = cand_v[ci];
        uint8_t subi = cand_sub[ci];
        int R = cand_R[ci];
        int sa[4], sb[4], vp[12], nv = 0, Rd = 0;
        uint8_t s_act[4] = { 0U, 0U, 0U, 0U };
        uint8_t seg_v[4] = { 0U, 0U, 0U, 0U };
        uint8_t q_vm[12];
        int K = g1_build_pure_segs(vi, subi, q_rms12, sa, sb, s_act, seg_v, q_vm, vp, &nv, &Rd);

        int vuv_bits = (R < 4) ? 10 : 8;
        int pit_bits = (nv == 0) ? 0 : ((nv <= 2) ? 6 : 9);
        int spec_bits = 64 - ((int)bp + vuv_bits + pit_bits);
        int st_b[4][4];
        g1_alloc_ph_bits(K, sa, sb, q_rms12, s_act, seg_v, spec_bits, st_b);

        /* Center-weighted 18D pure segment targets matching gen_luts.py */
        int16_t seg_tgt[4][LAPSE_MBE_G1_DCT_DIM];
        for (int s = 0; s < K; s++) {
            int c2 = sa[s] + sb[s];
            int any_match = 0;
            for (int k = sa[s]; k <= sb[s]; k++) {
                if (vf[k] == seg_v[s] && r20[k] >= 20U) {
                    any_match = 1;
                    break;
                }
            }
            uint64_t ws2 = 0ULL;
            int64_t acc[LAPSE_MBE_G1_DCT_DIM];
            memset(acc, 0, sizeof(acc));
            for (int k = sa[s]; k <= sb[s]; k++) {
                uint64_t w = ((r20[k] >= 20U) ? (uint64_t)(18 + (q2[k] >> 2)) : 1ULL) * 4ULL;
                if (any_match) {
                    w = (vf[k] == seg_v[s]) ? (w * 4ULL) : (w >> 2);
                }
                int dc = 2 * k - c2;
                if (dc < 0) dc = -dc;
                if (dc <= 1) {
                    w *= 2ULL;
                } else if (dc <= 3) {
                    w = (w * 3ULL) >> 1;
                }
                if (w < 1ULL) w = 1ULL;
                ws2 += w;
                for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
                    acc[d] += (int64_t)w * (int64_t)sf_in->mbe_dct_q5[k][d];
                }
            }
            for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
                int64_t v = acc[d];
                int64_t den = (int64_t)ws2;
                seg_tgt[s][d] = (int16_t)((v >= 0LL) ? ((v + (den >> 1)) / den) : -((-v + (den >> 1)) / den));
            }
        }

        /* Fit 6b or 9b pitch contour via g1_eval_pitch_contour */
        uint8_t pb0 = (pit_bits == 6) ? 31U : 15U;
        uint8_t psi = 3U;
        if (pit_bits > 0) {
            int any_vp = 0;
            int min_c7 = 127;
            int max_c7 = 0;
            for (int k = 0; k < 12; k++) {
                if (vf[k] && q_vm[k]) {
                    any_vp = 1;
                    int ck = (int)(c7_loc[k] & 127U);
                    if (ck < min_c7) min_c7 = ck;
                    if (ck > max_c7) max_c7 = ck;
                }
            }
            if (any_vp && pit_bits == 6) {
                uint64_t bpe = ~0ULL;
                for (uint8_t p0 = 0U; p0 < 64U; p0++) {
                    uint8_t tc7[12];
                    g1_eval_pitch_contour(6, p0, 0U, vp, nv, tc7);
                    uint64_t pe = 0ULL;
                    for (int k = 0; k < 12; k++) {
                        if (vf[k] && q_vm[k]) {
                            int df = (int)(c7_loc[k] & 127U) - (int)tc7[k];
                            pe += (uint64_t)(r20[k] + 1U) * (uint64_t)(df * df);
                        }
                    }
                    if (pe < bpe) {
                        bpe = pe;
                        pb0 = p0;
                    }
                }
            } else if (any_vp && pit_bits == 9) {
                uint64_t bpe = ~0ULL;
                for (uint8_t p0 = 0U; p0 < 32U; p0++) {
                    int c0_mid = (int)p0 * 4 + 2;
                    if (c0_mid < min_c7 - 36 || c0_mid > max_c7 + 36) {
                        continue;
                    }
                    for (uint8_t si = 0U; si < 16U; si++) {
                        uint8_t tc7[12];
                        g1_eval_pitch_contour(9, p0, si, vp, nv, tc7);
                        uint64_t pe = 0ULL;
                        for (int k = 0; k < 12; k++) {
                            if (vf[k] && q_vm[k]) {
                                int df = (int)(c7_loc[k] & 127U) - (int)tc7[k];
                                pe += (uint64_t)(r20[k] + 1U) * (uint64_t)(df * df);
                            }
                        }
                        if (pe < bpe) {
                            bpe = pe;
                            pb0 = p0;
                            psi = si;
                        }
                    }
                }
            }
        }

        /* Closed-loop M=2 segment trellis across s = 0..K-1 in 18D (persistent across 1 UV) */
        uint64_t surv_e[2] = { 0ULL, ~0ULL };
        uint8_t  surv_v[2] = { init_v_age, 0U };
        int16_t  surv_q[2][LAPSE_MBE_G1_DCT_DIM];
        int16_t  surv_seg_q[2][4][LAPSE_MBE_G1_DCT_DIM];
        uint16_t surv_idx[2][4][4];
        memset(surv_q, 0, sizeof(surv_q));
        memset(surv_seg_q, 0, sizeof(surv_seg_q));
        memset(surv_idx, 0, sizeof(surv_idx));
        memcpy(surv_q[0], init_vec, sizeof(init_vec));
        int n_surv = 1;

        for (int s = 0; s < K; s++) {
            if (!s_act[s] || st_b[s][0] == 0) {
                for (int m = 0; m < n_surv; m++) {
                    surv_v[m] = 0U;
                }
                continue;
            }
            const int16_t *tgt = seg_tgt[s];
            uint32_t wb_seg[LAPSE_MBE_BANDS];
            g1_compute_mel28_w18(tgt, 4U, (int)seg_v[s], wb_seg);

            uint64_t ne[2] = { ~0ULL, ~0ULL };
            uint8_t  nv_s[2] = { 0U, 0U };
            int16_t  nq[2][LAPSE_MBE_G1_DCT_DIM];
            int16_t  nseg_q[2][4][LAPSE_MBE_G1_DCT_DIM];
            uint16_t nidx[2][4][4];
            memset(nq, 0, sizeof(nq));
            memset(nseg_q, 0, sizeof(nseg_q));
            memset(nidx, 0, sizeof(nidx));

            for (int m = 0; m < n_surv; m++) {
                int cls = !seg_v[s] ? 0 : ((surv_v[m] == 1U || surv_v[m] == 2U) ? 2 : 1);
                int16_t pred[LAPSE_MBE_G1_DCT_DIM];
                memset(pred, 0, sizeof(pred));
                if (cls == 2) {
                    int is_gap = (surv_v[m] == 2U) ? 1 : 0;
                    for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
                        int32_t a_use = is_gap ? (((int32_t)g_lapse_g1_a1_q15[d] * 3) >> 2)
                                               : (int32_t)g_lapse_g1_a1_q15[d];
                        pred[d] = lapse_sat16((int32_t)g_lapse_g1_mu_va[d] +
                            ((((int32_t)surv_q[m][d] - (int32_t)g_lapse_g1_mu_va[d]) * a_use) >> 15));
                    }
                }
                uint16_t c_i[2][4];
                int16_t  c_q[2][LAPSE_MBE_G1_DCT_DIM];
                uint64_t c_me[2];
                int nc = g1_search_seg_top2(cls, tgt, pred, st_b[s], wb_seg, c_i, c_q, c_me);
                for (int z = 0; z < nc; z++) {
                    uint64_t tot = surv_e[m] + c_me[z] * (uint64_t)(sb[s] - sa[s] + 1);
                    if (tot < ne[1]) {
                        int p = (tot < ne[0]) ? 0 : 1;
                        if (p == 0) {
                            ne[1] = ne[0];
                            nv_s[1] = nv_s[0];
                            memcpy(nq[1], nq[0], sizeof(nq[0]));
                            memcpy(nseg_q[1], nseg_q[0], sizeof(nseg_q[0]));
                            memcpy(nidx[1], nidx[0], sizeof(nidx[0]));
                        }
                        ne[p] = tot;
                        if (seg_v[s]) {
                            nv_s[p] = 1U;
                            memcpy(nq[p], c_q[z], sizeof(c_q[z]));
                        } else {
                            nv_s[p] = (surv_v[m] == 1U) ? 2U : 0U;
                            memcpy(nq[p], surv_q[m], sizeof(surv_q[m]));
                        }
                        memcpy(nseg_q[p], surv_seg_q[m], sizeof(surv_seg_q[m]));
                        memcpy(nseg_q[p][s], c_q[z], sizeof(c_q[z]));
                        memcpy(nidx[p], surv_idx[m], sizeof(surv_idx[m]));
                        memcpy(nidx[p][s], c_i[z], sizeof(c_i[z]));
                    }
                }
            }
            n_surv = 0;
            for (int z = 0; z < 2 && ne[z] != ~0ULL; z++) {
                surv_e[z] = ne[z];
                surv_v[z] = nv_s[z];
                memcpy(surv_q[z], nq[z], sizeof(nq[z]));
                memcpy(surv_seg_q[z], nseg_q[z], sizeof(nseg_q[z]));
                memcpy(surv_idx[z], nidx[z], sizeof(nidx[z]));
                n_surv++;
            }
        }

        int16_t frame_q[12][LAPSE_MBE_G1_DCT_DIM];
        g1_expand_segs_to_frames(K, sa, sb, s_act, seg_v, surv_seg_q[0], prev_sf_end_v, init_vec, frame_q);
        uint64_t true_12f_err = 0ULL;
        for (int k = 0; k < 12; k++) {
            if (q_rms12[k] < 20U) continue;
            true_12f_err += g1_mel28_dist18(sf_in->mbe_dct_q5[k], frame_q[k], frm_wb28[k]);
            if (vf[k] != q_vm[k]) {
                uint64_t fw = (uint64_t)(8 + g1_rms_to_q2_exact(q_rms12[k]));
                true_12f_err += fw * 3200000ULL;
            }
        }
        if (true_12f_err < best_rd_tot) {
            best_rd_tot = true_12f_err;
            win_v_idx = vi;
            win_sub_idx = subi;
            win_R = R;
            win_K = K;
            memcpy(win_act, s_act, 4U);
            memcpy(win_stb, st_b, sizeof(st_b));
            memcpy(win_idx, surv_idx[0], sizeof(win_idx));
            win_end_v = surv_v[0];
            memcpy(win_end_vec, surv_q[0], sizeof(win_end_vec));
            win_pit_b0 = pb0;
            win_pit_si = psi;
            win_pit_bits = pit_bits;
        }
    }

    /* 4. Emit winning 8b vuv256 + (0/2b sub_split) + (0/6/9b pitch) + 4-stage MSVQ indices */
    put_bits_lsb(out_bytes, &bp, (uint32_t)win_v_idx, 8U);
    if (win_R < 4) {
        put_bits_lsb(out_bytes, &bp, (uint32_t)win_sub_idx, 2U);
    }
    if (win_pit_bits == 6) {
        put_bits_lsb(out_bytes, &bp, (uint32_t)win_pit_b0, 6U);
    } else if (win_pit_bits == 9) {
        put_bits_lsb(out_bytes, &bp, (uint32_t)win_pit_b0, 5U);
        put_bits_lsb(out_bytes, &bp, (uint32_t)win_pit_si, 4U);
    }
    for (int s = 0; s < win_K; s++) {
        if (!win_act[s] || win_stb[s][0] == 0) continue;
        for (int st_i = 0; st_i < 4; st_i++) {
            if (win_stb[s][st_i] > 0) {
                put_bits_lsb(out_bytes, &bp, (uint32_t)win_idx[s][st_i], (uint8_t)win_stb[s][st_i]);
            }
        }
    }
    if (enc != NULL) {
        enc->g1_prev_ph_v = win_end_v;
        memcpy(enc->g1_prev_dct_q5, win_end_vec, sizeof(enc->g1_prev_dct_q5));
        memset(enc->prev_bark_dct_q5, 0, sizeof(enc->prev_bark_dct_q5));
    }
}

void lapse_voc_unpack_sf_g1(
    lapse_voc_dec_t *dec,
    const uint8_t in_bytes[8],
    lapse_voc_20ms_t out_frames[LAPSE_VOC_G2_SUBFRAMES_PER_SF])
{
    memset(out_frames, 0, LAPSE_VOC_G2_SUBFRAMES_PER_SF * sizeof(lapse_voc_20ms_t));
    for (int k = 0; k < 12; k++) {
        out_frames[k].is_mbe = 3U;
    }
    uint32_t bp = 0U;

    /* 1. Unpack Nested [16, 32] Adaptive Half-SF Peak+Drop RMS (7 / 12 / 15 bits) */
    uint8_t p0 = (uint8_t)(get_bits_lsb(in_bytes, &bp, 4U) & 15U);
    uint8_t p1 = (uint8_t)(get_bits_lsb(in_bytes, &bp, 3U) & 7U);
    if (p0 == 0U && p1 == 0U) {
        dec->g1_prev_ph_v = 0U;
        memset(dec->g1_prev_dct_q5, 0, sizeof(dec->g1_prev_dct_q5));
        memset(dec->ar2_prev_dct_q5, 0, sizeof(dec->ar2_prev_dct_q5));
        return;
    }

    uint8_t sh_bits = (p0 > 0U && p1 > 0U) ? 4U : 5U;
    uint8_t sh_mask = (uint8_t)((1U << sh_bits) - 1U);
    uint16_t q_rms12[12];
    uint8_t pk0_val = g_lapse_g1_rms_p15[p0];
    if (p0 > 0U) {
        uint8_t sh0 = (uint8_t)(get_bits_lsb(in_bytes, &bp, sh_bits) & sh_mask);
        g1_decode_half_rms(pk0_val, sh0, &q_rms12[0]);
    } else {
        memset(&q_rms12[0], 0, 6U * sizeof(uint16_t));
    }
    if (p1 > 0U) {
        uint8_t sh1 = (uint8_t)(get_bits_lsb(in_bytes, &bp, sh_bits) & sh_mask);
        int pk1_i = (p0 == 0U) ? (int)g_lapse_g1_rms_p7[p1]
                               : ((int)pk0_val + (int)g_lapse_g1_rms_d7[p1]);
        if (pk1_i < 8) pk1_i = 8;
        if (pk1_i > 124) pk1_i = 124;
        g1_decode_half_rms((uint8_t)pk1_i, sh1, &q_rms12[6]);
    } else {
        memset(&q_rms12[6], 0, 6U * sizeof(uint16_t));
    }

    /* 2. Unpack 8b vuv256 + (0/2b Pure-Run Sub-Split) */
    uint8_t v_idx = (uint8_t)(get_bits_lsb(in_bytes, &bp, 8U) & 255U);
    int ra[4], rb[4];
    uint8_t rv[4];
    int R_probe = g1_extract_mask_runs(g_lapse_g1_vuv256[v_idx], ra, rb, rv);
    uint8_t sub_idx = (R_probe < 4) ? (uint8_t)(get_bits_lsb(in_bytes, &bp, 2U) & 3U) : 0U;

    int sa[4], sb[4], vp[12], nv = 0, R = 0;
    uint8_t s_act[4] = { 0U, 0U, 0U, 0U };
    uint8_t seg_v[4] = { 0U, 0U, 0U, 0U };
    uint8_t q_vm[12];
    int K = g1_build_pure_segs(v_idx, sub_idx, q_rms12, sa, sb, s_act, seg_v, q_vm, vp, &nv, &R);

    /* 3. Unpack 0 / 6 / 9b Pitch Contour */
    uint8_t q_c7[12];
    memset(q_c7, 0, sizeof(q_c7));
    int pit_bits = (nv == 0) ? 0 : ((nv <= 2) ? 6 : 9);
    if (pit_bits == 6) {
        uint8_t pb0 = (uint8_t)(get_bits_lsb(in_bytes, &bp, 6U) & 63U);
        g1_eval_pitch_contour(6, pb0, 0U, vp, nv, q_c7);
    } else if (pit_bits == 9) {
        uint8_t pb0 = (uint8_t)(get_bits_lsb(in_bytes, &bp, 5U) & 31U);
        uint8_t psi = (uint8_t)(get_bits_lsb(in_bytes, &bp, 4U) & 15U);
        g1_eval_pitch_contour(9, pb0, psi, vp, nv, q_c7);
    }

    /* 4. Unpack 4-Stage 18D Phoneme Spectra (persistent voiced predictor across 1 UV gap) */
    int spec_bits = 64 - (int)bp;
    int st_b[4][4];
    g1_alloc_ph_bits(K, sa, sb, q_rms12, s_act, seg_v, spec_bits, st_b);

    uint8_t cur_v_age = dec->g1_prev_ph_v;
    uint8_t prev_sf_end_v = (cur_v_age == 1U) ? 1U : 0U;
    int16_t prev_sf_end_vec[LAPSE_MBE_G1_DCT_DIM];
    memcpy(prev_sf_end_vec, dec->g1_prev_dct_q5, sizeof(prev_sf_end_vec));

    int16_t cur_q[LAPSE_MBE_G1_DCT_DIM];
    memcpy(cur_q, dec->g1_prev_dct_q5, sizeof(cur_q));
    int16_t seg_q[4][LAPSE_MBE_G1_DCT_DIM];
    memset(seg_q, 0, sizeof(seg_q));

    for (int s = 0; s < K; s++) {
        if (!s_act[s] || st_b[s][0] == 0) {
            cur_v_age = 0U;
            continue;
        }
        uint16_t idx[4] = { 0U, 0U, 0U, 0U };
        for (int st_i = 0; st_i < 4; st_i++) {
            if (st_b[s][st_i] > 0) {
                idx[st_i] = (uint16_t)get_bits_lsb(in_bytes, &bp, (uint8_t)st_b[s][st_i]);
            }
        }
        int cls = !seg_v[s] ? 0 : ((cur_v_age == 1U || cur_v_age == 2U) ? 2 : 1);
        int16_t pred[LAPSE_MBE_G1_DCT_DIM];
        memset(pred, 0, sizeof(pred));
        if (cls == 2) {
            int is_gap = (cur_v_age == 2U) ? 1 : 0;
            for (int d = 0; d < (int)LAPSE_MBE_G1_DCT_DIM; d++) {
                int32_t a_use = is_gap ? (((int32_t)g_lapse_g1_a1_q15[d] * 3) >> 2)
                                       : (int32_t)g_lapse_g1_a1_q15[d];
                pred[d] = lapse_sat16((int32_t)g_lapse_g1_mu_va[d] +
                    ((((int32_t)cur_q[d] - (int32_t)g_lapse_g1_mu_va[d]) * a_use) >> 15));
            }
        }
        g1_dequant_seg(cls, pred, st_b[s], idx, seg_q[s]);
        if (seg_v[s]) {
            cur_v_age = 1U;
            memcpy(cur_q, seg_q[s], sizeof(cur_q));
        } else {
            cur_v_age = (cur_v_age == 1U) ? 2U : 0U;
        }
    }
    dec->g1_prev_ph_v = cur_v_age;
    memcpy(dec->g1_prev_dct_q5, cur_q, sizeof(dec->g1_prev_dct_q5));

    int16_t frame_dct[12][LAPSE_MBE_G1_DCT_DIM];
    g1_expand_segs_to_frames(K, sa, sb, s_act, seg_v, seg_q, prev_sf_end_v, prev_sf_end_vec, frame_dct);

    for (int k = 0; k < 12; k++) {
        uint8_t vp_v = (k > 0) ? q_vm[k - 1] : prev_sf_end_v;
        uint8_t vn_v = (k < 11) ? q_vm[k + 1] : q_vm[k];
        out_frames[k].is_mbe     = 3U;
        out_frames[k].vmode      = q_vm[k];
        if (!q_vm[k]) {
            out_frames[k].band_v = 0U;
        } else if (frame_dct[k][0] > 2300 || frame_dct[k][1] < 160 || q_rms12[k] < 60U || (!vp_v && !vn_v)) {
            out_frames[k].band_v = 0x03U;
        } else if (frame_dct[k][0] < 1950 && frame_dct[k][1] > 640 && vp_v && vn_v && q_rms12[k] >= 140U) {
            out_frames[k].band_v = 0x0FU;
        } else {
            out_frames[k].band_v = 0x07U;
        }
        out_frames[k].lag_code7  = q_c7[k];
        out_frames[k].pitch_lag  = q_vm[k] ? (uint8_t)((g_lapse_mbe_lag128_q4[q_c7[k]] + 8U) >> 4) : 0U;
        out_frames[k].rms_10ms[0] = q_rms12[k];
        out_frames[k].rms_10ms[1] = q_rms12[k];
        out_frames[k].rms_target  = q_rms12[k];
        memcpy(out_frames[k].u.dct_q5, frame_dct[k], (size_t)LAPSE_MBE_G1_DCT_DIM * sizeof(int16_t));
    }
    for (int k = 0; k < 12; k++) {
        uint16_t r  = q_rms12[k];
        uint16_t rp = (k > 0) ? q_rms12[k - 1] : dec->prev_rms;
        uint16_t rn = (k < 11) ? q_rms12[k + 1] : r;
        uint8_t vp_v = (k > 0) ? q_vm[k - 1] : prev_sf_end_v;
        uint8_t vn_v = (k < 11) ? q_vm[k + 1] : q_vm[k];
        if (r > 0U && ((rp < (r >> 1) && rn >= r) || (!vp_v && q_vm[k] && (uint32_t)rp * 3U < (uint32_t)r * 2U))) {
            out_frames[k].rms_10ms[0] = (uint16_t)(((uint32_t)r * 180U) >> 8);
            out_frames[k].rms_10ms[1] = (uint16_t)(((uint32_t)r * 314U) >> 8);
        } else if (r > 0U && ((rn < (r >> 1) && rp >= r) || (q_vm[k] && !vn_v && (uint32_t)rn * 3U < (uint32_t)r * 2U))) {
            out_frames[k].rms_10ms[0] = (uint16_t)(((uint32_t)r * 314U) >> 8);
            out_frames[k].rms_10ms[1] = (uint16_t)(((uint32_t)r * 180U) >> 8);
        } else if (r > 0U && (uint32_t)rp * 4U < (uint32_t)r * 3U && rn >= r) {
            out_frames[k].rms_10ms[0] = (uint16_t)(((uint32_t)r * 206U) >> 8);
            out_frames[k].rms_10ms[1] = (uint16_t)(((uint32_t)r * 298U) >> 8);
        } else if (r > 0U && (uint32_t)rn * 4U < (uint32_t)r * 3U && rp >= r) {
            out_frames[k].rms_10ms[0] = (uint16_t)(((uint32_t)r * 298U) >> 8);
            out_frames[k].rms_10ms[1] = (uint16_t)(((uint32_t)r * 206U) >> 8);
        } else if (r > 0U && (uint32_t)rp * 8U < (uint32_t)r * 7U && rn >= r) {
            out_frames[k].rms_10ms[0] = (uint16_t)(((uint32_t)r * 228U) >> 8);
            out_frames[k].rms_10ms[1] = (uint16_t)(((uint32_t)r * 281U) >> 8);
        } else if (r > 0U && (uint32_t)rn * 8U < (uint32_t)r * 7U && rp >= r) {
            out_frames[k].rms_10ms[0] = (uint16_t)(((uint32_t)r * 281U) >> 8);
            out_frames[k].rms_10ms[1] = (uint16_t)(((uint32_t)r * 228U) >> 8);
        }
    }
    for (int k = 0; k < 11; k++) {
        if ((out_frames[k].vmode & 1U) && !(out_frames[k + 1].vmode & 1U)) {
            out_frames[k].vmode |= 2U;
        }
    }
    memset(dec->ar2_prev_dct_q5, 0, sizeof(dec->ar2_prev_dct_q5));
}

/*
 * High-Resolution Mel-28 Multi-Band MBE 10 ms-Hop (160-Sample) Split-Window OLA Synthesizer (Gear 2 & 2P):
 *   - 2 x 10 ms subframes (80-sample hop, 160-sample Hann/Power-COLA Sine OLA) with sharp V<->UV cut
 *   - Organic 5-band voicing cap + decoder-side voiced-fricative tilt guard + edge softening + 5-bin smooth
 *   - Quadratic-chirp harmonics with low-crest dispersion, gear-aware 2250/2700 Hz coherence & +/-0.4% jitter
 *   - Pitch-synchronous glottal aspiration noise + exact Parseval energy matching + zero-tilt formant contrast
 */
static void mbe_synth_20ms(
    lapse_voc_dec_t *dec,
    const lapse_voc_20ms_t *frame,
    int16_t pcm[LAPSE_FRAME_SAMPLES])
{
    uint16_t r1 = frame->rms_10ms[0];
    uint16_t r2 = frame->rms_10ms[1];

    int is_hd = (frame->is_mbe == 2U) ? 1 : 0;
    int is_g1 = (frame->is_mbe == 3U) ? 1 : 0;

    if (!dec->initialized) {
        memset(dec->ola_tail, 0, sizeof(dec->ola_tail));
        memcpy(dec->prev_dct_q5, frame->u.dct_q5, sizeof(dec->prev_dct_q5));
        dec->prev_rms2     = r1;
        dec->prev_rms      = r1;
        dec->prev_band_v   = frame->band_v;
        dec->prev_w0_q16   = 0;
        dec->f0_phase_q16  = 0U;
        dec->last_was_mbe  = frame->is_mbe;
        dec->initialized   = 1U;
    }

    uint16_t prev_rms = dec->prev_rms2;
    if (r1 < 1U && r2 < 1U && prev_rms < 1U) {
        for (int n = 0; n < 80; n++) {
            pcm[n] = dec->ola_tail[n];
            dec->ola_tail[n] = 0;
        }
        memset(&pcm[80], 0, 80U * sizeof(int16_t));
        dec->prev_rms2   = 0U;
        dec->prev_rms    = 0U;
        dec->prev_w0_q16 = 0;
        dec->prev_band_v = 0U;
        dec->plc_frames  = 0U;
        return;
    }

    int32_t out_buf[240];
    for (int n = 0; n < 80; n++) {
        out_buf[n] = (int32_t)dec->ola_tail[n];
    }
    memset(&out_buf[80], 0, 160U * sizeof(int32_t));

    uint8_t bv         = frame->band_v;
    int     cur_v      = ((bv & 1U) != 0U);
    int     prev_v     = ((dec->prev_band_v & 1U) != 0U);
    int     next_is_uv = ((frame->vmode & 2U) != 0U);

    int fj = ((uint32_t)r1 * 2U > (uint32_t)prev_rms * 5U) ||
             (prev_rms < 20U) ||
             ((uint32_t)r1 * 5U < (uint32_t)prev_rms * 2U);
    int vt = (cur_v != prev_v);

    uint16_t lag_q4   = g_lapse_mbe_lag128_q4[frame->lag_code7 & 127U];
    int32_t  w0_tgt   = cur_v ? (int32_t)((1024ULL << 20) / (uint64_t)lag_q4) : 0;
    int32_t  w0_start = w0_tgt;
    if (cur_v && dec->prev_w0_q16 > 0 && lapse_abs32(w0_tgt - dec->prev_w0_q16) < ((w0_tgt * 3) >> 3)) {
        w0_start = dec->prev_w0_q16;
    }
    int32_t w0_mid = (w0_start + w0_tgt) >> 1;

    uint32_t prng = dec->prng_state;

    for (int sf = 0; sf < 2; sf++) {
        int pos = sf * 80;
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
            if (!cur_v) {
                dec->prev_w0_q16 = 0;
            }
            continue;
        }

        /* 1. Gentle DCT formant contrast + G1-only contour restore + voiced warmth / unvoiced presence EQ */
        int32_t c_fac = cur_v ? (is_hd ? 1075 : 1065) : (is_hd ? 1085 : 1096);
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
        if (is_g1) {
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
                    band_db[k] = raw_db[k] + ((det * 4) >> 5);
                } else if (cur_v) {
                    int32_t cut = (det * 5) / 32;
                    if (cut < -72) cut = -72;
                    band_db[k] = raw_db[k] + cut;
                }
                if (!cur_v && k >= 14) {
                    band_db[k] += (k >= 17 && k <= 25) ? 16 : 8;
                }
            }
        }

        int32_t mag129[129];
        mag129[0] = 0;
        mag129[128] = 0;
        int32_t uv_top = is_hd ? 40 : 48;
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
            int32_t eq_q5;
            if (cur_v) {
                if (b <= 56)       eq_q5 = 0;
                else if (b <= 104) eq_q5 = ((b - 56) * 12) / 48;
                else if (b <= 118) eq_q5 = 12;
                else               eq_q5 = 12 - ((b - 118) * 6) / 9;
            } else {
                if (b <= 10)       eq_q5 = -30 + b * 3;
                else if (b <= 48)  eq_q5 = 0;
                else if (b <= 96)  eq_q5 = ((b - 48) * uv_top) / 48;
                else if (b <= 118) eq_q5 = uv_top;
                else               eq_q5 = uv_top - ((b - 118) * (uv_top / 2)) / 9;
            }
            mag129[b] = lapse_mbe_db_q5_to_mag_q12(db_val + (int32_t)g_lapse_mbe_pres_q5[is_hd][b] + eq_q5);
        }
        /* Warm H1 chest anchor + sub-100 Hz HPF taper + peak normalization to Q12 (4096) */
        mag129[1] = (mag129[1] * 4915) >> 15;
        mag129[2] = (mag129[2] * (cur_v ? (is_g1 ? 25395 : 31130) : 19661)) >> 15;
        int32_t pk = 0;
        for (int b = 1; b < 128; b++) {
            if (mag129[b] > pk) pk = mag129[b];
        }
        if (pk < 1) {
            continue;
        }
        for (int b = 1; b < 128; b++) {
            mag129[b] = (int32_t)(((int64_t)mag129[b] << 12) / (int64_t)pk);
        }

        if (cur_v) {
            /* 2. Organic 5-band voicing cap + voiced-fricative tilt guard + edge softening + 5-bin smooth */
            int32_t bv5[5];
            if ((bv & 0x80U) != 0U) {
                if ((bv & 2U) != 0U) {
                    bv5[0] = 31785; bv5[1] = 30802; bv5[2] = 28180; bv5[3] = 22938; bv5[4] = 13763;
                } else {
                    bv5[0] = 31457; bv5[1] = 29491; bv5[2] = 17039; bv5[3] = 0;     bv5[4] = 0;
                }
            } else {
                static const int32_t k_cap_hd[5]  = { 31949, 31130, 29164, 25559, 19005 };
                static const int32_t k_cap_std[5] = { 31785, 30802, 28836, 24904, 18022 };
                const int32_t *k_cap = is_hd ? k_cap_hd : k_cap_std;
                bv5[0] = k_cap[0];
                for (int k = 1; k < 5; k++) {
                    bv5[k] = (((bv >> k) & 1U) != 0U) ? k_cap[k] : 0;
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
                /* Strong HF energy on voiced frame -> voiced fricative (/z/, /zh/, /v/) */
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

            int32_t v_bin_q15[129];
            int32_t nv_bin_q15[129];
            v_bin_q15[0] = 0;   nv_bin_q15[0] = 32768;
            v_bin_q15[128] = 0; nv_bin_q15[128] = 32768;
            uint64_t e_v_tgt = 0ULL;
            uint64_t e_n_tgt = 0ULL;
            for (int b = 1; b < 128; b++) {
                int32_t s5 = 0;
                int lo = (b > 2) ? (b - 2) : 1;
                int hi = (b < 126) ? (b + 2) : 127;
                for (int j = lo; j <= hi; j++) {
                    s5 += v_raw[j];
                }
                int32_t vb = s5 / 5;
                if (vb < 0)     vb = 0;
                if (vb > 32768) vb = 32768;
                if (b > 24) {
                    vb = (int32_t)(((int64_t)vb * (int64_t)g_lapse_mbe_coh_q15[is_hd][b] + 16384LL) >> 15);
                }
                v_bin_q15[b] = vb;
                uint32_t rem2 = (vb >= 32768) ? 0U : (uint32_t)(1073741824ULL - (uint64_t)vb * (uint64_t)vb);
                int32_t nvb = (int32_t)lapse_isqrt32(rem2);
                nv_bin_q15[b] = nvb;

                int64_t mv = ((int64_t)mag129[b] * (int64_t)vb) >> 15;
                int64_t mn = ((int64_t)mag129[b] * (int64_t)nvb) >> 15;
                e_v_tgt += (uint64_t)(mv * mv);
                e_n_tgt += (uint64_t)(mn * mn);
            }

            /* 3. 160-sample quadratic-chirp phase with +/-0.25% organic micro-jitter */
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
                int64_t p64  = (int64_t)dec->f0_phase_q16 +
                               (int64_t)w_avg * (int64_t)(n - 40) + quad;
                phi_n[n] = (uint32_t)p64 & 0x03FFFFFFU;
            }
            dec->f0_phase_q16 = (dec->f0_phase_q16 + 80U * (uint32_t)w_avg) & 0x03FFFFFFU;
            dec->prev_w0_q16  = w0e;

            /* 4. Strictly phase-coherent harmonic synthesis (coherence rolloff routed to smooth IFFT aspiration) */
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

            /* 5. Complementary pitch-synchronous glottal aspiration noise (1 x 256-pt IFFT) */
            int32_t yn[160];
            memset(yn, 0, sizeof(yn));
            if (e_n_tgt > 0ULL) {
                int32_t mn_peak = 1;
                for (int m = 1; m < 128; m++) {
                    int32_t mn = (int32_t)(((int64_t)mag129[m] * (int64_t)nv_bin_q15[m]) >> 15);
                    if (mn > mn_peak) mn_peak = mn;
                }
                int32_t re_n[256];
                int32_t im_n[256];
                re_n[0] = 0;   im_n[0] = 0;
                re_n[128] = 0; im_n[128] = 0;
                for (int m = 1; m < 128; m++) {
                    int32_t mn = (int32_t)(((int64_t)mag129[m] * (int64_t)nv_bin_q15[m]) >> 15);
                    if (mn <= 0) {
                        re_n[m] = 0;       im_n[m] = 0;
                        re_n[256 - m] = 0; im_n[256 - m] = 0;
                        continue;
                    }
                    int32_t am = (int32_t)(((int64_t)mn * 131072LL) / (int64_t)mn_peak);
                    prng = prng * 1664525UL + 1013904223UL;
                    uint32_t ang = (prng >> 22) & 1023U;
                    int32_t xr = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[(ang + 256U) & 1023U]) >> 15);
                    int32_t xi = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[ang]) >> 15);
                    re_n[m]       = xr;
                    im_n[m]       = xi;
                    re_n[256 - m] = xr;
                    im_n[256 - m] = -xi;
                }
                lapse_fft256_q15(re_n, im_n, 1);
                for (int n = 0; n < 160; n++) {
                    int32_t c0 = (int32_t)g_lapse_sin_q15[((phi_n[n] >> 16) + 256U) & 1023U];
                    int32_t env_q15 = 32268 + (int32_t)(((int64_t)8067 * (int64_t)c0) >> 15);
                    yn[n] = (int32_t)(((int64_t)re_n[n] * (int64_t)env_q15) >> 15);
                }
            }

            /* 6. Exact Parseval matching + 160-sample Split-Window (Hann160 / Power-COLA Sine160) OLA */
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
                int64_t vc_u   = (cv_q15 > 0LL) ? (((int64_t)yv_coh[n] * cv_q15) / (int64_t)rv) : 0LL;
                int64_t vn_u   = (cn_q15 > 0LL) ? (((int64_t)yn[n]     * cn_q15) / (int64_t)rn) : 0LL;
                int64_t w_comb = (vc_u * (int64_t)ola_v_q15(n) + vn_u * (int64_t)ola_n_q15(n)) >> 15;
                out_buf[pos + n] += (int32_t)((w_comb * (int64_t)sr) >> 15);
            }
        } else {
            /* Unvoiced 10 ms subframe: peak-normalized 256-pt IFFT + 1.10x presence + Sine160 OLA */
            dec->prev_w0_q16 = 0;
            int32_t re_n[256];
            int32_t im_n[256];
            re_n[0] = 0;   im_n[0] = 0;
            re_n[128] = 0; im_n[128] = 0;
            for (int m = 1; m < 128; m++) {
                int32_t am = mag129[m] * 32; /* <= 131072 (peak mag129 = 4096) */
                prng = prng * 1664525UL + 1013904223UL;
                uint32_t ang = (prng >> 22) & 1023U;
                int32_t xr = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[(ang + 256U) & 1023U]) >> 15);
                int32_t xi = (int32_t)(((int64_t)am * (int64_t)g_lapse_sin_q15[ang]) >> 15);
                re_n[m]       = xr;
                im_n[m]       = xi;
                re_n[256 - m] = xr;
                im_n[256 - m] = -xi;
            }
            lapse_fft256_q15(re_n, im_n, 1);

            uint64_t en = 0ULL;
            for (int n = 0; n < 160; n++) {
                en += (uint64_t)((int64_t)re_n[n] * (int64_t)re_n[n]);
            }
            uint32_t rn = lapse_isqrt64(en / 160ULL);
            if (rn < 1U) rn = 1U;
            int32_t sr_uv = (int32_t)(((int64_t)sr * 282LL) >> 8); /* 1.10x consonant presence */
            for (int n = 0; n < 160; n++) {
                int64_t s = ((int64_t)re_n[n] * (int64_t)ola_n_q15(n)) >> 15;
                out_buf[pos + n] += (int32_t)((s * (int64_t)sr_uv) / (int64_t)rn);
            }
        }
    }

    dec->prng_state = prng;
    for (int n = 0; n < 160; n++) {
        pcm[n] = lapse_sat16(out_buf[n]);
    }
    for (int n = 0; n < 80; n++) {
        dec->ola_tail[n] = lapse_sat16(out_buf[160 + n]);
    }

    memcpy(dec->prev_dct_q5, frame->u.dct_q5, sizeof(dec->prev_dct_q5));
    dec->prev_rms2      = r2;
    dec->prev_rms       = r2;
    dec->prev_band_v    = bv;
    dec->prev_lag_code7 = frame->lag_code7;
    dec->last_was_mbe   = frame->is_mbe;
    dec->plc_frames     = 0U;
}

/* Unified 20 ms Fixed-Point Mel-28 MBE Synthesizer (Gear 1, 2, 2P) */
void lapse_voc_synth_20ms(
    lapse_voc_dec_t *dec,
    const lapse_voc_20ms_t *frame,
    int16_t pcm[LAPSE_FRAME_SAMPLES])
{
    mbe_synth_20ms(dec, frame, pcm);
}

void lapse_voc_plc_20ms(lapse_voc_dec_t *dec, int16_t pcm[LAPSE_FRAME_SAMPLES])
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

    lapse_voc_20ms_t plc_frame;
    memset(&plc_frame, 0, sizeof(plc_frame));
    plc_frame.is_mbe      = (dec->last_was_mbe != 0U) ? dec->last_was_mbe : 1U;
    memcpy(plc_frame.u.dct_q5, dec->prev_dct_q5, sizeof(plc_frame.u.dct_q5));
    plc_frame.rms_10ms[0] = decayed_rms;
    plc_frame.rms_10ms[1] = decayed_rms;
    plc_frame.rms_target  = decayed_rms;
    plc_frame.band_v      = (next_plc <= 3U && (dec->prev_band_v & 1U)) ? dec->prev_band_v : 0U;
    plc_frame.vmode       = (plc_frame.band_v & 1U) ? 1U : 0U;
    plc_frame.lag_code7   = dec->prev_lag_code7;
    mbe_synth_20ms(dec, &plc_frame, pcm);
    dec->plc_frames = next_plc;
}

void lapse_voc_dec_drain_silence(lapse_voc_dec_t *dec, int16_t spk_pcm[LAPSE_FRAME_SAMPLES])
{
    for (int n = 0; n < 80; n++) {
        spk_pcm[n] = dec->ola_tail[n];
        dec->ola_tail[n] = 0;
    }
    memset(&spk_pcm[80], 0, 80U * sizeof(int16_t));
    dec->prev_rms    = 0U;
    dec->prev_rms2   = 0U;
    dec->prev_vmode  = 0U;
    dec->prev_band_v = 0U;
    dec->prev_w0_q16 = 0;
    dec->g1_prev_ph_v = 0U;
    memset(dec->g1_prev_dct_q5, 0, sizeof(dec->g1_prev_dct_q5));
    memset(dec->ar2_prev_dct_q5, 0, sizeof(dec->ar2_prev_dct_q5));
}
