/*
 * liblapse - Physical Layer Implementation (LAPSE v2.1 Cellular-Hardened)
 *   - Frame 0: Quadrature Hilbert analytic sync (polarity/phase-invariant, +-P_start echo isolation, +-21 ms slip)
 *   - Gears 1 & 2: SFIM-4 (12 x 140-sample 4-Band All-QPSK Sparse-Formant + 80-sample +-P_end)
 *   - Gear 3: DF-SFIM-5 (12 x 140-sample 5-Band Dual-Tone All-QPSK Sparse + 80-sample +-P_end)
 *
 * 100% Fixed-Point C99, Zero Dynamic Allocation, No FPU.
 */

#include "lapse_phy.h"
#include <string.h>

static const int16_t g_sfim_ramp_q15[4] = { 4096, 12288, 20480, 28672 };

static const uint8_t k_sfim4_base[LAPSE_SFIM_BANDS] = { 5U, 13U, 21U, 29U };
static const uint8_t k_g3_base[LAPSE_G3_BANDS]      = { 5U, 12U, 19U, 26U, 33U };

/* 16 well-separated pairs (b - a >= 2, >=125 Hz apart except final pair) out of 7 bins {0..6} */
static const uint8_t k_g3_pair_a[16] = {
    0U, 0U, 0U, 0U, 1U, 1U, 1U, 1U, 2U, 2U, 2U, 3U, 3U, 4U, 0U, 2U
};
static const uint8_t k_g3_pair_b[16] = {
    2U, 3U, 4U, 5U, 3U, 4U, 5U, 6U, 4U, 5U, 6U, 5U, 6U, 6U, 6U, 3U
};

static const uint8_t k_p64_bins[4] = { 3U, 7U, 11U, 15U };

static inline int64_t phy_abs64(int64_t x)
{
    return (x < 0) ? -x : x;
}

static inline int8_t clamp_q7(int32_t v)
{
    if (v >  127) return (int8_t)127;
    if (v < -127) return (int8_t)-127;
    return (int8_t)v;
}

/* 12-iteration shift-add integer CORDIC atan2 returning binary radians (-32768..+32767 = -pi..+pi) */
static int16_t atan2_brad16(int32_t y, int32_t x)
{
    static const int16_t k_cordic_brad16[12] = {
        8192, 4836, 2555, 1297, 651, 326, 163, 81, 41, 20, 10, 5
    };
    if (x == 0 && y == 0) {
        return 0;
    }

    int32_t ax = (x < 0) ? -x : x;
    int32_t ay = (y < 0) ? -y : y;
    int32_t pk = ax | ay;
    while (pk > 1048576) {
        x >>= 1;
        y >>= 1;
        pk >>= 1;
    }
    while (pk > 0 && pk < 65536) {
        x <<= 1;
        y <<= 1;
        pk <<= 1;
    }

    int32_t ang = 0;
    if (x < 0) {
        if (y >= 0) {
            int32_t nx = y;
            int32_t ny = -x;
            x = nx;
            y = ny;
            ang = 16384;
        } else {
            int32_t nx = -y;
            int32_t ny = x;
            x = nx;
            y = ny;
            ang = -16384;
        }
    }

    for (int k = 0; k < 12; k++) {
        int32_t dx = x >> k;
        int32_t dy = y >> k;
        if (y >= 0) {
            x += dy;
            y -= dx;
            ang += (int32_t)k_cordic_brad16[k];
        } else {
            x -= dy;
            y += dx;
            ang -= (int32_t)k_cordic_brad16[k];
        }
    }

    uint16_t u = (uint16_t)ang;
    return (int16_t)u;
}

static inline int32_t brad16_abs_dist(int16_t a, int16_t b)
{
    uint16_t d = (uint16_t)((uint16_t)a - (uint16_t)b);
    return (d > 32768U) ? (int32_t)(65536U - d) : (int32_t)d;
}

static inline int16_t qpsk_signed_res_brad16(int16_t dp)
{
    uint16_t u = (uint16_t)dp - 8192U;
    return (int16_t)((int16_t)(u << 2) >> 2);
}

static void sort_u32_asc(uint32_t *arr, uint8_t n)
{
    for (uint8_t a = 1U; a < n; a++) {
        uint32_t key = arr[a];
        int b = (int)a - 1;
        while (b >= 0 && arr[b] > key) {
            arr[b + 1] = arr[b];
            b--;
        }
        arr[b + 1] = key;
    }
}

