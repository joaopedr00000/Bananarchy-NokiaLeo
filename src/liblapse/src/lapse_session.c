/*
 * liblapse - High-Level Full-Duplex Session Wrapper (20 ms RTOS Tick API, LAPSE v2.1)
 * 100% Fixed-Point C99, Zero Dynamic Allocation, No FPU.
 */

#include "lapse.h"
#include <string.h>

void lapse_config_default(lapse_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode               = LAPSE_MODE_HANDSHAKE;
    cfg->is_callee          = 0U;
    cfg->peer_duplex_offset = 1U;
    cfg->max_gear           = LAPSE_GEAR_3;
}

void lapse_session_init(lapse_session_t *sess, const lapse_config_t *cfg)
{
    memset(sess, 0, sizeof(*sess));
    lapse_phy_tx_init(&sess->phy_tx, cfg->is_callee);
    lapse_phy_rx_init(&sess->phy_rx, cfg->peer_duplex_offset);
    lapse_sync_init(&sess->sync);
    lapse_sync_set_peer_duplex(&sess->sync, cfg->peer_duplex_offset);
    lapse_voc_enc_init(&sess->voc_enc);
    lapse_voc_dec_init(&sess->voc_dec);
    lapse_link_init(&sess->link, cfg->mode, cfg->is_callee, cfg->max_gear, cfg->psk, cfg->seed);
    sess->tx_cur_gear = sess->link.tx_gear;
}

void lapse_session_reset_handshake(lapse_session_t *sess, const uint8_t seed_32[32])
{
    lapse_link_reset_handshake(&sess->link, seed_32);
    if (sess->link.state != LAPSE_STATE_ESTABLISHED) {
        uint8_t pdo = sess->sync.peer_duplex_offset;
        lapse_sync_init(&sess->sync);
        lapse_sync_set_peer_duplex(&sess->sync, pdo);
        sess->rx_q_head = 0U;
        sess->rx_q_tail = 0U;
        sess->rx_q_count = 0U;
    }
}

static void rx_q_push(lapse_session_t *sess, const lapse_rx_voc_item_t *item)
{
    if (sess->rx_q_count >= LAPSE_RX_VOC_Q_CAP) {
        sess->rx_q_head = (uint8_t)((sess->rx_q_head + 1U) % LAPSE_RX_VOC_Q_CAP);
        sess->rx_q_count--;
    }
    sess->rx_q[sess->rx_q_tail] = *item;
    sess->rx_q_tail = (uint8_t)((sess->rx_q_tail + 1U) % LAPSE_RX_VOC_Q_CAP);
    sess->rx_q_count++;
}

static int rx_q_pop(lapse_session_t *sess, lapse_rx_voc_item_t *out)
{
    if (sess->rx_q_count == 0U) {
        return 0;
    }
    *out = sess->rx_q[sess->rx_q_head];
    sess->rx_q_head = (uint8_t)((sess->rx_q_head + 1U) % LAPSE_RX_VOC_Q_CAP);
    sess->rx_q_count--;
    return 1;
}

