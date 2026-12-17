/*
 * liblapse - Superframe Link Layer Implementation (LAPSE v2.1 Cellular-Hardened)
 * Unified 3-byte envelope (hdr16 + crc8_gear), 4-SF G2-FAST / 7-SF G1-FALLBACK XOR-parity
 * selective-ACK X25519 handshake, hitless dual-epoch background rekeying, forward-monotonic
 * ROC fade recovery, TBCC K=7 soft Viterbi auto-detect (G3 -> G2 -> G1), and leaky BER hysteresis.
 *
 * 100% Fixed-Point C99, Zero Dynamic Allocation, No FPU.
 */

#include "lapse_link.h"
#include <string.h>

/* Handshake / MIXED rekey payload format markers (byte 0 = fmt | (epoch << 4) | chunk_id) */
#define HS_FMT_MASK         0xC0U
#define HS_FMT_G1_COMPACT   0xC0U   /*  7 B compact rekey chunk in G2 MIXED: 7x5B chunks + XOR parity + ack */
#define HS_FMT_G2_FAST      0x80U   /* 15 B Gear-2 payload: 3x11B chunks + XOR parity + 2B cfm + ack */
#define HS_FMT_G1_FALLBACK  0x40U   /*  8 B Gear-1 payload: 6x6B chunks + XOR parity + ack */
#define HS_CHUNK_CONFIRM    0x07U   /* Dedicated key-confirmation chunk for G2-FAST (7 B) & G1-FALLBACK (6 B) */
#define HS_CHUNK_CONFIRM_C  0x0FU   /* Dedicated key-confirmation chunk for HS_FMT_G1_COMPACT (5 B, n_data=7) */
#define HS_TAG_PSK_SALT     0x5AU   /* One-way PSK 5-byte random salt + 2-byte keyed check (G1) */

static const uint8_t k_gear_magic8[3] = { 0x5AU, 0xA5U, 0x3CU };

typedef struct {
    uint8_t  gear;
    uint8_t  pay_len;
    uint16_t info_bits;
    uint16_t coded_bits;
    uint16_t max_raw_err;
} gear_fec_spec_t;

static const gear_fec_spec_t k_gear_specs[3] = {
    { LAPSE_GEAR_1, LAPSE_SF_G1_PAYLOAD_BYTES, LAPSE_SF_G1_INFO_BITS, LAPSE_SFIM_CODED_BITS, 48U },
    { LAPSE_GEAR_2, LAPSE_SF_G2_PAYLOAD_BYTES, LAPSE_SF_G2_INFO_BITS, LAPSE_SFIM_CODED_BITS, 30U },
    { LAPSE_GEAR_3, LAPSE_SF_G3_PAYLOAD_BYTES, LAPSE_SF_G3_INFO_BITS, LAPSE_G3_CODED_BITS,   76U }
};

uint8_t lapse_link_arq_cap_for_gear(uint8_t gear)
{
    if (gear == LAPSE_GEAR_3) return LAPSE_ARQ_MAX_DATA;
    if (gear == LAPSE_GEAR_2) return 12U; /* 1B hdr + 12B data + 2B dmac16 = 15B */
    return 5U;                            /* 1B hdr +  5B data + 2B dmac16 =  8B */
}

static inline uint8_t gear_payload_bytes(uint8_t gear)
{
    return k_gear_specs[lapse_gear_rank(gear)].pay_len;
}

/* ---------------- Forward-Monotonic 60-bit ROC Estimation (Survives Long Cellular Fades) ---------------- */

static uint64_t estimate_roc(const lapse_link_t *link, uint8_t seq_lo)
{
    if (!link->rx_seq_init) {
        return link->rx_roc;
    }
    uint64_t cur_idx = (link->rx_roc << 4) | (uint64_t)(link->rx_last_seq_lo & 0x0FU);
    if (link->rx_gap_sfs <= 2U) {
        int diff = (int)seq_lo - (int)link->rx_last_seq_lo;
        if (diff < -8) {
            return link->rx_roc + 1ULL;
        }
        return link->rx_roc;
    }

    uint64_t d16 = (uint64_t)(((uint8_t)seq_lo - link->rx_last_seq_lo) & 0x0FU);
    if (d16 == 0ULL && link->rx_gap_sfs >= 8U) {
        d16 = 16ULL;
    }
    uint64_t min_adv = (link->rx_gap_sfs > 8U) ? (uint64_t)(link->rx_gap_sfs - 6U) : 1ULL;
    uint64_t cand = cur_idx + d16;
    while (cand + 8ULL < cur_idx + min_adv) {
        cand += 16ULL;
    }
    return cand >> 4;
}

static void update_roc(lapse_link_t *link, uint64_t roc, uint8_t seq_lo)
{
    if (!link->rx_seq_init) {
        link->rx_roc         = roc;
        link->rx_last_seq_lo = seq_lo;
        link->rx_seq_init    = 1U;
        link->rx_gap_sfs     = 0U;
        return;
    }
    uint64_t cur_idx = (link->rx_roc << 4) | (uint64_t)link->rx_last_seq_lo;
    uint64_t new_idx = (roc << 4) | (uint64_t)seq_lo;
    if (new_idx >= cur_idx) {
        link->rx_roc         = roc;
        link->rx_last_seq_lo = seq_lo;
        link->rx_gap_sfs     = 0U;
    }
}

/* ---------------- Initialization, Fast Handshake & Hitless Rekey ---------------- */

static void clear_handshake_progress(lapse_link_t *link)
{
    memset(link->peer_pk, 0, sizeof(link->peer_pk));
    memset(link->hs_parity_buf, 0, sizeof(link->hs_parity_buf));
    lapse_memzero(link->pending_shared, sizeof(link->pending_shared));
    lapse_memzero(link->pending_rx_mac, sizeof(link->pending_rx_mac));
    lapse_memzero(link->old_rx_enc, sizeof(link->old_rx_enc));
    lapse_memzero(link->pending_cfm_tx, sizeof(link->pending_cfm_tx));
    lapse_memzero(link->pending_cfm_rx, sizeof(link->pending_cfm_rx));
    link->peer_pk_mask      = 0U;
    link->hs_tx_step        = 0U;
    link->hs_keys_ready     = 0U;
    link->hs_confirm_rx     = 0U;
    link->hs_confirm_tx_cnt = 0U;
    link->peer_ack_mask     = 0U;
    link->peer_has_keys     = 0U;
    link->tx_hs_fmt         = 0U;
    link->rx_hs_fmt         = 0U;
    link->hs_g2_sent        = 0U;
    link->hs_parity_rx      = 0U;
    link->old_key_grace     = 0U;
    link->old_rx_roc        = 0ULL;
}

static void init_ephemeral_keys(lapse_link_t *link, const uint8_t seed_32[32])
{
    if (seed_32 != NULL) {
        lapse_blake2s(link->local_sk, 32U, NULL, 0U, seed_32, 32U);
    } else {
        uint8_t fallback[36];
        memcpy(fallback, link->local_sk, 32U);
        lapse_store_le32(&fallback[32], link->sf_tx_count ^ ((uint32_t)link->is_callee << 24) ^ 0x4C555832UL);
        lapse_blake2s(link->local_sk, 32U, NULL, 0U, fallback, sizeof(fallback));
        lapse_memzero(fallback, sizeof(fallback));
    }
    lapse_x25519_pubkey(link->local_pk, link->local_sk);
    clear_handshake_progress(link);
}

static void derive_pending_material(lapse_link_t *link)
{
    lapse_x25519(link->pending_shared, link->local_sk, link->peer_pk);

    lapse_keys_t tmp;
    if (!link->is_callee) {
        lapse_derive_session_keys(link->pending_shared, link->local_pk, link->peer_pk, 0U, &tmp);
    } else {
        lapse_derive_session_keys(link->pending_shared, link->peer_pk, link->local_pk, 1U, &tmp);
    }
    memcpy(link->pending_rx_mac, tmp.rx_mac_key, 32U);
    memcpy(link->pending_cfm_tx, tmp.confirm_tx, 8U);
    memcpy(link->pending_cfm_rx, tmp.confirm_rx, 8U);
    if (link->state == LAPSE_STATE_HANDSHAKE && !link->rekey_active) {
        link->keys = tmp;
    }
    lapse_memzero(&tmp, sizeof(tmp));

    uint8_t n_data = (link->tx_hs_fmt == HS_FMT_G1_COMPACT) ? 7U
                   : ((link->tx_hs_fmt == HS_FMT_G1_FALLBACK || link->hs_use_g1) ? 6U : 3U);
    link->hs_keys_ready = 1U;
    link->hs_tx_step    = (uint8_t)(n_data + 1U);
}

