/*
 * liblapse - Superframe Link Layer (LAPSE v2.1 Cellular-Hardened)
 * 240 ms superframe packing/unpacking, leaky cliff-proof Gear 1/2/3 BER hysteresis,
 * fast 4-SF G2-FAST / 7-SF G1-FALLBACK XOR-parity selective-ACK X25519 handshake,
 * hitless dual-epoch background renegotiation, forward-monotonic 60-bit ROC recovery,
 * 4-slot Selective-Repeat ARQ, and immediate MAC-failure PLC muting.
 */

#ifndef LAPSE_LINK_H
#define LAPSE_LINK_H

#include "lapse_config.h"
#include "lapse_phy.h"
#include "lapse_fec.h"
#include "lapse_crypto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Superframe Payload Types (2-bit header field) */
#define LAPSE_SF_TYPE_HANDSHAKE    0U
#define LAPSE_SF_TYPE_VOICE        1U
#define LAPSE_SF_TYPE_DATA         2U
#define LAPSE_SF_TYPE_MIXED        3U

/* Session Keying Modes */
#define LAPSE_MODE_HANDSHAKE       0U  /* Live 4-SF G2-FAST / 7-SF G1-FALLBACK X25519 handshake + hitless rekey */
#define LAPSE_MODE_PSK_DIRECT      1U  /* Instant pre-shared key (full-duplex directional) */
#define LAPSE_MODE_PSK_ONEWAY      2U  /* One-way PSK + redundant 2-SF random salt header (for WAV) */

/* Link State Machine */
#define LAPSE_STATE_IDLE           0U
#define LAPSE_STATE_HANDSHAKE      1U
#define LAPSE_STATE_ESTABLISHED    2U

/* Encrypted voice/data payload capacities (after 3-byte SF header+CRC) */
#define LAPSE_SF_G3_PAYLOAD_BYTES  36U  /* 288 bits (1200 bps) */
#define LAPSE_SF_G2P_PAYLOAD_BYTES LAPSE_SF_G3_PAYLOAD_BYTES
#define LAPSE_SF_G2_PAYLOAD_BYTES  15U  /* 120 bits (500 bps)  */
#define LAPSE_SF_G1_PAYLOAD_BYTES  8U   /* 64 bits  (266.7 bps)  */
#define LAPSE_ARQ_SLOTS            4U
#define LAPSE_ARQ_MAX_DATA         19U  /* Max data bytes per ARQ slot (19 in G3, 12 in G2, 5 in G1) */

typedef struct {
    uint8_t  in_use;
    uint8_t  len;
    uint8_t  tx_cooldown;
    uint8_t  data[LAPSE_ARQ_MAX_DATA];
} lapse_arq_slot_t;

typedef struct {
    /* Configuration */
    uint8_t  mode;
    uint8_t  is_callee;
    uint8_t  max_gear;
    uint8_t  preferred_gear;

    /* State */
    uint8_t  state;
    uint8_t  tx_gear;
    uint8_t  rx_gear;
    uint8_t  peer_req_gear;

    /* Non-oscillating leaky BER hysteresis counters */
    uint8_t  loss_pressure;
    uint8_t  good_curv_streak;
    uint8_t  consec_mac_fail;
    uint8_t  g3_cooldown;
    uint8_t  g3_fail_backoff;

    /* Sequence, Elapsed-SF Fade Gap & 60-bit Roll-Over Counters */
    uint64_t tx_pkt_idx;
    uint64_t rx_roc;
    uint16_t rx_gap_sfs;
    uint8_t  rx_last_seq_lo;
    uint8_t  rx_seq_init;
    uint8_t  old_key_grace;
    uint64_t old_rx_roc;

    /* Crypto keys, fast handshake & hitless dual-epoch rekey state */
    uint8_t  psk[32];
    uint8_t  oneway_salt[8];
    uint8_t  oneway_salt_sent;
    uint8_t  oneway_salt_rx;

    uint8_t  local_sk[32];
    uint8_t  local_pk[32];
    uint8_t  peer_pk[32];
    uint8_t  peer_pk_mask;          /* Bitmask 0x07 (G2-FAST) or 0x3F (G1-FALLBACK) */
    uint8_t  hs_tx_step;            /* Sweep index for selective-repeat & confirm */
    uint8_t  hs_keys_ready;
    uint8_t  hs_confirm_rx;
    uint8_t  hs_confirm_tx_cnt;
    uint8_t  rekey_active;          /* 1 = background rekey running while ESTABLISHED */
    uint8_t  local_rekey_epoch;     /* 0 = initial, cycling 1 -> 2 -> 3 -> 1 on rekey */
    uint8_t  peer_rekey_epoch;
    uint8_t  rekey_tx_toggle;       /* Alternates REKEY and VOICE SFs during speech */
    uint8_t  peer_ack_mask;         /* Peer's reported received mask for our pubkey chunks */
    uint8_t  peer_has_keys;         /* 1 when peer reports its X25519 keys are ready */
    uint8_t  hs_use_g1;             /* 1 = G1 8B handshake fallback, 0 = G2 15B / MIXED handshake */
    uint8_t  tx_hs_fmt;             /* Active TX handshake/rekey chunk format (HS_FMT_*) */
    uint8_t  rx_hs_fmt;             /* Active RX handshake/rekey chunk format (HS_FMT_*) */
    uint8_t  hs_g2_sent;            /* G2 handshake SFs sent without peer progress */
    uint8_t  hs_parity_rx;          /* 1 = XOR parity chunk cached in hs_parity_buf */
    uint8_t  hs_parity_buf[11];
    uint8_t  pending_shared[32];
    uint8_t  pending_rx_mac[32];    /* Pending RX MAC key during rekey, or old RX MAC during grace */
    uint8_t  old_rx_enc[32];        /* Saved previous RX ChaCha20 key during 3-SF cutover grace */
    uint8_t  pending_cfm_tx[8];
    uint8_t  pending_cfm_rx[8];
    lapse_keys_t keys;

    /* 4-Slot Selective-Repeat ARQ */
    lapse_arq_slot_t arq_tx[LAPSE_ARQ_SLOTS];
    uint8_t  arq_next_tx_slot;
    uint8_t  arq_last_rx_slot;
    uint8_t  arq_has_rx_ack;
    uint8_t  arq_rx_ready;
    uint8_t  arq_rx_len;
    uint8_t  arq_rx_buf[LAPSE_ARQ_MAX_DATA];
    uint8_t  arq_rx_seen_seq[LAPSE_ARQ_SLOTS];

    /* Telemetry */
    uint32_t sf_tx_count;
    uint32_t sf_rx_ok;
    uint32_t sf_rx_rs_fail;
    uint32_t sf_rx_mac_fail;
    int8_t   last_rs_errors;        /* Viterbi raw channel bit errors (capped 0..127, -1 = fail) */
    uint16_t last_curv_disp_q15;    /* Normalized channel raw BER metric in Q15 */
} lapse_link_t;

