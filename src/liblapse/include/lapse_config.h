/*
 * liblapse - Luxferre's Adaptive Private Speech Engine (Cellular-Hardened Secure Voiceband Modem & Vocoder)
 * Core configuration, constants, and 100% fixed-point integer utilities.
 *
 * Constraints: Portable C99, 100% Fixed-Point (Q15/Q31), Zero malloc, No FPU.
 */

#ifndef LAPSE_CONFIG_H
#define LAPSE_CONFIG_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Audio & Framing Constants */
#define LAPSE_FS_HZ                8000U
#define LAPSE_SUBSYM_SAMPLES       80U     /* 10 ms sub-symbol */
#define LAPSE_FRAME_SAMPLES        160U    /* 20 ms PCM frame  */
#define LAPSE_DATA_FRAMES          11U     /* 11 voiced data frames per superframe */
#define LAPSE_SUPERFRAME_FRAMES    12U     /* Frame 0 pilot + 11 data frames = 240 ms */
#define LAPSE_SUPERFRAME_SAMPLES   1920U   /* 12 * 160 samples = 240 ms */

/* Sine LUT geometry */
#define LAPSE_LUT_SIZE             1024U
#define LAPSE_LUT_MASK             1023U
#define LAPSE_LUT_QUARTER          256U    /* pi/2 cosine offset */

/* Crossfade guard (7 samples = 0.875 ms -> 73 pure samples >= max T0=73) */
#define LAPSE_XFADE_SAMPLES        7U

/* Vocoder geometry */
#define LAPSE_LPC_ORDER              10U
#define LAPSE_VOC_G2_SAMPLES         320U    /* 40 ms pair span (6 pairs / 240 ms SF) */
#define LAPSE_VOC_G2_FRAMES_PER_SF   6U
#define LAPSE_VOC_G2_SUBFRAMES_PER_SF 12U    /* 12 x 20 ms synthesis subframes per 240 ms SF */
#define LAPSE_VOC_G1_SAMPLES         640U    /* 80 ms nominal G1 span */
#define LAPSE_VOC_G1_FRAMES_PER_SF   3U

/* Modulation Gears (LAPSE v2.1 Cellular-Hardened Ladder: 266.7 / 500 / 1200 bps) */
#define LAPSE_GEAR_1               1U      /* Harsh / 2G Tandem fallback: SFIM-4 + K=7 R=0.367 TBCC, 266.7 bps (8 B/SF) */
#define LAPSE_GEAR_2               2U      /* Normal cellular (GSM-FR / AMR-NB): SFIM-4 + K=7 R=0.600 TBCC, 500 bps (15 B/SF) */
#define LAPSE_GEAR_3               4U      /* HD cellular / VoLTE / AMR-12.2k: DF-SFIM-5 + K=7 R=0.650 TBCC, 1200 bps (36 B/SF) */
#define LAPSE_GEAR_2P              LAPSE_GEAR_3 /* Backwards-compatible alias for Gear 3 */

/* Common Framing Envelope (3 Bytes = 24 bits across all gears) */
#define LAPSE_SF_HDR_BYTES         3U      /* 16-bit header (type/req_rank/ack/seq/mac5) + 8-bit crc8_gear */

/* Gears 1 & 2 Physical Layer: SFIM-4 (4-Band All-QPSK Sparse-Formant Index Modulation) */
#define LAPSE_SFIM_SYMS            12U     /* 12 data symbols x 140 samples + 80-sample P_end = 1760 samples */
#define LAPSE_SFIM_FFT_N           128U    /* N=128 FFT bins k=5..36 (312.5..2250 Hz, df=62.5 Hz) */
#define LAPSE_SFIM_CP              12U     /* 12-sample cyclic prefix (1.5 ms) */
#define LAPSE_SFIM_SYM_SAMPLES     140U    /* 128 + 12 samples per SFIM-4 symbol (17.5 ms) */
#define LAPSE_SFIM_PEND_SAMPLES    80U     /* 10 ms end-of-superframe 4-tone reference pilot +-P_end */
#define LAPSE_SFIM_BANDS           4U      /* 4 subbands k0={5, 13, 21, 29}, 8 bins/band */
#define LAPSE_SFIM_CODED_BITS      240U    /* 12 * 4 * (3 FSK + 2 QPSK) = 240 interleaved coded bits per SF */
#define LAPSE_SFIM_CODED_BYTES     30U     /* 240 / 8 */

