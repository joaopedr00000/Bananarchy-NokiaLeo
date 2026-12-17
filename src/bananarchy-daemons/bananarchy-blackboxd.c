/* SPDX-License-Identifier: Unlicense */
/*
 * bananarchy-blackboxd — On-demand C ARM daemon for Bananarchy Blackbox Mode
 *
 * - Runs at 0 B idle RAM off-call (spawned only on active/ringing cellular calls
 *   or for 3 s --selftest diagnostics).
 * - Bridges /dev/q6voice_pcm (Phase 0 QDSP6 VSS_IVPCM) <-> liblapse + Tier-2C
 * - Exposes /run/bananarchy/blackbox.sock for CallScreen / Dialer / CLI control
 * - Sends non-blocking state notices to /tmp/dwm_plugin_callscreen.fifo
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "blackbox_core.h"
#include "q6voice_pcm_uapi.h"

#define SELFTEST_FRAMES    150U

static volatile sig_atomic_t g_running = 1;
static bb_session_t g_bb;
static int16_t g_selftest_wb[SELFTEST_FRAMES * LAPSE_T2C_WB_FRAME_SAMPLES];
static int16_t g_last_spk_8k[LAPSE_FRAME_SAMPLES];
static int16_t g_tx_up8_hist[15];
static char g_sock_path[256] = "";

static void handle_sig(int sig)
{
  (void)sig;
  g_running = 0;
}

static int ensure_parent_dir(const char *sock_path)
{
  char dir[256];
  char *slash;

  snprintf(dir, sizeof(dir), "%s", sock_path);
  slash = strrchr(dir, '/');
  if (!slash)
    return 0;
  *slash = '\0';
  bb_ensure_dir(dir, 0755);
  return 0;
}

static int open_ctl_socket(void)
{
  struct sockaddr_un addr;
  int fd;

  bb_resolve_sock_path(g_sock_path, sizeof(g_sock_path));
  ensure_parent_dir(g_sock_path);
  unlink(g_sock_path);

  fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return -1;

  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  if (strlen(g_sock_path) >= sizeof(addr.sun_path)) {
    close(fd);
    return -1;
  }
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_sock_path);
  if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0 ||
      listen(fd, 8) != 0) {
    close(fd);
    return -1;
  }
  chmod(g_sock_path, 0600);
  return fd;
}

static int sync_q6_mode(int q6fd, const bb_session_t *bb, uint32_t *cur_q6_mode,
                        uint32_t *cur_bypass, uint32_t *cur_rx_rate,
                        int *rx_wb_fallback, int *wb_check_ticks,
                        int *wb_rx_seen)
{
  struct q6voice_pcm_cfg cfg;
  uint32_t target_mode = 0U;
  uint32_t target_bypass = 0U;
  uint32_t target_rx_rate = 8000U;
  const uint32_t target_tx_rate = 8000U;

  if (q6fd < 0)
    return 0;

  if (bb->state == BB_STATE_PASSIVE) {
    target_mode = Q6VOICE_PCM_MODE_RX_TAP;
    target_bypass = 0U;
    target_rx_rate = 8000U;
  } else if (bb->state != BB_STATE_BYPASS) {
    target_mode = Q6VOICE_PCM_MODE_FULL_DUPLEX;
    target_bypass = 1U;
    target_rx_rate = (!*rx_wb_fallback && bb->cfg.wideband_t2c) ? 16000U : 8000U;
  }

  if (target_mode == *cur_q6_mode && target_bypass == *cur_bypass &&
      (target_mode != Q6VOICE_PCM_MODE_FULL_DUPLEX ||
       target_rx_rate == *cur_rx_rate))
    return 0;

  if (target_mode == 0U) {
    if (*cur_q6_mode != 0U)
      ioctl(q6fd, Q6VOICE_PCM_IOC_STOP);
    if (*cur_bypass != 0U) {
      uint32_t z = 0U;
      ioctl(q6fd, Q6VOICE_PCM_IOC_SET_BYPASS, &z);
    }
    *cur_q6_mode = 0U;
    *cur_bypass = 0U;
    *cur_rx_rate = 0U;
    *wb_check_ticks = 0;
    *wb_rx_seen = 0;
    memset(g_last_spk_8k, 0, sizeof(g_last_spk_8k));
    return 0;
  }

  memset(&cfg, 0, sizeof(cfg));
  cfg.mode = target_mode;
  cfg.tx_rate = target_tx_rate;
  cfg.rx_rate = target_rx_rate;
  cfg.bypass_ecns = target_bypass;
  if (ioctl(q6fd, Q6VOICE_PCM_IOC_START, &cfg) != 0) {
    int err = errno;
    if (target_rx_rate == 16000U) {
      *rx_wb_fallback = 1;
      cfg.rx_rate = 8000U;
      if (ioctl(q6fd, Q6VOICE_PCM_IOC_START, &cfg) != 0)
        return -errno;
    } else {
      return -err;
    }
  }

  *cur_q6_mode = target_mode;
  *cur_bypass = target_bypass;
  *cur_rx_rate = cfg.rx_rate;
  *wb_check_ticks = 0;
  *wb_rx_seen = 0;
  memset(g_tx_up8_hist, 0, sizeof(g_tx_up8_hist));
  memset(g_last_spk_8k, 0, sizeof(g_last_spk_8k));

  if (target_mode == Q6VOICE_PCM_MODE_FULL_DUPLEX) {
    struct q6voice_pcm_frame prime;
    int p;
    for (p = 0; p < 2; ++p) {
      memset(&prime, 0, sizeof(prime));
      prime.dir = Q6VOICE_DIR_TX;
      prime.bytes = LAPSE_FRAME_SAMPLES * sizeof(int16_t);
      prime.rate = (uint16_t)cfg.tx_rate;
      {
        ssize_t w = write(q6fd, &prime, sizeof(prime));
        (void)w;
      }
      memset(&prime, 0, sizeof(prime));
      prime.dir = Q6VOICE_DIR_RX;
      prime.bytes = (uint16_t)(((cfg.rx_rate == 16000U)
                                    ? LAPSE_T2C_WB_FRAME_SAMPLES
                                    : LAPSE_FRAME_SAMPLES) *
                               sizeof(int16_t));
      prime.rate = (uint16_t)cfg.rx_rate;
      {
        ssize_t w = write(q6fd, &prime, sizeof(prime));
        (void)w;
      }
    }
  }
  return 0;
}

static void handle_ctl_cmd(int cfd, bb_session_t *bb)
{
  char buf[256];
  char rsp[512];
  ssize_t n = read(cfd, buf, sizeof(buf) - 1U);

  if (n <= 0)
    return;
  buf[n] = '\0';
  bb_trim(buf);

  if (strcmp(buf, "STOP") == 0) {
    g_running = 0;
    snprintf(rsp, sizeof(rsp), "OK\n");
  } else {
    int rc = bb_handle_text_cmd(bb, buf, rsp, sizeof(rsp), NULL);
    if (rc > 0)
      bb_notify_callscreen_fifo(bb, NULL);
  }

  {
    ssize_t wr = write(cfd, rsp, strlen(rsp));
    (void)wr;
  }
}

static int run_selftest(uint8_t gear, int play_audio)
{
  blackbox_config_t cfg;
  bb_selftest_result_t res;
  uint8_t eff_gear;
  int rc;

  bb_config_load(&cfg, NULL);
  eff_gear = gear ? gear : cfg.max_gear;
  rc = bb_selftest_run(eff_gear, cfg.wideband_t2c ? 1U : 0U, g_selftest_wb,
                       SELFTEST_FRAMES * LAPSE_T2C_WB_FRAME_SAMPLES, &res);
  printf("SELFTEST %s gear=%s established_ms=%u rms=%u peak=%u sas=\"%s\" pin=\"%s\"\n",
         res.passed ? "PASS" : "FAIL",
         bb_gear_label(res.tx_gear ? res.tx_gear : gear),
         (unsigned)res.established_ms,
         (unsigned)res.rms_wb,
         (unsigned)res.peak_wb_abs,
         res.sas_words,
         res.sas_digits);

  if (play_audio && res.passed) {
    FILE *fp = popen("aplay -q -f S16_LE -r 16000 -c 1 -t raw 2>/dev/null", "w");
    if (fp) {
      fwrite(g_selftest_wb, sizeof(int16_t),
             SELFTEST_FRAMES * LAPSE_T2C_WB_FRAME_SAMPLES, fp);
      pclose(fp);
    }
  }
  lapse_memzero(g_selftest_wb, sizeof(g_selftest_wb));
  return rc == 0 ? 0 : 1;
}

static int run_cellular_daemon(uint8_t is_callee, const char *peer,
                               int force_upgrade, int bypass_ecns)
{
  blackbox_config_t cfg;
  int q6fd = -1;
  int srvfd = -1;
  uint32_t cur_q6_mode = 0U;
  uint32_t cur_bypass = 0U;
  uint32_t cur_rx_rate = 0U;
  int rx_wb_fallback = 0;
  int wb_check_ticks = 0;
  int wb_rx_seen = 0;
  uint8_t last_pub_state = 255U;
  uint8_t last_pub_chunks = 255U;
  uint8_t last_pub_gear = 255U;
  uint8_t last_pub_verified = 255U;
  uint8_t last_pub_timed_out = 255U;
  uint8_t last_pub_peer_down = 255U;
  char last_pub_sas[7] = "";
  int wait_tries = 0;
  int start_err_logged = 0;

  /* Elevate priority slightly (matches low-latency ARMv7 voice worker guidance) */
  (void)setpriority(PRIO_PROCESS, 0, -15);
  {
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = 1;
    (void)sched_setscheduler(0, SCHED_FIFO, &sp);
  }

  bb_config_load(&cfg, NULL);
  bb_session_init(&g_bb, &cfg, peer ? peer : "", is_callee, NULL);
  {
    FILE *dfp = fopen("/tmp/sxmo_audio_out_device", "r");
    if (dfp) {
      char dev[64] = "";
      if (fgets(dev, sizeof(dev), dfp) && strncmp(dev, "Speaker", 7) == 0)
        bb_session_set_speaker(&g_bb, 1U);
      fclose(dfp);
    }
  }
  if (force_upgrade)
    bb_session_start_upgrade(&g_bb, 1);

  q6fd = open(Q6VOICE_PCM_DEV_PATH, O_RDWR | O_NONBLOCK | O_CLOEXEC);
  if (q6fd < 0) {
    fprintf(stderr, "bananarchy-blackboxd: failed to open %s: %s\n",
            Q6VOICE_PCM_DEV_PATH, strerror(errno));
    bb_session_destroy(&g_bb);
    return 1;
  }

  srvfd = open_ctl_socket();
  if (srvfd < 0) {
    fprintf(stderr, "bananarchy-blackboxd: failed to bind %s: %s\n",
            g_sock_path[0] ? g_sock_path : "blackbox.sock", strerror(errno));
    close(q6fd);
    bb_session_destroy(&g_bb);
    return 1;
  }

  bb_notify_callscreen_fifo(&g_bb, NULL);
  memset(g_last_spk_8k, 0, sizeof(g_last_spk_8k));
  memset(g_tx_up8_hist, 0, sizeof(g_tx_up8_hist));

  while (g_running) {
    struct pollfd pfds[2];
    int nfd;
    int prc;
    int poll_ms = 200;

    {
      int qrc = sync_q6_mode(q6fd, &g_bb, &cur_q6_mode, &cur_bypass,
                             &cur_rx_rate, &rx_wb_fallback, &wb_check_ticks,
                             &wb_rx_seen);
      if (qrc != 0 && qrc != -ENOTCONN && !start_err_logged) {
        fprintf(stderr, "bananarchy-blackboxd: q6voice start error %d\n", qrc);
        start_err_logged = 1;
      }
      if (bypass_ecns && cur_q6_mode != 0U && cur_bypass == 0U) {
        uint32_t b = 1U;
        if (ioctl(q6fd, Q6VOICE_PCM_IOC_SET_BYPASS, &b) == 0)
          cur_bypass = 1U;
      }
    }

    if (cur_q6_mode == Q6VOICE_PCM_MODE_FULL_DUPLEX &&
        cur_rx_rate == 16000U && !wb_rx_seen) {
      if (wb_check_ticks < 4) {
        wb_check_ticks++;
        poll_ms = 20;
      } else {
        struct q6voice_pcm_status st;
        memset(&st, 0, sizeof(st));
        if (ioctl(q6fd, Q6VOICE_PCM_IOC_GET_STATUS, &st) == 0 &&
            st.rx_notify_cnt == 0U && st.err_notify_cnt > 0U) {
          rx_wb_fallback = 1;
          sync_q6_mode(q6fd, &g_bb, &cur_q6_mode, &cur_bypass,
                       &cur_rx_rate, &rx_wb_fallback, &wb_check_ticks,
                       &wb_rx_seen);
        }
      }
    }

    pfds[0].fd = srvfd;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    pfds[1].fd = q6fd;
    pfds[1].events = (cur_q6_mode != 0U) ? POLLIN : 0;
    pfds[1].revents = 0;
    nfd = (cur_q6_mode != 0U) ? 2 : 1;

    if (cur_q6_mode == 0U && g_bb.state != BB_STATE_BYPASS && wait_tries < 250) {
      poll_ms = 20;
      wait_tries++;
    }
    prc = poll(pfds, (nfds_t)nfd, poll_ms);
    if (prc < 0) {
      if (errno == EINTR)
        continue;
      break;
    }

    if (nfd == 2 && (pfds[1].revents & POLLHUP)) {
      break;
    }

    if (nfd == 2 && (pfds[1].revents & POLLIN)) {
      struct q6voice_pcm_frame frames[8];
      ssize_t rbytes = read(q6fd, frames, sizeof(frames));
      if (rbytes == 0)
        break;
      if (rbytes > 0) {
        size_t count = (size_t)rbytes / sizeof(struct q6voice_pcm_frame);
        size_t idx;
        for (idx = 0; idx < count; ++idx) {
          struct q6voice_pcm_frame out_f;
          int16_t tmp_mic[LAPSE_FRAME_SAMPLES];
          int16_t tmp_out[LAPSE_FRAME_SAMPLES];
          int16_t tmp_wb[LAPSE_T2C_WB_FRAME_SAMPLES];
          int is_16k = (frames[idx].rate == 16000U ||
                        frames[idx].bytes ==
                            LAPSE_T2C_WB_FRAME_SAMPLES * sizeof(int16_t));
          size_t min_bytes = (is_16k ? LAPSE_T2C_WB_FRAME_SAMPLES
                                     : LAPSE_FRAME_SAMPLES) *
                             sizeof(int16_t);

          if (frames[idx].bytes < min_bytes)
            continue;

          memset(&out_f, 0, sizeof(out_f));
          out_f.dir = frames[idx].dir;

          if (frames[idx].dir == Q6VOICE_DIR_RX) {
            wb_rx_seen = 1;
            if (is_16k) {
              int16_t rx_8k[LAPSE_FRAME_SAMPLES];
              size_t k;
              for (k = 0; k < LAPSE_FRAME_SAMPLES; ++k) {
                rx_8k[k] = (int16_t)(((int32_t)frames[idx].samples[2U * k] +
                                      (int32_t)frames[idx].samples[2U * k + 1U]) /
                                     2);
              }
              bb_session_tick_rx_20ms(&g_bb, rx_8k, tmp_out, tmp_wb);
              memcpy(g_last_spk_8k, tmp_out, sizeof(tmp_out));
              if (cur_q6_mode == Q6VOICE_PCM_MODE_FULL_DUPLEX) {
                out_f.bytes = LAPSE_T2C_WB_FRAME_SAMPLES * sizeof(int16_t);
                out_f.rate = 16000U;
                memcpy(out_f.samples, tmp_wb, sizeof(tmp_wb));
                ssize_t w = write(q6fd, &out_f, sizeof(out_f));
                (void)w;
              }
            } else {
              bb_session_tick_rx_20ms(&g_bb, frames[idx].samples, tmp_out, NULL);
              memcpy(g_last_spk_8k, tmp_out, sizeof(tmp_out));
              if (cur_q6_mode == Q6VOICE_PCM_MODE_FULL_DUPLEX) {
                out_f.bytes = LAPSE_FRAME_SAMPLES * sizeof(int16_t);
                out_f.rate = 8000U;
                memcpy(out_f.samples, tmp_out, sizeof(tmp_out));
                ssize_t w = write(q6fd, &out_f, sizeof(out_f));
                (void)w;
              }
            }
          } else if (frames[idx].dir == Q6VOICE_DIR_TX &&
                     cur_q6_mode == Q6VOICE_PCM_MODE_FULL_DUPLEX) {
            if (is_16k) {
              size_t k;
              for (k = 0; k < LAPSE_FRAME_SAMPLES; ++k) {
                tmp_mic[k] = (int16_t)(((int32_t)frames[idx].samples[2U * k] +
                                        (int32_t)frames[idx].samples[2U * k + 1U]) /
                                       2);
              }
              if (g_bb.state >= BB_STATE_HANDSHAKE)
                bb_apply_spk_ducking(&g_bb, g_last_spk_8k, tmp_mic);
              bb_session_tick_tx_20ms(&g_bb, tmp_mic, tmp_out);
              lapse_t2c_upsample_8k_to_16k_20ms(g_tx_up8_hist, tmp_out,
                                                out_f.samples);
              out_f.bytes = LAPSE_T2C_WB_FRAME_SAMPLES * sizeof(int16_t);
              out_f.rate = 16000U;
            } else {
              memcpy(tmp_mic, frames[idx].samples, sizeof(tmp_mic));
              if (g_bb.state >= BB_STATE_HANDSHAKE)
                bb_apply_spk_ducking(&g_bb, g_last_spk_8k, tmp_mic);
              bb_session_tick_tx_20ms(&g_bb, tmp_mic, out_f.samples);
              out_f.bytes = LAPSE_FRAME_SAMPLES * sizeof(int16_t);
              out_f.rate = 8000U;
            }
            {
              ssize_t w = write(q6fd, &out_f, sizeof(out_f));
              (void)w;
            }
            lapse_memzero(tmp_mic, sizeof(tmp_mic));
          }
        }
      }
    }

    if (pfds[0].revents & POLLIN) {
      int cfd = accept4(srvfd, NULL, NULL, SOCK_CLOEXEC);
      if (cfd >= 0) {
        handle_ctl_cmd(cfd, &g_bb);
        close(cfd);
      }
    }

    {
      blackbox_status_t cur_st;
      bb_session_get_status(&g_bb, &cur_st);
      if (cur_st.state != last_pub_state ||
          cur_st.pub_chunks_rx != last_pub_chunks ||
          cur_st.tx_gear != last_pub_gear ||
          cur_st.sas_verified != last_pub_verified ||
          cur_st.handshake_timed_out != last_pub_timed_out ||
          cur_st.peer_requested_downgrade != last_pub_peer_down ||
          strcmp(cur_st.sas_digits, last_pub_sas) != 0) {
        bb_notify_callscreen_fifo(&g_bb, NULL);
        last_pub_state = cur_st.state;
        last_pub_chunks = cur_st.pub_chunks_rx;
        last_pub_gear = cur_st.tx_gear;
        last_pub_verified = cur_st.sas_verified;
        last_pub_timed_out = cur_st.handshake_timed_out;
        last_pub_peer_down = cur_st.peer_requested_downgrade;
        snprintf(last_pub_sas, sizeof(last_pub_sas), "%s", cur_st.sas_digits);
      }
    }
  }

  if (q6fd >= 0) {
    if (cur_q6_mode != 0U)
      ioctl(q6fd, Q6VOICE_PCM_IOC_STOP);
    if (cur_bypass != 0U) {
      uint32_t z = 0U;
      ioctl(q6fd, Q6VOICE_PCM_IOC_SET_BYPASS, &z);
    }
    close(q6fd);
  }
  if (srvfd >= 0)
    close(srvfd);
  if (g_sock_path[0])
    unlink(g_sock_path);
  bb_session_destroy(&g_bb);
  bb_notify_callscreen_fifo(NULL, NULL);
  lapse_memzero(g_last_spk_8k, sizeof(g_last_spk_8k));
  return 0;
}