void lapse_tx_process_20ms(
    lapse_session_t *sess,
    const int16_t mic_pcm[LAPSE_FRAME_SAMPLES],
    int16_t line_tx_pcm[LAPSE_FRAME_SAMPLES])
{
    if (sess->tx_frame_in_sf == 0U) {
        int ready_hi = (sess->link.state == LAPSE_STATE_ESTABLISHED &&
                        !(sess->link.mode == LAPSE_MODE_PSK_ONEWAY && sess->link.oneway_salt_sent < 2U));
        uint8_t tx_g_cand = ready_hi ? sess->link.tx_gear : LAPSE_GEAR_1;
        uint8_t max_arq   = lapse_link_arq_cap_for_gear(tx_g_cand);
        int will_arq = 0;
        if (ready_hi) {
            for (uint8_t i = 0U; i < LAPSE_ARQ_SLOTS; i++) {
                if (sess->link.arq_tx[i].in_use &&
                    sess->link.arq_tx[i].tx_cooldown <= 1U &&
                    sess->link.arq_tx[i].len <= max_arq) {
                    will_arq = 1;
                    break;
                }
            }
        }
        int send_rekey = 0;
        int send_mixed_g2 = 0;
        int send_mixed_g1 = 0;
        if (ready_hi && !will_arq && sess->link.rekey_active) {
            uint16_t max_rms = 0U;
            for (uint8_t f = 0U; f < sess->tx_voc_fidx && f < LAPSE_VOC_G2_SUBFRAMES_PER_SF; f++) {
                if (sess->tx_voc_sf.mbe_rms_10ms[f][0] > max_rms) {
                    max_rms = sess->tx_voc_sf.mbe_rms_10ms[f][0];
                }
                if (sess->tx_voc_sf.mbe_rms_10ms[f][1] > max_rms) {
                    max_rms = sess->tx_voc_sf.mbe_rms_10ms[f][1];
                }
            }
            if (max_rms < 36U) {
                send_rekey = 1;
            } else if (tx_g_cand == LAPSE_GEAR_1 || sess->link.hs_use_g1) {
                sess->link.rekey_tx_toggle = (uint8_t)((sess->link.rekey_tx_toggle + 1U) % 3U);
                if (sess->link.rekey_tx_toggle == 1U) {
                    send_rekey = 1;
                }
            } else if (tx_g_cand == LAPSE_GEAR_3) {
                send_mixed_g2 = 1;
            } else if (tx_g_cand == LAPSE_GEAR_2) {
                send_mixed_g1 = 1;
            }
        }

        int send_voice = (ready_hi && !will_arq && !send_rekey && sess->tx_voc_fidx > 0U);
        if (ready_hi && (will_arq || send_rekey)) {
            sess->voc_enc.g1_prev_ph_v = 0U;
            memset(sess->voc_enc.prev_bark_dct_q5, 0, sizeof(sess->voc_enc.prev_bark_dct_q5));
            memset(sess->voc_enc.g1_prev_dct_q5, 0, sizeof(sess->voc_enc.g1_prev_dct_q5));
        }

        uint8_t payload[LAPSE_SF_G3_PAYLOAD_BYTES];
        uint8_t pay_len = 0U;
        memset(payload, 0, sizeof(payload));

        if (!send_rekey) {
            if (send_mixed_g2) {
                if (send_voice) {
                    lapse_voc_pack_sf_g2(&sess->voc_enc, &sess->tx_voc_sf, payload);
                }
                pay_len = LAPSE_SF_G2_PAYLOAD_BYTES;
            } else if (send_mixed_g1) {
                if (send_voice) {
                    lapse_voc_pack_sf_g1(&sess->voc_enc, &sess->tx_voc_sf, payload);
                }
                pay_len = LAPSE_SF_G1_PAYLOAD_BYTES;
            } else if (tx_g_cand == LAPSE_GEAR_3) {
                if (send_voice) {
                    lapse_voc_pack_sf_g2p(&sess->voc_enc, &sess->tx_voc_sf, payload);
                }
                pay_len = LAPSE_SF_G3_PAYLOAD_BYTES;
            } else if (tx_g_cand == LAPSE_GEAR_2) {
                if (send_voice) {
                    lapse_voc_pack_sf_g2(&sess->voc_enc, &sess->tx_voc_sf, payload);
                }
                pay_len = LAPSE_SF_G2_PAYLOAD_BYTES;
            } else {
                if (send_voice) {
                    lapse_voc_pack_sf_g1(&sess->voc_enc, &sess->tx_voc_sf, payload);
                }
                pay_len = LAPSE_SF_G1_PAYLOAD_BYTES;
            }
        }
        memset(&sess->tx_voc_sf, 0, sizeof(sess->tx_voc_sf));
        sess->tx_voc_fidx = 0U;

        lapse_link_build_tx_superframe_v2(
            &sess->link,
            send_rekey ? NULL : payload,
            send_rekey ? 0U : pay_len,
            sess->tx_coded,
            &sess->tx_cur_gear);
        lapse_phy_modulate_pilot(&sess->phy_tx, line_tx_pcm);
        sess->tx_frame_in_sf = 1U;
    } else {
        uint8_t sym_idx = (uint8_t)(sess->tx_frame_in_sf - 1U);
        if (sess->tx_cur_gear == LAPSE_GEAR_3) {
            lapse_phy_modulate_g3_20ms(&sess->phy_tx, sess->tx_coded, sym_idx, line_tx_pcm);
        } else {
            lapse_phy_modulate_sfim_20ms(&sess->phy_tx, sess->tx_coded, sym_idx, line_tx_pcm);
        }
        sess->tx_frame_in_sf++;
        if (sess->tx_frame_in_sf >= LAPSE_SUPERFRAME_FRAMES) {
            sess->tx_frame_in_sf = 0U;
        }
    }

    uint8_t enc_gear = (sess->link.state == LAPSE_STATE_HANDSHAKE)
                       ? sess->link.preferred_gear : sess->link.tx_gear;
    if (sess->tx_voc_fidx < LAPSE_VOC_G2_SUBFRAMES_PER_SF) {
        lapse_voc_analyze_20ms_gear(&sess->voc_enc, mic_pcm, sess->tx_voc_fidx,
                                     enc_gear, &sess->tx_voc_sf);
        sess->tx_voc_fidx++;
    }
}

