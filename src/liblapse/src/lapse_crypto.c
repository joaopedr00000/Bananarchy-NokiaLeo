/*
 * liblapse - ARX & Elliptic-Curve Cryptography Stack
 * Constant-time, 32/64-bit integer-only, zero-malloc, endianness-safe:
 *   - ChaCha20 (RFC 8439)
 *   - BLAKE2s (RFC 7693)
 *   - X25519 (RFC 7748) using 16-limb radix-2^16 constant-time Montgomery ladder
 *   - Session KDF, 6-bit SF MAC, 32-bit Data MAC, 6-digit & 4-word SAS
 */

#include "lapse_crypto.h"
#include <string.h>

/* ---------------- Constant-Time Helpers ---------------- */

void lapse_memzero(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0U;
    }
}

int lapse_ct_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
    uint8_t diff = 0U;
    for (size_t i = 0; i < len; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return (diff == 0U) ? 1 : 0;
}

/* ---------------- ChaCha20 (RFC 8439) ---------------- */

static inline uint32_t rotl32(uint32_t v, unsigned int n)
{
    return (v << n) | (v >> (32U - n));
}

static inline uint32_t rotr32(uint32_t v, unsigned int n)
{
    return (v >> n) | (v << (32U - n));
}

#define CHACHA_QR(a, b, c, d) do { \
    (a) += (b); (d) ^= (a); (d) = rotl32((d), 16U); \
    (c) += (d); (b) ^= (c); (b) = rotl32((b), 12U); \
    (a) += (b); (d) ^= (a); (d) = rotl32((d),  8U); \
    (c) += (d); (b) ^= (c); (b) = rotl32((b),  7U); \
} while (0)

static void chacha20_block(const uint32_t state[16], uint8_t out[64])
{
    uint32_t x[16];
    for (int i = 0; i < 16; i++) {
        x[i] = state[i];
    }
    for (int i = 0; i < 10; i++) {
        /* Column rounds */
        CHACHA_QR(x[0], x[4], x[ 8], x[12]);
        CHACHA_QR(x[1], x[5], x[ 9], x[13]);
        CHACHA_QR(x[2], x[6], x[10], x[14]);
        CHACHA_QR(x[3], x[7], x[11], x[15]);
        /* Diagonal rounds */
        CHACHA_QR(x[0], x[5], x[10], x[15]);
        CHACHA_QR(x[1], x[6], x[11], x[12]);
        CHACHA_QR(x[2], x[7], x[ 8], x[13]);
        CHACHA_QR(x[3], x[4], x[ 9], x[14]);
    }
    for (int i = 0; i < 16; i++) {
        lapse_store_le32(&out[i * 4], x[i] + state[i]);
    }
}

void lapse_chacha20_xor(
    const uint8_t key[32],
    const uint8_t nonce[12],
    uint32_t counter,
    const uint8_t *in,
    uint8_t *out,
    size_t len)
{
    uint32_t state[16];
    uint8_t block[64];

    state[0]  = 0x61707865UL;
    state[1]  = 0x3320646EUL;
    state[2]  = 0x79622D32UL;
    state[3]  = 0x6B206574UL;
    for (int i = 0; i < 8; i++) {
        state[4 + i] = lapse_load_le32(&key[i * 4]);
    }
    state[12] = counter;
    state[13] = lapse_load_le32(&nonce[0]);
    state[14] = lapse_load_le32(&nonce[4]);
    state[15] = lapse_load_le32(&nonce[8]);

    size_t pos = 0;
    while (pos < len) {
        chacha20_block(state, block);
        state[12]++;
        size_t take = len - pos;
        if (take > 64U) take = 64U;
        for (size_t i = 0; i < take; i++) {
            out[pos + i] = (uint8_t)(in[pos + i] ^ block[i]);
        }
        pos += take;
    }
    lapse_memzero(block, sizeof(block));
    lapse_memzero(state, sizeof(state));
}