static void commit_pending_keys(lapse_link_t *link)
{
    if (!link->hs_keys_ready) {
        return;
    }
    int was_in_call_rekey = (link->rekey_active && link->state == LAPSE_STATE_ESTABLISHED);
    if (was_in_call_rekey) {
        memcpy(link->pending_rx_mac, link->keys.rx_mac_key, 32U);
        memcpy(link->old_rx_enc, link->keys.rx_enc_key, 32U);
        link->old_rx_roc    = link->rx_roc;
        link->old_key_grace = 3U;
    } else {
        lapse_memzero(link->pending_rx_mac, sizeof(link->pending_rx_mac));
        lapse_memzero(link->old_rx_enc, sizeof(link->old_rx_enc));
        link->old_key_grace = 0U;
        link->old_rx_roc    = 0ULL;
    }
    if (!link->is_callee) {
        lapse_derive_session_keys(link->pending_shared, link->local_pk, link->peer_pk, 0U, &link->keys);
    } else {
        lapse_derive_session_keys(link->pending_shared, link->peer_pk, link->local_pk, 1U, &link->keys);
    }
    lapse_memzero(link->pending_shared, sizeof(link->pending_shared));
    lapse_memzero(link->pending_cfm_tx, sizeof(link->pending_cfm_tx));
    lapse_memzero(link->pending_cfm_rx, sizeof(link->pending_cfm_rx));
    link->hs_keys_ready   = 0U;
    link->rekey_active    = 0U;
    link->tx_hs_fmt       = 0U;
    link->rx_hs_fmt       = 0U;
    link->state           = LAPSE_STATE_ESTABLISHED;
    link->tx_pkt_idx      = 0ULL;
    link->rx_roc          = 0ULL;
    link->rx_last_seq_lo  = 0U;
    link->rx_seq_init     = 0U;
    link->rx_gap_sfs      = 0U;
    link->consec_mac_fail = 0U;
    if (!was_in_call_rekey) {
        uint8_t start_g = (link->hs_use_g1 || link->max_gear == LAPSE_GEAR_1)
                          ? LAPSE_GEAR_1 : link->preferred_gear;
        link->tx_gear = start_g;
        link->rx_gear = start_g;
    }
}

void lapse_link_init(
    lapse_link_t *link,
    uint8_t mode,
    uint8_t is_callee,
    uint8_t max_gear,
    const uint8_t psk_or_null[32],
    const uint8_t seed_32[32])
{
    memset(link, 0, sizeof(*link));
    link->mode      = mode;
    link->is_callee = (uint8_t)(is_callee & 1U);
    if (max_gear != LAPSE_GEAR_1 && max_gear != LAPSE_GEAR_2 && max_gear != LAPSE_GEAR_3) {
        max_gear = LAPSE_GEAR_3;
    }
    link->max_gear       = max_gear;
    link->preferred_gear = max_gear;
    link->peer_req_gear  = max_gear;

    if (psk_or_null != NULL) {
        memcpy(link->psk, psk_or_null, 32U);
    }

    if (seed_32 != NULL) {
        memcpy(link->oneway_salt, seed_32, 5U);
    }

    if (mode == LAPSE_MODE_PSK_DIRECT) {
        static const uint8_t fixed_salt[8] = { 'L','A','P','S','E','-','0','2' };
        lapse_derive_psk_keys(link->psk, fixed_salt, link->is_callee, 0U, &link->keys);
        link->state   = LAPSE_STATE_ESTABLISHED;
        link->tx_gear = link->preferred_gear;
        link->rx_gear = link->preferred_gear;
    } else if (mode == LAPSE_MODE_PSK_ONEWAY) {
        link->oneway_salt[5] = 0U;
        link->oneway_salt[6] = 0U;
        link->oneway_salt[7] = 0U;
        lapse_derive_psk_keys(link->psk, link->oneway_salt, 0U, 1U, &link->keys);
        link->state   = LAPSE_STATE_ESTABLISHED;
        link->tx_gear = link->preferred_gear;
        link->rx_gear = link->preferred_gear;
    } else {
        /* 4-SF G2-FAST (or G1-FALLBACK if max_gear == G1) X25519 handshake */
        link->hs_use_g1 = (max_gear == LAPSE_GEAR_1) ? 1U : 0U;
        init_ephemeral_keys(link, seed_32);
        link->state   = LAPSE_STATE_HANDSHAKE;
        link->tx_gear = link->hs_use_g1 ? LAPSE_GEAR_1 : LAPSE_GEAR_2;
        link->rx_gear = LAPSE_GEAR_1;
    }
}

void lapse_link_reset_handshake(lapse_link_t *link, const uint8_t seed_32[32])
{
    if (link->mode != LAPSE_MODE_HANDSHAKE) {
        return;
    }
    uint8_t mix_seed[32];
    if (seed_32 != NULL) {
        lapse_blake2s_ctx_t ctx;
        lapse_blake2s_init(&ctx, 32U, NULL, 0U);
        lapse_blake2s_update(&ctx, seed_32, 32U);
        lapse_blake2s_update(&ctx, link->local_sk, 32U);
        uint8_t ctr[4];
        lapse_store_le32(ctr, link->sf_tx_count);
        lapse_blake2s_update(&ctx, ctr, 4U);
        lapse_blake2s_final(&ctx, mix_seed);
    }

    link->local_rekey_epoch = (uint8_t)((link->local_rekey_epoch % 3U) + 1U);
    link->peer_rekey_epoch  = link->local_rekey_epoch;
    init_ephemeral_keys(link, (seed_32 != NULL) ? mix_seed : NULL);
    lapse_memzero(mix_seed, sizeof(mix_seed));

    if (link->state == LAPSE_STATE_ESTABLISHED) {
        /* Hitless background dual-epoch rekey: keep active keys & audio gear intact */
        link->rekey_active    = 1U;
        link->rekey_tx_toggle = 0U;
        link->hs_use_g1       = (link->max_gear == LAPSE_GEAR_1 || link->rx_gear == LAPSE_GEAR_1) ? 1U : 0U;
    } else {
        link->rekey_active    = 0U;
        link->hs_use_g1       = (link->max_gear == LAPSE_GEAR_1) ? 1U : 0U;
        link->state           = LAPSE_STATE_HANDSHAKE;
        link->tx_gear         = link->hs_use_g1 ? LAPSE_GEAR_1 : LAPSE_GEAR_2;
        link->rx_gear         = LAPSE_GEAR_1;
        link->tx_pkt_idx      = 0ULL;
        link->rx_roc          = 0ULL;
        link->rx_gap_sfs      = 0U;
        link->rx_last_seq_lo  = 0U;
        link->rx_seq_init     = 0U;
        link->consec_mac_fail = 0U;
        link->good_curv_streak = 0U;
        link->loss_pressure   = 0U;
        link->g3_cooldown     = 0U;
        link->g3_fail_backoff = 0U;
    }
}

/* Auto-join when peer initiates unilateral rekey on a new epoch while we are ESTABLISHED */
static void auto_join_peer_rekey(
    lapse_link_t *link,
    uint8_t rx_epoch,
    uint8_t rx_fmt,
    const uint8_t *sample_bytes,
    uint8_t sample_len)
{
    uint8_t seed_in[76];
    memset(seed_in, 0, sizeof(seed_in));
    memcpy(&seed_in[0],  link->local_sk, 32U);
    memcpy(&seed_in[32], link->keys.tx_mac_key, 32U);
    if (sample_bytes != NULL && sample_len > 0U) {
        uint8_t cp = (sample_len <= 8U) ? sample_len : 8U;
        memcpy(&seed_in[64], sample_bytes, cp);
    }
    lapse_store_le32(&seed_in[72], link->sf_tx_count ^ ((uint32_t)rx_epoch << 16));

    uint8_t auto_seed[32];
    lapse_blake2s(auto_seed, 32U, NULL, 0U, seed_in, sizeof(seed_in));
    lapse_memzero(seed_in, sizeof(seed_in));

    link->local_rekey_epoch = rx_epoch;
    link->peer_rekey_epoch  = rx_epoch;
    link->rekey_active      = 1U;
    link->rekey_tx_toggle   = 0U;
    link->hs_use_g1         = (rx_fmt == HS_FMT_G1_FALLBACK ||
                               link->max_gear == LAPSE_GEAR_1 ||
                               link->rx_gear == LAPSE_GEAR_1) ? 1U : 0U;
    init_ephemeral_keys(link, auto_seed);
    lapse_memzero(auto_seed, sizeof(auto_seed));
}

