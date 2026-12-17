/*
 * liblapse - ARX & Elliptic-Curve Cryptography Stack
 * Constant-time, 32/64-bit integer-only, zero-malloc, endianness-safe:
 *   - ChaCha20 (RFC 8439)
 *   - BLAKE2s-256 / Keyed BLAKE2s MAC (RFC 7693)
 *   - X25519 Diffie-Hellman (RFC 7748)
 *   - Session KDF, 5-bit Superframe MAC (MAC5), 32-bit Data MAC, 6-digit & 4-word SAS
 */

#ifndef LAPSE_CRYPTO_H
#define LAPSE_CRYPTO_H

#include "lapse_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Streaming BLAKE2s context */
typedef struct {
    uint32_t h[8];
    uint32_t t[2];
    uint32_t f[2];
    uint8_t  buf[64];
    size_t   buflen;
    size_t   outlen;
} lapse_blake2s_ctx_t;

/* Derived directional session keys & Short Authentication String */
typedef struct {
    uint8_t tx_enc_key[32];
    uint8_t rx_enc_key[32];
    uint8_t tx_mac_key[32];
    uint8_t rx_mac_key[32];
    uint8_t confirm_tx[8];
    uint8_t confirm_rx[8];
    char    sas_digits[7];  /* 6-digit numeric SAS + NUL */
    char    sas_words[64];  /* 4-word phonetic SAS + NUL */
} lapse_keys_t;

/* Constant-time memory wipe & comparison */
void lapse_memzero(void *ptr, size_t len);
int  lapse_ct_equal(const uint8_t *a, const uint8_t *b, size_t len);

/* ChaCha20 (RFC 8439) */
void lapse_chacha20_xor(
    const uint8_t key[32],
    const uint8_t nonce[12],
    uint32_t counter,
    const uint8_t *in,
    uint8_t *out,
    size_t len);

/* Build 12-byte ChaCha20 nonce from 32-bit domain tag and 64-bit packet index ((ROC << 6) | seq_lo) */
void lapse_build_sf_nonce(uint8_t nonce[12], uint32_t domain_tag, uint64_t pkt_index);

/* BLAKE2s (RFC 7693) */
void lapse_blake2s_init(lapse_blake2s_ctx_t *ctx, size_t outlen, const uint8_t *key, size_t keylen);
void lapse_blake2s_update(lapse_blake2s_ctx_t *ctx, const uint8_t *in, size_t inlen);
void lapse_blake2s_final(lapse_blake2s_ctx_t *ctx, uint8_t *out);
void lapse_blake2s(
    uint8_t *out, size_t outlen,
    const uint8_t *key, size_t keylen,
    const uint8_t *in, size_t inlen);

/* Per-superframe 6-bit keyed BLAKE2s MAC over (ROC || seq_lo || type || ack || ciphertext) */
uint8_t lapse_compute_sf_mac6(
    const uint8_t mac_key[32],
    uint64_t roc,
    uint8_t seq_lo,
    uint8_t sf_type,
    uint8_t ack,
    const uint8_t *ciphertext,
    size_t ct_len);

/* LAPSE v2 compact 5-bit keyed BLAKE2s MAC over (ROC || seq_lo || type || ack_valid/slot || ciphertext) */
uint8_t lapse_compute_sf_mac5(
    const uint8_t mac_key[32],
    uint64_t roc,
    uint8_t seq_lo,
    uint8_t sf_type,
    uint8_t ack_valid,
    uint8_t ack_slot,
    const uint8_t *ciphertext,
    size_t ct_len);

/* Data-mode 32-bit keyed BLAKE2s MAC */
uint32_t lapse_compute_data_mac32(
    const uint8_t mac_key[32],
    uint64_t pkt_index,
    const uint8_t *data,
    size_t len);

/* X25519 (RFC 7748) */
void lapse_x25519(uint8_t shared[32], const uint8_t scalar[32], const uint8_t peer_pub[32]);
void lapse_x25519_pubkey(uint8_t pub[32], const uint8_t scalar[32]);

/* Derive 32-byte PSK from UTF-8 passphrase via iterated BLAKE2s-256 (4096 rounds) */
void lapse_kdf_passphrase(const char *passphrase, size_t pass_len, uint8_t out_psk[32]);

/* Derive directional session keys & SAS from X25519 shared secret + public keys */
void lapse_derive_session_keys(
    const uint8_t shared[32],
    const uint8_t caller_pub[32],
    const uint8_t callee_pub[32],
    uint8_t is_callee,
    lapse_keys_t *out);

/*
 * Derive keys from 32-byte PSK + 8-byte salt.
 * If symmetric != 0 (one-way WAV recording/playback), tx and rx keys are identical.
 * If symmetric == 0 (full-duplex live call), keys are directional by is_callee.
 */
void lapse_derive_psk_keys(
    const uint8_t psk[32],
    const uint8_t salt[8],
    uint8_t is_callee,
    uint8_t symmetric,
    lapse_keys_t *out);

#ifdef __cplusplus
}
#endif

#endif /* LAPSE_CRYPTO_H */
