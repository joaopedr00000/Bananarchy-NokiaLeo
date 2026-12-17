/*
 * liblapse - Forward Error Correction (LAPSE v2.1 K=7 WAVA TBCC, CRC-8-CCITT & Legacy RS Helpers)
 * Implements K=7 tail-biting convolutional coding plus shortened RS(34, 26) / RS(17, 11)
 * helpers using static ROM tables and zero malloc.
 */

#include "lapse_fec.h"
#include <string.h>

/* GF(2^8) antilog table (primitive poly x^8 + x^4 + x^3 + x^2 + 1 = 0x11D) */
static const uint8_t g_gf_exp[512] = {
      1,   2,   4,   8,  16,  32,  64, 128,  29,  58, 116, 232, 205, 135,  19,  38,
     76, 152,  45,  90, 180, 117, 234, 201, 143,   3,   6,  12,  24,  48,  96, 192,
    157,  39,  78, 156,  37,  74, 148,  53, 106, 212, 181, 119, 238, 193, 159,  35,
     70, 140,   5,  10,  20,  40,  80, 160,  93, 186, 105, 210, 185, 111, 222, 161,
     95, 190,  97, 194, 153,  47,  94, 188, 101, 202, 137,  15,  30,  60, 120, 240,
    253, 231, 211, 187, 107, 214, 177, 127, 254, 225, 223, 163,  91, 182, 113, 226,
    217, 175,  67, 134,  17,  34,  68, 136,  13,  26,  52, 104, 208, 189, 103, 206,
    129,  31,  62, 124, 248, 237, 199, 147,  59, 118, 236, 197, 151,  51, 102, 204,
    133,  23,  46,  92, 184, 109, 218, 169,  79, 158,  33,  66, 132,  21,  42,  84,
    168,  77, 154,  41,  82, 164,  85, 170,  73, 146,  57, 114, 228, 213, 183, 115,
    230, 209, 191,  99, 198, 145,  63, 126, 252, 229, 215, 179, 123, 246, 241, 255,
    227, 219, 171,  75, 150,  49,  98, 196, 149,  55, 110, 220, 165,  87, 174,  65,
    130,  25,  50, 100, 200, 141,   7,  14,  28,  56, 112, 224, 221, 167,  83, 166,
     81, 162,  89, 178, 121, 242, 249, 239, 195, 155,  43,  86, 172,  69, 138,   9,
     18,  36,  72, 144,  61, 122, 244, 245, 247, 243, 251, 235, 203, 139,  11,  22,
     44,  88, 176, 125, 250, 233, 207, 131,  27,  54, 108, 216, 173,  71, 142,   1,
      2,   4,   8,  16,  32,  64, 128,  29,  58, 116, 232, 205, 135,  19,  38,  76,
    152,  45,  90, 180, 117, 234, 201, 143,   3,   6,  12,  24,  48,  96, 192, 157,
     39,  78, 156,  37,  74, 148,  53, 106, 212, 181, 119, 238, 193, 159,  35,  70,
    140,   5,  10,  20,  40,  80, 160,  93, 186, 105, 210, 185, 111, 222, 161,  95,
    190,  97, 194, 153,  47,  94, 188, 101, 202, 137,  15,  30,  60, 120, 240, 253,
    231, 211, 187, 107, 214, 177, 127, 254, 225, 223, 163,  91, 182, 113, 226, 217,
    175,  67, 134,  17,  34,  68, 136,  13,  26,  52, 104, 208, 189, 103, 206, 129,
     31,  62, 124, 248, 237, 199, 147,  59, 118, 236, 197, 151,  51, 102, 204, 133,
     23,  46,  92, 184, 109, 218, 169,  79, 158,  33,  66, 132,  21,  42,  84, 168,
     77, 154,  41,  82, 164,  85, 170,  73, 146,  57, 114, 228, 213, 183, 115, 230,
    209, 191,  99, 198, 145,  63, 126, 252, 229, 215, 179, 123, 246, 241, 255, 227,
    219, 171,  75, 150,  49,  98, 196, 149,  55, 110, 220, 165,  87, 174,  65, 130,
     25,  50, 100, 200, 141,   7,  14,  28,  56, 112, 224, 221, 167,  83, 166,  81,
    162,  89, 178, 121, 242, 249, 239, 195, 155,  43,  86, 172,  69, 138,   9,  18,
     36,  72, 144,  61, 122, 244, 245, 247, 243, 251, 235, 203, 139,  11,  22,  44,
     88, 176, 125, 250, 233, 207, 131,  27,  54, 108, 216, 173,  71, 142,   1,   2
};

