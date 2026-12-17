/* Internal ROM declarations for Tier-2C QAT int8/Q12 weights & LUTs */
#ifndef LAPSE_T2C_MODEL_H
#define LAPSE_T2C_MODEL_H

#include "lapse_t2c.h"

extern const int16_t  g_lapse_t2c_tanh_q12[257];
extern const int16_t  g_lapse_t2c_sig_q12[257];

extern const int8_t   g_lapse_t2c_fc_in_w[128][96];
extern const uint16_t g_lapse_t2c_fc_in_s[128];
extern const int16_t  g_lapse_t2c_fc_in_b[128];

extern const int8_t   g_lapse_t2c_gru_ih_w[384][128];
extern const uint16_t g_lapse_t2c_gru_ih_s[384];
extern const int16_t  g_lapse_t2c_gru_ih_b[384];

extern const int8_t   g_lapse_t2c_gru_hh_w[384][128];
extern const uint16_t g_lapse_t2c_gru_hh_s[384];
extern const int16_t  g_lapse_t2c_gru_hh_b[384];

extern const int8_t   g_lapse_t2c_fc_skip_w[128][256];
extern const uint16_t g_lapse_t2c_fc_skip_s[128];
extern const int16_t  g_lapse_t2c_fc_skip_b[128];

extern const int8_t   g_lapse_t2c_fc_out_w[36][128];
extern const uint16_t g_lapse_t2c_fc_out_s[36];
extern const int16_t  g_lapse_t2c_fc_out_b[36];

extern const int8_t   g_lapse_t2c_fc_out_g1_w[36][128];
extern const uint16_t g_lapse_t2c_fc_out_g1_s[36];
extern const int16_t  g_lapse_t2c_fc_out_g1_b[36];

/* 16 kHz wideband COLA synthesis LUTs */
extern const int16_t  g_lapse_t2c_ola16_v_half_q15[160];
extern const int16_t  g_lapse_t2c_ola16_n_half_q15[160];

/* Shared C-exact Stage-A lookahead pitch de-staircasing base (lag_code7 << 4) */
int32_t lapse_t2c_base_c7_q4(
    uint8_t voiced_run,
    uint16_t prev_c7_q4,
    const lapse_voc_20ms_t *frame,
    uint8_t gear,
    const lapse_rx_voc_item_t *lookahead,
    uint8_t n_lookahead);

#endif /* LAPSE_T2C_MODEL_H */