void lapse_rx_ingest_20ms(
    lapse_session_t *sess,
    const int16_t line_rx_pcm[LAPSE_FRAME_SAMPLES])
{
    lapse_sync_event_t events[4];
    uint8_t n_ev = lapse_sync_feed_20ms(&sess->sync, line_rx_pcm, events, 4U);

    if (!sess->sync.locked) {
        sess->rx_data_frames_cnt++;
        if (sess->rx_data_frames_cnt >= LAPSE_SUPERFRAME_FRAMES) {
            sess->rx_data_frames_cnt = 0U;
            if (sess->link.rx_gap_sfs < 65000U) {
                sess->link.rx_gap_sfs++;
            }
        }
    }

    for (uint8_t i = 0U; i < n_ev; i++) {
        if (events[i].event_type == LAPSE_SYNC_EVENT_PILOT) {
            sess->rx_data_frames_cnt = 0U;
            sess->rx_pcm_peak = 0;
            lapse_phy_rx_on_pilot(&sess->phy_rx, events[i].frame_pcm);
        } else if (events[i].event_type == LAPSE_SYNC_EVENT_DATA) {
            uint8_t idx = (uint8_t)(events[i].frame_idx - 1U);
            if (idx < LAPSE_DATA_FRAMES) {
                for (uint32_t k = 0U; k < LAPSE_FRAME_SAMPLES; k++) {
                    int32_t a = lapse_abs32((int32_t)events[i].frame_pcm[k]);
                    if (a > sess->rx_pcm_peak) sess->rx_pcm_peak = a;
                }
                lapse_phy_demodulate_sfim_20ms(&sess->phy_rx, events[i].frame_pcm, idx);
                if (lapse_gear_allowed(sess->link.max_gear, LAPSE_GEAR_3)) {
                    lapse_phy_demodulate_g3_20ms(&sess->phy_rx, events[i].frame_pcm, idx);
                }
                sess->rx_data_frames_cnt++;

                if (events[i].frame_idx == LAPSE_DATA_FRAMES &&
                    sess->rx_data_frames_cnt == LAPSE_DATA_FRAMES) {
                    if (sess->rx_pcm_peak == 0) {
                        if (sess->link.rx_gap_sfs < 65000U) {
                            sess->link.rx_gap_sfs++;
                        }
                        continue;
                    }
                    int8_t sfim_llrs[LAPSE_SFIM_CODED_BITS];
                    int8_t g3_llrs[LAPSE_G3_CODED_BITS];
                    const int8_t *g3_ptr = NULL;

                    lapse_phy_extract_sfim_llrs(&sess->phy_rx, sfim_llrs);
                    if (lapse_gear_allowed(sess->link.max_gear, LAPSE_GEAR_3)) {
                        lapse_phy_extract_g3_llrs(&sess->phy_rx, g3_llrs);
                        g3_ptr = g3_llrs;
                    }

                    lapse_link_rx_out_t rx_out;
                    lapse_link_process_rx_superframe_v2(&sess->link, sfim_llrs, g3_ptr, &rx_out);

                    if (rx_out.valid && rx_out.mac_ok &&
                        (rx_out.sf_type == LAPSE_SF_TYPE_VOICE ||
                         rx_out.sf_type == LAPSE_SF_TYPE_MIXED) &&
                        !rx_out.muted) {
                        uint8_t vgear = rx_out.voice_gear ? rx_out.voice_gear : rx_out.gear;
                        lapse_voc_20ms_t frames[LAPSE_VOC_G2_SUBFRAMES_PER_SF];
                        if (vgear == LAPSE_GEAR_3) {
                            lapse_voc_unpack_sf_g2p(&sess->voc_dec, rx_out.payload, frames);
                        } else if (vgear == LAPSE_GEAR_2) {
                            lapse_voc_unpack_sf_g2(&sess->voc_dec, rx_out.payload, frames);
                        } else {
                            lapse_voc_unpack_sf_g1(&sess->voc_dec, rx_out.payload, frames);
                        }

                        /* Guard against rare noisy CRC8+MAC5 collisions causing full-scale vocoder blasts */
                        int8_t half_err = (rx_out.gear == LAPSE_GEAR_3) ? 38
                                        : ((rx_out.gear == LAPSE_GEAR_2) ? 15 : 24);
                        if (rx_out.rs_errors > half_err) {
                            uint16_t cap_rms = (sess->voc_dec.prev_rms > 1500U)
                                             ? (uint16_t)((uint32_t)sess->voc_dec.prev_rms * 3U)
                                             : 4500U;
                            if (cap_rms > 9000U) {
                                cap_rms = 9000U;
                            }
                            for (uint8_t f = 0U; f < LAPSE_VOC_G2_SUBFRAMES_PER_SF; f++) {
                                uint16_t peak_r = frames[f].rms_target;
                                if (frames[f].rms_10ms[0] > peak_r) peak_r = frames[f].rms_10ms[0];
                                if (frames[f].rms_10ms[1] > peak_r) peak_r = frames[f].rms_10ms[1];
                                if (peak_r > cap_rms && peak_r > 0U) {
                                    frames[f].rms_target  = (uint16_t)(((uint32_t)frames[f].rms_target  * cap_rms) / peak_r);
                                    frames[f].rms_10ms[0] = (uint16_t)(((uint32_t)frames[f].rms_10ms[0] * cap_rms) / peak_r);
                                    frames[f].rms_10ms[1] = (uint16_t)(((uint32_t)frames[f].rms_10ms[1] * cap_rms) / peak_r);
                                }
                            }
                        }

                        for (uint8_t f = 0U; f < LAPSE_VOC_G2_SUBFRAMES_PER_SF; f++) {
                            lapse_rx_voc_item_t it;
                            memset(&it, 0, sizeof(it));
                            it.voc    = frames[f];
                            it.gear   = vgear;
                            it.is_plc = 0U;
                            rx_q_push(sess, &it);
                        }
                    } else if (sess->link.state == LAPSE_STATE_ESTABLISHED &&
                               sess->link.consec_mac_fail < 2U) {
                        lapse_rx_voc_item_t it;
                        memset(&it, 0, sizeof(it));
                        it.gear   = sess->link.rx_gear;
                        it.is_plc = 1U;
                        for (uint8_t f = 0U; f < LAPSE_VOC_G2_SUBFRAMES_PER_SF; f++) {
                            rx_q_push(sess, &it);
                        }
                    }
                }
            }
        }
    }
}