void lapse_build_sf_nonce(uint8_t nonce[12], uint32_t domain_tag, uint64_t pkt_index)
{
    lapse_store_le32(&nonce[0], domain_tag);
    lapse_store_le64(&nonce[4], pkt_index);
}

/* ---------------- BLAKE2s (RFC 7693) ---------------- */

static const uint32_t g_b2s_iv[8] = {
    0x6A09E667UL, 0xBB67AE85UL, 0x3C6EF372UL, 0xA54FF53AUL,
    0x510E527FUL, 0x9B05688CUL, 0x1F83D9ABUL, 0x5BE0CD19UL
};

static const uint8_t g_b2s_sigma[10][16] = {
    {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
    { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 },
    { 11,  8, 12,  0,  5,  2, 15, 13, 10, 14,  3,  6,  7,  1,  9,  4 },
    {  7,  9,  3,  1, 13, 12, 11, 14,  2,  6,  5, 10,  4,  0, 15,  8 },
    {  9,  0,  5,  7,  2,  4, 10, 15, 14,  1, 11, 12,  6,  8,  3, 13 },
    {  2, 12,  6, 10,  0, 11,  8,  3,  4, 13,  7,  5, 15, 14,  1,  9 },
    { 12,  5,  1, 15, 14, 13,  4, 10,  0,  7,  6,  3,  9,  2,  8, 11 },
    { 13, 11,  7, 14, 12,  1,  3,  9,  5,  0, 15,  4,  8,  6,  2, 10 },
    {  6, 15, 14,  9, 11,  3,  0,  8, 12,  2, 13,  7,  1,  4, 10,  5 },
    { 10,  2,  8,  4,  7,  6,  1,  5, 15, 11,  9, 14,  3, 12, 13,  0 }
};

#define B2S_G(v, a, b, c, d, x, y) do { \
    v[a] = v[a] + v[b] + (x); \
    v[d] = rotr32(v[d] ^ v[a], 16U); \
    v[c] = v[c] + v[d]; \
    v[b] = rotr32(v[b] ^ v[c], 12U); \
    v[a] = v[a] + v[b] + (y); \
    v[d] = rotr32(v[d] ^ v[a],  8U); \
    v[c] = v[c] + v[d]; \
    v[b] = rotr32(v[b] ^ v[c],  7U); \
} while (0)

static void blake2s_compress(lapse_blake2s_ctx_t *ctx, const uint8_t block[64])
{
    uint32_t m[16];
    uint32_t v[16];

    for (int i = 0; i < 16; i++) {
        m[i] = lapse_load_le32(&block[i * 4]);
    }
    for (int i = 0; i < 8; i++) {
        v[i] = ctx->h[i];
        v[i + 8] = g_b2s_iv[i];
    }
    v[12] ^= ctx->t[0];
    v[13] ^= ctx->t[1];
    v[14] ^= ctx->f[0];
    v[15] ^= ctx->f[1];

    for (int r = 0; r < 10; r++) {
        const uint8_t *s = g_b2s_sigma[r];
        B2S_G(v, 0, 4,  8, 12, m[s[ 0]], m[s[ 1]]);
        B2S_G(v, 1, 5,  9, 13, m[s[ 2]], m[s[ 3]]);
        B2S_G(v, 2, 6, 10, 14, m[s[ 4]], m[s[ 5]]);
        B2S_G(v, 3, 7, 11, 15, m[s[ 6]], m[s[ 7]]);
        B2S_G(v, 0, 5, 10, 15, m[s[ 8]], m[s[ 9]]);
        B2S_G(v, 1, 6, 11, 12, m[s[10]], m[s[11]]);
        B2S_G(v, 2, 7,  8, 13, m[s[12]], m[s[13]]);
        B2S_G(v, 3, 4,  9, 14, m[s[14]], m[s[15]]);
    }

    for (int i = 0; i < 8; i++) {
        ctx->h[i] ^= v[i] ^ v[i + 8];
    }
}

