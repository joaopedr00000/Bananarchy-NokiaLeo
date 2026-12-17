/*
 * liblapse - Forward Error Correction (LAPSE v2.1 Unified K=7 Tail-Biting Convolutional Code & Legacy RS/Block Helpers)
 *   - Primary OTA FEC: K=7 (64-state) WAVA TBCC + gear-tagged CRC-8-CCITT
 *   - Legacy RS(34,26)/RS(17,11) and R=2/3 terminated Viterbi helpers retained for unit compatibility
 */

#ifndef LAPSE_FEC_H
#define LAPSE_FEC_H

#include "lapse_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LAPSE_RS_G2_N      34U
#define LAPSE_RS_G2_K      26U
#define LAPSE_RS_G2_PARITY 8U
#define LAPSE_RS_G2_T      4U

#define LAPSE_RS_G1_N      17U
#define LAPSE_RS_G1_K      11U
#define LAPSE_RS_G1_PARITY 6U
#define LAPSE_RS_G1_T      3U

/* Encode k message bytes into n codeword bytes (systematic: msg[0..k-1] || parity[0..2t-1]) */
void lapse_rs34_26_encode(const uint8_t msg[LAPSE_RS_G2_K], uint8_t cw[LAPSE_RS_G2_N]);
void lapse_rs17_11_encode(const uint8_t msg[LAPSE_RS_G1_K], uint8_t cw[LAPSE_RS_G1_N]);

/*
 * Decode codeword in-place using Berlekamp-Massey + Chien + Forney.
 * Returns number of corrected byte errors (0..t) on success, or -1 if uncorrectable
 * (in which case `cw` is left unmodified).
 */
int lapse_rs34_26_decode(uint8_t cw[LAPSE_RS_G2_N]);
int lapse_rs17_11_decode(uint8_t cw[LAPSE_RS_G1_N]);

/*
 * Legacy / Compact Soft-Decision & Block FEC Helpers
 */
uint16_t lapse_crc16_ccitt_bits(const uint8_t *buf, uint16_t n_bits);

void lapse_viterbi_k7_encode_r23(
    const uint8_t *info_bytes,
    uint16_t n_info_bits,
    uint8_t *coded_bytes,
    uint16_t max_coded_bits);

void lapse_viterbi_k7_decode_r23(
    const int8_t *llrs_q7,
    uint16_t n_coded_bits,
    uint8_t *info_bytes_out,
    uint16_t n_info_bits);

/*
 * LAPSE v2.1 Unified Soft-Decision FEC (All Gears 266.7 / 500 / 1200 bps):
 *   - CRC-8-CCITT (poly 0x07, init 0xFF)
 *   - Tail-Biting K=7 (64-state) Rate-1/3 Mother Code (0133, 0171, 0165 octal)
 *   - Coprime-stride 37 + reverse-k branch-1 rate matching (G1 88->240, G2 144->240, G3 312->480)
 *   - 4-pass WAVA Circular Soft-Decision Viterbi + re-encode channel bit disagreement counter
 */
#define LAPSE_TBCC_MAX_INFO_BITS 320U

uint8_t lapse_crc8_ccitt(const uint8_t *buf, size_t len);

void lapse_tbcc_k7_encode(
    const uint8_t *info_bytes,
    uint16_t n_info_bits,
    uint8_t *coded_bytes,
    uint16_t n_coded_bits);

uint16_t lapse_tbcc_k7_decode(
    const int8_t *llrs_q7,
    uint16_t n_coded_bits,
    uint8_t *info_bytes_out,
    uint16_t n_info_bits);

#ifdef __cplusplus
}
#endif

#endif /* LAPSE_FEC_H */