/* ---------------- 4-Slot Selective-Repeat ARQ ---------------- */

int lapse_link_queue_data(lapse_link_t *link, const uint8_t *data, uint8_t len)
{
    if (len == 0U || len > LAPSE_ARQ_MAX_DATA) {
        return -1;
    }
    for (uint8_t i = 0U; i < LAPSE_ARQ_SLOTS; i++) {
        uint8_t slot = (uint8_t)((link->arq_next_tx_slot + i) & 3U);
        if (!link->arq_tx[slot].in_use) {
            link->arq_tx[slot].in_use = 1U;
            link->arq_tx[slot].len = len;
            link->arq_tx[slot].tx_cooldown = 0U;
            memcpy(link->arq_tx[slot].data, data, len);
            link->arq_next_tx_slot = (uint8_t)((slot + 1U) & 3U);
            return 0;
        }
    }
    return -1;
}

uint8_t lapse_link_pop_data(lapse_link_t *link, uint8_t *out, uint8_t max_len)
{
    if (!link->arq_rx_ready) {
        return 0U;
    }
    uint8_t take = link->arq_rx_len;
    if (take > max_len) take = max_len;
    memcpy(out, link->arq_rx_buf, take);
    link->arq_rx_ready = 0U;
    link->arq_rx_len = 0U;
    return take;
}

/* ---------------- Superframe TX Builder ---------------- */

static void compute_mixed_g3_tag6(
    const uint8_t mac_key[32],
    uint64_t pkt_idx,
    const uint8_t plain30[30],
    uint8_t tag6_out[6])
{
    lapse_blake2s_ctx_t ctx;
    uint8_t hdr[16];
    memcpy(&hdr[0], "LAPSE-MX", 8U);
    lapse_store_le64(&hdr[8], pkt_idx);
    lapse_blake2s_init(&ctx, 6U, mac_key, 32U);
    lapse_blake2s_update(&ctx, hdr, sizeof(hdr));
    lapse_blake2s_update(&ctx, plain30, 30U);
    lapse_blake2s_final(&ctx, tag6_out);
}

static void build_tx_hs_chunk_fmt(
    lapse_link_t *link,
    uint8_t fmt,
    uint8_t *dst,
    int *out_defer_commit)
{
    uint8_t prev_fmt = link->tx_hs_fmt;
    if (prev_fmt != fmt) {
        link->tx_hs_fmt = fmt;
        if (prev_fmt != 0U) {
            link->peer_ack_mask = 0U;
            link->hs_tx_step    = 0U;
            link->hs_g2_sent    = 0U;
        }
    }

    uint8_t is_g1c    = (fmt == HS_FMT_G1_COMPACT) ? 1U : 0U;
    uint8_t is_g1f    = (fmt == HS_FMT_G1_FALLBACK) ? 1U : 0U;
    uint8_t n_data    = is_g1c ? 7U : (is_g1f ? 6U : 3U);
    uint8_t clen      = is_g1c ? 5U : (is_g1f ? 6U : 11U);
    uint8_t all_mask  = is_g1c ? 0x7FU : (is_g1f ? 0x3FU : 0x07U);
    uint8_t cfm_chunk = is_g1c ? HS_CHUNK_CONFIRM_C : HS_CHUNK_CONFIRM;

    /* Select next chunk: initial sweep [0..n_data] skipping ACKed chunks, then CONFIRM/un-ACKed */
    uint8_t chunk = cfm_chunk;
    if (link->hs_keys_ready && ((link->peer_ack_mask & all_mask) == all_mask || link->peer_has_keys)) {
        chunk = cfm_chunk;
    } else if (link->hs_keys_ready && link->hs_tx_step > n_data) {
        if ((link->hs_tx_step & 1U) == 0U) {
            chunk = cfm_chunk;
        } else {
            uint8_t miss = n_data; /* XOR parity fallback if missing not clear */
            for (uint8_t c = 0U; c < n_data; c++) {
                if ((link->peer_ack_mask & (uint8_t)(1U << c)) == 0U) {
                    miss = c;
                    break;
                }
            }
            chunk = miss;
        }
        link->hs_tx_step++;
        if (link->hs_tx_step >= 200U) {
            link->hs_tx_step = (uint8_t)(n_data + 1U);
        }
    } else {
        uint8_t c = (link->hs_tx_step <= n_data) ? link->hs_tx_step : 0U;
        while (c < n_data && (link->peer_ack_mask & (uint8_t)(1U << c)) != 0U) {
            c++;
        }
        if (c > n_data) {
            c = 0U;
        }
        if (c == n_data && link->hs_keys_ready && link->hs_confirm_tx_cnt == 0U &&
            (link->peer_ack_mask & all_mask) == all_mask) {
            chunk = cfm_chunk;
        } else {
            chunk = c;
        }
        link->hs_tx_step = (uint8_t)(c + 1U);
        if (link->hs_tx_step > n_data && !link->hs_keys_ready) {
            link->hs_tx_step = 0U;
        }
    }

    uint8_t rep_mask = (is_g1f && link->rx_hs_fmt != HS_FMT_G1_FALLBACK) ? 0U : link->peer_pk_mask;
    dst[0] = (uint8_t)(fmt | ((link->local_rekey_epoch & 3U) << 4) | (chunk & 0x0FU));
    if (is_g1c) {
        dst[1] = (uint8_t)((rep_mask & 0x7FU) | (link->hs_keys_ready ? 0x80U : 0U));
    } else {
        dst[1] = (uint8_t)((rep_mask & 0x3FU) |
                           (link->hs_keys_ready ? 0x40U : 0U) |
                           (link->hs_confirm_rx ? 0x80U : 0U));
    }

    if (chunk == cfm_chunk) {
        uint8_t cfm_len = is_g1c ? 5U : (is_g1f ? 6U : 7U);
        memcpy(&dst[2], link->pending_cfm_tx, cfm_len);
        link->hs_confirm_tx_cnt++;
        if (link->hs_confirm_rx && link->hs_confirm_tx_cnt >= 1U) {
            *out_defer_commit = 1;
        }
    } else if (chunk == n_data) {
        for (uint8_t k = 0U; k < clen; k++) {
            uint8_t x = 0U;
            for (uint8_t c = 0U; c < n_data; c++) {
                uint8_t off = (uint8_t)(c * clen + k);
                if (off < 32U) {
                    x ^= link->local_pk[off];
                }
            }
            dst[2U + k] = x;
        }
    } else {
        uint8_t off = (uint8_t)(chunk * clen);
        uint8_t cp  = (uint8_t)((off + clen <= 32U) ? clen : (32U - off));
        memcpy(&dst[2], &link->local_pk[off], cp);
        if (is_g1c && chunk == 6U && link->hs_keys_ready) {
            memcpy(&dst[4], link->pending_cfm_tx, 3U);
        }
    }

    if (!is_g1c && !is_g1f) {
        if (link->hs_keys_ready) {
            dst[13] = link->pending_cfm_tx[0];
            dst[14] = link->pending_cfm_tx[1];
        }
        if (!link->hs_keys_ready && link->hs_g2_sent < 255U) {
            link->hs_g2_sent++;
        }
    } else if (is_g1c && link->rekey_active && !link->hs_keys_ready && link->hs_g2_sent < 255U) {
        link->hs_g2_sent++;
    }
    if (link->rekey_active && !link->hs_keys_ready &&
        link->peer_ack_mask == 0U && !link->peer_has_keys &&
        link->hs_g2_sent >= 8U) {
        link->hs_use_g1  = 1U;
        link->hs_g2_sent = 0U;
    }
}