static int parse_bool_val(const char *v, uint8_t *out)
{
  if (!v || !out)
    return -1;
  if (strcmp(v, "1") == 0 || strcmp(v, "on") == 0 || strcmp(v, "true") == 0) {
    *out = 1U;
    return 0;
  }
  if (strcmp(v, "0") == 0 || strcmp(v, "off") == 0 || strcmp(v, "false") == 0) {
    *out = 0U;
    return 0;
  }
  return -1;
}

static int cmd_config_get(const char *key)
{
  blackbox_config_t cfg;
  bb_config_load(&cfg, NULL);
  if (!key || !key[0]) {
    printf("mode=%s\n"
           "max_gear=%s\n"
           "wideband_t2c=%u\n"
           "passive_rx=%u\n"
           "auto_accept_peers=%u\n"
           "remember_peers=%u\n"
           "strict_mute_plain=%u\n"
           "handshake_timeout_ms=%u\n"
           "link_lost_timeout_ms=%u\n",
           bb_mode_to_str(cfg.mode),
           bb_gear_label(cfg.max_gear),
           (unsigned)cfg.wideband_t2c,
           (unsigned)cfg.passive_rx,
           (unsigned)cfg.auto_accept_peers,
           (unsigned)cfg.remember_peers,
           (unsigned)cfg.strict_mute_plain,
           (unsigned)cfg.handshake_timeout_ms,
           (unsigned)cfg.link_lost_timeout_ms);
    return 0;
  }
  if (strcmp(key, "mode") == 0)
    printf("%s\n", bb_mode_to_str(cfg.mode));
  else if (strcmp(key, "max_gear") == 0)
    printf("%s\n", bb_gear_label(cfg.max_gear));
  else if (strcmp(key, "wideband_t2c") == 0)
    printf("%u\n", (unsigned)cfg.wideband_t2c);
  else if (strcmp(key, "passive_rx") == 0)
    printf("%u\n", (unsigned)cfg.passive_rx);
  else if (strcmp(key, "auto_accept_peers") == 0)
    printf("%u\n", (unsigned)cfg.auto_accept_peers);
  else if (strcmp(key, "remember_peers") == 0)
    printf("%u\n", (unsigned)cfg.remember_peers);
  else if (strcmp(key, "strict_mute_plain") == 0)
    printf("%u\n", (unsigned)cfg.strict_mute_plain);
  else if (strcmp(key, "handshake_timeout_ms") == 0)
    printf("%u\n", (unsigned)cfg.handshake_timeout_ms);
  else if (strcmp(key, "link_lost_timeout_ms") == 0)
    printf("%u\n", (unsigned)cfg.link_lost_timeout_ms);
  else {
    fprintf(stderr, "ERR unknown_key\n");
    return 1;
  }
  return 0;
}