/* GF(2^8) log table */
static const uint8_t g_gf_log[256] = {
      0,   0,   1,  25,   2,  50,  26, 198,   3, 223,  51, 238,  27, 104, 199,  75,
      4, 100, 224,  14,  52, 141, 239, 129,  28, 193, 105, 248, 200,   8,  76, 113,
      5, 138, 101,  47, 225,  36,  15,  33,  53, 147, 142, 218, 240,  18, 130,  69,
     29, 181, 194, 125, 106,  39, 249, 185, 201, 154,   9, 120,  77, 228, 114, 166,
      6, 191, 139,  98, 102, 221,  48, 253, 226, 152,  37, 179,  16, 145,  34, 136,
     54, 208, 148, 206, 143, 150, 219, 189, 241, 210,  19,  92, 131,  56,  70,  64,
     30,  66, 182, 163, 195,  72, 126, 110, 107,  58,  40,  84, 250, 133, 186,  61,
    202,  94, 155, 159,  10,  21, 121,  43,  78, 212, 229, 172, 115, 243, 167,  87,
      7, 112, 192, 247, 140, 128,  99,  13, 103,  74, 222, 237,  49, 197, 254,  24,
    227, 165, 153, 119,  38, 184, 180, 124,  17,  68, 146, 217,  35,  32, 137,  46,
     55,  63, 209,  91, 149, 188, 207, 205, 144, 135, 151, 178, 220, 252, 190,  97,
    242,  86, 211, 171,  20,  42,  93, 158, 132,  60,  57,  83,  71, 109,  65, 162,
     31,  45,  67, 216, 183, 123, 164, 118, 196,  23,  73, 236, 127,  12, 111, 246,
    108, 161,  59,  82,  41, 157,  85, 170, 251,  96, 134, 177, 187, 204,  62,  90,
    203,  89,  95, 176, 156, 169, 160,  81,  11, 245,  22, 235, 122, 117,  44, 215,
     79, 174, 213, 233, 230, 231, 173, 232, 116, 214, 244, 234, 168,  80,  88, 175
};

/* Generator polynomials g(x) = prod_{i=1}^{2t} (x - alpha^i), highest-degree first */
static const uint8_t g_rs34_gen[9]  = { 1, 227, 44, 178, 71, 172, 8, 224, 37 };
static const uint8_t g_rs17_gen[7]  = { 1, 126,  4, 158, 58,  49, 117 };

static inline uint8_t gf_mul(uint8_t a, uint8_t b)
{
    if (a == 0U || b == 0U) return 0U;
    return g_gf_exp[(uint16_t)g_gf_log[a] + (uint16_t)g_gf_log[b]];
}

static inline uint8_t gf_div(uint8_t a, uint8_t b)
{
    if (a == 0U) return 0U;
    return g_gf_exp[(uint16_t)g_gf_log[a] + 255U - (uint16_t)g_gf_log[b]];
}

static void rs_encode_generic(
    const uint8_t *msg,
    uint8_t *cw,
    uint8_t k,
    uint8_t nsym,
    const uint8_t *gen)
{
    uint8_t reg[LAPSE_RS_G2_PARITY];
    memset(reg, 0, nsym);

    for (uint8_t i = 0; i < k; i++) {
        uint8_t fb = (uint8_t)(msg[i] ^ reg[0]);
        for (uint8_t j = 0; j < (uint8_t)(nsym - 1U); j++) {
            reg[j] = (uint8_t)(reg[j + 1U] ^ gf_mul(fb, gen[j + 1U]));
        }
        reg[nsym - 1U] = gf_mul(fb, gen[nsym]);
    }

    memcpy(cw, msg, k);
    memcpy(cw + k, reg, nsym);
}