#define LAPSE_SF_G1_INFO_BYTES     11U     /* 3B hdr + 8B vocoder payload = 88 bits (R = 0.367) */
#define LAPSE_SF_G1_INFO_BITS      88U
#define LAPSE_SF_G2_INFO_BYTES     18U     /* 3B hdr + 15B vocoder payload = 144 bits (R = 0.600) */
#define LAPSE_SF_G2_INFO_BITS      144U

/* Gear 3 (1200 bps) DF-SFIM-5 Dual-Formant All-QPSK Sparse PHY (N=128, CP=12, 12 syms + +-P_end) */
#define LAPSE_G3_BANDS             5U      /* 5 subbands k0={5, 12, 19, 26, 33} (312.5..2437.5 Hz) */
#define LAPSE_G3_BINS_PER_BAND     7U      /* 7 bins/band, 2 non-adjacent tones selected per band (10 active tones/sym) */
#define LAPSE_G3_ACTIVE_BINS       35U     /* N=128 bins k=5..39 covers both SFIM-4 (5..36) and DF-SFIM-5 (5..39) */
#define LAPSE_G3_SUBCARRIERS       16U     /* Retained for pilot LUT compatibility */
#define LAPSE_G3_OFDM_SYMS         22U     /* Legacy alias retained for public header compatibility */
#define LAPSE_G3_PILOT_SYMS        4U
#define LAPSE_G3_DATA_SYMS         18U
#define LAPSE_G3_CODED_BITS        480U    /* 12 * 5 * (4 pair-index + 2*2 QPSK) = 480 coded bits per SF */
#define LAPSE_G3_CODED_BYTES       60U     /* 480 / 8 */
#define LAPSE_SF_G3_INFO_BYTES     39U     /* 3B hdr + 36B vocoder payload = 312 bits (R = 0.650) */
#define LAPSE_SF_G3_INFO_BITS      312U

/* Backwards-compatible Gear 2P geometry macro aliases */
#define LAPSE_G2P_SUBCARRIERS      LAPSE_G3_SUBCARRIERS
#define LAPSE_G2P_OFDM_SYMS        LAPSE_G3_OFDM_SYMS
#define LAPSE_G2P_DATA_SYMS        LAPSE_G3_DATA_SYMS
#define LAPSE_G2P_CODED_BITS       LAPSE_G3_CODED_BITS
#define LAPSE_G2P_CODED_BYTES      LAPSE_G3_CODED_BYTES
#define LAPSE_G2P_INFO_BITS        LAPSE_SF_G3_INFO_BITS
#define LAPSE_G2P_INFO_BYTES       LAPSE_SF_G3_INFO_BYTES

/* High-Resolution Mel-28 MBE Vocoder Geometry */
#define LAPSE_MBE_BANDS            28U
#define LAPSE_MBE_DCT_DIM          20U
#define LAPSE_MBE_G2_DCT_DIM       18U
#define LAPSE_MBE_G1_DCT_DIM       18U
#define LAPSE_MBE_BIQUAD_SECS      8U

/* Phase curvature dispersion threshold for Gear 2 upgrade: tan(pi/8) in Q15 */
#define LAPSE_CURV_DISP_PI_8_Q15   13573