static int cmd_config_set(const char *key, const char *val)
{
  blackbox_config_t cfg;
  if (!key || !key[0] || !val || !val[0]) {
    fprintf(stderr, "ERR invalid_args\n");
    return 1;
  }
  bb_config_load(&cfg, NULL);
  if (strcmp(key, "mode") == 0) {
    if (strcmp(val, "smart_auto") == 0 || strcmp(val, "auto") == 0)
      cfg.mode = BB_MODE_SMART_AUTO;
    else if (strcmp(val, "manual") == 0)
      cfg.mode = BB_MODE_MANUAL;
    else if (strcmp(val, "proactive") == 0)
      cfg.mode = BB_MODE_PROACTIVE;
    else if (strcmp(val, "strict") == 0)
      cfg.mode = BB_MODE_STRICT;
    else {
      fprintf(stderr, "ERR invalid_value\n");
      return 1;
    }
  } else if (strcmp(key, "max_gear") == 0) {
    if (strcmp(val, "1") == 0)
      cfg.max_gear = LAPSE_GEAR_1;
    else if (strcmp(val, "2") == 0)
      cfg.max_gear = LAPSE_GEAR_2;
    else if (strcmp(val, "3") == 0)
      cfg.max_gear = LAPSE_GEAR_3;
    else {
      fprintf(stderr, "ERR invalid_value\n");
      return 1;
    }
  } else if (strcmp(key, "wideband_t2c") == 0) {
    if (parse_bool_val(val, &cfg.wideband_t2c) != 0)
      return 1;
  } else if (strcmp(key, "passive_rx") == 0) {
    if (parse_bool_val(val, &cfg.passive_rx) != 0)
      return 1;
  } else if (strcmp(key, "auto_accept_peers") == 0) {
    if (parse_bool_val(val, &cfg.auto_accept_peers) != 0)
      return 1;
  } else if (strcmp(key, "remember_peers") == 0) {
    if (parse_bool_val(val, &cfg.remember_peers) != 0)
      return 1;
  } else if (strcmp(key, "strict_mute_plain") == 0) {
    if (parse_bool_val(val, &cfg.strict_mute_plain) != 0)
      return 1;
  } else if (strcmp(key, "handshake_timeout_ms") == 0) {
    long ms = strtol(val, NULL, 10);
    if (ms < 1000L || ms > 30000L)
      return 1;
    cfg.handshake_timeout_ms = (uint32_t)ms;
  } else if (strcmp(key, "link_lost_timeout_ms") == 0) {
    long ms = strtol(val, NULL, 10);
    if (ms < 1000L || ms > 30000L)
      return 1;
    cfg.link_lost_timeout_ms = (uint32_t)ms;
  } else {
    fprintf(stderr, "ERR unknown_key\n");
    return 1;
  }
  if (bb_config_save(&cfg, NULL) != 0)
    return 1;
  printf("OK\n");
  return 0;
}

