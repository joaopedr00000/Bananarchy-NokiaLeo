/*
 * liblapse - Physical Layer (LAPSE v2.1 Cellular-Hardened Modems & Quadrature Sync)
 *   - Frame 0: Polarity/phase-invariant Quadrature Hilbert 350-1910 Hz LFM Up/Down Chirp + +-P_start Pilot
 *              with caller/callee full-duplex echo cancellation (+-21 ms slip recovery)
 *   - Gears 1 & 2 (266.7 / 500 bps): SFIM-4 (12 x 140-sample 4-Band All-QPSK Sparse-Formant Index
 *              Modulation + 80-sample +-P_end), 3-hyp DD-PLL & ECU repeated-frame CSI soft LLR extraction
 *   - Gear 3 (1200 bps): DF-SFIM-5 (12 x 140-sample 5-Band Dual-Tone All-QPSK Sparse PHY + 80-sample +-P_end)
 */

#ifndef LAPSE_PHY_H
#define LAPSE_PHY_H

#include "lapse_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Modulator State */
typedef struct {
    int16_t  sfim_sym_pcm[LAPSE_SFIM_SYM_SAMPLES]; /* 140-sample streaming N=128 symbol buffer */
    int16_t  prev_last_sample;                     /* Boundary sample for click-free 4-sample smoothing */
    uint8_t  duplex_offset;                        /* 0 = caller (+P_start), 1 = callee (-P_start) */
    uint8_t  sfim_sym_idx;                         /* Next SFIM symbol to generate (0..12) */
    uint16_t sfim_sym_pos;                         /* Read cursor inside sfim_sym_pcm */
} lapse_phy_tx_t;

/* Demodulator State (shared N=128 bin cache for SFIM-4 & Gear 3 DF-SFIM-5, 2,000 B) */
typedef struct {
    uint8_t  peer_duplex_offset;                   /* Expected peer P_start/P_end polarity (0 = caller, 1 = callee) */
    uint8_t  p_start_valid;                        /* 1 after lapse_phy_rx_on_pilot, 0 if standalone/erased */
    uint8_t  sfim_rx_sym;                          /* 0..11 = data syms, 12 = waiting +-P_end */
    uint16_t sfim_rx_fill;                         /* Buffered samples in sfim_rx_buf */
    uint16_t rx_done_mask;                         /* Bitmask (bits 0..10) deduplicating SFIM-4 + G3 20ms feeds */
    int16_t  sfim_rx_buf[LAPSE_SFIM_SYM_SAMPLES];  /* 140-sample streaming accumulation buffer */
    int16_t  p_start_re[4];                        /* 4-tone P_start reference phasor */
    int16_t  p_start_im[4];
    int16_t  p_end_re[4];                          /* 4-tone +-P_end reference phasor */
    int16_t  p_end_im[4];
    int16_t  rx_re[LAPSE_SFIM_SYMS][LAPSE_G3_ACTIVE_BINS]; /* N=128 DFT bins k=5..39 (Re) */
    int16_t  rx_im[LAPSE_SFIM_SYMS][LAPSE_G3_ACTIVE_BINS]; /* N=128 DFT bins k=5..39 (Im) */
} lapse_phy_rx_t;

/* Frame 0 Quadrature Hilbert Sliding Sync Correlator State (supports +-21 ms slip recovery) */
#define LAPSE_SYNC_BUF_LEN 680U

typedef struct {
    int16_t  buf[LAPSE_SYNC_BUF_LEN];
    uint16_t fill;                  /* Valid samples currently in buf[0..fill-1] */
    uint8_t  peer_duplex_offset;    /* Expected peer P_start polarity (0 = +, 1 = -) */
    uint8_t  locked;                /* 0 = acquisition, 1 = locked tracking */
    uint8_t  frame_in_sf;           /* Next expected frame in superframe: 0 = pilot, 1..11 = data */
    uint8_t  missed_pilots;         /* Consecutive missed Frame 0 pilots while locked */
    int16_t  last_corr_q15;         /* Normalized analytic correlation peak (0..32767) */
    int16_t  last_drift_samples;    /* Re-alignment timing offset measured at last Frame 0 */
    uint32_t total_locks;           /* Cumulative pilot lock/re-lock count */
} lapse_sync_t;