/* 100% Fixed-Point Radix-2 64-Point FFT/IFFT using g_lapse_sin_q15[1024] (1/64 exact scaling) */
static void fft64_q15(int32_t re[64], int32_t im[64], int inverse)
{
    uint32_t j = 0U;
    for (uint32_t i = 1U; i < 64U; i++) {
        uint32_t bit = 32U;
        while ((j & bit) != 0U) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j) {
            int32_t tr = re[i]; re[i] = re[j]; re[j] = tr;
            int32_t ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    for (uint32_t half = 1U; half < 64U; half <<= 1) {
        uint32_t step = half << 1;
        uint32_t lut_step = LAPSE_LUT_SIZE / step;
        for (uint32_t k = 0U; k < 64U; k += step) {
            for (uint32_t m = 0U; m < half; m++) {
                uint32_t ang = (m * lut_step) & LAPSE_LUT_MASK;
                int64_t wr = (int64_t)g_lapse_sin_q15[(ang + LAPSE_LUT_QUARTER) & LAPSE_LUT_MASK];
                int64_t wi = inverse ? (int64_t)g_lapse_sin_q15[ang] : -(int64_t)g_lapse_sin_q15[ang];
                uint32_t i0 = k + m;
                uint32_t i1 = i0 + half;
                int64_t xr = (int64_t)re[i1];
                int64_t xi = (int64_t)im[i1];
                int32_t tr = (int32_t)((xr * wr - xi * wi) >> 15);
                int32_t ti = (int32_t)((xr * wi + xi * wr) >> 15);
                re[i1] = re[i0] - tr;
                im[i1] = im[i0] - ti;
                re[i0] = re[i0] + tr;
                im[i0] = im[i0] + ti;
            }
        }
        for (uint32_t i = 0U; i < 64U; i++) {
            re[i] >>= 1;
            im[i] >>= 1;
        }
    }
}

/* 100% Fixed-Point Radix-2 128-Point FFT/IFFT using g_lapse_sin_q15[1024] (1/128 exact scaling) */
static void fft128_q15(int32_t re[128], int32_t im[128], int inverse)
{
    uint32_t j = 0U;
    for (uint32_t i = 1U; i < 128U; i++) {
        uint32_t bit = 64U;
        while ((j & bit) != 0U) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j) {
            int32_t tr = re[i]; re[i] = re[j]; re[j] = tr;
            int32_t ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    for (uint32_t half = 1U; half < 128U; half <<= 1) {
        uint32_t step = half << 1;
        uint32_t lut_step = LAPSE_LUT_SIZE / step;
        for (uint32_t k = 0U; k < 128U; k += step) {
            for (uint32_t m = 0U; m < half; m++) {
                uint32_t ang = (m * lut_step) & LAPSE_LUT_MASK;
                int64_t wr = (int64_t)g_lapse_sin_q15[(ang + LAPSE_LUT_QUARTER) & LAPSE_LUT_MASK];
                int64_t wi = inverse ? (int64_t)g_lapse_sin_q15[ang] : -(int64_t)g_lapse_sin_q15[ang];
                uint32_t i0 = k + m;
                uint32_t i1 = i0 + half;
                int64_t xr = (int64_t)re[i1];
                int64_t xi = (int64_t)im[i1];
                int32_t tr = (int32_t)((xr * wr - xi * wi) >> 15);
                int32_t ti = (int32_t)((xr * wi + xi * wr) >> 15);
                re[i1] = re[i0] - tr;
                im[i1] = im[i0] - ti;
                re[i0] = re[i0] + tr;
                im[i0] = im[i0] + ti;
            }
        }
        for (uint32_t i = 0U; i < 128U; i++) {
            re[i] >>= 1;
            im[i] >>= 1;
        }
    }
}

static void smooth_boundary4(int16_t *pcm, int16_t prev_sample)
{
    for (int n = 0; n < 4; n++) {
        int32_t wi = (int32_t)g_sfim_ramp_q15[n];
        int32_t wo = 32768 - wi;
        int32_t v = ((int32_t)prev_sample * wo + (int32_t)pcm[n] * wi) >> 15;
        pcm[n] = lapse_sat16(v);
    }
}

/* ---------------- TRANSMITTER ---------------- */

void lapse_phy_tx_init(lapse_phy_tx_t *st, uint8_t duplex_offset)
{
    memset(st, 0, sizeof(*st));
    st->duplex_offset = (uint8_t)(duplex_offset & 1U);
    st->sfim_sym_pos  = LAPSE_SFIM_SYM_SAMPLES;
}

void lapse_phy_modulate_pilot(lapse_phy_tx_t *st, int16_t out_frame[LAPSE_FRAME_SAMPLES])
{
    int32_t sign_b = st->duplex_offset ? -1 : 1;

    /* Duplex 0 emits up-chirp + (+P_start); duplex 1 emits time-reversed down-chirp + (-P_start) */
    for (uint32_t n = 0U; n < 80U; n++) {
        out_frame[n] = st->duplex_offset ? g_lapse_pilot_q15[79U - n] : g_lapse_pilot_q15[n];
    }
    for (uint32_t n = 80U; n < LAPSE_FRAME_SAMPLES; n++) {
        out_frame[n] = (int16_t)((int32_t)g_lapse_pilot_q15[n] * sign_b);
    }

    smooth_boundary4(&out_frame[0], st->prev_last_sample);
    smooth_boundary4(&out_frame[80], out_frame[79]);

    st->prev_last_sample = out_frame[LAPSE_FRAME_SAMPLES - 1U];
    st->sfim_sym_idx     = 0U;
    st->sfim_sym_pos     = LAPSE_SFIM_SYM_SAMPLES;
}

static void add_tone_sym128(
    int32_t re[128],
    int32_t im[128],
    uint8_t k,
    int32_t amp64,
    uint32_t ang10)
{
    uint32_t a   = ang10 & LAPSE_LUT_MASK;
    int32_t  c_q = (int32_t)g_lapse_sin_q15[(a + LAPSE_LUT_QUARTER) & LAPSE_LUT_MASK];
    int32_t  s_q = (int32_t)g_lapse_sin_q15[a];
    int32_t  r   = (int32_t)(((int64_t)amp64 * (int64_t)c_q) >> 15);
    int32_t  q   = (int32_t)(((int64_t)amp64 * (int64_t)s_q) >> 15);
    re[k]        = r;
    im[k]        = q;
    re[128U - k] = r;
    im[128U - k] = -q;
}

static void finish_n128_symbol_cp(
    int32_t re[128],
    int32_t im[128],
    int16_t out_sym[LAPSE_SFIM_SYM_SAMPLES])
{
    fft128_q15(re, im, 1);
    for (uint16_t n = 0U; n < LAPSE_SFIM_CP; n++) {
        int32_t s = re[116U + n];
        if (s >  23170) s =  23170;
        if (s < -23170) s = -23170;
        out_sym[n] = (int16_t)s;
    }
    for (uint16_t n = 0U; n < LAPSE_SFIM_FFT_N; n++) {
        int32_t s = re[n];
        if (s >  23170) s =  23170;
        if (s < -23170) s = -23170;
        out_sym[LAPSE_SFIM_CP + n] = (int16_t)s;
    }
}

static uint8_t read_bit_ilv(const uint8_t *coded, const uint16_t *ilv, uint16_t slot)
{
    uint16_t p = ilv[slot];
    return (uint8_t)((coded[p >> 3] >> (p & 7U)) & 1U);
}

static void synth_sfim4_symbol(
    const uint8_t coded_bytes[LAPSE_SFIM_CODED_BYTES],
    uint8_t sym_idx,
    uint8_t duplex_offset,
    int16_t out_sym[LAPSE_SFIM_SYM_SAMPLES])
{
    static const int32_t k_band_amp64[LAPSE_SFIM_BANDS] = {
        5200 * 64, 5600 * 64, 6100 * 64, 6500 * 64
    };
    int32_t re[128];
    int32_t im[128];
    memset(re, 0, sizeof(re));
    memset(im, 0, sizeof(im));

    uint32_t sc_off = (uint32_t)sym_idx * 131U + (uint32_t)(duplex_offset & 1U) * 317U;
    for (uint8_t b = 0U; b < LAPSE_SFIM_BANDS; b++) {
        uint16_t sl = (uint16_t)((uint16_t)sym_idx * 20U + (uint16_t)b * 5U);
        uint8_t fb0 = read_bit_ilv(coded_bytes, g_lapse_sfim_interleave, sl);
        uint8_t fb1 = read_bit_ilv(coded_bytes, g_lapse_sfim_interleave, (uint16_t)(sl + 1U));
        uint8_t fb2 = read_bit_ilv(coded_bytes, g_lapse_sfim_interleave, (uint16_t)(sl + 2U));
        uint8_t gf  = (uint8_t)(fb0 | (fb1 << 1) | (fb2 << 2));
        uint8_t gi  = (uint8_t)(gf ^ (gf >> 1) ^ (gf >> 2));

        uint8_t p0  = read_bit_ilv(coded_bytes, g_lapse_sfim_interleave, (uint16_t)(sl + 3U));
        uint8_t p1  = read_bit_ilv(coded_bytes, g_lapse_sfim_interleave, (uint16_t)(sl + 4U));
        uint8_t gp  = (uint8_t)(p0 | (p1 << 1));
        uint8_t m   = (uint8_t)(gp ^ (gp >> 1));

        uint8_t  k     = (uint8_t)(k_sfim4_base[b] + gi);
        uint32_t ang10 = (uint32_t)m * 256U + 128U + sc_off;
        add_tone_sym128(re, im, k, k_band_amp64[b], ang10);
    }

    finish_n128_symbol_cp(re, im, out_sym);
}

static void synth_g3_dfsfim5_symbol(
    const uint8_t coded_bytes[LAPSE_G3_CODED_BYTES],
    uint8_t sym_idx,
    uint8_t duplex_offset,
    int16_t out_sym[LAPSE_SFIM_SYM_SAMPLES])
{
    static const int32_t k_band_amp64[LAPSE_G3_BANDS] = {
        3000 * 64, 3400 * 64, 3900 * 64, 4500 * 64, 5200 * 64
    };
    int32_t re[128];
    int32_t im[128];
    memset(re, 0, sizeof(re));
    memset(im, 0, sizeof(im));

    uint32_t sc_off = (uint32_t)sym_idx * 131U + (uint32_t)(duplex_offset & 1U) * 317U;
    for (uint8_t b = 0U; b < LAPSE_G3_BANDS; b++) {
        uint16_t sl  = (uint16_t)((uint16_t)sym_idx * 40U + (uint16_t)b * 8U);
        uint8_t  i0  = read_bit_ilv(coded_bytes, g_lapse_g3_interleave, sl);
        uint8_t  i1  = read_bit_ilv(coded_bytes, g_lapse_g3_interleave, (uint16_t)(sl + 1U));
        uint8_t  i2  = read_bit_ilv(coded_bytes, g_lapse_g3_interleave, (uint16_t)(sl + 2U));
        uint8_t  i3  = read_bit_ilv(coded_bytes, g_lapse_g3_interleave, (uint16_t)(sl + 3U));
        uint8_t  idx = (uint8_t)(i0 | (i1 << 1) | (i2 << 2) | (i3 << 3));
        uint8_t  g[2];
        g[0] = k_g3_pair_a[idx];
        g[1] = k_g3_pair_b[idx];

        for (uint8_t t = 0U; t < 2U; t++) {
            uint8_t p0 = read_bit_ilv(coded_bytes, g_lapse_g3_interleave, (uint16_t)(sl + 4U + t * 2U));
            uint8_t p1 = read_bit_ilv(coded_bytes, g_lapse_g3_interleave, (uint16_t)(sl + 5U + t * 2U));
            uint8_t gp = (uint8_t)(p0 | (p1 << 1));
            uint8_t m  = (uint8_t)(gp ^ (gp >> 1));
            uint8_t k  = (uint8_t)(k_g3_base[b] + g[t]);
            uint32_t ang10 = (uint32_t)m * 256U + 128U + (uint32_t)k * (uint32_t)k * 19U + sc_off;
            add_tone_sym128(re, im, k, k_band_amp64[b], ang10);
        }
    }

    finish_n128_symbol_cp(re, im, out_sym);
}

static void modulate_n128_stream_20ms(
    lapse_phy_tx_t *st,
    int is_g3,
    const uint8_t *coded_bytes,
    uint8_t sym_idx,
    int16_t out_frame[LAPSE_FRAME_SAMPLES])
{
    if (sym_idx == 0U) {
        st->sfim_sym_idx = 0U;
        st->sfim_sym_pos = LAPSE_SFIM_SYM_SAMPLES;
    }

    int32_t sign_b = st->duplex_offset ? -1 : 1;
    for (uint16_t n = 0U; n < LAPSE_FRAME_SAMPLES; n++) {
        uint16_t cur_len = (st->sfim_sym_idx > LAPSE_SFIM_SYMS)
                           ? LAPSE_SFIM_PEND_SAMPLES
                           : LAPSE_SFIM_SYM_SAMPLES;
        if (st->sfim_sym_pos >= cur_len) {
            uint16_t new_len;
            if (st->sfim_sym_idx < LAPSE_SFIM_SYMS) {
                if (is_g3) {
                    synth_g3_dfsfim5_symbol(coded_bytes, st->sfim_sym_idx, st->duplex_offset, st->sfim_sym_pcm);
                } else {
                    synth_sfim4_symbol(coded_bytes, st->sfim_sym_idx, st->duplex_offset, st->sfim_sym_pcm);
                }
                new_len = LAPSE_SFIM_SYM_SAMPLES;
            } else {
                for (uint16_t k = 0U; k < LAPSE_SFIM_PEND_SAMPLES; k++) {
                    st->sfim_sym_pcm[k] = (int16_t)((int32_t)g_lapse_p80_q15[k] * sign_b);
                }
                new_len = LAPSE_SFIM_PEND_SAMPLES;
            }
            smooth_boundary4(st->sfim_sym_pcm, st->prev_last_sample);
            st->prev_last_sample = st->sfim_sym_pcm[new_len - 1U];
            st->sfim_sym_idx++;
            st->sfim_sym_pos = 0U;
        }
        out_frame[n] = st->sfim_sym_pcm[st->sfim_sym_pos++];
    }
}

void lapse_phy_modulate_sfim_20ms(
    lapse_phy_tx_t *st,
    const uint8_t coded_bytes[LAPSE_SFIM_CODED_BYTES],
    uint8_t sym_idx,
    int16_t out_frame[LAPSE_FRAME_SAMPLES])
{
    modulate_n128_stream_20ms(st, 0, coded_bytes, sym_idx, out_frame);
}

void lapse_phy_modulate_g3_20ms(
    lapse_phy_tx_t *st,
    const uint8_t coded_bytes[LAPSE_G3_CODED_BYTES],
    uint8_t sym_idx,
    int16_t out_frame[LAPSE_FRAME_SAMPLES])
{
    modulate_n128_stream_20ms(st, 1, coded_bytes, sym_idx, out_frame);
}

/* ---------------- RECEIVER: SHARED STREAMING N=128 (SFIM-4 & DF-SFIM-5) ---------------- */

void lapse_phy_rx_init(lapse_phy_rx_t *st, uint8_t peer_duplex_offset)
{
    memset(st, 0, sizeof(*st));
    st->peer_duplex_offset = (uint8_t)(peer_duplex_offset & 1U);
}

static void extract_4tone_pilot_phasors(
    const int16_t *slice64,
    int32_t sign_scale,
    const int8_t newman_signs[4],
    int16_t out_re[4],
    int16_t out_im[4])
{
    int32_t re[64];
    int32_t im[64];

    for (int n = 0; n < 64; n++) {
        re[n] = ((int32_t)slice64[n] * sign_scale) << 5;
        im[n] = 0;
    }
    fft64_q15(re, im, 0);

    int32_t peak = 1;
    for (int p = 0; p < 4; p++) {
        uint8_t k = k_p64_bins[p];
        int32_t ar = lapse_abs32(re[k]);
        int32_t ai = lapse_abs32(im[k]);
        if (ar > peak) peak = ar;
        if (ai > peak) peak = ai;
    }
    int shift = 0;
    while (peak > 16384) {
        peak >>= 1;
        shift++;
    }
    for (int p = 0; p < 4; p++) {
        uint8_t k = k_p64_bins[p];
        int32_t r = (shift > 0) ? (re[k] >> shift) : re[k];
        int32_t q = (shift > 0) ? (im[k] >> shift) : im[k];
        out_re[p] = lapse_sat16(r * (int32_t)newman_signs[p]);
        out_im[p] = lapse_sat16(q * (int32_t)newman_signs[p]);
    }
}

void lapse_phy_rx_on_pilot(
    lapse_phy_rx_t *st,
    const int16_t frame0_pcm[LAPSE_FRAME_SAMPLES])
{
    static const int8_t k_newman_start[4] = { 1, -1, 1, 1 };
    int32_t sign_b = st->peer_duplex_offset ? -1 : 1;
    /* P_start sits in frame0_pcm[80..159]; CP=16, N=64, slice -6 samples early -> [90..153] */
    extract_4tone_pilot_phasors(&frame0_pcm[90], sign_b, k_newman_start, st->p_start_re, st->p_start_im);
    st->p_start_valid = 1U;
    st->sfim_rx_sym   = 0U;
    st->sfim_rx_fill  = 0U;
    st->rx_done_mask  = 0U;
}

static void process_n128_symbol(lapse_phy_rx_t *st, uint8_t sym_idx)
{
    int32_t re[128];
    int32_t im[128];

    /* CP=12, N=128, slice -6 samples early -> [6..133] */
    for (int n = 0; n < 128; n++) {
        re[n] = (int32_t)st->sfim_rx_buf[6 + n] << 6;
        im[n] = 0;
    }
    fft128_q15(re, im, 0);

    for (uint8_t i = 0U; i < LAPSE_G3_ACTIVE_BINS; i++) {
        uint8_t k = (uint8_t)(5U + i);
        st->rx_re[sym_idx][i] = lapse_sat16(re[k] >> 4);
        st->rx_im[sym_idx][i] = lapse_sat16(im[k] >> 4);
    }
}

static void feed_n128_stream_20ms(
    lapse_phy_rx_t *st,
    const int16_t rx_frame[LAPSE_FRAME_SAMPLES],
    uint8_t sym_idx)
{
    if (sym_idx >= LAPSE_DATA_FRAMES) {
        return;
    }
    if (sym_idx == 0U && st->rx_done_mask != 0U) {
        st->rx_done_mask = 0U;
        st->sfim_rx_sym  = 0U;
        st->sfim_rx_fill = 0U;
    }
    uint16_t bit = (uint16_t)(1U << sym_idx);
    if ((st->rx_done_mask & bit) != 0U) {
        return;
    }
    st->rx_done_mask |= bit;

    for (uint16_t n = 0U; n < LAPSE_FRAME_SAMPLES; n++) {
        st->sfim_rx_buf[st->sfim_rx_fill++] = rx_frame[n];
        if (st->sfim_rx_sym < LAPSE_SFIM_SYMS) {
            if (st->sfim_rx_fill == LAPSE_SFIM_SYM_SAMPLES) {
                process_n128_symbol(st, st->sfim_rx_sym);
                st->sfim_rx_sym++;
                st->sfim_rx_fill = 0U;
            }
        } else if (st->sfim_rx_sym == LAPSE_SFIM_SYMS) {
            if (st->sfim_rx_fill == LAPSE_SFIM_PEND_SAMPLES) {
                /* Orthogonal +-P_end (80 samples, +1/+1/-1/+1 Newman signs): CP=16, N=64, slice [10..73] */
                static const int8_t k_newman_end[4] = { 1, 1, -1, 1 };
                int32_t sign_b = st->peer_duplex_offset ? -1 : 1;
                extract_4tone_pilot_phasors(&st->sfim_rx_buf[10], sign_b, k_newman_end, st->p_end_re, st->p_end_im);
                st->sfim_rx_sym++;
                st->sfim_rx_fill = 0U;
            }
        } else {
            st->sfim_rx_fill = 0U;
        }
    }
}

void lapse_phy_demodulate_sfim_20ms(
    lapse_phy_rx_t *st,
    const int16_t rx_frame[LAPSE_FRAME_SAMPLES],
    uint8_t sym_idx)
{
    feed_n128_stream_20ms(st, rx_frame, sym_idx);
}

void lapse_phy_demodulate_g3_20ms(
    lapse_phy_rx_t *st,
    const int16_t rx_frame[LAPSE_FRAME_SAMPLES],
    uint8_t sym_idx)
{
    feed_n128_stream_20ms(st, rx_frame, sym_idx);
}

static void extract_pilot_phases(
    const lapse_phy_rx_t *st,
    int16_t ph0[4],
    int16_t ph1[4],
    int16_t dph_t[4])
{
    for (int p = 0; p < 4; p++) {
        uint16_t comp = (uint16_t)((uint16_t)k_p64_bins[p] * 6144U);
        int16_t r1 = (int16_t)((uint16_t)atan2_brad16((int32_t)st->p_end_im[p], (int32_t)st->p_end_re[p]) + comp);
        ph1[p] = r1;
        if (st->p_start_valid) {
            int16_t r0 = (int16_t)((uint16_t)atan2_brad16((int32_t)st->p_start_im[p], (int32_t)st->p_start_re[p]) + comp);
            ph0[p] = r0;
            dph_t[p] = (int16_t)((uint16_t)r1 - (uint16_t)r0);
        } else {
            ph0[p] = r1;
            dph_t[p] = 0;
        }
    }

    if (st->p_start_valid && brad16_abs_dist(dph_t[2], dph_t[1]) < 6144) {
        int16_t pred3 = (int16_t)(uint16_t)(2 * (int32_t)dph_t[2] - (int32_t)dph_t[1]);
        if (brad16_abs_dist(dph_t[3], pred3) > 8192) {
            dph_t[3] = pred3;
            int32_t es3 = (int32_t)st->p_start_re[3] * st->p_start_re[3] +
                          (int32_t)st->p_start_im[3] * st->p_start_im[3];
            int32_t ee3 = (int32_t)st->p_end_re[3] * st->p_end_re[3] +
                          (int32_t)st->p_end_im[3] * st->p_end_im[3];
            if (es3 * 3 < ee3) {
                ph0[3] = (int16_t)((uint16_t)ph1[3] - (uint16_t)dph_t[3]);
            }
        }
    }
}

static void compute_mag_and_rep_csi(
    const lapse_phy_rx_t *st,
    uint8_t n_bins,
    uint16_t thr_q8,
    uint16_t mag_out[LAPSE_SFIM_SYMS][LAPSE_G3_ACTIVE_BINS],
    uint16_t sym_rep_q8[LAPSE_SFIM_SYMS])
{
    for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
        for (uint8_t i = 0U; i < n_bins; i++) {
            int64_t xr = (int64_t)st->rx_re[f][i];
            int64_t xi = (int64_t)st->rx_im[f][i];
            uint32_t m = lapse_isqrt64((uint64_t)(xr * xr + xi * xi));
            mag_out[f][i] = (m > 65535U) ? 65535U : (uint16_t)m;
        }
    }

    sym_rep_q8[0] = 256U;
    for (uint8_t f = 1U; f < LAPSE_SFIM_SYMS; f++) {
        uint64_t dot = 0ULL;
        uint64_t e0  = 1ULL;
        uint64_t e1  = 1ULL;
        for (uint8_t i = 0U; i < n_bins; i++) {
            uint64_t m0 = (uint64_t)mag_out[f - 1U][i];
            uint64_t m1 = (uint64_t)mag_out[f][i];
            dot += m0 * m1;
            e0  += m0 * m0;
            e1  += m1 * m1;
        }
        uint64_t denom = (uint64_t)lapse_isqrt64(e0) * (uint64_t)lapse_isqrt64(e1) + 1ULL;
        uint32_t rcos_q8 = (uint32_t)((dot * 256ULL) / denom);
        if (rcos_q8 > (uint32_t)thr_q8) {
            int32_t w = 256 - (int32_t)(((rcos_q8 - (uint32_t)thr_q8) * 9U) >> 1);
            if (w < 20) w = 20;
            sym_rep_q8[f] = (uint16_t)w;
        } else {
            sym_rep_q8[f] = 256U;
        }
    }
}

void lapse_phy_extract_sfim_llrs(
    const lapse_phy_rx_t *st,
    int8_t llr_out[LAPSE_SFIM_CODED_BITS])
{
    memset(llr_out, 0, LAPSE_SFIM_CODED_BITS);

    int16_t ph0[4], ph1[4], dph_t[4];
    extract_pilot_phases(st, ph0, ph1, dph_t);

    uint16_t mag_all[LAPSE_SFIM_SYMS][LAPSE_G3_ACTIVE_BINS];
    uint16_t sym_rep_q8[LAPSE_SFIM_SYMS];
    compute_mag_and_rep_csi(st, 32U, 190U, mag_all, sym_rep_q8);

    uint8_t  win_gi[LAPSE_SFIM_SYMS][LAPSE_SFIM_BANDS];
    int16_t  win_ph[LAPSE_SFIM_SYMS][LAPSE_SFIM_BANDS];
    uint16_t win_dom_q8[LAPSE_SFIM_SYMS][LAPSE_SFIM_BANDS];
    uint32_t band_bm[LAPSE_SFIM_SYMS][LAPSE_SFIM_BANDS];
    int8_t   fsk_raw[LAPSE_SFIM_SYMS][LAPSE_SFIM_BANDS * 3U];
    uint32_t peer_dup = (uint32_t)(st->peer_duplex_offset & 1U);

    for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
        uint32_t sc_off = (uint32_t)f * 131U + peer_dup * 317U;
        for (uint8_t b = 0U; b < LAPSE_SFIM_BANDS; b++) {
            uint8_t i0 = (uint8_t)(k_sfim4_base[b] - 5U);
            uint32_t mag[8];
            uint32_t bm = 0U, sm = 0U, sum_m = 1U;
            uint8_t  wgi = 0U;

            for (uint8_t gi = 0U; gi < 8U; gi++) {
                uint32_t m = (uint32_t)mag_all[f][i0 + gi];
                mag[gi] = m;
                sum_m += m;
                if (m >= bm) {
                    sm  = bm;
                    bm  = m;
                    wgi = gi;
                } else if (m > sm) {
                    sm = m;
                }
            }
            band_bm[f][b] = bm;
            win_gi[f][b]  = wgi;

            uint8_t wi = (uint8_t)(i0 + wgi);
            uint8_t wk = (uint8_t)(k_sfim4_base[b] + wgi);
            uint16_t rot_comp = (uint16_t)((uint16_t)wk * 3072U) -
                                (uint16_t)((sc_off & LAPSE_LUT_MASK) << 6);
            win_ph[f][b] = (int16_t)((uint16_t)atan2_brad16((int32_t)st->rx_im[f][wi],
                                                              (int32_t)st->rx_re[f][wi]) + rot_comp);
            win_dom_q8[f][b] = (bm > sm) ? (uint16_t)(((bm - sm) * 256U) / (bm + 1U)) : 0U;

            for (uint8_t j = 0U; j < 3U; j++) {
                uint32_t m0 = 0U, m1 = 0U;
                for (uint8_t gi = 0U; gi < 8U; gi++) {
                    uint8_t g = (uint8_t)(gi ^ (gi >> 1));
                    if ((g >> j) & 1U) {
                        if (mag[gi] > m1) m1 = mag[gi];
                    } else {
                        if (mag[gi] > m0) m0 = mag[gi];
                    }
                }
                int64_t diff = (int64_t)m1 - (int64_t)m0;
                fsk_raw[f][b * 3U + j] = clamp_q7((int32_t)((diff * 175LL) / (int64_t)sum_m));
            }
        }
    }

    uint32_t bmed[LAPSE_SFIM_BANDS], dmed[LAPSE_SFIM_BANDS];
    uint32_t peak_bmed = 1U;
    for (uint8_t b = 0U; b < LAPSE_SFIM_BANDS; b++) {
        uint32_t t1[LAPSE_SFIM_SYMS], t2[LAPSE_SFIM_SYMS];
        for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
            t1[f] = band_bm[f][b];
            t2[f] = win_dom_q8[f][b];
        }
        sort_u32_asc(t1, LAPSE_SFIM_SYMS);
        sort_u32_asc(t2, LAPSE_SFIM_SYMS);
        bmed[b] = ((t1[5] + t1[6]) >> 1) + 1U;
        dmed[b] = (t2[5] + t2[6]) >> 1;
        if (bmed[b] > peak_bmed) peak_bmed = bmed[b];
    }

    for (uint8_t b = 0U; b < LAPSE_SFIM_BANDS; b++) {
        uint64_t den_bg = ((uint64_t)peak_bmed * 115ULL >> 8) + 1ULL;
        uint32_t gain_r = (uint32_t)(((uint64_t)bmed[b] * 256ULL) / den_bg);
        uint32_t dom_r  = ((dmed[b] + 15U) * 256U) / 97U;
        uint32_t bg_q8  = (gain_r * dom_r) >> 8;
        if (bg_q8 > 294U) bg_q8 = 294U;
        if (bg_q8 < 13U)  bg_q8 = 13U;

        uint8_t p_lo_i = (b < 3U) ? b : 2U;
        uint8_t p_hi_i = (uint8_t)(p_lo_i + 1U);
        int16_t kbase2 = (int16_t)((uint16_t)k_p64_bins[p_lo_i] * 2U);

        int16_t dphi_h[3][LAPSE_SFIM_SYMS];
        int64_t err_h[3] = { 0LL, 0LL, 0LL };
        int64_t unwt_d[3] = { 0LL, 0LL, 0LL };

        /* H0: Dual-pilot P_start -> P_end linear phase interpolation */
        for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
            int32_t num_t = 27 + 35 * (int32_t)f;
            int16_t p_lo  = (int16_t)((uint16_t)ph0[p_lo_i] + (uint16_t)((int32_t)dph_t[p_lo_i] * num_t / 440));
            int16_t p_hi  = (int16_t)((uint16_t)ph0[p_hi_i] + (uint16_t)((int32_t)dph_t[p_hi_i] * num_t / 440));
            int32_t df    = ((int32_t)(int16_t)((uint16_t)p_hi - (uint16_t)p_lo)) / 8;
            int32_t wk    = (int32_t)k_sfim4_base[b] + (int32_t)win_gi[f][b];
            int16_t pref  = (int16_t)((uint16_t)p_lo + (uint16_t)(df * (wk - kbase2)));
            dphi_h[0][f]  = (int16_t)((uint16_t)win_ph[f][b] - (uint16_t)pref);
        }

        /* H1: Forward DD-PLL from P_start */
        int32_t df0 = ((int32_t)(int16_t)((uint16_t)ph0[p_hi_i] - (uint16_t)ph0[p_lo_i])) / 8;
        int32_t trk = 0;
        for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
            int32_t wk   = (int32_t)k_sfim4_base[b] + (int32_t)win_gi[f][b];
            int16_t pref = (int16_t)((uint16_t)ph0[p_lo_i] + (uint16_t)(df0 * (wk - kbase2) + trk));
            int16_t dp   = (int16_t)((uint16_t)win_ph[f][b] - (uint16_t)pref);
            dphi_h[1][f] = dp;
            if (win_dom_q8[f][b] > 56U && sym_rep_q8[f] > 128U) {
                trk += ((int32_t)qpsk_signed_res_brad16(dp) * 98) >> 8;
            }
        }

        /* H2: Backward DD-PLL from +-P_end (survives P_start erasure & standalone RX) */
        int32_t df1 = ((int32_t)(int16_t)((uint16_t)ph1[p_hi_i] - (uint16_t)ph1[p_lo_i])) / 8;
        trk = 0;
        for (int f = (int)LAPSE_SFIM_SYMS - 1; f >= 0; f--) {
            int32_t wk   = (int32_t)k_sfim4_base[b] + (int32_t)win_gi[f][b];
            int16_t pref = (int16_t)((uint16_t)ph1[p_lo_i] + (uint16_t)(df1 * (wk - kbase2) + trk));
            int16_t dp   = (int16_t)((uint16_t)win_ph[f][b] - (uint16_t)pref);
            dphi_h[2][f] = dp;
            if (win_dom_q8[f][b] > 56U && sym_rep_q8[f] > 128U) {
                trk += ((int32_t)qpsk_signed_res_brad16(dp) * 98) >> 8;
            }
        }

        uint8_t bh = 2U;
        for (int h = 0; h < 3; h++) {
            for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
                int32_t best_d = 65536;
                for (uint8_t m = 0U; m < 4U; m++) {
                    int32_t d = brad16_abs_dist(dphi_h[h][f], (int16_t)((uint16_t)m * 16384U + 8192U));
                    if (d < best_d) best_d = d;
                }
                int64_t wt = (int64_t)(64U + win_dom_q8[f][b]) * (int64_t)sym_rep_q8[f];
                err_h[h] += ((int64_t)best_d * wt) >> 12;
                unwt_d[h] += best_d;
            }
        }
        if (st->p_start_valid) {
            bh = 0U;
            int64_t best_e = (err_h[0] * 15LL) >> 4;
            if (err_h[1] < best_e) { best_e = err_h[1]; bh = 1U; }
            if (err_h[2] < best_e) { bh = 2U; }
        }

        int32_t avg_d = (int32_t)(unwt_d[bh] / (int64_t)LAPSE_SFIM_SYMS);
        int32_t coh_q8 = ((4380 - avg_d) * 256) / 2920;
        if (coh_q8 < 31)  coh_q8 = 31;
        if (coh_q8 > 256) coh_q8 = 256;

        for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
            uint16_t sl = (uint16_t)((uint16_t)f * 20U + (uint16_t)b * 5U);
            uint32_t csi_q8 = (uint32_t)(((uint64_t)band_bm[f][b] * 256ULL) / (uint64_t)bmed[b]);
            if (csi_q8 > 307U) csi_q8 = 307U;
            if (csi_q8 < 26U)  csi_q8 = 26U;

            uint32_t dom_w_q8 = ((win_dom_q8[f][b] + 38U) * 256U) / 141U;
            if (dom_w_q8 > 294U) dom_w_q8 = 294U;

            uint32_t w_q8 = ((((csi_q8 * bg_q8) >> 8) * sym_rep_q8[f]) >> 8);
            uint32_t wf_q8 = (w_q8 * dom_w_q8) >> 8;

            for (uint8_t j = 0U; j < 3U; j++) {
                uint16_t dst_p = g_lapse_sfim_interleave[sl + j];
                int32_t  fl    = ((int32_t)fsk_raw[f][b * 3U + j] * (int32_t)wf_q8 * 397) >> 16;
                llr_out[dst_p] = clamp_q7(fl);
            }

            int16_t  dp     = dphi_h[bh][f];
            uint32_t snr_q8 = ((((win_dom_q8[f][b] + 31U) * (uint32_t)coh_q8) >> 8) * w_q8) >> 8;
            for (uint8_t j = 0U; j < 2U; j++) {
                int32_t min0 = 65536;
                int32_t min1 = 65536;
                for (uint8_t m = 0U; m < 4U; m++) {
                    int16_t tgt_ang = (int16_t)((uint16_t)m * 16384U + 8192U);
                    int32_t d = brad16_abs_dist(dp, tgt_ang);
                    uint8_t gm = (uint8_t)(m ^ (m >> 1));
                    if ((gm >> j) & 1U) {
                        if (d < min1) min1 = d;
                    } else {
                        if (d < min0) min0 = d;
                    }
                }
                int32_t  llr   = ((min0 - min1) * (int32_t)snr_q8) >> 15;
                uint16_t dst_p = g_lapse_sfim_interleave[sl + 3U + j];
                llr_out[dst_p] = clamp_q7(llr);
            }
        }
    }
}