uint8_t lapse_rx_pop_voc_20ms(
    lapse_session_t *sess,
    lapse_rx_voc_item_t *out_cur,
    lapse_rx_voc_item_t *out_lookahead,
    uint8_t max_lookahead)
{
    if (!rx_q_pop(sess, out_cur)) {
        return 0U;
    }
    uint8_t n_look = 0U;
    if (out_lookahead != NULL && max_lookahead > 0U) {
        while (n_look < sess->rx_q_count && n_look < max_lookahead) {
            uint8_t idx = (uint8_t)((sess->rx_q_head + n_look) % LAPSE_RX_VOC_Q_CAP);
            out_lookahead[n_look] = sess->rx_q[idx];
            n_look++;
        }
    }
    return (uint8_t)(1U + n_look);
}

void lapse_rx_process_20ms(
    lapse_session_t *sess,
    const int16_t line_rx_pcm[LAPSE_FRAME_SAMPLES],
    int16_t spk_pcm[LAPSE_FRAME_SAMPLES])
{
    lapse_rx_ingest_20ms(sess, line_rx_pcm);

    lapse_rx_voc_item_t it;
    if (lapse_rx_pop_voc_20ms(sess, &it, NULL, 0U) != 0U) {
        if (it.is_plc) {
            lapse_voc_plc_20ms(&sess->voc_dec, spk_pcm);
        } else {
            lapse_voc_synth_20ms(&sess->voc_dec, &it.voc, spk_pcm);
        }
    } else {
        if (sess->link.state == LAPSE_STATE_ESTABLISHED &&
            sess->link.consec_mac_fail < 2U &&
            sess->voc_dec.prev_rms > 16U &&
            sess->voc_dec.plc_frames < 6U) {
            lapse_voc_plc_20ms(&sess->voc_dec, spk_pcm);
        } else {
            lapse_voc_dec_drain_silence(&sess->voc_dec, spk_pcm);
        }
    }
}

int lapse_send_data(lapse_session_t *sess, const uint8_t *data, uint8_t len)
{
    return lapse_link_queue_data(&sess->link, data, len);
}

uint8_t lapse_recv_data(lapse_session_t *sess, uint8_t *out, uint8_t max_len)
{
    return lapse_link_pop_data(&sess->link, out, max_len);
}

void lapse_get_status(const lapse_session_t *sess, lapse_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->state              = sess->link.state;
    out->tx_gear            = sess->link.tx_gear;
    out->rx_gear            = sess->link.rx_gear;
    out->rx_locked          = sess->sync.locked;
    out->last_corr_q15      = sess->sync.last_corr_q15;
    out->last_drift_samples = sess->sync.last_drift_samples;
    out->last_rs_errors     = sess->link.last_rs_errors;
    out->last_curv_disp_q15 = sess->link.last_curv_disp_q15;
    out->sf_tx_count        = sess->link.sf_tx_count;
    out->sf_rx_ok           = sess->link.sf_rx_ok;
    out->sf_rx_rs_fail      = sess->link.sf_rx_rs_fail;
    out->sf_rx_mac_fail     = sess->link.sf_rx_mac_fail;
    out->total_sync_locks   = sess->sync.total_locks;
    memcpy(out->sas_digits, sess->link.keys.sas_digits, sizeof(out->sas_digits));
    memcpy(out->sas_words,  sess->link.keys.sas_words,  sizeof(out->sas_words));
}