static uint8_t build_tx_handshake_payload(
    lapse_link_t *link,
    uint8_t plain[LAPSE_SF_G3_PAYLOAD_BYTES],
    int *out_defer_commit)
{
    if (link->max_gear == LAPSE_GEAR_1) {
        link->hs_use_g1 = 1U;
    } else if (!link->hs_use_g1 &&
               link->hs_g2_sent >= 7U &&
               link->peer_ack_mask == 0U &&
               link->peer_pk_mask == 0U &&
               !link->hs_keys_ready) {
        link->hs_use_g1  = 1U;
        link->hs_tx_step = 0U;
    }

    if (link->state == LAPSE_STATE_ESTABLISHED && link->rekey_active &&
        !link->hs_use_g1 && link->tx_hs_fmt == HS_FMT_G1_COMPACT) {
        build_tx_hs_chunk_fmt(link, HS_FMT_G1_COMPACT, plain, out_defer_commit);
        return LAPSE_GEAR_2;
    }
    uint8_t fmt = link->hs_use_g1 ? HS_FMT_G1_FALLBACK : HS_FMT_G2_FAST;
    build_tx_hs_chunk_fmt(link, fmt, plain, out_defer_commit);
    return link->hs_use_g1 ? LAPSE_GEAR_1 : LAPSE_GEAR_2;
}

void lapse_link_build_tx_superframe_v2(
    lapse_link_t *link,
    const uint8_t *voice_payload,
    uint8_t voice_len,
    uint8_t coded_out[LAPSE_G3_CODED_BYTES],
    uint8_t *gear_out)
{
    uint8_t plain[LAPSE_SF_G3_PAYLOAD_BYTES];
    uint8_t cipher[LAPSE_SF_G3_PAYLOAD_BYTES];
    uint8_t info[LAPSE_SF_G3_INFO_BYTES];
    memset(plain, 0, sizeof(plain));
    memset(cipher, 0, sizeof(cipher));
    memset(info, 0, sizeof(info));

    uint8_t sf_type = LAPSE_SF_TYPE_VOICE;
    uint8_t use_gear = link->tx_gear;
    uint8_t encrypt_payload = 1U;
    uint8_t ack_valid = link->arq_has_rx_ack ? 1U : 0U;
    uint8_t ack_slot  = link->arq_has_rx_ack ? (uint8_t)(link->arq_last_rx_slot & 3U) : 0U;
    int     defer_commit = 0;

    for (uint8_t i = 0U; i < LAPSE_ARQ_SLOTS; i++) {
        if (link->arq_tx[i].in_use && link->arq_tx[i].tx_cooldown > 0U) {
            link->arq_tx[i].tx_cooldown--;
        }
    }

    if (link->mode == LAPSE_MODE_PSK_ONEWAY && link->oneway_salt_sent < 2U) {
        /* 8-byte Gear-1 one-way salt header (emitted twice at stream start): tag(1B) || salt(5B) || keyed kchk(2B) */
        sf_type = LAPSE_SF_TYPE_HANDSHAKE;
        use_gear = LAPSE_GEAR_1;
        encrypt_payload = 0U;
        plain[0] = HS_TAG_PSK_SALT;
        link->oneway_salt[5] = 0U;
        link->oneway_salt[6] = 0U;
        link->oneway_salt[7] = 0U;
        memcpy(&plain[1], link->oneway_salt, 5U);
        uint8_t kchk[4];
        lapse_blake2s(kchk, 4U, link->psk, 32U, link->oneway_salt, 5U);
        plain[6] = kchk[0];
        plain[7] = kchk[1];
        link->oneway_salt_sent++;
    } else if (link->state == LAPSE_STATE_HANDSHAKE ||
               (link->state == LAPSE_STATE_ESTABLISHED && link->rekey_active &&
                voice_payload == NULL && voice_len == 0U)) {
        sf_type = LAPSE_SF_TYPE_HANDSHAKE;
        use_gear = build_tx_handshake_payload(link, plain, &defer_commit);
        encrypt_payload = 0U;
    } else {
        uint8_t max_arq = lapse_link_arq_cap_for_gear(use_gear);
        int chosen_slot = -1;
        for (uint8_t i = 0U; i < LAPSE_ARQ_SLOTS; i++) {
            if (link->arq_tx[i].in_use && link->arq_tx[i].tx_cooldown == 0U &&
                link->arq_tx[i].len <= max_arq) {
                chosen_slot = (int)i;
                break;
            }
        }

        if (chosen_slot >= 0) {
            sf_type = LAPSE_SF_TYPE_DATA;
            lapse_arq_slot_t *sl = &link->arq_tx[chosen_slot];
            plain[0] = (uint8_t)(((uint8_t)chosen_slot << 6) | (sl->len & 0x3FU));
            memcpy(&plain[1], sl->data, sl->len);
            uint32_t dmac = lapse_compute_data_mac32(
                link->keys.tx_mac_key, link->tx_pkt_idx, &plain[0], (size_t)(1U + sl->len));
            if (use_gear == LAPSE_GEAR_3) {
                lapse_store_le32(&plain[1U + sl->len], dmac);
            } else {
                plain[1U + sl->len]      = (uint8_t)(dmac & 0xFFU);
                plain[1U + sl->len + 1U] = (uint8_t)((dmac >> 8) & 0xFFU);
            }
            sl->tx_cooldown = 2U;
        } else if (link->state == LAPSE_STATE_ESTABLISHED && link->rekey_active &&
                   use_gear == LAPSE_GEAR_3 &&
                   voice_payload != NULL && voice_len == LAPSE_SF_G2_PAYLOAD_BYTES) {
            /* Zero-dropout Gear-3 MIXED rekey: 15 B Gear-2 speech + 15 B G2-FAST rekey + 6 B keyed tag */
            sf_type = LAPSE_SF_TYPE_MIXED;
            memcpy(&plain[0], voice_payload, LAPSE_SF_G2_PAYLOAD_BYTES);
            build_tx_hs_chunk_fmt(link, HS_FMT_G2_FAST, &plain[15], &defer_commit);
            compute_mixed_g3_tag6(link->keys.tx_mac_key, link->tx_pkt_idx, plain, &plain[30]);
        } else if (link->state == LAPSE_STATE_ESTABLISHED && link->rekey_active &&
                   use_gear == LAPSE_GEAR_2 &&
                   voice_payload != NULL && voice_len == LAPSE_SF_G1_PAYLOAD_BYTES) {
            /* Zero-dropout Gear-2 MIXED rekey: 8 B Gear-1 speech + 7 B compact G1 rekey */
            sf_type = LAPSE_SF_TYPE_MIXED;
            memcpy(&plain[0], voice_payload, LAPSE_SF_G1_PAYLOAD_BYTES);
            build_tx_hs_chunk_fmt(link, HS_FMT_G1_COMPACT, &plain[8], &defer_commit);
        } else {
            sf_type = LAPSE_SF_TYPE_VOICE;
            uint8_t cap = gear_payload_bytes(use_gear);
            uint8_t copy_len = (voice_len < cap) ? voice_len : cap;
            if (voice_payload != NULL && copy_len > 0U) {
                memcpy(plain, voice_payload, copy_len);
            }
        }
    }

    uint8_t rank = lapse_gear_rank(use_gear);
    const gear_fec_spec_t *spec = &k_gear_specs[rank];
    uint8_t pay_len = spec->pay_len;

    uint64_t pkt_idx = link->tx_pkt_idx;
    uint64_t roc     = pkt_idx >> 4;
    uint8_t  seq_lo  = (uint8_t)(pkt_idx & 0x0FU);
    uint8_t  mac5    = 0U;

    if (encrypt_payload) {
        uint8_t nonce[12];
        lapse_build_sf_nonce(nonce, 0x4C555832UL, pkt_idx);
        lapse_chacha20_xor(link->keys.tx_enc_key, nonce, 1UL, plain, cipher, pay_len);
        mac5 = lapse_compute_sf_mac5(
            link->keys.tx_mac_key, roc, seq_lo, sf_type, ack_valid, ack_slot, cipher, pay_len);
        link->tx_pkt_idx++;
    } else {
        memcpy(cipher, plain, pay_len);
        uint8_t htag[4];
        lapse_blake2s(htag, 4U, NULL, 0U, cipher, pay_len);
        mac5 = (uint8_t)(htag[0] & 0x1FU);
    }

    /* Full 2-bit peer request rank sent cleanly in all gears (fixes v1 1-bit ctrl3 bug) */
    uint8_t req_peer = lapse_gear_allowed(link->max_gear, link->rx_gear) ? link->rx_gear : link->max_gear;
    uint8_t req_rank = lapse_gear_rank(req_peer);

    /* Pack 16-bit header: type(2b) | req_rank(2b) | ack_valid(1b) | ack_slot(2b) | seq_lo(4b) | mac5(5b) */
    uint16_t hdr16 = (uint16_t)(((uint16_t)(sf_type   & 0x03U) << 0)  |
                                ((uint16_t)(req_rank  & 0x03U) << 2)  |
                                ((uint16_t)(ack_valid & 0x01U) << 4)  |
                                ((uint16_t)(ack_slot  & 0x03U) << 5)  |
                                ((uint16_t)(seq_lo    & 0x0FU) << 7)  |
                                ((uint16_t)(mac5      & 0x1FU) << 11));
    info[0] = (uint8_t)(hdr16 & 0xFFU);
    info[1] = (uint8_t)((hdr16 >> 8) & 0xFFU);
    memcpy(&info[2], cipher, pay_len);
    info[2U + pay_len] = (uint8_t)(lapse_crc8_ccitt(info, (size_t)(2U + pay_len)) ^ k_gear_magic8[rank]);

    memset(coded_out, 0, LAPSE_G3_CODED_BYTES);
    lapse_tbcc_k7_encode(info, spec->info_bits, coded_out, spec->coded_bits);

    link->sf_tx_count++;
    if (gear_out != NULL) {
        *gear_out = use_gear;
    }
    if (defer_commit) {
        commit_pending_keys(link);
    }
}