void lapse_phy_extract_g3_llrs(
    const lapse_phy_rx_t *st,
    int8_t llr_out[LAPSE_G3_CODED_BITS])
{
    memset(llr_out, 0, LAPSE_G3_CODED_BITS);

    int16_t ph0[4], ph1[4], dph_t[4];
    extract_pilot_phases(st, ph0, ph1, dph_t);

    uint16_t mag_all[LAPSE_SFIM_SYMS][LAPSE_G3_ACTIVE_BINS];
    uint16_t sym_rep_q8[LAPSE_SFIM_SYMS];
    compute_mag_and_rep_csi(st, LAPSE_G3_ACTIVE_BINS, 195U, mag_all, sym_rep_q8);

    uint8_t  win_pair[LAPSE_SFIM_SYMS][LAPSE_G3_BANDS];
    int16_t  ph_all[LAPSE_SFIM_SYMS][LAPSE_G3_BANDS][LAPSE_G3_BINS_PER_BAND];
    uint32_t bpair_bm[LAPSE_SFIM_SYMS][LAPSE_G3_BANDS];
    uint16_t b_conc_q8[LAPSE_SFIM_SYMS][LAPSE_G3_BANDS];
    uint32_t peer_dup = (uint32_t)(st->peer_duplex_offset & 1U);

    for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
        uint32_t sc_off = (uint32_t)f * 131U + peer_dup * 317U;
        for (uint8_t b = 0U; b < LAPSE_G3_BANDS; b++) {
            uint8_t  i0    = (uint8_t)(k_g3_base[b] - 5U);
            uint32_t sum_m = 1U;
            for (uint8_t gi = 0U; gi < LAPSE_G3_BINS_PER_BAND; gi++) {
                uint8_t  ii = (uint8_t)(i0 + gi);
                uint8_t  wk = (uint8_t)(k_g3_base[b] + gi);
                uint32_t rot = ((uint32_t)wk * (uint32_t)wk * 19U + sc_off) & LAPSE_LUT_MASK;
                uint16_t rot_comp = (uint16_t)((uint16_t)wk * 3072U) - (uint16_t)(rot << 6);
                sum_m += (uint32_t)mag_all[f][ii];
                ph_all[f][b][gi] = (int16_t)((uint16_t)atan2_brad16((int32_t)st->rx_im[f][ii],
                                                                    (int32_t)st->rx_re[f][ii]) + rot_comp);
            }

            uint8_t  bp = 0U;
            uint32_t bm = 0U;
            for (uint8_t idx = 0U; idx < 16U; idx++) {
                uint32_t pm = (uint32_t)mag_all[f][i0 + k_g3_pair_a[idx]] +
                              (uint32_t)mag_all[f][i0 + k_g3_pair_b[idx]];
                if (pm > bm) {
                    bm = pm;
                    bp = idx;
                }
            }
            win_pair[f][b] = bp;
            bpair_bm[f][b] = bm;

            /* Genuine 2-of-7 sparse pair has bm/sum_m ~0.65..0.85 vs ~0.35..0.48 during erasure smear */
            uint32_t r_q8 = (uint32_t)(((uint64_t)bm * 256ULL) / (uint64_t)sum_m);
            int32_t  cq8  = (((int32_t)r_q8 - 87) * 256) / 77;
            if (cq8 < 31)  cq8 = 31;
            if (cq8 > 294) cq8 = 294;
            b_conc_q8[f][b] = (uint16_t)cq8;
        }
    }

    uint32_t bmed[LAPSE_G3_BANDS];
    uint32_t peak_bmed = 1U;
    for (uint8_t b = 0U; b < LAPSE_G3_BANDS; b++) {
        uint32_t tmp[LAPSE_SFIM_SYMS];
        for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
            tmp[f] = bpair_bm[f][b];
        }
        sort_u32_asc(tmp, LAPSE_SFIM_SYMS);
        bmed[b] = ((tmp[5] + tmp[6]) >> 1) + 1U;
        if (bmed[b] > peak_bmed) peak_bmed = bmed[b];
    }

    for (uint8_t b = 0U; b < LAPSE_G3_BANDS; b++) {
        uint64_t den_bg = ((uint64_t)peak_bmed * 115ULL >> 8) + 1ULL;
        uint32_t bg_q8  = (uint32_t)(((uint64_t)bmed[b] * 256ULL) / den_bg);
        if (bg_q8 > 294U) bg_q8 = 294U;
        if (bg_q8 < 20U)  bg_q8 = 20U;

        uint8_t p_lo_i = (b < 3U) ? b : 2U;
        uint8_t p_hi_i = (uint8_t)(p_lo_i + 1U);
        int16_t kbase2 = (int16_t)((uint16_t)k_p64_bins[p_lo_i] * 2U);

        int16_t dp_h[3][LAPSE_SFIM_SYMS][2];
        int64_t err_h[3]  = { 0LL, 0LL, 0LL };
        int64_t unwt_d[3] = { 0LL, 0LL, 0LL };

        /* H0: Dual-pilot interpolation */
        for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
            int32_t num_t = 27 + 35 * (int32_t)f;
            int16_t p_lo  = (int16_t)((uint16_t)ph0[p_lo_i] + (uint16_t)((int32_t)dph_t[p_lo_i] * num_t / 440));
            int16_t p_hi  = (int16_t)((uint16_t)ph0[p_hi_i] + (uint16_t)((int32_t)dph_t[p_hi_i] * num_t / 440));
            int32_t df    = ((int32_t)(int16_t)((uint16_t)p_hi - (uint16_t)p_lo)) / 8;
            uint8_t wp    = win_pair[f][b];
            uint8_t gs[2] = { k_g3_pair_a[wp], k_g3_pair_b[wp] };
            for (uint8_t ti = 0U; ti < 2U; ti++) {
                int32_t wk    = (int32_t)k_g3_base[b] + (int32_t)gs[ti];
                int16_t pref  = (int16_t)((uint16_t)p_lo + (uint16_t)(df * (wk - kbase2)));
                dp_h[0][f][ti] = (int16_t)((uint16_t)ph_all[f][b][gs[ti]] - (uint16_t)pref);
            }
        }

        /* H1: Forward DD-PLL from P_start */
        int32_t df0 = ((int32_t)(int16_t)((uint16_t)ph0[p_hi_i] - (uint16_t)ph0[p_lo_i])) / 8;
        int32_t trk = 0;
        for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
            uint8_t wp    = win_pair[f][b];
            uint8_t gs[2] = { k_g3_pair_a[wp], k_g3_pair_b[wp] };
            int32_t res_sum = 0;
            for (uint8_t ti = 0U; ti < 2U; ti++) {
                int32_t wk   = (int32_t)k_g3_base[b] + (int32_t)gs[ti];
                int16_t pref = (int16_t)((uint16_t)ph0[p_lo_i] + (uint16_t)(df0 * (wk - kbase2) + trk));
                int16_t dp   = (int16_t)((uint16_t)ph_all[f][b][gs[ti]] - (uint16_t)pref);
                dp_h[1][f][ti] = dp;
                res_sum += (int32_t)qpsk_signed_res_brad16(dp);
            }
            if (sym_rep_q8[f] > 128U && b_conc_q8[f][b] > 102U) {
                trk += ((res_sum >> 1) * 98) >> 8;
            }
        }

        /* H2: Backward DD-PLL from +-P_end */
        int32_t df1 = ((int32_t)(int16_t)((uint16_t)ph1[p_hi_i] - (uint16_t)ph1[p_lo_i])) / 8;
        trk = 0;
        for (int f = (int)LAPSE_SFIM_SYMS - 1; f >= 0; f--) {
            uint8_t wp    = win_pair[f][b];
            uint8_t gs[2] = { k_g3_pair_a[wp], k_g3_pair_b[wp] };
            int32_t res_sum = 0;
            for (uint8_t ti = 0U; ti < 2U; ti++) {
                int32_t wk   = (int32_t)k_g3_base[b] + (int32_t)gs[ti];
                int16_t pref = (int16_t)((uint16_t)ph1[p_lo_i] + (uint16_t)(df1 * (wk - kbase2) + trk));
                int16_t dp   = (int16_t)((uint16_t)ph_all[f][b][gs[ti]] - (uint16_t)pref);
                dp_h[2][f][ti] = dp;
                res_sum += (int32_t)qpsk_signed_res_brad16(dp);
            }
            if (sym_rep_q8[f] > 128U && b_conc_q8[f][b] > 102U) {
                trk += ((res_sum >> 1) * 98) >> 8;
            }
        }

        uint8_t bh = 2U;
        for (int h = 0; h < 3; h++) {
            for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
                for (uint8_t ti = 0U; ti < 2U; ti++) {
                    int32_t best_d = 65536;
                    for (uint8_t m = 0U; m < 4U; m++) {
                        int32_t d = brad16_abs_dist(dp_h[h][f][ti], (int16_t)((uint16_t)m * 16384U + 8192U));
                        if (d < best_d) best_d = d;
                    }
                    err_h[h]  += ((int64_t)best_d * (int64_t)sym_rep_q8[f]) >> 8;
                    unwt_d[h] += best_d;
                }
            }
        }
        if (st->p_start_valid) {
            bh = 0U;
            int64_t best_e = (err_h[0] * 15LL) >> 4;
            if (err_h[1] < best_e) { best_e = err_h[1]; bh = 1U; }
            if (err_h[2] < best_e) { bh = 2U; }
        }

        int32_t avg_d  = (int32_t)(unwt_d[bh] / 24LL);
        int32_t coh_q8 = ((4590 - avg_d) * 256) / 2920;
        if (coh_q8 < 31)  coh_q8 = 31;
        if (coh_q8 > 256) coh_q8 = 256;

        uint8_t i0 = (uint8_t)(k_g3_base[b] - 5U);
        for (uint8_t f = 0U; f < LAPSE_SFIM_SYMS; f++) {
            uint16_t sl = (uint16_t)((uint16_t)f * 40U + (uint16_t)b * 8U);
            uint32_t csi_q8 = (uint32_t)(((uint64_t)bpair_bm[f][b] * 256ULL) / (uint64_t)bmed[b]);
            if (csi_q8 > 307U) csi_q8 = 307U;
            if (csi_q8 < 26U)  csi_q8 = 26U;

            uint32_t w_q8 = (((((csi_q8 * bg_q8) >> 8) * b_conc_q8[f][b]) >> 8) * sym_rep_q8[f]) >> 8;

            uint32_t sum_m = 1U;
            for (uint8_t gi = 0U; gi < LAPSE_G3_BINS_PER_BAND; gi++) {
                sum_m += (uint32_t)mag_all[f][i0 + gi];
            }
            uint32_t pm[16];
            uint32_t best_p = 0U, sec_p = 0U;
            for (uint8_t idx = 0U; idx < 16U; idx++) {
                pm[idx] = (uint32_t)mag_all[f][i0 + k_g3_pair_a[idx]] +
                          (uint32_t)mag_all[f][i0 + k_g3_pair_b[idx]];
                if (pm[idx] >= best_p) {
                    sec_p  = best_p;
                    best_p = pm[idx];
                } else if (pm[idx] > sec_p) {
                    sec_p = pm[idx];
                }
            }
            for (uint8_t j = 0U; j < 4U; j++) {
                uint32_t m0 = 0U, m1 = 0U;
                for (uint8_t idx = 0U; idx < 16U; idx++) {
                    if ((idx >> j) & 1U) {
                        if (pm[idx] > m1) m1 = pm[idx];
                    } else {
                        if (pm[idx] > m0) m0 = pm[idx];
                    }
                }
                int64_t  diff  = (int64_t)m1 - (int64_t)m0;
                int32_t  llr   = (int32_t)((diff * 210LL * (int64_t)w_q8) / ((int64_t)sum_m * 256LL));
                uint16_t dst_p = g_lapse_g3_interleave[sl + j];
                llr_out[dst_p] = clamp_q7(llr);
            }

            uint32_t dom_q8 = (best_p > sec_p) ? (((best_p - sec_p) * 256U) / (best_p + 1U)) : 0U;
            uint32_t snr_q8 = ((((dom_q8 + 38U) * (uint32_t)coh_q8) >> 8) * w_q8) >> 8;
            for (uint8_t ti = 0U; ti < 2U; ti++) {
                int16_t dp = dp_h[bh][f][ti];
                for (uint8_t j = 0U; j < 2U; j++) {
                    int32_t min0 = 65536;
                    int32_t min1 = 65536;
                    for (uint8_t m = 0U; m < 4U; m++) {
                        int16_t tgt_ang = (int16_t)((uint16_t)m * 16384U + 8192U);
                        int32_t d = brad16_abs_dist(dp, tgt_ang);
                        uint8_t gm = (uint8_t)(m ^ (m >> 1));
                        if ((gm >> j) & 1U) {
                            if (d < min1) min1 = d;
                        } else {
                            if (d < min0) min0 = d;
                        }
                    }
                    int32_t  llr   = ((min0 - min1) * (int32_t)snr_q8) >> 15;
                    uint16_t dst_p = g_lapse_g3_interleave[sl + 4U + ti * 2U + j];
                    llr_out[dst_p] = clamp_q7(llr);
                }
            }
        }
    }
}

