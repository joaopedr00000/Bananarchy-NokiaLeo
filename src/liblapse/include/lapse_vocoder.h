/*
 * liblapse - Fixed-Point Speech Vocoders (Unified Mel-28 MBE):
 *   Gear 1  (266.7 bps): 18D Pure-Voicing Trajectory Mel-28 PhMBE Vocoder (8 B/SF, Half-SF Peak+Drop RMS, vuv256, Curved Pitch)
 *   Gear 2  (500 bps):   Progressive 8-Stage Exact-Q5 Self-Healing 36D AR-2 Mel-28 MBE Vocoder (15 B/SF, Pitch/Silent-Pair Donation, Base-6 Viterbi RMS)
 *   Gear 3  (1200 bps):  High-Resolution Mel-28 HD MBE Vocoder (36 B/SF, alias Gear 2P; 20D M=4 AR-1 Trellis, Pitch-Donated Stages, 10 ms RMS)
 */

#ifndef LAPSE_VOCODER_H
#define LAPSE_VOCODER_H

#include "lapse_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Encoder accumulation buffer across 12 x 20 ms ticks (240 ms superframe) */
typedef struct {
    /* Unified High-Resolution Mel-28 MBE fields (shared across Gear 1 266.7, Gear 2 500, Gear 3 1200 bps) */
    int16_t  mbe_dct_q5[LAPSE_VOC_G2_SUBFRAMES_PER_SF][LAPSE_MBE_DCT_DIM];
    uint16_t mbe_rms_10ms[LAPSE_VOC_G2_SUBFRAMES_PER_SF][2];
    uint8_t  mbe_band_v[LAPSE_VOC_G2_SUBFRAMES_PER_SF];                  /* bit0: voiced, bits1..4: bands 1..4, bit6: glitch-suspect */
    uint8_t  mbe_lag_code7[LAPSE_VOC_G2_SUBFRAMES_PER_SF];               /* 0..127 log-spaced lag LUT index */
} lapse_voc_sf_in_t;

/* Decoded 20 ms synthesis parameters (52 bytes) */
typedef struct {
    union {
        int16_t lsp_q15[LAPSE_LPC_ORDER];
        int16_t dct_q5[LAPSE_MBE_DCT_DIM];
    } u;
    uint16_t rms_target;
    uint16_t rms_10ms[2];
    uint8_t  vmode;                        /* bit0=V, bit1=V->UV lookahead */
    uint8_t  pitch_lag;                    /* integer lag 20..147 (0 when UV) */
    uint8_t  band_v;                       /* MBE 5-band voicing mask (bits 0..4) + bit7=G2 2-tier HF profile */
    uint8_t  lag_code7;                    /* MBE 7-bit log-lag index (0..127) */
    uint8_t  is_mbe;                       /* 1 = Gear 2 Mel-28 MBE, 2 = Gear 2P HD Mel-28 MBE, 3 = Gear 1 Mel-28 PhMBE */
} lapse_voc_20ms_t;

/* Vocoder Encoder State (static, zero malloc) */
typedef struct {
    int32_t  hpf_z[2];                     /* 2nd-order 85 Hz Butterworth HPF state */
    int32_t  band_z[LAPSE_MBE_BIQUAD_SECS][2]; /* 5 MELPe band biquad states (8 sections) */
    int16_t  hpf_hist[160];                /* Previous 20 ms HPF speech */
    int16_t  band_hist[5][80];             /* Previous 10 ms 5-band filtered speech */
    int16_t  prev_bark_dct_q5[LAPSE_MBE_G2_DCT_DIM]; /* Gear 2 AR-2 cross-SF state */
    int16_t  g1_prev_dct_q5[LAPSE_MBE_G1_DCT_DIM];   /* Gear 1 cross-SF phoneme AR-1 state */
    uint8_t  mbe_prev_voiced;
    uint8_t  mbe_prev_lag;
    uint8_t  mbe_prev_sf_last_v;           /* Last frame voiced bit from prior SF (glitch filter) */
    uint8_t  g1_prev_ph_v;                 /* Prior Gear 1 SF trailing phoneme voicing */
} lapse_voc_enc_t;

/* Vocoder Decoder State (static, zero malloc) */
typedef struct {
    int16_t  prev_dct_q5[LAPSE_MBE_DCT_DIM];
    int16_t  ar2_prev_dct_q5[LAPSE_MBE_G2_DCT_DIM];  /* Gear 2 cross-SF AR-2 unpack predictor state */
    int16_t  g1_prev_dct_q5[LAPSE_MBE_G1_DCT_DIM];   /* Gear 1 cross-SF phoneme AR-1 state */
    int16_t  ola_tail[80];                 /* 10 ms (0..79) OLA overlap tail for MBE */
    uint32_t f0_phase_q16;                 /* Continuous fundamental phase (1024-LUT Q16, 26-bit wrap) */
    int32_t  prev_w0_q16;                  /* Previous subframe fundamental angular step */
    uint32_t prng_state;
    uint16_t prev_rms;
    uint16_t prev_rms2;
    uint8_t  prev_vmode;
    uint8_t  prev_pitch;
    uint8_t  prev_band_v;
    uint8_t  prev_lag_code7;
    uint8_t  last_was_mbe;                 /* 1 = G2 MBE, 2 = G2P HD MBE, 3 = G1 PhMBE */
    uint8_t  initialized;
    uint8_t  plc_frames;
    uint8_t  g1_prev_ph_v;                 /* Prior Gear 1 SF trailing phoneme voicing */
} lapse_voc_dec_t;