/* ---------------- Superframe RX Auto-Detector & Gear Hysteresis ---------------- */

static int try_decode_gear_candidate(
    uint8_t rank,
    uint16_t max_err_override,
    const int8_t *llrs,
    uint8_t info_out[LAPSE_SF_G3_INFO_BYTES],
    uint16_t *raw_err_out)
{
    const gear_fec_spec_t *spec = &k_gear_specs[rank];
    uint16_t raw_err = lapse_tbcc_k7_decode(llrs, spec->coded_bits, info_out, spec->info_bits);
    uint8_t  exp_crc = (uint8_t)(lapse_crc8_ccitt(info_out, (size_t)(2U + spec->pay_len)) ^
                                 k_gear_magic8[rank]);
    uint8_t  sf_type = (uint8_t)(info_out[0] & 0x03U);
    uint16_t err_cap = (max_err_override < spec->max_raw_err) ? max_err_override : spec->max_raw_err;
    if (sf_type == LAPSE_SF_TYPE_HANDSHAKE && spec->gear == LAPSE_GEAR_3) {
        return 0;
    }
    if (sf_type == LAPSE_SF_TYPE_MIXED) {
        if (spec->gear == LAPSE_GEAR_1) {
            return 0;
        }
        uint16_t mixed_cap = (uint16_t)((spec->max_raw_err * 3U) / 5U);
        if (mixed_cap < err_cap) {
            err_cap = mixed_cap;
        }
    }
    if (info_out[2U + spec->pay_len] == exp_crc && raw_err <= err_cap) {
        *raw_err_out = raw_err;
        return 1;
    }
    return 0;
}

static int candidate_passes_quick_auth(
    const lapse_link_t *link,
    const uint8_t *info,
    uint8_t pay_len)
{
    uint16_t hdr16    = (uint16_t)((uint16_t)info[0] | ((uint16_t)info[1] << 8));
    uint8_t sf_type   = (uint8_t)((hdr16 >> 0) & 0x03U);
    uint8_t ack_valid = (uint8_t)((hdr16 >> 4) & 0x01U);
    uint8_t ack_slot  = (uint8_t)((hdr16 >> 5) & 0x03U);
    uint8_t seq_lo    = (uint8_t)((hdr16 >> 7) & 0x0FU);
    uint8_t rx_mac5   = (uint8_t)((hdr16 >> 11) & 0x1FU);
    const uint8_t *cipher = &info[2];

    if (sf_type == LAPSE_SF_TYPE_HANDSHAKE) {
        uint8_t htag[4];
        lapse_blake2s(htag, 4U, NULL, 0U, cipher, pay_len);
        if ((htag[0] & 0x1FU) != rx_mac5) {
            return 0;
        }
        if (cipher[0] == HS_TAG_PSK_SALT && link->mode == LAPSE_MODE_PSK_ONEWAY) {
            uint8_t kchk[4];
            lapse_blake2s(kchk, 4U, link->psk, 32U, &cipher[1], 5U);
            return (cipher[6] == kchk[0] && cipher[7] == kchk[1]) ? 1 : 0;
        }
        return 1;
    }
    if (link->state == LAPSE_STATE_HANDSHAKE && !link->hs_keys_ready) {
        return 0;
    }

    uint64_t est_roc = estimate_roc(link, seq_lo);
    if (lapse_compute_sf_mac5(link->keys.rx_mac_key, est_roc, seq_lo,
                              sf_type, ack_valid, ack_slot, cipher, pay_len) == rx_mac5) {
        return 1;
    }
    if (link->rx_gap_sfs >= 8U && link->rx_seq_init &&
        lapse_compute_sf_mac5(link->keys.rx_mac_key, est_roc + 1ULL, seq_lo,
                              sf_type, ack_valid, ack_slot, cipher, pay_len) == rx_mac5) {
        return 1;
    }
    if (link->rekey_active && link->hs_keys_ready &&
        lapse_compute_sf_mac5(link->pending_rx_mac, 0ULL, seq_lo,
                              sf_type, ack_valid, ack_slot, cipher, pay_len) == rx_mac5) {
        return 1;
    }
    if (!link->rekey_active && link->old_key_grace > 0U) {
        if (lapse_compute_sf_mac5(link->pending_rx_mac, link->old_rx_roc, seq_lo,
                                  sf_type, ack_valid, ack_slot, cipher, pay_len) == rx_mac5 ||
            lapse_compute_sf_mac5(link->pending_rx_mac, link->old_rx_roc + 1ULL, seq_lo,
                                  sf_type, ack_valid, ack_slot, cipher, pay_len) == rx_mac5) {
            return 1;
        }
    }
    return 0;
}