/* External ROM tables defined in lapse_luts.c */
extern const int16_t  g_lapse_sin_q15[LAPSE_LUT_SIZE];
extern const int16_t  g_lapse_pilot_q15[LAPSE_FRAME_SAMPLES];
extern const int16_t  g_lapse_pilot_hilb_q15[LAPSE_FRAME_SAMPLES];
extern const int16_t  g_lapse_pilot_dec2_q15[80];
extern const int16_t  g_lapse_pilot_hilb_dec2_q15[80];
extern const uint64_t g_lapse_pilot_energy;
extern const uint64_t g_lapse_pilot_dec2_energy;
extern const int16_t  g_lapse_p80_q15[LAPSE_SFIM_PEND_SAMPLES];
extern const int16_t  g_lapse_cheb_cos_q15[129];
extern const uint8_t  g_lapse_pitch_lut[64];
extern const int16_t  g_lapse_rms_lut[32];
/* Gear 1 (266.7 bps) 18D Pure-Voicing Trajectory Mel-28 MBE & Shared OLA Windows */
extern const uint8_t  g_lapse_g1_rms_p15[16];
extern const uint8_t  g_lapse_g1_rms_p7[8];
extern const int8_t   g_lapse_g1_rms_d7[8];
extern const uint8_t  g_lapse_g1_rms6_drop[32][6];
extern const int16_t  g_lapse_ola_v_half_q15[80];
extern const int16_t  g_lapse_ola_n_half_q15[80];
extern const uint32_t g_lapse_ola_disp_q16[72];
extern const uint16_t g_lapse_g1_vuv256[256];
extern const uint16_t g_lapse_g1_w18_q8[LAPSE_MBE_G1_DCT_DIM];
extern const int16_t  g_lapse_g1_a1_q15[LAPSE_MBE_G1_DCT_DIM];
extern const int16_t  g_lapse_g1_mu_uv[LAPSE_MBE_G1_DCT_DIM];
extern const int16_t  g_lapse_g1_mu_va[LAPSE_MBE_G1_DCT_DIM];
extern const int16_t  g_lapse_g1_sc0_uv[LAPSE_MBE_G1_DCT_DIM];
extern const int16_t  g_lapse_g1_sc0_va[LAPSE_MBE_G1_DCT_DIM];
extern const int16_t  g_lapse_g1_sc0_vr[LAPSE_MBE_G1_DCT_DIM];
extern const int16_t  g_lapse_g1_sc1[LAPSE_MBE_G1_DCT_DIM];
extern const int16_t  g_lapse_g1_sc2[LAPSE_MBE_G1_DCT_DIM];
extern const int16_t  g_lapse_g1_sc3[LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_uv_s0[1024][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_uv_s1[32][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_uv_s2[32][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_uv_s3[16][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_va_s0[1024][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_va_s1[32][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_va_s2[32][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_va_s3[16][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_vr_s0[1024][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_vr_s1[32][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_vr_s2[32][LAPSE_MBE_G1_DCT_DIM];
extern const int8_t   g_lapse_g1_vr_s3[16][LAPSE_MBE_G1_DCT_DIM];
/* High-Resolution Mel-28 MBE (Gears 2 & 3) & PHY Interleaver Tables */
extern const uint8_t  g_lapse_mbe_fb_start[LAPSE_MBE_BANDS];
extern const uint8_t  g_lapse_mbe_fb_len[LAPSE_MBE_BANDS];
extern const uint16_t g_lapse_mbe_fb_off[LAPSE_MBE_BANDS];
extern const uint16_t g_lapse_mbe_fb_w_q15[];
extern const uint16_t g_lapse_mbe_band_bin_q8[LAPSE_MBE_BANDS];
extern const int16_t  g_lapse_mbe_dct_q14[LAPSE_MBE_DCT_DIM][LAPSE_MBE_BANDS];
extern const int16_t  g_lapse_mbe_idct_q14[LAPSE_MBE_BANDS][LAPSE_MBE_DCT_DIM];
extern const int32_t  g_lapse_mbe_biquad_q14[LAPSE_MBE_BIQUAD_SECS][5];
extern const int16_t  g_lapse_mbe_win240_half_q15[120];
extern const uint16_t g_lapse_mbe_lag128_q4[128];
extern const uint16_t g_lapse_mbe_lag64_q4[64];
extern const uint16_t g_lapse_mbe_rms64[64];
extern const uint16_t g_lapse_mbe_coh_q15[2][129];
extern const uint16_t g_lapse_mbe_inc_q15[2][129];
extern const int8_t   g_lapse_mbe_pres_q5[2][129];
extern const int16_t  g_lapse_mbe_abs_s0[64][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_abs_s1[64][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_abs_s2[32][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_abs_s3[16][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_abs_s4[16][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_abs_s5[16][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_ar1_s0[64][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_ar1_s1[32][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_ar1_s2[16][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_ar1_s3[16][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_ar1_s4[16][LAPSE_MBE_DCT_DIM];
extern const int16_t  g_lapse_mbe_ar1_s5[16][LAPSE_MBE_DCT_DIM];
/* Gear 2 (500 bps) Closed-Loop Self-Healing AR-2 8-Stage 36D MSVQ Codebooks (Q5 dB) */
extern const int16_t  g_lapse_mbe_ar2_s0[128][LAPSE_MBE_G2_DCT_DIM * 2U];
extern const int16_t  g_lapse_mbe_ar2_s1[32][LAPSE_MBE_G2_DCT_DIM * 2U];
extern const int16_t  g_lapse_mbe_ar2_s2[16][LAPSE_MBE_G2_DCT_DIM * 2U];
extern const int16_t  g_lapse_mbe_ar2_s3[16][LAPSE_MBE_G2_DCT_DIM * 2U];
extern const int16_t  g_lapse_mbe_ar2_s4[16][LAPSE_MBE_G2_DCT_DIM * 2U];
extern const int16_t  g_lapse_mbe_ar2_s5[16][LAPSE_MBE_G2_DCT_DIM * 2U];
extern const int16_t  g_lapse_mbe_ar2_s6[16][LAPSE_MBE_G2_DCT_DIM * 2U];
extern const int16_t  g_lapse_mbe_ar2_s7[16][LAPSE_MBE_G2_DCT_DIM * 2U];
extern const uint16_t g_lapse_sfim_interleave[LAPSE_SFIM_CODED_BITS];
extern const uint16_t g_lapse_g3_interleave[LAPSE_G3_CODED_BITS];
extern const int16_t  g_lapse_g3_pilot_re_q15[LAPSE_G3_SUBCARRIERS];
extern const int16_t  g_lapse_g3_pilot_im_q15[LAPSE_G3_SUBCARRIERS];
#define g_lapse_g2p_interleave   g_lapse_g3_interleave
#define g_lapse_g2p_pilot_re_q15 g_lapse_g3_pilot_re_q15
#define g_lapse_g2p_pilot_im_q15 g_lapse_g3_pilot_im_q15
extern const uint16_t g_lapse_log2_q8[64];
extern const uint16_t g_lapse_exp2_frac_q12[64];
extern const char * const g_lapse_sas_words[64];

/* ---------------- Gear-Ladder Ordering Helpers ---------------- */

/* Monotonic bitrate rank: GEAR_1 (300) = 0, GEAR_2 (800) = 1, GEAR_2P (1500) = 2 */
static inline uint8_t lapse_gear_rank(uint8_t gear)
{
    switch (gear) {
        case LAPSE_GEAR_1:  return 0U;
        case LAPSE_GEAR_2:  return 1U;
        case LAPSE_GEAR_2P: return 2U;
        default:             return 0U;
    }
}

static inline uint8_t lapse_rank_to_gear(uint8_t rank)
{
    switch (rank) {
        case 0U: return LAPSE_GEAR_1;
        case 1U: return LAPSE_GEAR_2;
        default: return LAPSE_GEAR_2P;
    }
}

static inline int lapse_gear_allowed(uint8_t max_gear, uint8_t gear)
{
    return (lapse_gear_rank(gear) <= lapse_gear_rank(max_gear)) ? 1 : 0;
}

/* ---------------- Fixed-Point & Endianness Inline Helpers ---------------- */

static inline int16_t lapse_sat16(int32_t x)
{
    if (x > 32767) return 32767;
    if (x < -32768) return -32768;
    return (int16_t)x;
}

static inline int32_t lapse_abs32(int32_t x)
{
    return (x < 0) ? -x : x;
}

/* Exact integer square root: floor(sqrt(x)) for 32-bit unsigned */
static inline uint32_t lapse_isqrt32(uint32_t x)
{
    uint32_t res = 0;
    uint32_t bit = 1UL << 30;
    while (bit > x) {
        bit >>= 2;
    }
    while (bit != 0U) {
        if (x >= res + bit) {
            x -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

/* Exact integer square root: floor(sqrt(x)) for 64-bit unsigned */
static inline uint32_t lapse_isqrt64(uint64_t x)
{
    uint64_t res = 0;
    uint64_t bit = (uint64_t)1ULL << 62;
    while (bit > x) {
        bit >>= 2;
    }
    while (bit != 0ULL) {
        if (x >= res + bit) {
            x -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)res;
}

static inline uint32_t lapse_load_le32(const uint8_t *p)
{
    return ((uint32_t)p[0])       |
           ((uint32_t)p[1] << 8)  |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void lapse_store_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint64_t lapse_load_le64(const uint8_t *p)
{
    return ((uint64_t)lapse_load_le32(p)) |
           (((uint64_t)lapse_load_le32(p + 4)) << 32);
}

static inline void lapse_store_le64(uint8_t *p, uint64_t v)
{
    lapse_store_le32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    lapse_store_le32(p + 4, (uint32_t)(v >> 32));
}

#ifdef __cplusplus
}
#endif

#endif /* LAPSE_CONFIG_H */