static void blake2s_inc_counter(lapse_blake2s_ctx_t *ctx, uint32_t inc)
{
    ctx->t[0] += inc;
    if (ctx->t[0] < inc) {
        ctx->t[1]++;
    }
}

void lapse_blake2s_init(lapse_blake2s_ctx_t *ctx, size_t outlen, const uint8_t *key, size_t keylen)
{
    if (outlen == 0U || outlen > 32U) outlen = 32U;
    if (keylen > 32U) keylen = 32U;

    memset(ctx, 0, sizeof(*ctx));
    for (int i = 0; i < 8; i++) {
        ctx->h[i] = g_b2s_iv[i];
    }
    ctx->h[0] ^= 0x01010000UL ^ ((uint32_t)keylen << 8) ^ (uint32_t)outlen;
    ctx->outlen = outlen;

    if (key != NULL && keylen > 0U) {
        uint8_t block[64];
        memset(block, 0, sizeof(block));
        memcpy(block, key, keylen);
        lapse_blake2s_update(ctx, block, 64U);
        lapse_memzero(block, sizeof(block));
    }
}

void lapse_blake2s_update(lapse_blake2s_ctx_t *ctx, const uint8_t *in, size_t inlen)
{
    while (inlen > 0U) {
        if (ctx->buflen == 64U) {
            blake2s_inc_counter(ctx, 64U);
            blake2s_compress(ctx, ctx->buf);
            ctx->buflen = 0U;
        }
        size_t take = 64U - ctx->buflen;
        if (take > inlen) take = inlen;
        memcpy(&ctx->buf[ctx->buflen], in, take);
        ctx->buflen += take;
        in += take;
        inlen -= take;
    }
}

void lapse_blake2s_final(lapse_blake2s_ctx_t *ctx, uint8_t *out)
{
    uint8_t digest[32];
    blake2s_inc_counter(ctx, (uint32_t)ctx->buflen);
    ctx->f[0] = 0xFFFFFFFFUL;
    if (ctx->buflen < 64U) {
        memset(&ctx->buf[ctx->buflen], 0, 64U - ctx->buflen);
    }
    blake2s_compress(ctx, ctx->buf);
    for (int i = 0; i < 8; i++) {
        lapse_store_le32(&digest[i * 4], ctx->h[i]);
    }
    memcpy(out, digest, ctx->outlen);
    lapse_memzero(digest, sizeof(digest));
    lapse_memzero(ctx, sizeof(*ctx));
}

void lapse_blake2s(
    uint8_t *out, size_t outlen,
    const uint8_t *key, size_t keylen,
    const uint8_t *in, size_t inlen)
{
    lapse_blake2s_ctx_t ctx;
    lapse_blake2s_init(&ctx, outlen, key, keylen);
    if (in != NULL && inlen > 0U) {
        lapse_blake2s_update(&ctx, in, inlen);
    }
    lapse_blake2s_final(&ctx, out);
}

uint8_t lapse_compute_sf_mac6(
    const uint8_t mac_key[32],
    uint64_t roc,
    uint8_t seq_lo,
    uint8_t sf_type,
    uint8_t ack,
    const uint8_t *ciphertext,
    size_t ct_len)
{
    uint8_t hdr[11];
    uint8_t tag[4];
    lapse_blake2s_ctx_t ctx;

    lapse_store_le64(&hdr[0], roc);
    hdr[8]  = (uint8_t)(seq_lo & 0x3FU);
    hdr[9]  = (uint8_t)(sf_type & 0x03U);
    hdr[10] = (uint8_t)(ack & 0x03U);

    lapse_blake2s_init(&ctx, 4U, mac_key, 32U);
    lapse_blake2s_update(&ctx, hdr, sizeof(hdr));
    if (ciphertext != NULL && ct_len > 0U) {
        lapse_blake2s_update(&ctx, ciphertext, ct_len);
    }
    lapse_blake2s_final(&ctx, tag);
    return (uint8_t)(tag[0] & 0x3FU);
}