/* ---------------- FRAME 0 QUADRATURE HILBERT SYNC CORRELATOR ---------------- */

void lapse_sync_init(lapse_sync_t *sync)
{
    memset(sync, 0, sizeof(*sync));
}

void lapse_sync_set_peer_duplex(lapse_sync_t *sync, uint8_t peer_duplex_offset)
{
    sync->peer_duplex_offset = (uint8_t)(peer_duplex_offset & 1U);
}

static int16_t tri_seg_score_q15(
    int64_t IA, int64_t QA, uint64_t exA, uint64_t epA,
    int64_t IB, int64_t QB, uint64_t exB, uint64_t epB,
    int64_t IC, int64_t QC, uint64_t exC, uint64_t epC,
    uint64_t min_ex_half)
{
    if (exA < min_ex_half || exB < min_ex_half || exC < (min_ex_half << 1) ||
        epA == 0ULL || epB == 0ULL || epC == 0ULL) {
        return 0;
    }

    uint64_t m = (uint64_t)(phy_abs64(IA) | phy_abs64(QA) |
                            phy_abs64(IB) | phy_abs64(QB) |
                            phy_abs64(IC) | phy_abs64(QC));
    int shift = 0;
    while (m >= (1ULL << 28)) {
        m >>= 1;
        shift++;
    }
    int64_t sIA = IA >> shift;
    int64_t sQA = QA >> shift;
    int64_t sIB = IB >> shift;
    int64_t sQB = QB >> shift;
    int64_t sIC = IC >> shift;
    int64_t sQC = QC >> shift;

    uint64_t zA = (uint64_t)lapse_isqrt64((uint64_t)(sIA * sIA + sQA * sQA));
    uint64_t zB = (uint64_t)lapse_isqrt64((uint64_t)(sIB * sIB + sQB * sQB));
    uint64_t zC = (uint64_t)lapse_isqrt64((uint64_t)(sIC * sIC + sQC * sQC));
    if (zA == 0ULL || zB == 0ULL || zC == 0ULL) {
        return 0;
    }

    /* Require mutual phase alignment (cos >= 0.40) across all 3 segments to reject echo while surviving IIR dispersion */
    int64_t crAB = sIA * sIB + sQA * sQB;
    int64_t crAC = sIA * sIC + sQA * sQC;
    int64_t crBC = sIB * sIC + sQB * sQC;
    if (crAB <= 0 || crAC <= 0 || crBC <= 0) {
        return 0;
    }
    if ((uint64_t)crAB * 5ULL < zA * zB * 2ULL ||
        (uint64_t)crAC * 5ULL < zA * zC * 2ULL ||
        (uint64_t)crBC * 5ULL < zB * zC * 2ULL) {
        return 0;
    }

    uint64_t dA = (uint64_t)lapse_isqrt64(exA) * (uint64_t)lapse_isqrt64(epA);
    uint64_t dB = (uint64_t)lapse_isqrt64(exB) * (uint64_t)lapse_isqrt64(epB);
    uint64_t dC = (uint64_t)lapse_isqrt64(exC) * (uint64_t)lapse_isqrt64(epC);
    if (dA == 0ULL || dB == 0ULL || dC == 0ULL) {
        return 0;
    }

    uint64_t scA = ((zA << shift) * 32767ULL) / dA;
    uint64_t scB = ((zB << shift) * 32767ULL) / dB;
    uint64_t scC = ((zC << shift) * 32767ULL) / dC;
    if (scA > 32767ULL) scA = 32767ULL;
    if (scB > 32767ULL) scB = 32767ULL;
    if (scC > 32767ULL) scC = 32767ULL;

    uint64_t smin = scA;
    if (scB < smin) smin = scB;
    if (scC < smin) smin = scC;
    if (smin < 9500ULL) {
        return 0;
    }

    int64_t sIt = sIA + sIB + sIC;
    int64_t sQt = sQA + sQB + sQC;
    uint64_t zt = (uint64_t)lapse_isqrt64((uint64_t)(sIt * sIt + sQt * sQt)) << shift;
    uint64_t dt = (uint64_t)lapse_isqrt64(exA + exB + exC) *
                  (uint64_t)lapse_isqrt64(epA + epB + epC);
    uint64_t sct = (dt > 0ULL) ? ((zt * 32767ULL) / dt) : 0ULL;
    if (sct > 32767ULL) sct = 32767ULL;

    return (int16_t)((sct + smin) >> 1);
}