static void update_gear_hysteresis_v2(
    lapse_link_t *link,
    int valid,
    uint8_t dec_gear,
    uint16_t raw_err,
    uint16_t coded_bits,
    uint8_t peer_req_gear)
{
    if (!valid) {
        link->last_rs_errors = -1;
        link->last_curv_disp_q15 = 32767U;
    } else {
        link->last_rs_errors = (raw_err > 127U) ? (int8_t)127 : (int8_t)raw_err;
        link->last_curv_disp_q15 = (coded_bits > 0U)
            ? (uint16_t)(((uint32_t)raw_err * 32767U) / (uint32_t)coded_bits)
            : 0U;
    }

    if (peer_req_gear != LAPSE_GEAR_1 && peer_req_gear != LAPSE_GEAR_2 && peer_req_gear != LAPSE_GEAR_3) {
        peer_req_gear = link->peer_req_gear;
    }
    link->peer_req_gear = peer_req_gear;

    if (link->state != LAPSE_STATE_ESTABLISHED || link->max_gear == LAPSE_GEAR_1) {
        link->rx_gear = LAPSE_GEAR_1;
        if (link->max_gear == LAPSE_GEAR_1) {
            link->tx_gear = LAPSE_GEAR_1;
        }
        return;
    }

    if (!valid) {
        uint8_t next_p = (uint8_t)((link->loss_pressure <= 252U) ? (link->loss_pressure + 3U) : 255U);
        link->loss_pressure    = next_p;
        link->good_curv_streak = 0U;
        if (link->loss_pressure >= 6U) {
            if (link->rx_gear == LAPSE_GEAR_3) {
                link->rx_gear = LAPSE_GEAR_2;
                if (link->g3_fail_backoff == 0U) {
                    link->g3_fail_backoff = 16U;
                } else if (link->g3_fail_backoff <= 64U) {
                    link->g3_fail_backoff = (uint8_t)(link->g3_fail_backoff << 1);
                }
                link->g3_cooldown = link->g3_fail_backoff;
            } else if (link->rx_gear == LAPSE_GEAR_2) {
                link->rx_gear = LAPSE_GEAR_1;
            }
            link->loss_pressure = 0U;
        }
    } else {
        uint16_t max_err = k_gear_specs[lapse_gear_rank(dec_gear)].max_raw_err;
        if (raw_err > (uint16_t)((max_err * 3U) / 5U)) {
            if (link->loss_pressure < 255U) {
                link->loss_pressure++;
            }
            link->good_curv_streak = 0U;
            if (link->loss_pressure >= 6U) {
                if (link->rx_gear == LAPSE_GEAR_3) {
                    link->rx_gear = LAPSE_GEAR_2;
                    if (link->g3_fail_backoff == 0U) {
                        link->g3_fail_backoff = 16U;
                    } else if (link->g3_fail_backoff <= 64U) {
                        link->g3_fail_backoff = (uint8_t)(link->g3_fail_backoff << 1);
                    }
                    link->g3_cooldown = link->g3_fail_backoff;
                } else if (link->rx_gear == LAPSE_GEAR_2) {
                    link->rx_gear = LAPSE_GEAR_1;
                }
                link->loss_pressure = 0U;
            }
        } else if (raw_err <= (uint16_t)(max_err / 3U)) {
            if (link->loss_pressure > 0U) {
                link->loss_pressure--;
            }
        }

        if (link->g3_cooldown > 0U) {
            link->g3_cooldown--;
        }

        if (link->rx_gear == LAPSE_GEAR_3) {
            if (dec_gear == LAPSE_GEAR_3 && raw_err <= 8U) {
                link->g3_fail_backoff = 0U;
            }
            link->good_curv_streak = 0U;
        } else if (link->rx_gear == LAPSE_GEAR_2) {
            if (lapse_gear_allowed(link->max_gear, LAPSE_GEAR_3) &&
                link->g3_cooldown == 0U &&
                dec_gear != LAPSE_GEAR_1 &&
                raw_err <= 4U) {
                if (link->good_curv_streak < 200U) {
                    link->good_curv_streak++;
                }
                if (link->good_curv_streak >= 8U) {
                    link->rx_gear = LAPSE_GEAR_3;
                    link->good_curv_streak = 0U;
                }
            } else if (raw_err > 8U) {
                link->good_curv_streak = 0U;
            }
        } else {
            /* Decoded Gear 1/2 SFIM-4: upgrade to Gear 2 ONLY if SFIM raw errors <= 8/240 for 6 SFs */
            if (lapse_gear_allowed(link->max_gear, LAPSE_GEAR_2) &&
                raw_err <= 8U) {
                if (link->good_curv_streak < 200U) {
                    link->good_curv_streak++;
                }
                if (link->good_curv_streak >= 6U) {
                    link->rx_gear = LAPSE_GEAR_2;
                    link->good_curv_streak = 0U;
                }
            } else {
                link->good_curv_streak = 0U;
            }
        }
    }

    if (link->mode != LAPSE_MODE_PSK_ONEWAY) {
        link->tx_gear = lapse_gear_allowed(link->max_gear, link->peer_req_gear)
                        ? link->peer_req_gear : link->max_gear;
    }
}

static void process_rx_handshake_chunk(lapse_link_t *link, const uint8_t *buf, uint8_t len)
{
    uint8_t tag      = buf[0];
    uint8_t fmt      = (uint8_t)(tag & HS_FMT_MASK);
    uint8_t rx_epoch = (uint8_t)((tag >> 4) & 0x03U);
    uint8_t chunk    = (uint8_t)(tag & 0x0FU);
    int     is_g2    = (fmt == HS_FMT_G2_FAST && len >= LAPSE_SF_G2_PAYLOAD_BYTES);
    int     is_g1f   = (fmt == HS_FMT_G1_FALLBACK && len >= LAPSE_SF_G1_PAYLOAD_BYTES);
    int     is_g1c   = (fmt == HS_FMT_G1_COMPACT && len >= 7U);

    if (!is_g2 && !is_g1f && !is_g1c) {
        return;
    }

    uint8_t n_data   = is_g1c ? 7U : (is_g1f ? 6U : 3U);
    uint8_t clen     = is_g1c ? 5U : (is_g1f ? 6U : 11U);
    uint8_t all_mask = is_g1c ? 0x7FU : (is_g1f ? 0x3FU : 0x07U);
    int     is_cfm   = is_g1c ? (chunk == HS_CHUNK_CONFIRM_C)
                              : (chunk == HS_CHUNK_CONFIRM || chunk == HS_CHUNK_CONFIRM_C);
    if (chunk > n_data && !is_cfm) {
        return;
    }

    if (link->state == LAPSE_STATE_ESTABLISHED) {
        if (rx_epoch != link->peer_rekey_epoch) {
            auto_join_peer_rekey(link, rx_epoch, fmt, buf, len);
        } else if (!link->rekey_active) {
            /* Duplicate trailing chunk/confirm from already-committed epoch: ignore safely */
            return;
        }
    } else if (!link->hs_keys_ready && rx_epoch != link->peer_rekey_epoch) {
        link->peer_rekey_epoch  = rx_epoch;
        link->local_rekey_epoch = rx_epoch;
    }

    if (is_g1f && !link->hs_use_g1) {
        link->hs_use_g1  = 1U;
        link->hs_tx_step = 0U;
    }

    if (link->rx_hs_fmt != fmt) {
        link->rx_hs_fmt = fmt;
        if (!link->hs_keys_ready) {
            link->peer_pk_mask = 0U;
            link->hs_parity_rx = 0U;
        }
    }

    uint8_t peer_mask_rx = is_g1c ? (uint8_t)(buf[1] & 0x7FU) : (uint8_t)(buf[1] & 0x3FU);
    uint8_t peer_rdy_rx  = is_g1c ? (uint8_t)((buf[1] >> 7) & 0x01U) : (uint8_t)((buf[1] >> 6) & 0x01U);
    uint8_t my_all_mask  = (link->tx_hs_fmt == HS_FMT_G1_COMPACT) ? 0x7FU
                         : ((link->tx_hs_fmt == HS_FMT_G1_FALLBACK || link->hs_use_g1) ? 0x3FU : 0x07U);

    if ((link->tx_hs_fmt != HS_FMT_G1_FALLBACK && !link->hs_use_g1) || fmt == HS_FMT_G1_FALLBACK) {
        link->peer_ack_mask |= (uint8_t)(peer_mask_rx & my_all_mask);
    }
    if (peer_rdy_rx) {
        link->peer_has_keys = 1U;
    }
    if (peer_mask_rx != 0U || peer_rdy_rx != 0U) {
        link->hs_g2_sent = 0U;
    }

    if (chunk < n_data) {
        uint8_t off = (uint8_t)(chunk * clen);
        uint8_t cp  = (uint8_t)((off + clen <= 32U) ? clen : (32U - off));
        memcpy(&link->peer_pk[off], &buf[2], cp);
        link->peer_pk_mask |= (uint8_t)(1U << chunk);
    } else if (chunk == n_data) {
        memcpy(link->hs_parity_buf, &buf[2], clen);
        link->hs_parity_rx = 1U;
    }

    if ((link->peer_pk_mask & all_mask) != all_mask && link->hs_parity_rx) {
        uint8_t miss_cnt = 0U;
        uint8_t miss_c   = 0U;
        for (uint8_t c = 0U; c < n_data; c++) {
            if ((link->peer_pk_mask & (uint8_t)(1U << c)) == 0U) {
                miss_cnt++;
                miss_c = c;
            }
        }
        if (miss_cnt == 1U) {
            uint8_t rec[11];
            memcpy(rec, link->hs_parity_buf, clen);
            for (uint8_t c = 0U; c < n_data; c++) {
                if (c == miss_c) continue;
                for (uint8_t k = 0U; k < clen; k++) {
                    uint8_t off = (uint8_t)(c * clen + k);
                    if (off < 32U) {
                        rec[k] ^= link->peer_pk[off];
                    }
                }
            }
            uint8_t moff = (uint8_t)(miss_c * clen);
            uint8_t mcp  = (uint8_t)((moff + clen <= 32U) ? clen : (32U - moff));
            memcpy(&link->peer_pk[moff], rec, mcp);
            link->peer_pk_mask |= (uint8_t)(1U << miss_c);
        }
    }

    if ((link->peer_pk_mask & all_mask) == all_mask && !link->hs_keys_ready) {
        derive_pending_material(link);
    }

    if (is_cfm && link->hs_keys_ready) {
        uint8_t cfm_len = is_g1c ? 5U : (is_g1f ? 6U : 7U);
        if (lapse_ct_equal(&buf[2], link->pending_cfm_rx, cfm_len)) {
            link->hs_confirm_rx = 1U;
            if (link->hs_confirm_tx_cnt >= 1U) {
                commit_pending_keys(link);
            }
        }
    }
}