uint8_t lapse_compute_sf_mac5(
    const uint8_t mac_key[32],
    uint64_t roc,
    uint8_t seq_lo,
    uint8_t sf_type,
    uint8_t ack_valid,
    uint8_t ack_slot,
    const uint8_t *ciphertext,
    size_t ct_len)
{
    uint8_t hdr[11];
    uint8_t tag[4];
    lapse_blake2s_ctx_t ctx;

    lapse_store_le64(&hdr[0], roc);
    hdr[8]  = (uint8_t)(seq_lo & 0x0FU);
    hdr[9]  = (uint8_t)(sf_type & 0x03U);
    hdr[10] = (uint8_t)(((ack_valid & 1U) << 2) | (ack_slot & 0x03U));

    lapse_blake2s_init(&ctx, 4U, mac_key, 32U);
    lapse_blake2s_update(&ctx, hdr, sizeof(hdr));
    if (ciphertext != NULL && ct_len > 0U) {
        lapse_blake2s_update(&ctx, ciphertext, ct_len);
    }
    lapse_blake2s_final(&ctx, tag);
    return (uint8_t)(tag[0] & 0x1FU);
}

uint32_t lapse_compute_data_mac32(
    const uint8_t mac_key[32],
    uint64_t pkt_index,
    const uint8_t *data,
    size_t len)
{
    uint8_t hdr[12];
    uint8_t tag[4];
    lapse_blake2s_ctx_t ctx;

    hdr[0] = 'D'; hdr[1] = 'A'; hdr[2] = 'T'; hdr[3] = 'A';
    lapse_store_le64(&hdr[4], pkt_index);

    lapse_blake2s_init(&ctx, 4U, mac_key, 32U);
    lapse_blake2s_update(&ctx, hdr, sizeof(hdr));
    if (data != NULL && len > 0U) {
        lapse_blake2s_update(&ctx, data, len);
    }
    lapse_blake2s_final(&ctx, tag);
    return lapse_load_le32(tag);
}

/* ---------------- X25519 (RFC 7748) ---------------- */
/* Constant-time 16-limb radix-2^16 field arithmetic over GF(2^255 - 19) */

typedef int64_t fe25519[16];

static void fe_unpack(fe25519 o, const uint8_t n[32])
{
    for (int i = 0; i < 16; i++) {
        o[i] = (int64_t)n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    }
    o[15] &= 0x7FFF;
}

static void fe_carry(fe25519 o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) & 15] += (c - 1) * (i == 15 ? 38 : 1);
        o[i] -= c << 16;
    }
}

static void fe_cswap(fe25519 p, fe25519 q, int b)
{
    int64_t c = ~(int64_t)(b - 1);
    for (int i = 0; i < 16; i++) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void fe_pack(uint8_t o[32], const fe25519 n)
{
    fe25519 t, m;
    for (int i = 0; i < 16; i++) t[i] = n[i];
    fe_carry(t);
    fe_carry(t);
    fe_carry(t);

    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xFFED;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xFFFF - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xFFFF;
        }
        m[15] = t[15] - 0x7FFF - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xFFFF;
        fe_cswap(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i]     = (uint8_t)(t[i] & 0xFF);
        o[2 * i + 1] = (uint8_t)((t[i] >> 8) & 0xFF);
    }
}

static void fe_add(fe25519 o, const fe25519 a, const fe25519 b)
{
    for (int i = 0; i < 16; i++) o[i] = a[i] + b[i];
}

static void fe_sub(fe25519 o, const fe25519 a, const fe25519 b)
{
    for (int i = 0; i < 16; i++) o[i] = a[i] - b[i];
}