static int rs_decode_generic(uint8_t *cw, uint8_t n, uint8_t nsym)
{
    uint8_t t = (uint8_t)(nsym >> 1);
    uint8_t S[LAPSE_RS_G2_PARITY];
    uint8_t any_err = 0U;

    /* 1. Compute syndromes S[j] = R(alpha^(j+1)) via Horner's rule */
    for (uint8_t j = 0; j < nsym; j++) {
        uint8_t a = g_gf_exp[j + 1U];
        uint8_t s = 0U;
        for (uint8_t p = 0; p < n; p++) {
            s = (uint8_t)(gf_mul(s, a) ^ cw[p]);
        }
        S[j] = s;
        any_err |= s;
    }
    if (any_err == 0U) {
        return 0;
    }

    /* 2. Berlekamp-Massey to find error locator polynomial Lambda(x) */
    uint8_t C[LAPSE_RS_G2_PARITY + 1U];
    uint8_t B[LAPSE_RS_G2_PARITY + 1U];
    uint8_t T[LAPSE_RS_G2_PARITY + 1U];
    memset(C, 0, sizeof(C));
    memset(B, 0, sizeof(B));
    C[0] = 1U;
    B[0] = 1U;
    uint8_t L = 0U;
    uint8_t m = 1U;
    uint8_t b = 1U;

    for (uint8_t r = 0; r < nsym; r++) {
        uint8_t d = S[r];
        for (uint8_t i = 1; i <= L; i++) {
            d ^= gf_mul(C[i], S[r - i]);
        }
        if (d == 0U) {
            m++;
        } else {
            memcpy(T, C, sizeof(T));
            uint8_t coef = gf_div(d, b);
            for (uint8_t i = m; i <= nsym; i++) {
                C[i] ^= gf_mul(coef, B[i - m]);
            }
            if ((uint8_t)(2U * L) <= r) {
                L = (uint8_t)(r + 1U - L);
                memcpy(B, T, sizeof(B));
                b = d;
                m = 1U;
            } else {
                m++;
            }
        }
    }

    if (L == 0U || L > t) {
        return -1;
    }

    /* 3. Chien search over codeword positions p = 0..n-1 (power x^(n-1-p)) */
    uint8_t err_pos[LAPSE_RS_G2_T];
    uint8_t err_xinv[LAPSE_RS_G2_T];
    uint8_t n_found = 0U;

    for (uint8_t p = 0; p < n; p++) {
        uint8_t deg = (uint8_t)(n - 1U - p);
        uint8_t xinv = (deg == 0U) ? 1U : g_gf_exp[255U - deg];
        uint8_t val = C[0];
        uint8_t xpow = xinv;
        for (uint8_t i = 1; i <= L; i++) {
            val ^= gf_mul(C[i], xpow);
            xpow = gf_mul(xpow, xinv);
        }
        if (val == 0U) {
            if (n_found >= t) {
                return -1;
            }
            err_pos[n_found] = p;
            err_xinv[n_found] = xinv;
            n_found++;
        }
    }

    if (n_found != L) {
        return -1;
    }

    /* 4. Forney algorithm: Omega(x) = S(x) * Lambda(x) mod x^(2t) */
    uint8_t omega[LAPSE_RS_G2_PARITY];
    for (uint8_t i = 0; i < nsym; i++) {
        uint8_t sum = 0U;
        for (uint8_t j = 0; j <= i && j <= L; j++) {
            sum ^= gf_mul(C[j], S[i - j]);
        }
        omega[i] = sum;
    }

    uint8_t backup[LAPSE_RS_G2_N];
    memcpy(backup, cw, n);

    for (uint8_t k = 0; k < L; k++) {
        uint8_t xinv = err_xinv[k];
        /* Evaluate Omega(xinv) */
        uint8_t num = 0U;
        uint8_t xpow = 1U;
        for (uint8_t i = 0; i < nsym; i++) {
            num ^= gf_mul(omega[i], xpow);
            xpow = gf_mul(xpow, xinv);
        }
        /* Evaluate formal derivative Lambda'(xinv): odd indices i = 1, 3, ... */
        uint8_t den = 0U;
        uint8_t x2 = gf_mul(xinv, xinv);
        xpow = 1U;
        for (uint8_t i = 1; i <= L; i = (uint8_t)(i + 2U)) {
            den ^= gf_mul(C[i], xpow);
            xpow = gf_mul(xpow, x2);
        }
        if (den == 0U) {
            memcpy(cw, backup, n);
            return -1;
        }
        /* For narrow-sense b = 1: e_k = Omega(X_k^-1) / Lambda'(X_k^-1) */
        uint8_t mag = gf_div(num, den);
        cw[err_pos[k]] ^= mag;
    }

    /* 5. Re-verify all syndromes are strictly zero */
    for (uint8_t j = 0; j < nsym; j++) {
        uint8_t a = g_gf_exp[j + 1U];
        uint8_t s = 0U;
        for (uint8_t p = 0; p < n; p++) {
            s = (uint8_t)(gf_mul(s, a) ^ cw[p]);
        }
        if (s != 0U) {
            memcpy(cw, backup, n);
            return -1;
        }
    }

    return (int)L;
}