/* 2x boxcar-decimated (4 kHz) 3-segment Quadrature Hilbert correlation at offset `pos` (160 samples) */
static int16_t corr_pilot_dec2_at(const int16_t *buf, uint16_t pos, uint8_t peer_dup)
{
    int32_t d[80];
    int32_t sum = 0;
    for (int i = 0; i < 80; i++) {
        uint16_t idx = (uint16_t)(pos + (uint16_t)(i * 2));
        int32_t v = ((int32_t)buf[idx] + (int32_t)buf[idx + 1]) >> 1;
        d[i] = v;
        sum += v;
    }
    int32_t mean = sum / 80;
    int32_t sign_b = peer_dup ? -1 : 1;
    int64_t IA = 0, QA = 0, IB = 0, QB = 0, IC = 0, QC = 0;
    uint64_t exA = 0ULL, exB = 0ULL, exC = 0ULL;
    uint64_t epA = 0ULL, epB = 0ULL, epC = 0ULL;

    for (int i = 0; i < 20; i++) {
        int32_t x  = d[i] - mean;
        int ti     = peer_dup ? (39 - i) : i;
        int32_t pr = (int32_t)g_lapse_pilot_dec2_q15[ti];
        int32_t pi = peer_dup ? -(int32_t)g_lapse_pilot_hilb_dec2_q15[ti]
                              :  (int32_t)g_lapse_pilot_hilb_dec2_q15[ti];
        IA  += (int64_t)x * pr;
        QA  += (int64_t)x * pi;
        exA += (uint64_t)((int64_t)x * x);
        epA += (uint64_t)((int64_t)pr * pr);
    }
    for (int i = 20; i < 40; i++) {
        int32_t x  = d[i] - mean;
        int ti     = peer_dup ? (39 - i) : i;
        int32_t pr = (int32_t)g_lapse_pilot_dec2_q15[ti];
        int32_t pi = peer_dup ? -(int32_t)g_lapse_pilot_hilb_dec2_q15[ti]
                              :  (int32_t)g_lapse_pilot_hilb_dec2_q15[ti];
        IB  += (int64_t)x * pr;
        QB  += (int64_t)x * pi;
        exB += (uint64_t)((int64_t)x * x);
        epB += (uint64_t)((int64_t)pr * pr);
    }
    for (int i = 40; i < 80; i++) {
        int32_t x  = d[i] - mean;
        int32_t pr = (int32_t)g_lapse_pilot_dec2_q15[i] * sign_b;
        int32_t pi = (int32_t)g_lapse_pilot_hilb_dec2_q15[i] * sign_b;
        IC  += (int64_t)x * pr;
        QC  += (int64_t)x * pi;
        exC += (uint64_t)((int64_t)x * x);
        epC += (uint64_t)((int64_t)pr * pr);
    }
    return tri_seg_score_q15(IA, QA, exA, epA, IB, QB, exB, epB, IC, QC, exC, epC, 10000ULL);
}

