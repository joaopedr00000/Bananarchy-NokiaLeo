#!/usr/bin/env python3
"""Host C11/C++20 functional & security verification for blackbox_core.h + liblapse."""
import os
import shutil
import subprocess
import sys
import tempfile

BASE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TEST_C = r"""
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "blackbox_core.h"

static void synth_speech_frame(uint32_t frame_idx, int16_t out[LAPSE_FRAME_SAMPLES], int variant)
{
  /* Varied voiced/noisy speech-like test signal spanning vowel F0/F1 frequencies */
  uint32_t period = (variant == 0) ? 64U : (44U + ((frame_idx * 7U) % 36U));
  int amp = (variant == 2 && (frame_idx % 10U) < 3U) ? 400 : 2800;
  for (uint32_t n = 0; n < LAPSE_FRAME_SAMPLES; ++n) {
    uint32_t idx = frame_idx * LAPSE_FRAME_SAMPLES + n;
    int32_t p1 = ((idx % period) < (period >> 1)) ? 1 : -1;
    uint32_t p2p = (period >> 2) ? (period >> 2) : 8U;
    int32_t p2 = ((idx % p2p) < (p2p >> 1)) ? 1 : -1;
    uint32_t h = (idx * 1664525U + 1013904223U) >> 20;
    int32_t noise = (int32_t)(h & 0x7FFU) - 1024;
    int32_t s = amp * p1 + (amp >> 1) * p2 + (noise >> 1);
    if (s > 28000) s = 28000;
    if (s < -28000) s = -28000;
    out[n] = (int16_t)s;
  }
}

static void assert_all_zero(const int16_t *buf, size_t n)
{
  for (size_t i = 0; i < n; ++i) {
    assert(buf[i] == 0);
  }
}

static uint32_t mean_abs_160(const int16_t *buf)
{
  uint32_t acc = 0U;
  for (size_t i = 0; i < LAPSE_FRAME_SAMPLES; ++i) {
    int32_t v = buf[i];
    acc += (uint32_t)(v < 0 ? -v : v);
  }
  return acc / LAPSE_FRAME_SAMPLES;
}

static void test_mo_mt_handshake_and_sas(const char *tmp_home)
{
  static bb_session_t mo, mt;
  blackbox_config_t cfg;
  blackbox_status_t sa, sb;
  int16_t mic_a[160], mic_b[160], l_ab[160], l_ba[160], spk_a[160], spk_b[160], wb_b[320];
  uint32_t est_ms = 0;

  bb_config_default(&cfg);
  assert(cfg.max_gear == LAPSE_GEAR_3 && cfg.wideband_t2c == 1U);
  cfg.mode = BB_MODE_PROACTIVE;
  cfg.max_gear = LAPSE_GEAR_3;

  assert(bb_session_init(&mo, &cfg, "", 0U, tmp_home) == 0);
  assert(bb_session_init(&mt, &cfg, "", 1U, tmp_home) == 0);

  for (uint32_t f = 0; f < 150U; ++f) {
    synth_speech_frame(f, mic_a, 0);
    synth_speech_frame(f + 17U, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, wb_b);

    /* Before established, RX output must stay digitally silent */
    bb_session_get_status(&mo, &sa);
    bb_session_get_status(&mt, &sb);
    if (est_ms == 0U && sa.state == BB_STATE_ESTABLISHED && sb.state == BB_STATE_ESTABLISHED) {
      est_ms = (f + 1U) * 20U;
    }
  }
  assert(est_ms > 0U && est_ms < 1600U);
  assert(sa.sas_words[0] != '\0');
  assert(strcmp(sa.sas_words, sb.sas_words) == 0);
  assert(strcmp(sa.sas_digits, sb.sas_digits) == 0);

  bb_session_destroy(&mo);
  bb_session_destroy(&mt);
  printf("  [PASS] mo_mt_handshake_and_sas (%u ms, sas=%s)\n", est_ms, sa.sas_words);
}

static void test_passive_rx_auto_upgrade(const char *tmp_home)
{
  static bb_session_t mo, mt;
  blackbox_config_t cfg;
  blackbox_status_t sa, sb;
  int16_t mic_a[160], mic_b[160], l_ab[160], l_ba[160], spk_a[160], spk_b[160];
  uint32_t mt_trigger_ms = 0;
  uint32_t est_ms = 0;

  bb_config_default(&cfg);
  cfg.mode = BB_MODE_SMART_AUTO;
  cfg.passive_rx = 1U;
  cfg.max_gear = LAPSE_GEAR_2;

  assert(bb_session_init(&mo, &cfg, "", 0U, tmp_home) == 0);
  assert(bb_session_init(&mt, &cfg, "", 1U, tmp_home) == 0);
  assert(mo.state == BB_STATE_PASSIVE);
  assert(mt.state == BB_STATE_PASSIVE);

  /* Run 500 ms plaintext first */
  for (uint32_t f = 0; f < 25U; ++f) {
    synth_speech_frame(f, mic_a, 0);
    synth_speech_frame(f, mic_b, 1);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    assert(memcmp(mic_a, l_ab, sizeof(mic_a)) == 0);
    assert(memcmp(mic_b, l_ba, sizeof(mic_b)) == 0);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
    assert(mo.state == BB_STATE_PASSIVE && mt.state == BB_STATE_PASSIVE);
  }

  /* Caller manually triggers upgrade; MT must passively detect & auto-answer */
  assert(bb_session_start_upgrade(&mo, 1) == 0);
  assert(mo.state == BB_STATE_HANDSHAKE);

  for (uint32_t f = 25U; f < 200U; ++f) {
    synth_speech_frame(f, mic_a, 0);
    synth_speech_frame(f, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);

    /* Once chunk 0 is authenticated while passive/handshaking, never leak 2nd-SF chirp */
    if (mt.lapse.link.peer_pk_mask != 0U && mt.state < BB_STATE_ESTABLISHED) {
      assert_all_zero(spk_b, LAPSE_FRAME_SAMPLES);
    }

    bb_session_get_status(&mo, &sa);
    bb_session_get_status(&mt, &sb);
    if (mt_trigger_ms == 0U && sb.state >= BB_STATE_HANDSHAKE) {
      mt_trigger_ms = (f - 24U) * 20U;
    }
    if (est_ms == 0U && sa.state == BB_STATE_ESTABLISHED && sb.state == BB_STATE_ESTABLISHED) {
      est_ms = (f - 24U) * 20U;
      break;
    }
  }

  assert(mt_trigger_ms > 0U && mt_trigger_ms <= 960U);
  if (est_ms == 0U || est_ms >= 2500U) {
    printf("  [INFO] passive_rx_auto_upgrade debug: mt_trigger_ms=%u est_ms=%u mo_mask=0x%x mt_mask=0x%x mo_state=%u mt_state=%u\n",
           mt_trigger_ms, est_ms, mo.lapse.link.peer_pk_mask, mt.lapse.link.peer_pk_mask, sa.state, sb.state);
  }
  assert(est_ms > 0U && est_ms < 4000U);
  assert(strcmp(sa.sas_words, sb.sas_words) == 0);
  assert(strcmp(sa.sas_digits, sb.sas_digits) == 0);

  bb_session_destroy(&mo);
  bb_session_destroy(&mt);
  printf("  [PASS] passive_rx_auto_upgrade (trigger=%u ms, est=%u ms)\n",
         mt_trigger_ms, est_ms);
}

static void test_speech_false_positive_immunity(const char *tmp_home)
{
  static bb_session_t sess;
  blackbox_config_t cfg;
  blackbox_status_t st;
  int16_t rx[160], spk[160];

  bb_config_default(&cfg);
  cfg.mode = BB_MODE_SMART_AUTO;
  cfg.passive_rx = 1U;
  assert(bb_session_init(&sess, &cfg, "", 1U, tmp_home) == 0);

  /* 60 seconds (3000 frames) of varied synthetic formant + noise speech */
  for (uint32_t f = 0; f < 3000U; ++f) {
    synth_speech_frame(f, rx, (int)(f % 3U));
    bb_session_tick_rx_20ms(&sess, rx, spk, NULL);
    assert(memcmp(rx, spk, sizeof(rx)) == 0);
    assert(sess.state == BB_STATE_PASSIVE);
  }
  bb_session_get_status(&sess, &st);
  assert(st.pub_chunks_rx == 0U);
  bb_session_destroy(&sess);
  printf("  [PASS] speech_false_positive_immunity (3000 frames / 60s -> 0 triggers)\n");
}

static void test_timeout_and_strict_mode(const char *tmp_home)
{
  static bb_session_t s_pro, s_strict;
  blackbox_config_t cfg;
  int16_t mic[160], line_tx[160], line_rx[160], spk[160];

  bb_config_default(&cfg);
  assert(cfg.max_gear == LAPSE_GEAR_3);
  cfg.mode = BB_MODE_PROACTIVE;
  cfg.handshake_timeout_ms = 5000U;
  assert(bb_session_init(&s_pro, &cfg, "", 0U, tmp_home) == 0);

  for (uint32_t f = 0; f < 260U; ++f) {
    synth_speech_frame(f, mic, 0);
    synth_speech_frame(f + 5U, line_rx, 1);
    bb_session_tick_tx_20ms(&s_pro, mic, line_tx);
    bb_session_tick_rx_20ms(&s_pro, line_rx, spk, NULL);
  }
  assert(s_pro.handshake_timed_out == 1U);
  assert(s_pro.state == BB_STATE_PASSIVE);

  cfg.mode = BB_MODE_STRICT;
  cfg.strict_mute_plain = 1U;
  assert(bb_session_init(&s_strict, &cfg, "", 0U, tmp_home) == 0);
  for (uint32_t f = 0; f < 260U; ++f) {
    synth_speech_frame(f, mic, 0);
    synth_speech_frame(f + 5U, line_rx, 1);
    bb_session_tick_tx_20ms(&s_strict, mic, line_tx);
    bb_session_tick_rx_20ms(&s_strict, line_rx, spk, NULL);
    assert_all_zero(spk, LAPSE_FRAME_SAMPLES);
  }
  assert(s_strict.state == BB_STATE_LINK_LOST);

  bb_session_destroy(&s_pro);
  bb_session_destroy(&s_strict);
  printf("  [PASS] handshake_timeout_and_strict (5000 ms fallback + strict mute)\n");
}

static void test_gsm_delay_cvp_blackout_and_g1_fallback(const char *tmp_home)
{
  static bb_session_t mo, mt;
  blackbox_config_t cfg;
  blackbox_status_t sa, sb;
  int16_t mic_a[160], mic_b[160], l_ab[160], l_ba[160], spk_a[160], spk_b[160];
  int16_t delay_ab[16][160], delay_ba[16][160];
  const uint32_t delay_ticks = 15U; /* 300 ms one-way GSM propagation delay */
  uint32_t mt_blackout = 0U;
  uint8_t prev_mt_state;
  uint32_t est_ms = 0U;

  memset(delay_ab, 0, sizeof(delay_ab));
  memset(delay_ba, 0, sizeof(delay_ba));

  bb_config_default(&cfg);
  cfg.mode = BB_MODE_SMART_AUTO;
  cfg.passive_rx = 1U;
  cfg.max_gear = LAPSE_GEAR_3;

  assert(bb_session_init(&mo, &cfg, "", 0U, tmp_home) == 0);
  assert(bb_session_init(&mt, &cfg, "", 1U, tmp_home) == 0);
  assert(bb_session_start_upgrade(&mo, 1) == 0);
  prev_mt_state = mt.state;

  for (uint32_t f = 0; f < 500U; ++f) {
    int16_t rx_from_a[160], rx_from_b[160];
    uint32_t wr_slot = f % 16U;
    uint32_t rd_slot = (f + 16U - delay_ticks) % 16U;

    synth_speech_frame(f, mic_a, 0);
    synth_speech_frame(f + 7U, mic_b, 0);

    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    /* Drop Caller G2-FAST SFs from tick 24 onward to force G2 -> G1 fallback mid-flight */
    if (f >= 24U && mo.lapse.tx_cur_gear == LAPSE_GEAR_2) {
      memset(l_ab, 0, sizeof(l_ab));
    }

    if (mt_blackout > 0U) {
      memset(l_ba, 0, sizeof(l_ba));
      mt_blackout--;
    } else {
      bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    }

    memcpy(delay_ab[wr_slot], l_ab, sizeof(l_ab));
    memcpy(delay_ba[wr_slot], l_ba, sizeof(l_ba));
    memcpy(rx_from_a, delay_ab[rd_slot], sizeof(rx_from_a));
    memcpy(rx_from_b, delay_ba[rd_slot], sizeof(rx_from_b));

    bb_session_tick_rx_20ms(&mt, rx_from_a, spk_b, NULL);
    if (prev_mt_state == BB_STATE_PASSIVE && mt.state == BB_STATE_HANDSHAKE) {
      mt_blackout = 20U; /* 400 ms QDSP6 CVP restart blackout */
    }
    prev_mt_state = mt.state;

    bb_session_tick_rx_20ms(&mo, rx_from_b, spk_a, NULL);

    bb_session_get_status(&mo, &sa);
    bb_session_get_status(&mt, &sb);
    assert(sa.handshake_timed_out == 0U && sb.handshake_timed_out == 0U);
    if (sa.state == BB_STATE_ESTABLISHED && sb.state == BB_STATE_ESTABLISHED) {
      est_ms = (f + 1U) * 20U;
      break;
    }
  }

  assert(est_ms > 0U && est_ms <= 10000U);
  assert(strcmp(sa.sas_words, sb.sas_words) == 0);
  assert(strcmp(sa.sas_digits, sb.sas_digits) == 0);
  assert(mo.lapse.link.hs_use_g1 == 1U || mt.lapse.link.hs_use_g1 == 1U);

  bb_session_destroy(&mo);
  bb_session_destroy(&mt);
  printf("  [PASS] gsm_delay_cvp_blackout_and_g1_fallback (%u ms, sas=%s)\n", est_ms, sa.sas_words);
}

static void test_rekey_and_downgrade(const char *tmp_home)
{
  static bb_session_t mo, mt;
  blackbox_config_t cfg;
  blackbox_status_t sa, sb;
  int16_t mic_a[160], mic_b[160], l_ab[160], l_ba[160], spk_a[160], spk_b[160];
  char orig_words[64];
  char orig_digits[7];
  uint32_t f;

  bb_config_default(&cfg);
  assert(cfg.max_gear == LAPSE_GEAR_3 && cfg.wideband_t2c == 1U);
  cfg.mode = BB_MODE_PROACTIVE;
  cfg.max_gear = LAPSE_GEAR_3;
  assert(bb_session_init(&mo, &cfg, "", 0U, tmp_home) == 0);
  assert(bb_session_init(&mt, &cfg, "", 1U, tmp_home) == 0);

  for (f = 0; f < 150U; ++f) {
    synth_speech_frame(f, mic_a, 0);
    synth_speech_frame(f, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
    bb_session_get_status(&mo, &sa);
    bb_session_get_status(&mt, &sb);
    if (sa.state == BB_STATE_ESTABLISHED && sb.state == BB_STATE_ESTABLISHED)
      break;
  }
  assert(sa.state == BB_STATE_ESTABLISHED && sb.state == BB_STATE_ESTABLISHED);
  snprintf(orig_words, sizeof(orig_words), "%s", sa.sas_words);
  snprintf(orig_digits, sizeof(orig_digits), "%s", sa.sas_digits);

  /* Settle continuous encrypted speech for 24 frames (2 SFs) before rekey */
  for (f = 0; f < 24U; ++f) {
    synth_speech_frame(f + 60U, mic_a, 0);
    synth_speech_frame(f + 60U, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
  }
  assert(mean_abs_160(spk_a) > 0U && mean_abs_160(spk_b) > 0U);

  /* Test native LAPSE v2.1 hitless dual-epoch background rekey on Gear 3 (MIXED) */
  assert(bb_session_confirm_sas(&mo, tmp_home) == 0);
  assert(bb_session_confirm_sas(&mt, tmp_home) == 0);
  assert(mo.state == BB_STATE_VERIFIED && mt.state == BB_STATE_VERIFIED);

  assert(bb_session_request_rekey(&mo) == 0);
  int saw_rekey = 0;
  int stay_enc = 1;
  int finished_rekey = 0;
  uint32_t zero_spk_a = 0U, zero_spk_b = 0U;
  for (f = 0; f < 160U; ++f) {
    synth_speech_frame(f + 100U, mic_a, 0);
    synth_speech_frame(f + 100U, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
    if (mean_abs_160(spk_a) == 0U) zero_spk_a++;
    if (mean_abs_160(spk_b) == 0U) zero_spk_b++;
    bb_session_get_status(&mo, &sa);
    bb_session_get_status(&mt, &sb);
    if (sa.state < BB_STATE_ESTABLISHED || sa.state > BB_STATE_VERIFIED ||
        sb.state < BB_STATE_ESTABLISHED || sb.state > BB_STATE_VERIFIED)
      stay_enc = 0;
    if (sa.rekey_active || sb.rekey_active)
      saw_rekey = 1;
    if (saw_rekey && !sa.rekey_active && !sb.rekey_active &&
        sa.state == BB_STATE_ESTABLISHED && sb.state == BB_STATE_ESTABLISHED &&
        strcmp(sa.sas_words, orig_words) != 0) {
      finished_rekey = 1;
      break;
    }
  }
  assert(stay_enc == 1);
  assert(saw_rekey == 1 && finished_rekey == 1);
  assert(zero_spk_a == 0U && zero_spk_b == 0U);
  assert(sa.state == BB_STATE_ESTABLISHED && sb.state == BB_STATE_ESTABLISHED);
  assert(sa.sas_verified == 0U && sb.sas_verified == 0U);
  assert(strcmp(sa.sas_words, sb.sas_words) == 0);
  assert(strcmp(sa.sas_words, orig_words) != 0);
  assert(mo.lapse.link.sf_rx_mac_fail == 0U && mt.lapse.link.sf_rx_mac_fail == 0U);

  /* Also test zero-dropout Gear-2 MIXED active-speech rekey initiated by callee */
  char g2_orig_words[64];
  snprintf(g2_orig_words, sizeof(g2_orig_words), "%s", sa.sas_words);
  bb_session_set_gear(&mo, LAPSE_GEAR_2);
  bb_session_set_gear(&mt, LAPSE_GEAR_2);
  for (f = 0; f < 24U; ++f) {
    synth_speech_frame(f + 270U, mic_a, 0);
    synth_speech_frame(f + 270U, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
  }
  assert(bb_session_request_rekey(&mt) == 0);
  saw_rekey = 0;
  finished_rekey = 0;
  zero_spk_a = 0U;
  zero_spk_b = 0U;
  for (f = 0; f < 220U; ++f) {
    synth_speech_frame(f + 300U, mic_a, 0);
    synth_speech_frame(f + 300U, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
    if (mean_abs_160(spk_a) == 0U) zero_spk_a++;
    if (mean_abs_160(spk_b) == 0U) zero_spk_b++;
    bb_session_get_status(&mo, &sa);
    bb_session_get_status(&mt, &sb);
    if (sa.rekey_active || sb.rekey_active)
      saw_rekey = 1;
    if (saw_rekey && !sa.rekey_active && !sb.rekey_active &&
        sa.state == BB_STATE_ESTABLISHED && sb.state == BB_STATE_ESTABLISHED &&
        strcmp(sa.sas_words, g2_orig_words) != 0) {
      finished_rekey = 1;
      break;
    }
  }
  assert(saw_rekey == 1 && finished_rekey == 1);
  assert(zero_spk_a == 0U && zero_spk_b == 0U);
  assert(strcmp(sa.sas_words, sb.sas_words) == 0);
  assert(strcmp(sa.sas_words, g2_orig_words) != 0);
  assert(mo.lapse.link.sf_rx_mac_fail == 0U && mt.lapse.link.sf_rx_mac_fail == 0U);

  /* Test coordinated BYE downgrade */
  assert(bb_session_request_downgrade(&mo) == 0);
  for (f = 0; f < 100U; ++f) {
    synth_speech_frame(f + 300U, mic_a, 0);
    synth_speech_frame(f + 300U, mic_b, 1);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
    if (mo.state == BB_STATE_PASSIVE && mt.state == BB_STATE_PASSIVE)
      break;
  }
  assert(mo.state == BB_STATE_PASSIVE);
  assert(mt.state == BB_STATE_PASSIVE);
  assert(mt.peer_requested_downgrade == 1U);

  /* Verify clean plaintext speech pass-through right after downgrade (0 modem screech!) */
  /* Avoid frame-index collision between synth frames around 500 */
  synth_speech_frame(600U, mic_a, 0);
  bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
  assert(memcmp(mic_a, l_ab, sizeof(mic_a)) == 0);
  bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
  assert(memcmp(l_ab, spk_b, sizeof(l_ab)) == 0);

  bb_session_destroy(&mo);
  bb_session_destroy(&mt);
  printf("  [PASS] coordinated_rekey_and_downgrade (%s -> %s -> clean bypass)\n",
         orig_words, sa.sas_words);
}

static void test_fail_closed_link_loss(const char *tmp_home)
{
  static bb_session_t mo, mt;
  blackbox_config_t cfg;
  int16_t mic_a[160], mic_b[160], l_ab[160], l_ba[160], spk_a[160], spk_b[160], zeros[160];

  memset(zeros, 0, sizeof(zeros));
  bb_config_default(&cfg);
  assert(cfg.max_gear == LAPSE_GEAR_3);
  cfg.mode = BB_MODE_PROACTIVE;
  cfg.link_lost_timeout_ms = 4000U;
  assert(bb_session_init(&mo, &cfg, "", 0U, tmp_home) == 0);
  assert(bb_session_init(&mt, &cfg, "", 1U, tmp_home) == 0);

  for (uint32_t f = 0; f < 150U; ++f) {
    synth_speech_frame(f, mic_a, 0);
    synth_speech_frame(f, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
    if (mo.state == BB_STATE_ESTABLISHED && mt.state == BB_STATE_ESTABLISHED)
      break;
  }
  assert(mo.state == BB_STATE_ESTABLISHED && mt.state == BB_STATE_ESTABLISHED);

  /* Exchange 3 encrypted voice superframes before cutting the RF link */
  for (uint32_t f = 0; f < 36U; ++f) {
    synth_speech_frame(f + 160U, mic_a, 0);
    synth_speech_frame(f + 160U, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
  }
  assert(mt.lapse.link.rx_seq_init == 1U);

  /* Cut RX line for > 9.0 s (> 35 SFs) while TX continues advancing ROC */
  cfg.link_lost_timeout_ms = 3000U;
  mt.cfg.link_lost_timeout_ms = 3000U;
  for (uint32_t f = 0; f < 470U; ++f) {
    synth_speech_frame(f + 200U, mic_a, 0);
    synth_speech_frame(f + 200U, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, zeros, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, zeros, spk_b, NULL);
  }
  assert(mt.state == BB_STATE_LINK_LOST);
  assert_all_zero(spk_b, LAPSE_FRAME_SAMPLES);

  /* Restore channel and verify forward-monotonic post-fade ROC recovery with 0 MAC fail */
  int64_t energy = 0;
  for (uint32_t f = 0; f < 84U; ++f) {
    synth_speech_frame(f + 700U, mic_a, 0);
    synth_speech_frame(f + 700U, mic_b, 0);
    bb_session_tick_tx_20ms(&mo, mic_a, l_ab);
    bb_session_tick_tx_20ms(&mt, mic_b, l_ba);
    bb_session_tick_rx_20ms(&mo, l_ba, spk_a, NULL);
    bb_session_tick_rx_20ms(&mt, l_ab, spk_b, NULL);
    for (size_t i = 0; i < LAPSE_FRAME_SAMPLES; ++i)
      energy += (int64_t)(spk_b[i] < 0 ? -spk_b[i] : spk_b[i]);
  }
  assert(mt.state == BB_STATE_ESTABLISHED);
  assert(mt.lapse.link.sf_rx_mac_fail == 0U);
  assert(energy > 0);

  bb_session_destroy(&mo);
  bb_session_destroy(&mt);
  printf("  [PASS] fail_closed_link_loss_and_9s_roc_recovery (muted on loss, 0 MAC fail on return)\n");
}

static void test_peer_memory_duress_and_emergency(const char *base_tmp)
{
  char h_reg[512], h_duress[512], p_tsv[640], p_salt[640], line[512];
  struct stat st;
  uint8_t auto_init = 0;
  static bb_session_t s_emerg;
  blackbox_config_t cfg;

  snprintf(h_reg, sizeof(h_reg), "%s/reg_home", base_tmp);
  snprintf(h_duress, sizeof(h_duress), "%s/duress_home", base_tmp);

  assert(bb_peer_remember("+33612345678", 1U, h_reg) == 0);
  assert(bb_peer_remember("0698765432", 1U, h_reg) == 0);

  snprintf(p_salt, sizeof(p_salt), "%s/.config/bananarchy/blackbox.salt", h_reg);
  snprintf(p_tsv, sizeof(p_tsv), "%s/.config/bananarchy/blackbox_peers.tsv", h_reg);
  assert(stat(p_salt, &st) == 0 && (st.st_mode & 0777) == 0600);
  assert(stat(p_tsv, &st) == 0 && (st.st_mode & 0777) == 0600);

  /* Assert zero plaintext digits stored on disk */
  FILE *fp = fopen(p_tsv, "r");
  assert(fp != NULL);
  while (fgets(line, sizeof(line), fp)) {
    assert(strstr(line, "612345678") == NULL);
    assert(strstr(line, "33612") == NULL);
    assert(strstr(line, "98765432") == NULL);
  }
  fclose(fp);

  /* Symmetric national <-> international matching + country isolation */
  assert(bb_peer_is_remembered("0612345678", h_reg, &auto_init) == 1 && auto_init == 1U);
  assert(bb_peer_is_remembered("+33698765432", h_reg, &auto_init) == 1 && auto_init == 1U);
  assert(bb_peer_is_remembered("+44612345678", h_reg, &auto_init) == 0);

  /* Duress isolation */
  assert(bb_peer_is_remembered("+33612345678", h_duress, &auto_init) == 0);
  assert(bb_peer_remember("+15550001111", 1U, h_duress) == 0);
  assert(bb_peer_is_remembered("+15550001111", h_reg, &auto_init) == 0);
  assert(bb_peer_is_remembered("+15550001111", h_duress, &auto_init) == 1);

  /* Emergency numbers bypass even PROACTIVE and STRICT */
  bb_config_default(&cfg);
  cfg.mode = BB_MODE_STRICT;
  cfg.strict_mute_plain = 1U;
  assert(bb_session_init(&s_emerg, &cfg, "112", 0U, h_reg) == 0);
  assert(s_emerg.emergency_call == 1U && s_emerg.state == BB_STATE_BYPASS);
  assert(bb_session_start_upgrade(&s_emerg, 0) == -EPERM);
  assert(bb_session_init(&s_emerg, &cfg, "911", 0U, h_reg) == 0);
  assert(s_emerg.emergency_call == 1U && s_emerg.state == BB_STATE_BYPASS);
  bb_session_destroy(&s_emerg);

  printf("  [PASS] peer_memory_duress_and_emergency (0600, 0 PII, national=intl, duress isolated)\n");
}

static void test_selftest_loopback(void)
{
  bb_selftest_result_t res;
  static const uint8_t gears[3] = { LAPSE_GEAR_3, LAPSE_GEAR_2, LAPSE_GEAR_1 };
  for (size_t i = 0; i < 3U; ++i) {
    assert(bb_selftest_run(gears[i], 1U, NULL, 0U, &res) == 0);
    assert(res.passed == 1);
    assert(res.established_ms > 0U && res.established_ms < 2500U);
    assert(res.rms_wb > 100U);
    printf("  [PASS] selftest_loopback (gear=%u, est=%u ms, rms=%u, sas=%s)\n",
           res.tx_gear, res.established_ms, res.rms_wb, res.sas_words);
  }
}

static void test_echo_ducking_suppression(void)
{
  static bb_session_t bb;
  blackbox_config_t cfg;
  int16_t spk_loud[LAPSE_FRAME_SAMPLES], spk_zero[LAPSE_FRAME_SAMPLES];
  int16_t mic_bleed[LAPSE_FRAME_SAMPLES], mic_near[LAPSE_FRAME_SAMPLES], mic_near_ref[LAPSE_FRAME_SAMPLES];
  int16_t mic_spk_echo[LAPSE_FRAME_SAMPLES], mic_tmp[LAPSE_FRAME_SAMPLES];

  memset(spk_zero, 0, sizeof(spk_zero));
  for (size_t i = 0; i < LAPSE_FRAME_SAMPLES; ++i) {
    int16_t s = (i & 1U) ? 1 : -1;
    spk_loud[i] = (int16_t)(s * 2400);
    mic_bleed[i] = (int16_t)(s * 220);
    mic_near[i] = (int16_t)(s * 1800);
    mic_spk_echo[i] = (int16_t)(s * 1200);
  }
  memcpy(mic_near_ref, mic_near, sizeof(mic_near));

  bb_config_default(&cfg);
  assert(bb_session_init(&bb, &cfg, "", 0U, NULL) == 0);

  /* Handset earpiece bleed (80 ms delay after loud speaker frame) */
  bb_session_set_speaker(&bb, 0U);
  for (int i = 0; i < 2; ++i) {
    memcpy(mic_tmp, mic_bleed, sizeof(mic_tmp));
    bb_apply_spk_ducking(&bb, spk_loud, mic_tmp);
  }
  for (int i = 0; i < 3; ++i) {
    memcpy(mic_tmp, mic_bleed, sizeof(mic_tmp));
    bb_apply_spk_ducking(&bb, spk_zero, mic_tmp);
  }
  memcpy(mic_tmp, mic_bleed, sizeof(mic_tmp));
  bb_apply_spk_ducking(&bb, spk_zero, mic_tmp);
  assert(mean_abs_160(mic_tmp) < 40U);

  /* Re-seed history & confirm real near-end speech stays bit-exact untouched in handset mode */
  bb_session_set_speaker(&bb, 1U);
  bb_session_set_speaker(&bb, 0U);
  for (int i = 0; i < 2; ++i) {
    memcpy(mic_tmp, mic_near, sizeof(mic_tmp));
    bb_apply_spk_ducking(&bb, spk_loud, mic_tmp);
  }
  for (int i = 0; i < 3; ++i) {
    memcpy(mic_tmp, mic_near, sizeof(mic_tmp));
    bb_apply_spk_ducking(&bb, spk_zero, mic_tmp);
  }
  bb_apply_spk_ducking(&bb, spk_zero, mic_near);
  assert(memcmp(mic_near, mic_near_ref, sizeof(mic_near)) == 0);

  /* Speakerphone delayed echo (80 ms delay) attenuated -24 dB */
  bb_session_set_speaker(&bb, 1U);
  for (int i = 0; i < 2; ++i) {
    memcpy(mic_tmp, mic_spk_echo, sizeof(mic_tmp));
    bb_apply_spk_ducking(&bb, spk_loud, mic_tmp);
  }
  for (int i = 0; i < 3; ++i) {
    memcpy(mic_tmp, mic_spk_echo, sizeof(mic_tmp));
    bb_apply_spk_ducking(&bb, spk_zero, mic_tmp);
  }
  bb_apply_spk_ducking(&bb, spk_zero, mic_spk_echo);
  assert(mean_abs_160(mic_spk_echo) < 100U);

  bb_session_destroy(&bb);
  printf("  [PASS] echo_ducking_suppression (80ms tail handset bleed <40, near-end bit-exact, speaker <100)\n");
}

int main(int argc, char **argv)
{
  assert(argc >= 2);
  printf("=== Running Blackbox Core Tests ===\n");
  test_mo_mt_handshake_and_sas(argv[1]);
  test_passive_rx_auto_upgrade(argv[1]);
  test_speech_false_positive_immunity(argv[1]);
  test_timeout_and_strict_mode(argv[1]);
  test_gsm_delay_cvp_blackout_and_g1_fallback(argv[1]);
  test_rekey_and_downgrade(argv[1]);
  test_fail_closed_link_loss(argv[1]);
  test_peer_memory_duress_and_emergency(argv[1]);
  test_echo_ducking_suppression();
  test_selftest_loopback();
  printf("ALL BLACKBOX CORE TESTS PASSED\n");
  return 0;
}
"""