void lapse_rs34_26_encode(const uint8_t msg[LAPSE_RS_G2_K], uint8_t cw[LAPSE_RS_G2_N])
{
    rs_encode_generic(msg, cw, LAPSE_RS_G2_K, LAPSE_RS_G2_PARITY, g_rs34_gen);
}

void lapse_rs17_11_encode(const uint8_t msg[LAPSE_RS_G1_K], uint8_t cw[LAPSE_RS_G1_N])
{
    rs_encode_generic(msg, cw, LAPSE_RS_G1_K, LAPSE_RS_G1_PARITY, g_rs17_gen);
}

int lapse_rs34_26_decode(uint8_t cw[LAPSE_RS_G2_N])
{
    return rs_decode_generic(cw, LAPSE_RS_G2_N, LAPSE_RS_G2_PARITY);
}

int lapse_rs17_11_decode(uint8_t cw[LAPSE_RS_G1_N])
{
    return rs_decode_generic(cw, LAPSE_RS_G1_N, LAPSE_RS_G1_PARITY);
}

/* ---------------- Gear 2P: CRC-16-CCITT & K=7 Rate-2/3 Soft-Decision Viterbi ---------------- */

uint16_t lapse_crc16_ccitt_bits(const uint8_t *buf, uint16_t n_bits)
{
    uint16_t crc = 0xFFFFU;
    for (uint16_t i = 0U; i < n_bits; i++) {
        uint16_t bit = (uint16_t)((buf[i >> 3] >> (i & 7U)) & 1U);
        uint16_t msb = (uint16_t)((crc >> 15) & 1U);
        crc = (uint16_t)(crc << 1);
        if ((msb ^ bit) != 0U) {
            crc ^= 0x1021U;
        }
    }
    return crc;
}

static inline uint8_t parity7_u8(uint8_t x)
{
    x ^= (uint8_t)(x >> 4);
    x ^= (uint8_t)(x >> 2);
    x ^= (uint8_t)(x >> 1);
    return (uint8_t)(x & 1U);
}

void lapse_viterbi_k7_encode_r23(
    const uint8_t *info_bytes,
    uint16_t n_info_bits,
    uint8_t *coded_bytes,
    uint16_t max_coded_bits)
{
    uint16_t out_bytes = (uint16_t)((max_coded_bits + 7U) >> 3);
    memset(coded_bytes, 0, out_bytes);

    uint16_t n_steps = (uint16_t)(n_info_bits + 6U);
    uint8_t  state = 0U;
    uint16_t out_pos = 0U;

    for (uint16_t t = 0U; t < n_steps; t++) {
        uint8_t bit = (t < n_info_bits)
                      ? (uint8_t)((info_bytes[t >> 3] >> (t & 7U)) & 1U)
                      : 0U;
        uint8_t reg = (uint8_t)(((uint16_t)state << 1) | (uint16_t)bit);
        uint8_t c0  = parity7_u8((uint8_t)(reg & 0x5BU)); /* 0133 octal */
        uint8_t c1  = parity7_u8((uint8_t)(reg & 0x79U)); /* 0171 octal */
        state = (uint8_t)(reg & 0x3FU);

        if (out_pos < max_coded_bits) {
            if (c0) coded_bytes[out_pos >> 3] |= (uint8_t)(1U << (out_pos & 7U));
            out_pos++;
        }
        /* Rate-2/3 puncturing mask [1, 1, 1, 0]: emit c1 on even trellis steps */
        if (((t & 1U) == 0U) && (out_pos < max_coded_bits)) {
            if (c1) coded_bytes[out_pos >> 3] |= (uint8_t)(1U << (out_pos & 7U));
            out_pos++;
        }
    }
}

#define VITERBI_K7_MAX_STEPS 420U