/* Sync feed callback event types */
#define LAPSE_SYNC_EVENT_NONE      0U
#define LAPSE_SYNC_EVENT_PILOT     1U
#define LAPSE_SYNC_EVENT_DATA      2U

typedef struct {
    uint8_t event_type;                         /* LAPSE_SYNC_EVENT_* */
    uint8_t frame_idx;                          /* 1..11 when DATA, 0 when PILOT */
    int16_t frame_pcm[LAPSE_FRAME_SAMPLES];     /* Aligned 20 ms frame for PILOT or DATA */
} lapse_sync_event_t;

/* ---------------- Public PHY API ---------------- */

void lapse_phy_tx_init(lapse_phy_tx_t *st, uint8_t duplex_offset);

/* Synthesize Frame 0 (80-sample up/down LFM chirp + 80-sample +-P_start pilot) */
void lapse_phy_modulate_pilot(lapse_phy_tx_t *st, int16_t out_frame[LAPSE_FRAME_SAMPLES]);

/* Gear 1 & 2 (266.7 / 500 bps): Streaming SFIM-4 modulator (sym_idx = 0..10 for Frames 1..11) */
void lapse_phy_modulate_sfim_20ms(
    lapse_phy_tx_t *st,
    const uint8_t coded_bytes[LAPSE_SFIM_CODED_BYTES],
    uint8_t sym_idx,
    int16_t out_frame[LAPSE_FRAME_SAMPLES]);

/* Gear 3 (1200 bps): DF-SFIM-5 Dual-Formant All-QPSK modulator (sym_idx = 0..10) */
void lapse_phy_modulate_g3_20ms(
    lapse_phy_tx_t *st,
    const uint8_t coded_bytes[LAPSE_G3_CODED_BYTES],
    uint8_t sym_idx,
    int16_t out_frame[LAPSE_FRAME_SAMPLES]);

void lapse_phy_rx_init(lapse_phy_rx_t *st, uint8_t peer_duplex_offset);

/* Capture P_start 4-tone reference phasor from aligned Frame 0 PCM and reset N=128 RX stream */
void lapse_phy_rx_on_pilot(
    lapse_phy_rx_t *st,
    const int16_t frame0_pcm[LAPSE_FRAME_SAMPLES]);

/* Stream one aligned 20 ms data frame (idx = 0..10) into SFIM-4 demodulator */
void lapse_phy_demodulate_sfim_20ms(
    lapse_phy_rx_t *st,
    const int16_t rx_frame[LAPSE_FRAME_SAMPLES],
    uint8_t sym_idx);

/* Compute 240 soft Q7 LLRs (de-interleaved) after Frame 11 (+-P_end) has been processed */
void lapse_phy_extract_sfim_llrs(
    const lapse_phy_rx_t *st,
    int8_t llr_out[LAPSE_SFIM_CODED_BITS]);

/* Gear 3 (1200 bps) DF-SFIM-5 demodulator (sym_idx = 0..10) and 480 soft LLR extractor */
void lapse_phy_demodulate_g3_20ms(
    lapse_phy_rx_t *st,
    const int16_t rx_frame[LAPSE_FRAME_SAMPLES],
    uint8_t sym_idx);

void lapse_phy_extract_g3_llrs(
    const lapse_phy_rx_t *st,
    int8_t llr_out[LAPSE_G3_CODED_BITS]);

#define lapse_phy_modulate_g2p_20ms   lapse_phy_modulate_g3_20ms
#define lapse_phy_demodulate_g2p_20ms lapse_phy_demodulate_g3_20ms
#define lapse_phy_extract_g2p_llrs    lapse_phy_extract_g3_llrs

/* Sync Correlator API */
void lapse_sync_init(lapse_sync_t *sync);
void lapse_sync_set_peer_duplex(lapse_sync_t *sync, uint8_t peer_duplex_offset);

/*
 * Feed 160 samples (20 ms) of incoming PCM into the Quadrature Hilbert sliding sync correlator.
 * Emits LAPSE_SYNC_EVENT_PILOT (with aligned Frame 0 PCM) and LAPSE_SYNC_EVENT_DATA events.
 */
uint8_t lapse_sync_feed_20ms(
    lapse_sync_t *sync,
    const int16_t in_pcm[LAPSE_FRAME_SAMPLES],
    lapse_sync_event_t *events_out,
    uint8_t max_events);

#ifdef __cplusplus
}
#endif

#endif /* LAPSE_PHY_H */