void lapse_voc_enc_init(lapse_voc_enc_t *enc);
void lapse_voc_dec_init(lapse_voc_dec_t *dec);
void lapse_voc_dec_drain_silence(lapse_voc_dec_t *dec, int16_t spk_pcm[LAPSE_FRAME_SAMPLES]);

/* Incremental 20 ms analysis tick (0 <= frame_idx_in_sf < 12); gear-aware skips unused FFT/LPC */
void lapse_voc_analyze_20ms_gear(
    lapse_voc_enc_t *enc,
    const int16_t pcm[LAPSE_FRAME_SAMPLES],
    uint8_t frame_idx_in_sf,
    uint8_t gear,
    lapse_voc_sf_in_t *sf_in);

/* Backwards-compatible wrapper that populates both Gear 1 and MBE features */
void lapse_voc_analyze_20ms(
    lapse_voc_enc_t *enc,
    const int16_t pcm[LAPSE_FRAME_SAMPLES],
    uint8_t frame_idx_in_sf,
    lapse_voc_sf_in_t *sf_in);

/* Superframe pack/unpack for Gear 3 (1200 bps = 36 bytes / 240 ms, Mel-28 HD MBE) */
void lapse_voc_pack_sf_g2p(
    lapse_voc_enc_t *enc,
    const lapse_voc_sf_in_t *sf_in,
    uint8_t out_bytes[36]);

void lapse_voc_unpack_sf_g2p(
    lapse_voc_dec_t *dec,
    const uint8_t in_bytes[36],
    lapse_voc_20ms_t out_frames[LAPSE_VOC_G2_SUBFRAMES_PER_SF]);

#define lapse_voc_pack_sf_g3   lapse_voc_pack_sf_g2p
#define lapse_voc_unpack_sf_g3 lapse_voc_unpack_sf_g2p

/* Superframe pack/unpack for Gear 2 (500 bps = 15 bytes / 240 ms, Mel-28 MBE) */
void lapse_voc_pack_sf_g2(
    lapse_voc_enc_t *enc,
    const lapse_voc_sf_in_t *sf_in,
    uint8_t out_bytes[15]);

void lapse_voc_unpack_sf_g2(
    lapse_voc_dec_t *dec,
    const uint8_t in_bytes[15],
    lapse_voc_20ms_t out_frames[LAPSE_VOC_G2_SUBFRAMES_PER_SF]);

/* Superframe pack/unpack for Gear 1 (266.7 bps = 8 bytes / 240 ms, Mel-28 PhMBE) */
void lapse_voc_pack_sf_g1(
    lapse_voc_enc_t *enc,
    const lapse_voc_sf_in_t *sf_in,
    uint8_t out_bytes[8]);

void lapse_voc_unpack_sf_g1(
    lapse_voc_dec_t *dec,
    const uint8_t in_bytes[8],
    lapse_voc_20ms_t out_frames[LAPSE_VOC_G2_SUBFRAMES_PER_SF]);

/* Unified 20 ms Fixed-Point Mel-28 Split-Window OLA MBE Synthesizer & PLC */
void lapse_voc_synth_20ms(
    lapse_voc_dec_t *dec,
    const lapse_voc_20ms_t *frame,
    int16_t pcm[LAPSE_FRAME_SAMPLES]);

void lapse_voc_plc_20ms(
    lapse_voc_dec_t *dec,
    int16_t pcm[LAPSE_FRAME_SAMPLES]);

/* Exposed core DSP helpers (100% fixed-point; shared with Tier-2C without duplicating ROM) */
int     lapse_lpc_to_lsp_q15(const int16_t a_q12[LAPSE_LPC_ORDER + 1], int16_t lsp_q15[LAPSE_LPC_ORDER]);
void    lapse_lsp_to_lpc_q12(const int16_t lsp_q15[LAPSE_LPC_ORDER], int16_t a_q12[LAPSE_LPC_ORDER + 1]);
void    lapse_fft256_q15(int32_t re[256], int32_t im[256], int inverse);
int32_t lapse_mbe_log2_u64_q8(uint64_t x);
int32_t lapse_mbe_pow_to_db_q5(uint64_t x);
int32_t lapse_mbe_db_q5_to_mag_q12(int32_t db_q5);

#ifdef __cplusplus
}
#endif

#endif /* LAPSE_VOCODER_H */