void lapse_viterbi_k7_decode_r23(
    const int8_t *llrs_q7,
    uint16_t n_coded_bits,
    uint8_t *info_bytes_out,
    uint16_t n_info_bits)
{
    uint16_t out_bytes = (uint16_t)((n_info_bits + 7U) >> 3);
    memset(info_bytes_out, 0, out_bytes);

    uint16_t n_steps = (uint16_t)(n_info_bits + 6U);
    if (n_steps > VITERBI_K7_MAX_STEPS) {
        return;
    }

    /* Precompute 128-entry branch parity sign LUTs in small stack arrays */
    int8_t p0_sgn[128];
    int8_t p1_sgn[128];
    for (uint8_t reg = 0U; reg < 128U; reg++) {
        p0_sgn[reg] = parity7_u8((uint8_t)(reg & 0x5BU)) ? (int8_t)1 : (int8_t)-1;
        p1_sgn[reg] = parity7_u8((uint8_t)(reg & 0x79U)) ? (int8_t)1 : (int8_t)-1;
    }

    int32_t  pm[64];
    int32_t  npm[64];
    uint64_t tb[VITERBI_K7_MAX_STEPS]; /* 1 survivor bit per state (3,360 B stack, 0 B static RAM) */

    pm[0] = 0;
    for (uint8_t s = 1U; s < 64U; s++) {
        pm[s] = -1000000000;
    }

    uint16_t in_pos = 0U;
    for (uint16_t t = 0U; t < n_steps; t++) {
        int32_t l0 = (in_pos < n_coded_bits) ? (int32_t)llrs_q7[in_pos++] : 0;
        int32_t l1 = (((t & 1U) == 0U) && (in_pos < n_coded_bits))
                     ? (int32_t)llrs_q7[in_pos++] : 0;

        uint64_t row = 0ULL;
        for (uint8_t sn = 0U; sn < 64U; sn++) {
            uint8_t s0   = (uint8_t)(sn >> 1);
            uint8_t s1   = (uint8_t)(s0 | 32U);
            uint8_t reg0 = sn;
            uint8_t reg1 = (uint8_t)(sn | 64U);

            int32_t m0 = pm[s0] + (int32_t)p0_sgn[reg0] * l0 + (int32_t)p1_sgn[reg0] * l1;
            int32_t m1 = pm[s1] + (int32_t)p0_sgn[reg1] * l0 + (int32_t)p1_sgn[reg1] * l1;

            if (m1 > m0) {
                npm[sn] = m1;
                row |= (1ULL << sn);
            } else {
                npm[sn] = m0;
            }
        }
        tb[t] = row;
        memcpy(pm, npm, sizeof(pm));
    }

    /* Terminated traceback from state 0 */
    uint8_t s = 0U;
    for (int t = (int)n_steps - 1; t >= 0; t--) {
        uint8_t bit = (uint8_t)(s & 1U);
        if ((uint16_t)t < n_info_bits && bit != 0U) {
            info_bytes_out[(uint16_t)t >> 3] |= (uint8_t)(1U << ((uint16_t)t & 7U));
        }
        uint8_t prev_msb = (uint8_t)((tb[t] >> s) & 1ULL);
        s = (uint8_t)((s >> 1) | (prev_msb << 5));
    }
}

/* ---------------- LAPSE v2.1: CRC-8-CCITT & Tail-Biting K=7 Rate-1/3 Mother Code ---------------- */

