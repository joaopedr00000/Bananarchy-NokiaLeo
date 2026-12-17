/*
 * liblapse - Top-Level Public API (LAPSE v2.1 Cellular-Hardened)
 * Luxferre's Adaptive Private Speech Engine (GSM-Hardened Secure Voiceband Modem & Vocoder)
 *
 * Portable C99, 100% Fixed-Point (Q15/Q31), Zero Dynamic Heap Allocation (malloc-free),
 * Statically Linkable (liblapse.a), Suitable for Bare-Metal / RTOS & Desktop Linux.
 */

#ifndef LAPSE_H
#define LAPSE_H

#include "lapse_config.h"
#include "lapse_phy.h"
#include "lapse_fec.h"
#include "lapse_crypto.h"
#include "lapse_vocoder.h"
#include "lapse_link.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LAPSE_VERSION_MAJOR 2
#define LAPSE_VERSION_MINOR 1
#define LAPSE_VERSION_PATCH 0

/* Session Configuration (caller populates before lapse_session_init) */
typedef struct {
    uint8_t mode;               /* LAPSE_MODE_HANDSHAKE | LAPSE_MODE_PSK_DIRECT | LAPSE_MODE_PSK_ONEWAY */
    uint8_t is_callee;          /* 0 = caller (duplex_offset=0), 1 = callee (duplex_offset=1) */
    uint8_t peer_duplex_offset; /* Expected peer duplex offset (normal call: !is_callee; WAV/loopback: is_callee) */
    uint8_t max_gear;           /* LAPSE_GEAR_1, LAPSE_GEAR_2, or LAPSE_GEAR_3 */
    uint8_t psk[32];            /* 32-byte pre-shared key (used in PSK modes; derive via lapse_kdf_passphrase) */
    uint8_t seed[32];           /* 32-byte entropy seed (X25519 secret / one-way salt) */
} lapse_config_t;

/* Live Telemetry & Diagnostics Snapshot */
typedef struct {
    uint8_t  state;             /* LAPSE_STATE_IDLE | HANDSHAKE | ESTABLISHED */
    uint8_t  tx_gear;           /* Current TX gear (1=266.7bps, 2=500bps, 4=1200bps) */
    uint8_t  rx_gear;           /* Current RX gear (1=266.7bps, 2=500bps, 4=1200bps) */
    uint8_t  rx_locked;         /* 1 if Frame 0 analytic sync is locked */
    int16_t  last_corr_q15;     /* Frame 0 analytic correlation peak (0..32767) */
    int16_t  last_drift_samples;/* Frame 0 jitter/clock drift offset in samples */
    int8_t   last_rs_errors;    /* Viterbi raw channel bit errors in last SF (-1 = FEC fail) */
    uint16_t last_curv_disp_q15;/* Normalized raw channel BER in Q15 */
    uint32_t sf_tx_count;
    uint32_t sf_rx_ok;
    uint32_t sf_rx_rs_fail;
    uint32_t sf_rx_mac_fail;
    uint32_t total_sync_locks;
    char     sas_digits[7];     /* 6-digit SAS (valid once ESTABLISHED) */
    char     sas_words[64];     /* 4-word SAS  (valid once ESTABLISHED) */
} lapse_status_t;

/* Internal queued vocoder frame for RX playout (>= 12 for 12x20ms frames/SF) */
#define LAPSE_RX_VOC_Q_CAP 16U

typedef struct {
    lapse_voc_20ms_t voc;
    uint8_t          gear;
    uint8_t          is_plc;
} lapse_rx_voc_item_t;