/* Full 8 kHz 3-segment Quadrature Hilbert analytic correlation at offset `pos` (160 samples) */
static int16_t corr_pilot_full_at(const int16_t *buf, uint16_t pos, uint8_t peer_dup)
{
    int32_t sum = 0;
    for (uint16_t i = 0U; i < LAPSE_FRAME_SAMPLES; i++) {
        sum += (int32_t)buf[pos + i];
    }
    int32_t mean = sum / (int32_t)LAPSE_FRAME_SAMPLES;
    int32_t sign_b = peer_dup ? -1 : 1;

    int64_t IA = 0, QA = 0, IB = 0, QB = 0, IC = 0, QC = 0;
    uint64_t exA = 0ULL, exB = 0ULL, exC = 0ULL;
    uint64_t epA = 0ULL, epB = 0ULL, epC = 0ULL;

    for (uint16_t i = 0U; i < 40U; i++) {
        int32_t x  = (int32_t)buf[pos + i] - mean;
        uint16_t ti = peer_dup ? (uint16_t)(79U - i) : i;
        int32_t pr = (int32_t)g_lapse_pilot_q15[ti];
        int32_t pi = peer_dup ? -(int32_t)g_lapse_pilot_hilb_q15[ti]
                              :  (int32_t)g_lapse_pilot_hilb_q15[ti];
        IA  += (int64_t)x * pr;
        QA  += (int64_t)x * pi;
        exA += (uint64_t)((int64_t)x * x);
        epA += (uint64_t)((int64_t)pr * pr);
    }
    for (uint16_t i = 40U; i < 80U; i++) {
        int32_t x  = (int32_t)buf[pos + i] - mean;
        uint16_t ti = peer_dup ? (uint16_t)(79U - i) : i;
        int32_t pr = (int32_t)g_lapse_pilot_q15[ti];
        int32_t pi = peer_dup ? -(int32_t)g_lapse_pilot_hilb_q15[ti]
                              :  (int32_t)g_lapse_pilot_hilb_q15[ti];
        IB  += (int64_t)x * pr;
        QB  += (int64_t)x * pi;
        exB += (uint64_t)((int64_t)x * x);
        epB += (uint64_t)((int64_t)pr * pr);
    }
    for (uint16_t i = 80U; i < LAPSE_FRAME_SAMPLES; i++) {
        int32_t x  = (int32_t)buf[pos + i] - mean;
        int32_t pr = (int32_t)g_lapse_pilot_q15[i] * sign_b;
        int32_t pi = (int32_t)g_lapse_pilot_hilb_q15[i] * sign_b;
        IC  += (int64_t)x * pr;
        QC  += (int64_t)x * pi;
        exC += (uint64_t)((int64_t)x * x);
        epC += (uint64_t)((int64_t)pr * pr);
    }
    return tri_seg_score_q15(IA, QA, exA, epA, IB, QB, exB, epB, IC, QC, exC, epC, 20000ULL);
}