uint8_t lapse_crc8_ccitt(const uint8_t *buf, size_t len)
{
    uint8_t crc = 0xFFU;
    for (size_t i = 0U; i < len; i++) {
        crc ^= buf[i];
        for (uint8_t b = 0U; b < 8U; b++) {
            crc = (crc & 0x80U) ? (uint8_t)((crc << 1) ^ 0x07U) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

void lapse_tbcc_k7_encode(
    const uint8_t *info_bytes,
    uint16_t n_info_bits,
    uint8_t *coded_bytes,
    uint16_t n_coded_bits)
{
    uint16_t out_bytes = (uint16_t)((n_coded_bits + 7U) >> 3);
    memset(coded_bytes, 0, out_bytes);
    if (n_info_bits < 6U || n_info_bits > LAPSE_TBCC_MAX_INFO_BITS ||
        n_coded_bits < n_info_bits || n_coded_bits > (uint16_t)(3U * n_info_bits)) {
        return;
    }

    uint8_t c[3][LAPSE_TBCC_MAX_INFO_BITS];

    /* Tail-biting start state = last 6 info bits shifted MSB-first */
    uint8_t state = 0U;
    for (uint16_t k = (uint16_t)(n_info_bits - 6U); k < n_info_bits; k++) {
        uint8_t bit = (uint8_t)((info_bytes[k >> 3] >> (k & 7U)) & 1U);
        state = (uint8_t)(((state << 1) | bit) & 0x3FU);
    }

    for (uint16_t t = 0U; t < n_info_bits; t++) {
        uint8_t bit = (uint8_t)((info_bytes[t >> 3] >> (t & 7U)) & 1U);
        uint8_t reg = (uint8_t)(((uint16_t)state << 1) | (uint16_t)bit);
        c[0][t] = parity7_u8((uint8_t)(reg & 0x5BU)); /* 0133 octal */
        c[1][t] = parity7_u8((uint8_t)(reg & 0x79U)); /* 0171 octal */
        c[2][t] = parity7_u8((uint8_t)(reg & 0x75U)); /* 0165 octal */
        state = (uint8_t)(reg & 0x3FU);
    }

    /* Coprime-stride (37) + reverse-k branch-1 rate matching for unequal-error-protection SFIM-4 / DF-SFIM-5 */
    uint16_t out_pos = 0U;
    for (uint8_t br = 0U; br < 3U && out_pos < n_coded_bits; br++) {
        for (uint16_t k = 0U; k < n_info_bits && out_pos < n_coded_bits; k++) {
            uint16_t kk = (br == 1U) ? (uint16_t)(n_info_bits - 1U - k) : k;
            uint16_t t  = (uint16_t)(((uint32_t)kk * 37U) % (uint32_t)n_info_bits);
            if (c[br][t] != 0U) {
                coded_bytes[out_pos >> 3] |= (uint8_t)(1U << (out_pos & 7U));
            }
            out_pos++;
        }
    }
}

uint16_t lapse_tbcc_k7_decode(
    const int8_t *llrs_q7,
    uint16_t n_coded_bits,
    uint8_t *info_bytes_out,
    uint16_t n_info_bits)
{
    uint16_t out_bytes = (uint16_t)((n_info_bits + 7U) >> 3);
    memset(info_bytes_out, 0, out_bytes);
    if (n_info_bits < 6U || n_info_bits > LAPSE_TBCC_MAX_INFO_BITS ||
        n_coded_bits < n_info_bits || n_coded_bits > (uint16_t)(3U * n_info_bits)) {
        return n_coded_bits;
    }

    int16_t l[3][LAPSE_TBCC_MAX_INFO_BITS];
    memset(l, 0, sizeof(l));

    uint16_t in_pos = 0U;
    for (uint8_t br = 0U; br < 3U && in_pos < n_coded_bits; br++) {
        for (uint16_t k = 0U; k < n_info_bits && in_pos < n_coded_bits; k++) {
            uint16_t kk = (br == 1U) ? (uint16_t)(n_info_bits - 1U - k) : k;
            uint16_t t  = (uint16_t)(((uint32_t)kk * 37U) % (uint32_t)n_info_bits);
            l[br][t] = (int16_t)(l[br][t] + (int16_t)llrs_q7[in_pos++]);
        }
    }

    int8_t p0_sgn[128];
    int8_t p1_sgn[128];
    int8_t p2_sgn[128];
    for (uint8_t reg = 0U; reg < 128U; reg++) {
        p0_sgn[reg] = parity7_u8((uint8_t)(reg & 0x5BU)) ? (int8_t)1 : (int8_t)-1;
        p1_sgn[reg] = parity7_u8((uint8_t)(reg & 0x79U)) ? (int8_t)1 : (int8_t)-1;
        p2_sgn[reg] = parity7_u8((uint8_t)(reg & 0x75U)) ? (int8_t)1 : (int8_t)-1;
    }

    int32_t  pm[64];
    int32_t  npm[64];
    int32_t  pm_start[64];
    uint64_t tb[LAPSE_TBCC_MAX_INFO_BITS];
    memset(pm, 0, sizeof(pm));

    /* 4-Pass WAVA Circular Tail-Biting Viterbi (early exit on closed Pass 2 path) */
    uint8_t chosen_end = 0U;
    for (uint8_t pass = 0U; pass < 4U; pass++) {
        memcpy(pm_start, pm, sizeof(pm));
        for (uint16_t t = 0U; t < n_info_bits; t++) {
            int32_t a0 = (int32_t)l[0][t];
            int32_t a1 = (int32_t)l[1][t];
            int32_t a2 = (int32_t)l[2][t];
            uint64_t row = 0ULL;

            for (uint8_t sn = 0U; sn < 64U; sn++) {
                uint8_t s0   = (uint8_t)(sn >> 1);
                uint8_t s1   = (uint8_t)(s0 | 32U);
                uint8_t reg0 = sn;
                uint8_t reg1 = (uint8_t)(sn | 64U);

                int32_t m0 = pm[s0] + (int32_t)p0_sgn[reg0] * a0 +
                                      (int32_t)p1_sgn[reg0] * a1 +
                                      (int32_t)p2_sgn[reg0] * a2;
                int32_t m1 = pm[s1] + (int32_t)p0_sgn[reg1] * a0 +
                                      (int32_t)p1_sgn[reg1] * a1 +
                                      (int32_t)p2_sgn[reg1] * a2;
                if (m1 > m0) {
                    npm[sn] = m1;
                    row |= (1ULL << sn);
                } else {
                    npm[sn] = m0;
                }
            }
            if (pass >= 1U) {
                tb[t] = row;
            }
            memcpy(pm, npm, sizeof(pm));
        }

        int32_t ref = pm[0];
        for (uint8_t s = 0U; s < 64U; s++) {
            pm[s] -= ref;
            pm_start[s] -= ref;
        }

        if (pass >= 1U) {
            uint8_t best_s = 0U;
            int32_t best_pm = pm[0];
            for (uint8_t s = 1U; s < 64U; s++) {
                if (pm[s] > best_pm) {
                    best_pm = pm[s];
                    best_s = s;
                }
            }
            uint8_t cs = best_s;
            for (int t = (int)n_info_bits - 1; t >= 0; t--) {
                uint8_t prev_msb = (uint8_t)((tb[t] >> cs) & 1ULL);
                cs = (uint8_t)((cs >> 1) | (prev_msb << 5));
            }
            if (cs == best_s) {
                chosen_end = best_s;
                break;
            }
            if (pass == 3U) {
                int found_closed = 0;
                int32_t best_gain = 0;
                for (uint8_t s = 0U; s < 64U; s++) {
                    uint8_t c2 = s;
                    for (int t = (int)n_info_bits - 1; t >= 0; t--) {
                        uint8_t prev_msb = (uint8_t)((tb[t] >> c2) & 1ULL);
                        c2 = (uint8_t)((c2 >> 1) | (prev_msb << 5));
                    }
                    if (c2 == s) {
                        int32_t gain = pm[s] - pm_start[s];
                        if (!found_closed || gain > best_gain) {
                            best_gain = gain;
                            chosen_end = s;
                            found_closed = 1;
                        }
                    }
                }
                if (!found_closed) {
                    chosen_end = best_s;
                }
            }
        }
    }

    uint8_t cur_s = chosen_end;
    for (int t = (int)n_info_bits - 1; t >= 0; t--) {
        uint8_t bit = (uint8_t)(cur_s & 1U);
        if (bit != 0U) {
            info_bytes_out[(uint16_t)t >> 3] |= (uint8_t)(1U << ((uint16_t)t & 7U));
        }
        uint8_t prev_msb = (uint8_t)((tb[t] >> cur_s) & 1ULL);
        cur_s = (uint8_t)((cur_s >> 1) | (prev_msb << 5));
    }

    /* Re-encode decoded info bits and count hard-decision coded bit disagreements */
    uint8_t recoded[72];
    lapse_tbcc_k7_encode(info_bytes_out, n_info_bits, recoded, n_coded_bits);
    uint16_t raw_err = 0U;
    for (uint16_t i = 0U; i < n_coded_bits; i++) {
        if (llrs_q7[i] == 0) {
            continue;
        }
        uint8_t rx_b = (llrs_q7[i] > 0) ? 1U : 0U;
        uint8_t re_b = (uint8_t)((recoded[i >> 3] >> (i & 7U)) & 1U);
        if (rx_b != re_b) {
            raw_err++;
        }
    }
    return raw_err;
}
