/*
 * liblapse - Tier-2C Wire-Compatible Fixed-Point Neural RX Decoder
 *
 * 50 Hz (20 ms frame-rate) fixed-point residual + prosody/HNR enhancer predicting
 * 20D Mel-28 DCT, 10 ms sub-frame RMS gain/tilt, continuous 5-band voicing (HNR),
 * prosodic F0 preservation, and 16 kHz wideband BWE for low-crest COLA MBE synthesis.
 * Designed for low-end smartphone CPUs (Qualcomm MSM8905 / MediaTek MT6572 Cortex-A7
 * + NEON) and Linux x86_64 hosts with 100% OTA interoperability with RTOS handsets.
 *
 * Constraints: Portable C99, 100% Fixed-Point (int8/Q12/Q15), Zero malloc, .bss == 0 B.
 */

#ifndef LAPSE_T2C_H
#define LAPSE_T2C_H

#include "lapse.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LAPSE_T2C_WB_FS_HZ         16000U
#define LAPSE_T2C_WB_FRAME_SAMPLES 320U
#define LAPSE_T2C_WB_HALF_SAMPLES  160U
#define LAPSE_T2C_HB_BANDS         8U

#define LAPSE_T2C_IN_DIM   96U
#define LAPSE_T2C_HID_DIM  128U
#define LAPSE_T2C_OUT_DIM  36U

/* Caller-allocated static context (< 768 B, zero malloc) */
typedef struct {
    int16_t  gru_h_q12[LAPSE_T2C_HID_DIM];
    int16_t  prev_in_dct_q5[LAPSE_MBE_DCT_DIM];
    int16_t  prev_dd_q5[LAPSE_MBE_DCT_DIM];
    int16_t  prev_hb_q5[LAPSE_T2C_HB_BANDS];
    int16_t  prev_bv5_q15[5];
    int16_t  ola16_tail[LAPSE_T2C_WB_HALF_SAMPLES];
    int16_t  up8_hist[15];
    uint16_t prev_in_r2;
    uint16_t ema_l2r_q8;
    uint16_t prev_c7_q4;
    uint16_t vib_phase_q10;
    uint8_t  prev_in_v;
    uint8_t  prev_in_c7;
    uint8_t  voiced_run;
    uint8_t  nn_initialized;
    uint8_t  silent_frames;
    uint8_t  enabled;
    uint8_t  wb_active;
} lapse_t2c_t;

void lapse_t2c_init(lapse_t2c_t *t2c);
void lapse_t2c_reset(lapse_t2c_t *t2c);
void lapse_t2c_set_enabled(lapse_t2c_t *t2c, uint8_t enabled);

/* Bit-exact dot products (int8 weights x int16 Q12 activations -> int32 sum) */
int32_t lapse_t2c_dot_i8_i16_scalar(const int8_t *w, const int16_t *x, int n);
int32_t lapse_t2c_dot_i8_i16(const int8_t *w, const int16_t *x, int n);

/* Build 96-dim Q12 20 ms frame feature vector with 0 ms lookahead context */
void lapse_t2c_build_frame_features_q12(
    const lapse_t2c_t *t2c,
    const lapse_voc_20ms_t *frame,
    uint8_t gear,
    const lapse_rx_voc_item_t *lookahead,
    uint8_t n_lookahead,
    int16_t feat_q12[LAPSE_T2C_IN_DIM]);

/* Run fixed-point Dense -> GRU -> Skip -> Dense forward pass (writes 36 Q12 outputs) */
void lapse_t2c_step_nn_q12(
    lapse_t2c_t *t2c,
    const int16_t feat_q12[LAPSE_T2C_IN_DIM],
    int16_t out_q12[LAPSE_T2C_OUT_DIM]);

/* Wire-compatible 20 ms Tier-2C Neural Mel-28 OLA MBE synthesis */
void lapse_t2c_synth_20ms(
    lapse_voc_dec_t *dec,
    lapse_t2c_t *t2c,
    const lapse_voc_20ms_t *frame,
    uint8_t gear,
    const lapse_rx_voc_item_t *lookahead,
    uint8_t n_lookahead,
    int16_t pcm[LAPSE_FRAME_SAMPLES]);

/* Drop-in replacement for lapse_rx_process_20ms using Tier-2C Neural RX when enabled */
void lapse_t2c_rx_process_20ms(
    lapse_session_t *sess,
    lapse_t2c_t *t2c,
    const int16_t line_rx_pcm[LAPSE_FRAME_SAMPLES],
    int16_t spk_pcm[LAPSE_FRAME_SAMPLES]);

/* Zero-latency causal 8 kHz -> 16 kHz half-band 2x upsampler (20 ms = 160 -> 320 samples) */
void lapse_t2c_upsample_8k_to_16k_20ms(
    int16_t hist15[15],
    const int16_t in_8k[LAPSE_FRAME_SAMPLES],
    int16_t out_16k[LAPSE_T2C_WB_FRAME_SAMPLES]);

/* Wire-compatible 20 ms Tier-2C v4 Wideband (16 kHz / 320-sample) Neural HD MBE synthesis */
void lapse_t2c_synth_wb_20ms(
    lapse_voc_dec_t *dec,
    lapse_t2c_t *t2c,
    const lapse_voc_20ms_t *frame,
    uint8_t gear,
    const lapse_rx_voc_item_t *lookahead,
    uint8_t n_lookahead,
    int16_t pcm[LAPSE_T2C_WB_FRAME_SAMPLES]);

/* Drop-in 16 kHz wideband RX path (same 8 kHz wire RX input, 320-sample / 16 kHz speaker output) */
void lapse_t2c_rx_process_wb_20ms(
    lapse_session_t *sess,
    lapse_t2c_t *t2c,
    const int16_t line_rx_pcm[LAPSE_FRAME_SAMPLES],
    int16_t spk_wb_pcm[LAPSE_T2C_WB_FRAME_SAMPLES]);

#ifdef __cplusplus
}
#endif

#endif /* LAPSE_T2C_H */