static void print_usage(const char *argv0)
{
  fprintf(stderr,
          "Usage:\n"
          "  %s --selftest [--play] [--gear=1|2|3]\n"
          "  %s --cellular --role=caller|callee [--peer=<num>] [--force] [--bypass-ecns]\n"
          "  %s --ctl <CMD...>\n"
          "  %s --config-get [key]\n"
          "  %s --config-set <key> <val>\n"
          "  %s --forget-peers\n",
          argv0, argv0, argv0, argv0, argv0, argv0);
}

int main(int argc, char **argv)
{
  int selftest = 0;
  int cellular = 0;
  int play = 0;
  int force = 0;
  int bypass_ecns = 0;
  uint8_t is_callee = 0U;
  uint8_t gear = 0U;
  const char *peer = "";
  int i;
  struct sigaction sa;

  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_sig;
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);

  if (argc >= 2 && strcmp(argv[1], "--ctl") == 0) {
    char cmdline[448];
    char rsp[512];
    size_t off = 0U;
    if (argc < 3) {
      print_usage(argv[0]);
      return 2;
    }
    cmdline[0] = '\0';
    for (i = 2; i < argc && off + 2U < sizeof(cmdline); ++i) {
      int n = snprintf(cmdline + off, sizeof(cmdline) - off, "%s%s",
                       (i > 2) ? " " : "", argv[i]);
      if (n < 0 || off + (size_t)n >= sizeof(cmdline))
        break;
      off += (size_t)n;
    }
    if (bb_send_sock_cmd(NULL, cmdline, rsp, sizeof(rsp), 1500) != 0 || !rsp[0]) {
      fprintf(stderr, "ERR blackbox_daemon_unavailable\n");
      return 1;
    }
    printf("%s%s", rsp, (rsp[strlen(rsp) - 1U] == '\n') ? "" : "\n");
    return (strncmp(rsp, "OK", 2) == 0) ? 0 : 1;
  }
  if (argc >= 2 && strcmp(argv[1], "--config-get") == 0)
    return cmd_config_get(argc >= 3 ? argv[2] : NULL);
  if (argc >= 2 && strcmp(argv[1], "--config-set") == 0) {
    if (argc < 4) {
      print_usage(argv[0]);
      return 2;
    }
    return cmd_config_set(argv[2], argv[3]);
  }
  if (argc >= 2 && strcmp(argv[1], "--forget-peers") == 0) {
    bb_peers_clear_all(NULL);
    printf("OK\n");
    return 0;
  }

  for (i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--selftest") == 0) {
      selftest = 1;
    } else if (strcmp(argv[i], "--cellular") == 0) {
      cellular = 1;
    } else if (strcmp(argv[i], "--play") == 0) {
      play = 1;
    } else if (strcmp(argv[i], "--force") == 0) {
      force = 1;
    } else if (strcmp(argv[i], "--bypass-ecns") == 0) {
      bypass_ecns = 1;
    } else if (strcmp(argv[i], "--role=callee") == 0) {
      is_callee = 1U;
    } else if (strcmp(argv[i], "--role=caller") == 0) {
      is_callee = 0U;
    } else if (strncmp(argv[i], "--peer=", 7) == 0) {
      peer = argv[i] + 7;
    } else if (strncmp(argv[i], "--gear=", 7) == 0) {
      const char *g = argv[i] + 7;
      if (strcmp(g, "1") == 0)
        gear = LAPSE_GEAR_1;
      else if (strcmp(g, "2") == 0)
        gear = LAPSE_GEAR_2;
      else if (strcmp(g, "3") == 0)
        gear = LAPSE_GEAR_3;
      else {
        print_usage(argv[0]);
        return 2;
      }
    } else {
      print_usage(argv[0]);
      return 2;
    }
  }

  if (selftest)
    return run_selftest(gear, play);
  if (cellular)
    return run_cellular_daemon(is_callee, peer, force, bypass_ecns);

  print_usage(argv[0]);
  return 2;
}