void lapse_link_process_rx_superframe_v2(
    lapse_link_t *link,
    const int8_t sfim_llrs[LAPSE_SFIM_CODED_BITS],
    const int8_t *g3_llrs_or_null,
    lapse_link_rx_out_t *out)
{
    memset(out, 0, sizeof(*out));
    out->rs_errors = -1;

    uint8_t  info[LAPSE_SF_G3_INFO_BYTES];
    uint8_t  fallback_info[LAPSE_SF_G3_INFO_BYTES];
    uint16_t raw_err = 0U;
    uint16_t fallback_err = 0U;
    int      dec_rank = -1;
    int      fallback_rank = -1;

    /* Try expected rx_gear first, then fall through across allowed gears; verify MAC before settling */
    uint8_t exp_rank = lapse_gear_rank(link->rx_gear);
    uint8_t order[3];
    uint8_t n_ord = 0U;
    order[n_ord++] = exp_rank;
    for (int r = 2; r >= 0; r--) {
        if ((uint8_t)r != exp_rank) {
            order[n_ord++] = (uint8_t)r;
        }
    }

    for (uint8_t idx = 0U; idx < n_ord; idx++) {
        uint8_t r = order[idx];
        const gear_fec_spec_t *sp = &k_gear_specs[r];
        if (!lapse_gear_allowed(link->max_gear, sp->gear)) {
            continue;
        }
        const int8_t *llrs = (sp->gear == LAPSE_GEAR_3) ? g3_llrs_or_null : sfim_llrs;
        if (llrs == NULL) {
            continue;
        }
        uint16_t err_cap = (link->state == LAPSE_STATE_ESTABLISHED && r != exp_rank)
                         ? (uint16_t)((sp->max_raw_err * 2U) / 3U)
                         : sp->max_raw_err;
        if (try_decode_gear_candidate(r, err_cap, llrs, info, &raw_err)) {
            if (candidate_passes_quick_auth(link, info, sp->pay_len)) {
                dec_rank = (int)r;
                break;
            }
            if (fallback_rank < 0) {
                fallback_rank = (int)r;
                fallback_err  = raw_err;
                memcpy(fallback_info, info, sizeof(info));
            }
        }
    }
    if (dec_rank < 0 && fallback_rank >= 0) {
        dec_rank = fallback_rank;
        raw_err  = fallback_err;
        memcpy(info, fallback_info, sizeof(info));
    }

    if (dec_rank < 0) {
        link->sf_rx_rs_fail++;
        if (link->rx_seq_init && link->rx_gap_sfs < 65000U) {
            link->rx_gap_sfs++;
        }
        out->valid = 0U;
        out->muted = 1U;
        out->rs_errors = -1;
        update_gear_hysteresis_v2(link, 0, link->rx_gear, 0U, 0U, link->peer_req_gear);
        return;
    }

    const gear_fec_spec_t *spec = &k_gear_specs[dec_rank];
    uint8_t dec_gear = spec->gear;
    uint8_t pay_len  = spec->pay_len;

    uint16_t hdr16    = (uint16_t)((uint16_t)info[0] | ((uint16_t)info[1] << 8));
    uint8_t sf_type   = (uint8_t)((hdr16 >> 0) & 0x03U);
    uint8_t req_rank  = (uint8_t)((hdr16 >> 2) & 0x03U);
    uint8_t ack_valid = (uint8_t)((hdr16 >> 4) & 0x01U);
    uint8_t ack_slot  = (uint8_t)((hdr16 >> 5) & 0x03U);
    uint8_t seq_lo    = (uint8_t)((hdr16 >> 7) & 0x0FU);
    uint8_t rx_mac5   = (uint8_t)((hdr16 >> 11) & 0x1FU);
    const uint8_t *cipher = &info[2];
    uint8_t preq = (req_rank <= 2U) ? lapse_rank_to_gear(req_rank) : link->peer_req_gear;

    out->valid       = 1U;
    out->sf_type     = sf_type;
    out->gear        = dec_gear;
    out->voice_gear  = dec_gear;
    out->rs_errors   = (raw_err > 127U) ? (int8_t)127 : (int8_t)raw_err;
    out->payload_len = pay_len;

    /* ---- HANDSHAKE / CONTROL SUPERFRAME ---- */
    if (sf_type == LAPSE_SF_TYPE_HANDSHAKE) {
        uint8_t htag[4];
        lapse_blake2s(htag, 4U, NULL, 0U, cipher, pay_len);
        if ((htag[0] & 0x1FU) != rx_mac5) {
            link->sf_rx_mac_fail++;
            if (link->rx_seq_init && link->rx_gap_sfs < 65000U) {
                link->rx_gap_sfs++;
            }
            out->mac_ok = 0U;
            out->muted = 1U;
            update_gear_hysteresis_v2(link, 0, link->rx_gear, 0U, 0U, link->peer_req_gear);
            return;
        }
        if (link->rx_seq_init && link->rx_gap_sfs < 65000U) {
            link->rx_gap_sfs++;
        }
        if (preq != link->peer_req_gear) {
            link->peer_req_gear = preq;
        }
        if (link->state == LAPSE_STATE_ESTABLISHED && !link->rekey_active &&
            raw_err > (uint16_t)(spec->max_raw_err / 2U)) {
            out->mac_ok = 0U;
            out->muted = 1U;
            update_gear_hysteresis_v2(link, 0, link->rx_gear, 0U, 0U, link->peer_req_gear);
            return;
        }

        uint8_t tag = cipher[0];
        if (tag == HS_TAG_PSK_SALT && link->mode == LAPSE_MODE_PSK_ONEWAY) {
            uint8_t kchk[4];
            lapse_blake2s(kchk, 4U, link->psk, 32U, &cipher[1], 5U);
            if (cipher[6] != kchk[0] || cipher[7] != kchk[1]) {
                link->sf_rx_mac_fail++;
                link->consec_mac_fail = 3U;
                out->mac_ok = 0U;
                out->muted = 1U;
                return;
            }
            if (!link->oneway_salt_rx || memcmp(link->oneway_salt, &cipher[1], 5U) != 0) {
                memcpy(link->oneway_salt, &cipher[1], 5U);
                link->oneway_salt[5] = 0U;
                link->oneway_salt[6] = 0U;
                link->oneway_salt[7] = 0U;
                lapse_derive_psk_keys(link->psk, link->oneway_salt, 0U, 1U, &link->keys);
                link->oneway_salt_rx = 1U;
                link->rx_roc = 0ULL;
                link->rx_gap_sfs = 0U;
                link->rx_last_seq_lo = 0U;
                link->rx_seq_init = 0U;
            }
            link->consec_mac_fail = 0U;
            out->mac_ok = 1U;
            out->muted = 1U;
            link->sf_rx_ok++;
        } else if (link->mode == LAPSE_MODE_HANDSHAKE) {
            out->mac_ok = 1U;
            out->muted = 1U;
            link->sf_rx_ok++;
            process_rx_handshake_chunk(link, cipher, pay_len);
        } else {
            out->mac_ok = 0U;
            out->muted = 1U;
        }
        return;
    }

    /* ---- ENCRYPTED VOICE / DATA / MIXED SUPERFRAME ---- */
    if (link->state == LAPSE_STATE_HANDSHAKE && !link->hs_keys_ready) {
        out->mac_ok = 0U;
        out->muted = 1U;
        return;
    }

    uint64_t est_roc = estimate_roc(link, seq_lo);
    uint8_t exp_mac5 = lapse_compute_sf_mac5(
        link->keys.rx_mac_key, est_roc, seq_lo, sf_type, ack_valid, ack_slot, cipher, pay_len);

    int mac_matched = (exp_mac5 == rx_mac5);
    if (!mac_matched && link->rx_gap_sfs >= 8U && link->rx_seq_init) {
        /* Multi-ROC trial on post-fade recovery */
        uint8_t alt_mac5 = lapse_compute_sf_mac5(
            link->keys.rx_mac_key, est_roc + 1ULL, seq_lo, sf_type, ack_valid, ack_slot, cipher, pay_len);
        if (alt_mac5 == rx_mac5) {
            est_roc = est_roc + 1ULL;
            mac_matched = 1;
        }
    }

    if (!mac_matched && link->rekey_active && link->hs_keys_ready) {
        uint8_t new_mac5 = lapse_compute_sf_mac5(
            link->pending_rx_mac, 0ULL, seq_lo, sf_type, ack_valid, ack_slot, cipher, pay_len);
        if (new_mac5 == rx_mac5) {
            /* Peer already switched to pending epoch keys: atomic cutover & implicit confirmation */
            commit_pending_keys(link);
            est_roc = 0ULL;
            mac_matched = 1;
        }
    }

    int      used_old_key_grace = 0;
    uint64_t matched_old_roc    = 0ULL;
    if (!mac_matched && !link->rekey_active && link->old_key_grace > 0U) {
        uint8_t grace_m0 = lapse_compute_sf_mac5(
            link->pending_rx_mac, link->old_rx_roc, seq_lo, sf_type, ack_valid, ack_slot, cipher, pay_len);
        uint8_t grace_m1 = lapse_compute_sf_mac5(
            link->pending_rx_mac, link->old_rx_roc + 1ULL, seq_lo, sf_type, ack_valid, ack_slot, cipher, pay_len);
        if (grace_m0 == rx_mac5 || grace_m1 == rx_mac5) {
            /* In-flight pre-commit SF from peer during atomic cutover: decrypt seamlessly with saved old key */
            used_old_key_grace = 1;
            matched_old_roc    = (grace_m0 == rx_mac5) ? link->old_rx_roc : (link->old_rx_roc + 1ULL);
            mac_matched        = 1;
        }
    }

    if (!mac_matched) {
        link->sf_rx_mac_fail++;
        if (link->consec_mac_fail < 255U) {
            link->consec_mac_fail++;
        }
        if (link->rx_seq_init && link->rx_gap_sfs < 65000U) {
            link->rx_gap_sfs++;
        }
        out->mac_ok = 0U;
        out->muted  = 1U;
        update_gear_hysteresis_v2(link, 0, link->rx_gear, 0U, 0U, link->peer_req_gear);
        return;
    }

    const uint8_t *active_rx_mac = used_old_key_grace ? link->pending_rx_mac : link->keys.rx_mac_key;
    const uint8_t *active_rx_enc = used_old_key_grace ? link->old_rx_enc     : link->keys.rx_enc_key;
    uint64_t       active_roc    = used_old_key_grace ? matched_old_roc      : est_roc;
    uint64_t       pkt_idx       = (active_roc << 4) | (uint64_t)seq_lo;

    uint8_t nonce[12];
    lapse_build_sf_nonce(nonce, 0x4C555832UL, pkt_idx);
    lapse_chacha20_xor(active_rx_enc, nonce, 1UL, cipher, out->payload, pay_len);

    if (sf_type == LAPSE_SF_TYPE_MIXED) {
        int mixed_ok = 0;
        if (dec_gear == LAPSE_GEAR_3) {
            uint8_t exp_tag6[6];
            compute_mixed_g3_tag6(active_rx_mac, pkt_idx, out->payload, exp_tag6);
            mixed_ok = lapse_ct_equal(&out->payload[30], exp_tag6, 6U);
        } else if (dec_gear == LAPSE_GEAR_2) {
            uint8_t mtag = out->payload[8];
            uint8_t mchk = (uint8_t)(mtag & 0x0FU);
            mixed_ok = ((mtag & HS_FMT_MASK) == HS_FMT_G1_COMPACT) &&
                       (((mtag >> 4) & 0x03U) != 0U) &&
                       (mchk <= 7U || mchk == HS_CHUNK_CONFIRM_C);
        }
        if (!mixed_ok) {
            link->sf_rx_mac_fail++;
            if (link->consec_mac_fail < 255U) {
                link->consec_mac_fail++;
            }
            if (link->rx_seq_init && link->rx_gap_sfs < 65000U) {
                link->rx_gap_sfs++;
            }
            memset(out->payload, 0, sizeof(out->payload));
            out->mac_ok = 0U;
            out->muted  = 1U;
            update_gear_hysteresis_v2(link, 0, link->rx_gear, 0U, 0U, link->peer_req_gear);
            return;
        }
    }

    /* Authenticated ACK */
    if (ack_valid != 0U && link->state == LAPSE_STATE_ESTABLISHED) {
        link->arq_tx[ack_slot & 3U].in_use = 0U;
    }

    /* Implicit handshake confirmation when encrypted frame passes MAC */
    if (link->state == LAPSE_STATE_HANDSHAKE && link->hs_keys_ready) {
        link->hs_confirm_rx = 1U;
        commit_pending_keys(link);
        est_roc = 0ULL;
    }

    if (used_old_key_grace) {
        link->old_key_grace--;
        if (link->old_key_grace == 0U) {
            lapse_memzero(link->pending_rx_mac, sizeof(link->pending_rx_mac));
            lapse_memzero(link->old_rx_enc, sizeof(link->old_rx_enc));
        }
    } else if (!link->rekey_active && link->old_key_grace > 0U) {
        link->old_key_grace = 0U;
        lapse_memzero(link->pending_rx_mac, sizeof(link->pending_rx_mac));
        lapse_memzero(link->old_rx_enc, sizeof(link->old_rx_enc));
    }

    if (link->consec_mac_fail >= 2U) {
        link->consec_mac_fail--;
        out->mac_ok = 1U;
        out->muted  = 1U;
        if (!used_old_key_grace) {
            update_roc(link, est_roc, seq_lo);
        }
        update_gear_hysteresis_v2(link, 1, dec_gear, raw_err, spec->coded_bits, preq);
        return;
    }

    link->consec_mac_fail = 0U;
    link->sf_rx_ok++;
    if (!used_old_key_grace) {
        update_roc(link, est_roc, seq_lo);
    }

    out->mac_ok = 1U;
    out->muted  = 0U;

    if (sf_type == LAPSE_SF_TYPE_DATA) {
        uint8_t slot      = (uint8_t)((out->payload[0] >> 6) & 3U);
        uint8_t dlen      = (uint8_t)(out->payload[0] & 0x3FU);
        uint8_t mac_bytes = (dec_gear == LAPSE_GEAR_3) ? 4U : 2U;
        uint8_t max_d     = (uint8_t)(pay_len - 1U - mac_bytes);
        if (dlen > 0U && dlen <= max_d && dlen <= LAPSE_ARQ_MAX_DATA) {
            uint32_t ex_dmac = lapse_compute_data_mac32(
                active_rx_mac, pkt_idx, &out->payload[0], (size_t)(1U + dlen));
            int dmac_match = 0;
            if (mac_bytes == 4U) {
                dmac_match = (lapse_load_le32(&out->payload[1U + dlen]) == ex_dmac);
            } else {
                uint16_t rx_d16 = (uint16_t)((uint16_t)out->payload[1U + dlen] |
                                             ((uint16_t)out->payload[2U + dlen] << 8));
                dmac_match = (rx_d16 == (uint16_t)(ex_dmac & 0xFFFFU));
            }
            if (dmac_match) {
                link->arq_last_rx_slot = slot;
                link->arq_has_rx_ack = 1U;
                if (!link->arq_rx_ready && link->arq_rx_seen_seq[slot] != (uint8_t)(seq_lo + 1U)) {
                    memcpy(link->arq_rx_buf, &out->payload[1], dlen);
                    link->arq_rx_len = dlen;
                    link->arq_rx_ready = 1U;
                    link->arq_rx_seen_seq[slot] = (uint8_t)(seq_lo + 1U);
                }
            }
        }
        out->muted = 1U;
    } else if (sf_type == LAPSE_SF_TYPE_MIXED) {
        if (dec_gear == LAPSE_GEAR_3) {
            if (!used_old_key_grace) {
                process_rx_handshake_chunk(link, &out->payload[15], 15U);
            }
            out->voice_gear  = LAPSE_GEAR_2;
            out->payload_len = LAPSE_SF_G2_PAYLOAD_BYTES;
        } else if (dec_gear == LAPSE_GEAR_2) {
            if (!used_old_key_grace) {
                process_rx_handshake_chunk(link, &out->payload[8], 7U);
            }
            out->voice_gear  = LAPSE_GEAR_1;
            out->payload_len = LAPSE_SF_G1_PAYLOAD_BYTES;
        }
    }

    update_gear_hysteresis_v2(link, 1, dec_gear, raw_err, spec->coded_bits, preq);
    if (link->mode == LAPSE_MODE_PSK_ONEWAY) {
        link->rx_gear = dec_gear;
    }
}