static void fe_mul(fe25519 o, const fe25519 a, const fe25519 b)
{
    int64_t t[31];
    for (int i = 0; i < 31; i++) t[i] = 0;
    for (int i = 0; i < 16; i++) {
        for (int j = 0; j < 16; j++) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; i++) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; i++) {
        o[i] = t[i];
    }
    fe_carry(o);
    fe_carry(o);
}

static void fe_sq(fe25519 o, const fe25519 a)
{
    fe_mul(o, a, a);
}

static void fe_inv(fe25519 o, const fe25519 i)
{
    fe25519 c;
    for (int a = 0; a < 16; a++) c[a] = i[a];
    for (int a = 253; a >= 0; a--) {
        fe_sq(c, c);
        if (a != 2 && a != 4) {
            fe_mul(c, c, i);
        }
    }
    for (int a = 0; a < 16; a++) o[a] = c[a];
}

void lapse_x25519(uint8_t shared[32], const uint8_t scalar[32], const uint8_t peer_pub[32])
{
    static const fe25519 g_121665 = { 0xDB41, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t z[32];
    fe25519 a, b, c, d, e, f, x;

    memcpy(z, scalar, 32U);
    z[0]  &= 248U;
    z[31] &= 127U;
    z[31] |= 64U;

    fe_unpack(x, peer_pub);
    for (int i = 0; i < 16; i++) {
        a[i] = 0;
        b[i] = x[i];
        c[i] = 0;
        d[i] = 0;
    }
    a[0] = 1;
    d[0] = 1;

    for (int i = 254; i >= 0; i--) {
        int r = (int)((z[i >> 3] >> (i & 7)) & 1U);
        fe_cswap(a, b, r);
        fe_cswap(c, d, r);
        fe_add(e, a, c);
        fe_sub(a, a, c);
        fe_add(c, b, d);
        fe_sub(b, b, d);
        fe_sq(d, e);
        fe_sq(f, a);
        fe_mul(a, c, a);
        fe_mul(c, b, e);
        fe_add(e, a, c);
        fe_sub(a, a, c);
        fe_sq(b, a);
        fe_sub(c, d, f);
        fe_mul(a, c, g_121665);
        fe_add(a, a, d);
        fe_mul(c, c, a);
        fe_mul(a, d, f);
        fe_mul(d, b, x);
        fe_sq(b, e);
        fe_cswap(a, b, r);
        fe_cswap(c, d, r);
    }

    fe_inv(c, c);
    fe_mul(a, a, c);
    fe_pack(shared, a);
    lapse_memzero(z, sizeof(z));
}

void lapse_x25519_pubkey(uint8_t pub[32], const uint8_t scalar[32])
{
    uint8_t basepoint[32];
    memset(basepoint, 0, sizeof(basepoint));
    basepoint[0] = 9U;
    lapse_x25519(pub, scalar, basepoint);
}

/* ---------------- KDF & SAS Formatting ---------------- */

static void format_sas(const uint8_t sas_hash[8], char digits[7], char words[64])
{
    uint32_t v0 = lapse_load_le32(&sas_hash[0]);
    uint32_t num = v0 % 1000000UL;
    for (int i = 5; i >= 0; i--) {
        digits[i] = (char)('0' + (num % 10UL));
        num /= 10UL;
    }
    digits[6] = '\0';

    uint32_t v1 = lapse_load_le32(&sas_hash[4]);
    size_t pos = 0;
    for (int w = 0; w < 4; w++) {
        const char *word = g_lapse_sas_words[(v1 >> (w * 6)) & 63U];
        if (w > 0 && pos < 62U) {
            words[pos++] = '-';
        }
        while (*word != '\0' && pos < 63U) {
            words[pos++] = *word++;
        }
    }
    words[pos] = '\0';
}

static void kdf_expand(
    const uint8_t prk[32],
    const char *label,
    const uint8_t *ctx_data,
    size_t ctx_len,
    uint8_t *out,
    size_t outlen)
{
    lapse_blake2s_ctx_t b;
    lapse_blake2s_init(&b, outlen, prk, 32U);
    lapse_blake2s_update(&b, (const uint8_t *)label, strlen(label));
    if (ctx_data != NULL && ctx_len > 0U) {
        lapse_blake2s_update(&b, ctx_data, ctx_len);
    }
    lapse_blake2s_final(&b, out);
}

void lapse_kdf_passphrase(const char *passphrase, size_t pass_len, uint8_t out_psk[32])
{
    static const uint8_t salt[15] = "LAPSE-PSK-V1.0";
    uint8_t state[32];
    lapse_blake2s_ctx_t ctx;

    lapse_blake2s_init(&ctx, 32U, salt, sizeof(salt));
    if (passphrase != NULL && pass_len > 0U) {
        lapse_blake2s_update(&ctx, (const uint8_t *)passphrase, pass_len);
    }
    lapse_blake2s_final(&ctx, state);

    for (uint32_t r = 0; r < 4096U; r++) {
        uint8_t ctr[4];
        lapse_store_le32(ctr, r);
        lapse_blake2s_init(&ctx, 32U, state, 32U);
        lapse_blake2s_update(&ctx, ctr, 4U);
        if (passphrase != NULL && pass_len > 0U) {
            lapse_blake2s_update(&ctx, (const uint8_t *)passphrase, pass_len);
        }
        lapse_blake2s_final(&ctx, state);
    }
    memcpy(out_psk, state, 32U);
    lapse_memzero(state, sizeof(state));
}

void lapse_derive_session_keys(
    const uint8_t shared[32],
    const uint8_t caller_pub[32],
    const uint8_t callee_pub[32],
    uint8_t is_callee,
    lapse_keys_t *out)
{
    uint8_t transcript[64];
    uint8_t prk[32];
    uint8_t k_c2r_enc[32], k_r2c_enc[32];
    uint8_t k_c2r_mac[32], k_r2c_mac[32];
    uint8_t conf_c2r[8],   conf_r2c[8];
    uint8_t sas_hash[8];

    memcpy(&transcript[0],  caller_pub, 32U);
    memcpy(&transcript[32], callee_pub, 32U);

    kdf_expand(shared, "LAPSE-PRK-V1", transcript, sizeof(transcript), prk, 32U);
    kdf_expand(prk, "C2R-ENC", transcript, sizeof(transcript), k_c2r_enc, 32U);
    kdf_expand(prk, "R2C-ENC", transcript, sizeof(transcript), k_r2c_enc, 32U);
    kdf_expand(prk, "C2R-MAC", transcript, sizeof(transcript), k_c2r_mac, 32U);
    kdf_expand(prk, "R2C-MAC", transcript, sizeof(transcript), k_r2c_mac, 32U);
    kdf_expand(prk, "C2R-CFM", transcript, sizeof(transcript), conf_c2r, 8U);
    kdf_expand(prk, "R2C-CFM", transcript, sizeof(transcript), conf_r2c, 8U);
    kdf_expand(prk, "SAS-V1",  transcript, sizeof(transcript), sas_hash, 8U);

    if (!is_callee) {
        memcpy(out->tx_enc_key, k_c2r_enc, 32U);
        memcpy(out->rx_enc_key, k_r2c_enc, 32U);
        memcpy(out->tx_mac_key, k_c2r_mac, 32U);
        memcpy(out->rx_mac_key, k_r2c_mac, 32U);
        memcpy(out->confirm_tx, conf_c2r,  8U);
        memcpy(out->confirm_rx, conf_r2c,  8U);
    } else {
        memcpy(out->tx_enc_key, k_r2c_enc, 32U);
        memcpy(out->rx_enc_key, k_c2r_enc, 32U);
        memcpy(out->tx_mac_key, k_r2c_mac, 32U);
        memcpy(out->rx_mac_key, k_c2r_mac, 32U);
        memcpy(out->confirm_tx, conf_r2c,  8U);
        memcpy(out->confirm_rx, conf_c2r,  8U);
    }

    format_sas(sas_hash, out->sas_digits, out->sas_words);

    lapse_memzero(prk, sizeof(prk));
    lapse_memzero(k_c2r_enc, sizeof(k_c2r_enc));
    lapse_memzero(k_r2c_enc, sizeof(k_r2c_enc));
    lapse_memzero(k_c2r_mac, sizeof(k_c2r_mac));
    lapse_memzero(k_r2c_mac, sizeof(k_r2c_mac));
}

void lapse_derive_psk_keys(
    const uint8_t psk[32],
    const uint8_t salt[8],
    uint8_t is_callee,
    uint8_t symmetric,
    lapse_keys_t *out)
{
    uint8_t prk[32];
    uint8_t sas_hash[8];

    kdf_expand(psk, "LAPSE-PSK-SESS-V1", salt, 8U, prk, 32U);
    kdf_expand(prk, "PSK-SAS-V1", salt, 8U, sas_hash, 8U);

    if (symmetric) {
        kdf_expand(prk, "SYM-ENC", salt, 8U, out->tx_enc_key, 32U);
        memcpy(out->rx_enc_key, out->tx_enc_key, 32U);
        kdf_expand(prk, "SYM-MAC", salt, 8U, out->tx_mac_key, 32U);
        memcpy(out->rx_mac_key, out->tx_mac_key, 32U);
        kdf_expand(prk, "SYM-CFM", salt, 8U, out->confirm_tx, 8U);
        memcpy(out->confirm_rx, out->confirm_tx, 8U);
    } else {
        uint8_t k_c2r_enc[32], k_r2c_enc[32];
        uint8_t k_c2r_mac[32], k_r2c_mac[32];
        uint8_t conf_c2r[8],   conf_r2c[8];
        kdf_expand(prk, "C2R-ENC", salt, 8U, k_c2r_enc, 32U);
        kdf_expand(prk, "R2C-ENC", salt, 8U, k_r2c_enc, 32U);
        kdf_expand(prk, "C2R-MAC", salt, 8U, k_c2r_mac, 32U);
        kdf_expand(prk, "R2C-MAC", salt, 8U, k_r2c_mac, 32U);
        kdf_expand(prk, "C2R-CFM", salt, 8U, conf_c2r, 8U);
        kdf_expand(prk, "R2C-CFM", salt, 8U, conf_r2c, 8U);
        if (!is_callee) {
            memcpy(out->tx_enc_key, k_c2r_enc, 32U);
            memcpy(out->rx_enc_key, k_r2c_enc, 32U);
            memcpy(out->tx_mac_key, k_c2r_mac, 32U);
            memcpy(out->rx_mac_key, k_r2c_mac, 32U);
            memcpy(out->confirm_tx, conf_c2r,  8U);
            memcpy(out->confirm_rx, conf_r2c,  8U);
        } else {
            memcpy(out->tx_enc_key, k_r2c_enc, 32U);
            memcpy(out->rx_enc_key, k_c2r_enc, 32U);
            memcpy(out->tx_mac_key, k_r2c_mac, 32U);
            memcpy(out->rx_mac_key, k_c2r_mac, 32U);
            memcpy(out->confirm_tx, conf_r2c,  8U);
            memcpy(out->confirm_rx, conf_c2r,  8U);
        }
        lapse_memzero(k_c2r_enc, sizeof(k_c2r_enc));
        lapse_memzero(k_r2c_enc, sizeof(k_r2c_enc));
        lapse_memzero(k_c2r_mac, sizeof(k_c2r_mac));
        lapse_memzero(k_r2c_mac, sizeof(k_r2c_mac));
    }

    format_sas(sas_hash, out->sas_digits, out->sas_words);
    lapse_memzero(prk, sizeof(prk));
}