/* Full-Duplex Zero-Malloc Session Context (7,408 B / ~7.23 KB static footprint << 13.7 KB SC6531E budget) */
typedef struct {
    lapse_phy_tx_t    phy_tx;
    lapse_phy_rx_t    phy_rx;
    lapse_sync_t      sync;
    lapse_voc_enc_t   voc_enc;
    lapse_voc_dec_t   voc_dec;
    lapse_link_t      link;

    /* TX framing pipeline (20 ms ticks -> 240 ms superframes) */
    lapse_voc_sf_in_t   tx_voc_sf;
    uint8_t             tx_voc_fidx;
    uint8_t             tx_coded[LAPSE_G3_CODED_BYTES];
    uint8_t             tx_cur_gear;
    uint8_t             tx_frame_in_sf; /* 0 = pilot, 1..11 = data */

    /* RX framing pipeline (sync -> demod -> superframe -> vocoder playout) */
    int32_t             rx_pcm_peak;
    uint8_t             rx_data_frames_cnt;
    lapse_rx_voc_item_t rx_q[LAPSE_RX_VOC_Q_CAP];
    uint8_t             rx_q_head;
    uint8_t             rx_q_tail;
    uint8_t             rx_q_count;
} lapse_session_t;

/* Populate sensible defaults in cfg (caller role, handshake mode, Gear 3 1200 bps max with 3<->2<->1 adaptation) */
void lapse_config_default(lapse_config_t *cfg);

/* Initialize static session context (zero heap allocation) */
void lapse_session_init(lapse_session_t *sess, const lapse_config_t *cfg);

/* Restart ephemeral X25519 handshake with fresh entropy seed */
void lapse_session_reset_handshake(lapse_session_t *sess, const uint8_t seed_32[32]);

/*
 * TX 20 ms tick (RTOS-safe, bounded time, zero malloc):
 *   mic_pcm[160]     -> 8 kHz 16-bit mono clear speech input
 *   line_tx_pcm[160] -> 8 kHz 16-bit mono encrypted voiceband output
 */
void lapse_tx_process_20ms(
    lapse_session_t *sess,
    const int16_t mic_pcm[LAPSE_FRAME_SAMPLES],
    int16_t line_tx_pcm[LAPSE_FRAME_SAMPLES]);

/*
 * RX 20 ms tick (RTOS-safe, bounded time, zero malloc):
 *   line_rx_pcm[160] -> 8 kHz 16-bit mono encrypted voiceband input
 *   spk_pcm[160]     -> 8 kHz 16-bit mono decrypted reconstructed speech output
 */
void lapse_rx_process_20ms(
    lapse_session_t *sess,
    const int16_t line_rx_pcm[LAPSE_FRAME_SAMPLES],
    int16_t spk_pcm[LAPSE_FRAME_SAMPLES]);

/*
 * Zero-RAM RX queue helpers for wire-compatible host decoders (Tier-2C):
 *   - lapse_rx_ingest_20ms runs sync/PHY/FEC/crypto and pushes decoded items into sess->rx_q.
 *   - lapse_rx_pop_voc_20ms pops *out_cur and copies up to max_lookahead queued future items
 *     (0.0 ms added latency). Returns 0 if rx_q is empty, else 1 + n_lookahead.
 */
void lapse_rx_ingest_20ms(
    lapse_session_t *sess,
    const int16_t line_rx_pcm[LAPSE_FRAME_SAMPLES]);

uint8_t lapse_rx_pop_voc_20ms(
    lapse_session_t *sess,
    lapse_rx_voc_item_t *out_cur,
    lapse_rx_voc_item_t *out_lookahead,
    uint8_t max_lookahead);

/* Reliable ARQ data side-channel (up to 19 B in Gear 3, 12 B in Gear 2, 5 B in Gear 1) */
int     lapse_send_data(lapse_session_t *sess, const uint8_t *data, uint8_t len);
uint8_t lapse_recv_data(lapse_session_t *sess, uint8_t *out, uint8_t max_len);

/* Query current link/sync/SAS telemetry snapshot */
void lapse_get_status(const lapse_session_t *sess, lapse_status_t *out);

#ifdef __cplusplus
}
#endif

#endif /* LAPSE_H */