static void sync_consume(lapse_sync_t *sync, uint16_t count)
{
    if (count >= sync->fill) {
        sync->fill = 0U;
    } else if (count > 0U) {
        uint16_t rem = (uint16_t)(sync->fill - count);
        memmove(&sync->buf[0], &sync->buf[count], (size_t)rem * sizeof(int16_t));
        sync->fill = rem;
    }
}

uint8_t lapse_sync_feed_20ms(
    lapse_sync_t *sync,
    const int16_t in_pcm[LAPSE_FRAME_SAMPLES],
    lapse_sync_event_t *events_out,
    uint8_t max_events)
{
    if ((uint32_t)sync->fill + LAPSE_FRAME_SAMPLES > LAPSE_SYNC_BUF_LEN) {
        uint16_t drop = (uint16_t)((uint32_t)sync->fill + LAPSE_FRAME_SAMPLES - LAPSE_SYNC_BUF_LEN);
        sync_consume(sync, drop);
    }
    memcpy(&sync->buf[sync->fill], in_pcm, LAPSE_FRAME_SAMPLES * sizeof(int16_t));
    sync->fill = (uint16_t)(sync->fill + LAPSE_FRAME_SAMPLES);

    uint8_t peer_dup = (uint8_t)(sync->peer_duplex_offset & 1U);
    uint8_t n_ev = 0U;

    for (;;) {
        if (n_ev >= max_events) {
            break;
        }

        if (!sync->locked) {
            if (sync->fill < (LAPSE_FRAME_SAMPLES + 16U)) {
                break;
            }
            uint16_t scan_end = (uint16_t)(sync->fill - LAPSE_FRAME_SAMPLES - 8U);
            int16_t best_c = 0;
            uint16_t best_pos = 0U;

            for (uint16_t pos = 0U; pos <= scan_end; pos = (uint16_t)(pos + 2U)) {
                int16_t c = corr_pilot_dec2_at(sync->buf, pos, peer_dup);
                if (c > best_c) {
                    best_c = c;
                    best_pos = pos;
                }
            }

            if (best_c >= 13200) {
                uint16_t f_lo = (best_pos >= 6U) ? (uint16_t)(best_pos - 6U) : 0U;
                uint16_t f_hi = (uint16_t)(best_pos + 6U);
                if (f_hi > (uint16_t)(sync->fill - LAPSE_FRAME_SAMPLES)) {
                    f_hi = (uint16_t)(sync->fill - LAPSE_FRAME_SAMPLES);
                }
                int16_t best_f = 0;
                uint16_t best_fpos = best_pos;
                for (uint16_t p = f_lo; p <= f_hi; p++) {
                    int16_t cf = corr_pilot_full_at(sync->buf, p, peer_dup);
                    if (cf > best_f) {
                        best_f = cf;
                        best_fpos = p;
                    }
                }
                if (best_f >= 15000) {
                    sync->locked = 1U;
                    sync->frame_in_sf = 1U;
                    sync->missed_pilots = 0U;
                    sync->last_corr_q15 = best_f;
                    sync->last_drift_samples = 0;
                    sync->total_locks++;
                    events_out[n_ev].event_type = LAPSE_SYNC_EVENT_PILOT;
                    events_out[n_ev].frame_idx  = 0U;
                    memcpy(events_out[n_ev].frame_pcm, &sync->buf[best_fpos],
                           LAPSE_FRAME_SAMPLES * sizeof(int16_t));
                    n_ev++;
                    sync_consume(sync, (uint16_t)(best_fpos + LAPSE_FRAME_SAMPLES));
                    continue;
                }
            }
            if (scan_end > 4U) {
                sync_consume(sync, (uint16_t)(scan_end - 4U));
            }
            break;
        } else {
            if (sync->frame_in_sf >= 1U && sync->frame_in_sf <= (LAPSE_DATA_FRAMES - 1U)) {
                if (sync->fill < LAPSE_FRAME_SAMPLES) {
                    break;
                }
                events_out[n_ev].event_type = LAPSE_SYNC_EVENT_DATA;
                events_out[n_ev].frame_idx  = sync->frame_in_sf;
                memcpy(events_out[n_ev].frame_pcm, sync->buf,
                       LAPSE_FRAME_SAMPLES * sizeof(int16_t));
                n_ev++;

                if (sync->frame_in_sf < (LAPSE_DATA_FRAMES - 1U)) {
                    sync_consume(sync, LAPSE_FRAME_SAMPLES);
                    sync->frame_in_sf++;
                } else {
                    /* Retain trailing 16 samples of Frame 10 -> 176-sample lookback before Frame 0 */
                    sync_consume(sync, (uint16_t)(LAPSE_FRAME_SAMPLES - 16U));
                    sync->frame_in_sf = LAPSE_DATA_FRAMES;
                }
            } else if (sync->frame_in_sf == LAPSE_DATA_FRAMES) {
                if (sync->fill < (LAPSE_FRAME_SAMPLES + 16U)) {
                    break;
                }
                events_out[n_ev].event_type = LAPSE_SYNC_EVENT_DATA;
                events_out[n_ev].frame_idx  = LAPSE_DATA_FRAMES;
                memcpy(events_out[n_ev].frame_pcm, &sync->buf[16],
                       LAPSE_FRAME_SAMPLES * sizeof(int16_t));
                n_ev++;
                sync->frame_in_sf = 0U;
            } else {
                const uint16_t nominal_pos = 176U;
                const uint16_t search_lo   = 8U;
                const uint16_t search_hi   = 344U; /* +-168 samples = +-21.0 ms slip window */
                if (sync->fill < (nominal_pos + LAPSE_FRAME_SAMPLES + 6U)) {
                    break;
                }

                /* Zone 1: Narrow crystal-drift tracking around nominal_pos +/- 6 samples */
                int16_t best_f = 0;
                uint16_t best_fpos = nominal_pos;
                for (uint16_t p = (uint16_t)(nominal_pos - 6U); p <= (uint16_t)(nominal_pos + 6U); p++) {
                    int16_t cf = corr_pilot_full_at(sync->buf, p, peer_dup);
                    if (cf > best_f) {
                        best_f = cf;
                        best_fpos = p;
                    }
                }

                if (best_fpos != nominal_pos &&
                    lapse_abs32((int)best_fpos - (int)nominal_pos) <= 1) {
                    int16_t nom_f = corr_pilot_full_at(sync->buf, nominal_pos, peer_dup);
                    if (nom_f >= 13000 && (int32_t)best_f <= (int32_t)nom_f + 800) {
                        best_f = nom_f;
                        best_fpos = nominal_pos;
                    }
                }

                /* Zone 2: Wide +-21 ms cellular/VoLTE-jitter step recovery [8..344] */
                if (best_f < 11800) {
                    if (sync->fill < (search_hi + LAPSE_FRAME_SAMPLES + 6U)) {
                        break;
                    }
                    int16_t best_c = 0;
                    uint16_t best_pos = nominal_pos;
                    for (uint16_t pos = search_lo; pos <= search_hi; pos = (uint16_t)(pos + 2U)) {
                        int16_t c = corr_pilot_dec2_at(sync->buf, pos, peer_dup);
                        if (c > best_c) {
                            best_c = c;
                            best_pos = pos;
                        }
                    }
                    if (best_c >= 13200) {
                        uint16_t f_lo = (best_pos >= 6U) ? (uint16_t)(best_pos - 6U) : 0U;
                        uint16_t f_hi = (uint16_t)(best_pos + 6U);
                        if (f_hi > (uint16_t)(sync->fill - LAPSE_FRAME_SAMPLES)) {
                            f_hi = (uint16_t)(sync->fill - LAPSE_FRAME_SAMPLES);
                        }
                        int16_t wf = 0;
                        uint16_t wpos = nominal_pos;
                        for (uint16_t p = f_lo; p <= f_hi; p++) {
                            int16_t cf = corr_pilot_full_at(sync->buf, p, peer_dup);
                            if (cf > wf) {
                                wf = cf;
                                wpos = p;
                            }
                        }
                        if (wf >= 15000) {
                            best_f = wf;
                            best_fpos = wpos;
                        }
                    }
                }

                if (best_f >= 11800) {
                    sync->missed_pilots = 0U;
                    sync->last_corr_q15 = best_f;
                    sync->last_drift_samples = (int16_t)((int)best_fpos - (int)nominal_pos);
                    sync->total_locks++;
                    events_out[n_ev].event_type = LAPSE_SYNC_EVENT_PILOT;
                    events_out[n_ev].frame_idx  = 0U;
                    memcpy(events_out[n_ev].frame_pcm, &sync->buf[best_fpos],
                           LAPSE_FRAME_SAMPLES * sizeof(int16_t));
                    n_ev++;
                    sync_consume(sync, (uint16_t)(best_fpos + LAPSE_FRAME_SAMPLES));
                    sync->frame_in_sf = 1U;
                } else {
                    sync->missed_pilots++;
                    sync->last_corr_q15 = best_f;
                    sync->last_drift_samples = 0;
                    if (sync->missed_pilots >= 4U) {
                        sync->locked = 0U;
                        sync->frame_in_sf = 0U;
                        sync_consume(sync, (uint16_t)(nominal_pos + LAPSE_FRAME_SAMPLES));
                    } else {
                        events_out[n_ev].event_type = LAPSE_SYNC_EVENT_PILOT;
                        events_out[n_ev].frame_idx  = 0U;
                        memcpy(events_out[n_ev].frame_pcm, &sync->buf[nominal_pos],
                               LAPSE_FRAME_SAMPLES * sizeof(int16_t));
                        n_ev++;
                        sync_consume(sync, (uint16_t)(nominal_pos + LAPSE_FRAME_SAMPLES));
                        sync->frame_in_sf = 1U;
                    }
                }
            }
        }
    }

    return n_ev;
}