/* Result returned from processing a received superframe */
typedef struct {
    uint8_t  valid;             /* 1 if FEC + CRC-8 + raw_err gate succeeded */
    uint8_t  mac_ok;            /* 1 if 5-bit MAC matched (or unauthenticated handshake) */
    uint8_t  muted;             /* 1 if voice should output PLC silence */
    uint8_t  sf_type;           /* LAPSE_SF_TYPE_* */
    uint8_t  gear;              /* Transport gear: LAPSE_GEAR_1, LAPSE_GEAR_2, or LAPSE_GEAR_3 */
    uint8_t  voice_gear;        /* Vocoder payload gear (G2 in G3 MIXED, G1 in G2 MIXED, else gear) */
    int8_t   rs_errors;         /* Clamped raw channel bit errors, or -1 if uncorrectable */
    uint8_t  payload_len;       /* 36 (G3), 15 (G2), or 8 (G1) */
    uint8_t  payload[LAPSE_SF_G3_PAYLOAD_BYTES];
} lapse_link_rx_out_t;

void lapse_link_init(
    lapse_link_t *link,
    uint8_t mode,
    uint8_t is_callee,
    uint8_t max_gear,
    const uint8_t psk_or_null[32],
    const uint8_t seed_32[32]);

void lapse_link_reset_handshake(lapse_link_t *link, const uint8_t seed_32[32]);

/* Queue a reliable ARQ data message (up to 19 B in G3, 12 B in G2, 5 B in G1) */
int lapse_link_queue_data(lapse_link_t *link, const uint8_t *data, uint8_t len);

/* Pop a verified received ARQ data message (returns length > 0 if available, 0 otherwise) */
uint8_t lapse_link_pop_data(lapse_link_t *link, uint8_t *out, uint8_t max_len);

/* Return max ARQ message bytes supported cleanly inside a single superframe at `gear` */
uint8_t lapse_link_arq_cap_for_gear(uint8_t gear);

/*
 * Build next outbound encoded superframe (`coded_out` receives 240 coded bits for G1/G2 SFIM-4
 * or 480 coded bits for G3 DF-SFIM-5) and outputs the active TX gear into `*gear_out`.
 * Passing `voice_payload == NULL` during active background rekeying emits the next pure REKEY SF;
 * passing G2 (15 B) at Gear 3 or G1 (8 B) at Gear 2 emits a zero-dropout `LAPSE_SF_TYPE_MIXED` SF.
 */
void lapse_link_build_tx_superframe_v2(
    lapse_link_t *link,
    const uint8_t *voice_payload,
    uint8_t voice_len,
    uint8_t coded_out[LAPSE_G3_CODED_BYTES],
    uint8_t *gear_out);

/*
 * Decode and process an inbound superframe from soft Q7 LLRs (`sfim_llrs` required;
 * `g3_llrs_or_null` provided when G3 OFDM is allowed by max_gear).
 * Auto-detects Gear 3 / Gear 2 / Gear 1 via CRC-8-CCITT ^ GEAR_MAGIC8 + raw_err gate.
 */
void lapse_link_process_rx_superframe_v2(
    lapse_link_t *link,
    const int8_t sfim_llrs[LAPSE_SFIM_CODED_BITS],
    const int8_t *g3_llrs_or_null,
    lapse_link_rx_out_t *out);

#ifdef __cplusplus
}
#endif

#endif /* LAPSE_LINK_H */