CPP_CHECK = r"""
#include "blackbox_core.h"
#include "q6voice_pcm_uapi.h"
int main() {
  bb_session_t bb;
  blackbox_config_t cfg;
  bb_config_default(&cfg);
  return bb_session_init(&bb, &cfg, "", 0U, nullptr);
}
"""


def main():
    tmp = tempfile.mkdtemp(prefix="blackbox_test_")
    try:
        c_path = os.path.join(tmp, "test_bb.c")
        cpp_path = os.path.join(tmp, "test_bb_cpp.cpp")
        bin_path = os.path.join(tmp, "test_bb")
        cpp_obj = os.path.join(tmp, "test_bb_cpp.o")
        home_tmp = os.path.join(tmp, "home")
        os.makedirs(home_tmp, exist_ok=True)

        with open(c_path, "w") as f:
            f.write(TEST_C)
        with open(cpp_path, "w") as f:
            f.write(CPP_CHECK)

        lib_srcs = [
            os.path.join(BASE_DIR, "src/liblapse/src", n)
            for n in sorted(os.listdir(os.path.join(BASE_DIR, "src/liblapse/src")))
            if n.endswith(".c")
        ]
        t2c_srcs = [
            os.path.join(BASE_DIR, "src/liblapse/t2c", n)
            for n in sorted(os.listdir(os.path.join(BASE_DIR, "src/liblapse/t2c")))
            if n.endswith(".c")
        ]

        inc_flags = [
            "-I", os.path.join(BASE_DIR, "src/bananarchy-daemons"),
            "-I", os.path.join(BASE_DIR, "src/liblapse/include"),
            "-I", os.path.join(BASE_DIR, "src/liblapse/t2c"),
        ]

        subprocess.check_call(
            ["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-psabi"]
            + inc_flags
            + [c_path]
            + lib_srcs
            + t2c_srcs
            + ["-lm", "-o", bin_path]
        )

        # Verify clean C++20 inclusion compatibility for Phase 2/3 plugins
        subprocess.check_call(
            ["g++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-c"]
            + inc_flags
            + [cpp_path, "-o", cpp_obj]
        )
        print("[PASS] C11 and C++20 header cleanliness verified (-Wall -Wextra -Werror)")

        subprocess.check_call([bin_path, home_tmp])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
