#!/usr/bin/env python3
"""Host C++20 verification for Blackbox transport integration (VoWiFi, SIP, CLI/FIFO)."""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

BASE_DIR = Path(__file__).resolve().parents[1]
DAEMONS_DIR = BASE_DIR / "src/bananarchy-daemons"
PLUG_DIR = BASE_DIR / "src/dwm-plugins"
LIBLAPSE_DIR = BASE_DIR / "src/liblapse"

HARNESS_CPP = r'''
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "blackbox_core.h"

static void expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
}

static uint64_t now_ms() {
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000ULL +
         static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

static void downsample2(const int16_t* in16k, size_t n16, int16_t* out8k) {
  size_t n8 = n16 / 2;
  for (size_t i = 0; i < n8; ++i) {
    out8k[i] = static_cast<int16_t>(
        (static_cast<int32_t>(in16k[2U * i]) + in16k[2U * i + 1U]) / 2);
  }
}

static void test_text_commands_and_fifo(const char* tmpdir) {
  char rsp[512];
  expect(bb_handle_text_cmd(nullptr, "STATUS", rsp, sizeof(rsp), nullptr) == 0,
         "STATUS with NULL session must return 0");
  expect(std::strstr(rsp, "OK state=BYPASS") != nullptr,
         "STATUS with NULL session must report BYPASS");
  expect(bb_handle_text_cmd(nullptr, "UPGRADE", rsp, sizeof(rsp), nullptr) == -1,
         "UPGRADE with NULL session must fail");
  expect(std::strcmp(rsp, "ERR no_active_call\n") == 0,
         "NULL UPGRADE error mismatch");

  std::string home = std::string(tmpdir) + "/cmd_home";
  mkdir(home.c_str(), 0700);
  bb_session_t sess{};
  blackbox_config_t cfg{};
  bb_config_default(&cfg);
  cfg.mode = BB_MODE_MANUAL;
  cfg.passive_rx = 0;
  expect(bb_session_init(&sess, &cfg, "+15550101", 0U, home.c_str()) == 0,
         "session_init cmd test");

  expect(bb_handle_text_cmd(&sess, "GEAR 1", rsp, sizeof(rsp), home.c_str()) == 1,
         "GEAR 1");
  expect(sess.cfg.max_gear == LAPSE_GEAR_1, "gear changed to 1");
  expect(bb_handle_text_cmd(&sess, "GEAR 3", rsp, sizeof(rsp), home.c_str()) == 1,
         "GEAR 3");
  expect(sess.cfg.max_gear == LAPSE_GEAR_3, "gear changed to 3");
  expect(bb_handle_text_cmd(&sess, "GEAR 2", rsp, sizeof(rsp), home.c_str()) == 1,
         "GEAR 2");
  expect(sess.cfg.max_gear == LAPSE_GEAR_2, "gear changed to 2");
  expect(bb_handle_text_cmd(&sess, "GEAR 2p", rsp, sizeof(rsp), home.c_str()) == -1,
         "legacy GEAR 2p rejected");
  expect(std::strcmp(rsp, "ERR invalid_gear\n") == 0, "legacy GEAR 2p error message");
  expect(bb_handle_text_cmd(&sess, "GEAR bad", rsp, sizeof(rsp), home.c_str()) == -1,
         "invalid GEAR rejected");
  expect(std::strcmp(rsp, "ERR invalid_gear\n") == 0, "invalid GEAR message");

  expect(bb_handle_text_cmd(&sess, "SPEAKER 1", rsp, sizeof(rsp), home.c_str()) == 1,
         "SPEAKER 1");
  expect(sess.speaker_mode == 1U, "speaker enabled");

  expect(bb_handle_text_cmd(&sess, "T2C 0", rsp, sizeof(rsp), home.c_str()) == 1,
         "T2C 0");
  expect(sess.cfg.wideband_t2c == 0U && sess.t2c.enabled == 0U, "t2c disabled live");
  expect(bb_handle_text_cmd(&sess, "T2C 1", rsp, sizeof(rsp), home.c_str()) == 1,
         "T2C 1");
  expect(sess.cfg.wideband_t2c == 1U && sess.t2c.enabled == 1U, "t2c enabled live");

  expect(bb_handle_text_cmd(&sess, "VERIFY", rsp, sizeof(rsp), home.c_str()) == -1,
         "VERIFY before establish rejected");
  expect(bb_handle_text_cmd(&sess, "REKEY", rsp, sizeof(rsp), home.c_str()) == -1,
         "REKEY before establish rejected");
  expect(bb_handle_text_cmd(&sess, "NOPE", rsp, sizeof(rsp), home.c_str()) == -1,
         "unknown command rejected");
  expect(std::strcmp(rsp, "ERR unknown\n") == 0, "unknown error message");

  expect(bb_handle_text_cmd(&sess, "UPGRADE\n", rsp, sizeof(rsp), home.c_str()) == 1,
         "UPGRADE with trailing newline");
  expect(sess.state == BB_STATE_HANDSHAKE, "UPGRADE moved to HANDSHAKE");
  expect(bb_handle_text_cmd(&sess, "STATUS", rsp, sizeof(rsp), home.c_str()) == 0,
         "STATUS in HANDSHAKE");
  expect(std::strstr(rsp, "OK state=HANDSHAKE") != nullptr,
         "STATUS reports HANDSHAKE");
  expect(bb_handle_text_cmd(&sess, "CANCEL", rsp, sizeof(rsp), home.c_str()) == 1,
         "CANCEL in HANDSHAKE");
  expect(sess.state == BB_STATE_BYPASS, "CANCEL returned to BYPASS");

  // FIFO test 1: non-blocking when NO reader is open (ENXIO)
  std::string fifo = std::string(tmpdir) + "/callscreen.fifo";
  expect(mkfifo(fifo.c_str(), 0600) == 0, "mkfifo");
  uint64_t t0 = now_ms();
  bb_notify_callscreen_fifo(&sess, fifo.c_str());
  uint64_t dt = now_ms() - t0;
  expect(dt < 200, "bb_notify_callscreen_fifo must not block without reader");

  // FIFO test 2: exact formatted message when reader IS open
  int rfd = open(fifo.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  expect(rfd >= 0, "open fifo reader");
  expect(bb_handle_text_cmd(&sess, "GEAR 3", rsp, sizeof(rsp), home.c_str()) == 1,
         "GEAR 3 for fifo test");
  expect(bb_handle_text_cmd(&sess, "UPGRADE", rsp, sizeof(rsp), home.c_str()) == 1,
         "UPGRADE for fifo test");
  bb_notify_callscreen_fifo(&sess, fifo.c_str());
  char rbuf[512]{};
  ssize_t nr = read(rfd, rbuf, sizeof(rbuf) - 1);
  expect(nr > 0, "fifo read non-empty");
  rbuf[nr] = '\0';
  expect(std::strcmp(rbuf, "BLACKBOX HANDSHAKE 2 0 - - 0 0 0\n") == 0,
         "exact formatted G2-FAST FIFO message");

  expect(bb_handle_text_cmd(&sess, "GEAR 1", rsp, sizeof(rsp), home.c_str()) == 1,
         "GEAR 1 during handshake");
  bb_notify_callscreen_fifo(&sess, fifo.c_str());
  nr = read(rfd, rbuf, sizeof(rbuf) - 1);
  expect(nr > 0, "fifo read G1 handshake");
  rbuf[nr] = '\0';
  expect(std::strcmp(rbuf, "BLACKBOX HANDSHAKE 1 0 - - 0 0 0\n") == 0,
         "exact formatted G1 handshake FIFO message");

  bb_notify_callscreen_fifo(nullptr, fifo.c_str());
  nr = read(rfd, rbuf, sizeof(rbuf) - 1);
  expect(nr > 0, "fifo read teardown bypass");
  rbuf[nr] = '\0';
  expect(std::strcmp(rbuf, "BLACKBOX BYPASS 3 0 - - 0 0 0\n") == 0,
         "exact formatted NULL bypass FIFO message");
  close(rfd);
  bb_session_destroy(&sess);
  std::printf("  [PASS] text_commands_and_fifo_nonblocking\n");
}

static void test_wideband_16k_resampling_loopback(const char* tmpdir) {
  std::string homeA = std::string(tmpdir) + "/wb_home_a";
  std::string homeB = std::string(tmpdir) + "/wb_home_b";
  mkdir(homeA.c_str(), 0700);
  mkdir(homeB.c_str(), 0700);

  bb_session_t caller{}, callee{};
  blackbox_config_t cfg{};
  bb_config_default(&cfg);
  cfg.mode = BB_MODE_PROACTIVE;
  cfg.max_gear = LAPSE_GEAR_3;
  cfg.wideband_t2c = 1U;

  expect(bb_session_init(&caller, &cfg, "+15559999", 0U, homeA.c_str()) == 0, "init caller");
  expect(bb_session_init(&callee, &cfg, "+15558888", 1U, homeB.c_str()) == 0, "init callee");

  int16_t up_hist_a[15]{};
  int16_t up_hist_b[15]{};
  int16_t mic16_a[320], mic16_b[320];
  int16_t mic8_a[160], mic8_b[160];
  int16_t line8_a2b[160], line8_b2a[160];
  int16_t wire16_a2b[320], wire16_b2a[320];
  int16_t rx8_a[160], rx8_b[160];
  int16_t spk8_a[160], spk8_b[160];
  int16_t spk16_a[320], spk16_b[320];

  uint32_t est_ms = 0;
  uint64_t sq_acc = 0;
  uint32_t sq_cnt = 0;

  for (uint32_t f = 0; f < 160; ++f) {
    for (uint32_t n = 0; n < 320; ++n) {
      uint32_t idx = f * 320U + n;
      int32_t v = 2200 * ((idx % 128U) < 64U ? 1 : -1) +
                  1600 * ((idx % 32U) < 16U ? 1 : -1) +
                  900 * ((idx % 12U) < 6U ? 1 : -1);
      mic16_a[n] = static_cast<int16_t>(v);
      mic16_b[n] = static_cast<int16_t>(v >> 1);
    }

    downsample2(mic16_a, 320, mic8_a);
    downsample2(mic16_b, 320, mic8_b);

    bb_session_tick_tx_20ms(&caller, mic8_a, line8_a2b);
    bb_session_tick_tx_20ms(&callee, mic8_b, line8_b2a);

    // Wideband codec simulation (AMR-WB / Opus 16 kHz upsample -> wire -> downsample)
    lapse_t2c_upsample_8k_to_16k_20ms(up_hist_a, line8_a2b, wire16_a2b);
    lapse_t2c_upsample_8k_to_16k_20ms(up_hist_b, line8_b2a, wire16_b2a);
    downsample2(wire16_a2b, 320, rx8_b);
    downsample2(wire16_b2a, 320, rx8_a);

    bb_session_tick_rx_20ms(&caller, rx8_a, spk8_a, spk16_a);
    bb_session_tick_rx_20ms(&callee, rx8_b, spk8_b, spk16_b);

    blackbox_status_t sta{}, stb{};
    bb_session_get_status(&caller, &sta);
    bb_session_get_status(&callee, &stb);
    if (est_ms == 0 && sta.state == BB_STATE_ESTABLISHED &&
        stb.state == BB_STATE_ESTABLISHED) {
      est_ms = (f + 1U) * 20U;
    }
    if (est_ms > 0) {
      for (uint32_t n = 0; n < 320; ++n) {
        int32_t x = spk16_b[n];
        sq_acc += static_cast<uint64_t>(static_cast<int64_t>(x) * static_cast<int64_t>(x));
        ++sq_cnt;
      }
    }
  }

  blackbox_status_t sta{}, stb{};
  bb_session_get_status(&caller, &sta);
  bb_session_get_status(&callee, &stb);
  expect(est_ms > 0, "wideband 16k resampled loopback failed to establish");
  expect(sta.state == BB_STATE_ESTABLISHED && stb.state == BB_STATE_ESTABLISHED,
         "both wideband endpoints established");
  expect(sta.sas_words[0] != '\0' && std::strcmp(sta.sas_words, stb.sas_words) == 0,
         "wideband SAS words match");
  expect(sta.sas_digits[0] != '\0' && std::strcmp(sta.sas_digits, stb.sas_digits) == 0,
         "wideband SAS PIN matches");
  uint32_t rms = lapse_isqrt64(sq_acc / (sq_cnt ? sq_cnt : 1U));
  expect(rms > 100U, "wideband 16k Tier-2C speech RMS must exceed 100");

  char rsp[512];
  expect(bb_handle_text_cmd(&caller, "VERIFY", rsp, sizeof(rsp), homeA.c_str()) == 1,
         "VERIFY established caller via bb_handle_text_cmd");
  expect(caller.state == BB_STATE_VERIFIED, "caller VERIFIED");
  expect(bb_handle_text_cmd(&caller, "DOWNGRADE", rsp, sizeof(rsp), homeA.c_str()) == 1,
         "DOWNGRADE via bb_handle_text_cmd");
  expect(caller.state == BB_STATE_DOWNGRADING, "caller DOWNGRADING");

  bb_session_destroy(&caller);
  bb_session_destroy(&callee);
  std::printf("  [PASS] wideband_16k_resampling_loopback (est=%u ms, rms=%u, sas=%s)\n",
              est_ms, rms, sta.sas_words);
}

int main(int argc, char** argv) {
  expect(argc == 2, "expected tmpdir arg");
  std::printf("=== Running Blackbox Transport Tests ===\n");
  test_text_commands_and_fifo(argv[1]);
  test_wideband_16k_resampling_loopback(argv[1]);
  std::printf("ALL BLACKBOX TRANSPORT TESTS PASSED\n");
  return 0;
}
'''


def check_static_invariants():
  vowifi_src = (PLUG_DIR / "bananarchy_vowifi.cpp").read_text()
  for needle in (
      '#include "../bananarchy-daemons/blackbox_core.h"',
      "bb_session_init(&bbSession",
      "bb_session_tick_tx_20ms(&bbSession",
      "bb_session_tick_rx_20ms(&bbSession",
      "bb_notify_callscreen_fifo",
      "bb_handle_text_cmd",
      "DIAL_BB ",
      "\"BLACKBOX \"",
      "\"FORCE_NEXT\"",
  ):
    if needle not in vowifi_src:
      raise RuntimeError(f"bananarchy_vowifi.cpp missing expected Blackbox hook: {needle}")

  sip_src = (PLUG_DIR / "sip_plugin.cpp").read_text()
  for needle in (
      '#include "../bananarchy-daemons/blackbox_core.h"',
      "bb_session_init(&bb_",
      "bb_session_tick_tx_20ms(&bb_",
      "bb_session_tick_rx_20ms(&bb_",
      "bb_handle_text_cmd",
      "bb_format_callscreen_msg",
      "consumeBlackboxUpdate",
      "DIAL_BB ",
      "BLACKBOX ",
  ):
    if needle not in sip_src:
      raise RuntimeError(f"sip_plugin.cpp missing expected Blackbox hook: {needle}")

  daemon_src = (DAEMONS_DIR / "bananarchy-blackboxd.c").read_text()
  for needle in ("bb_notify_callscreen_fifo", "bb_handle_text_cmd", "bb_gear_label"):
    if needle not in daemon_src:
      raise RuntimeError(f"bananarchy-blackboxd.c must use shared helper {needle}")
  for dup in ("static void notify_callscreen_fifo", "static const char *state_label"):
    if dup in daemon_src:
      raise RuntimeError(f"bananarchy-blackboxd.c retains duplicate helper {dup}")

  for build_sh in ("scripts/build-dwm-plugins.sh", "scripts/build-sxmo-x11.sh"):
    btxt = (BASE_DIR / build_sh).read_text()
    for needle in ("liblapse_t2c.a", "liblapse.a", "/bananarchy/src/bananarchy-daemons"):
      if needle not in btxt:
        raise RuntimeError(f"{build_sh} missing {needle}")

  print("  [PASS] static_transport_and_build_invariants")


def main():
  check_static_invariants()
  with tempfile.TemporaryDirectory(prefix="bananarchy-bb-transports-") as td:
    tmp = Path(td)
    objs = []
    for c_src in sorted((LIBLAPSE_DIR / "src").glob("*.c")):
      obj = tmp / f"lapse_{c_src.stem}.o"
      subprocess.run(
          ["gcc", "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror",
           f"-I{LIBLAPSE_DIR / 'include'}", "-c", str(c_src), "-o", str(obj)],
          check=True,
      )
      objs.append(str(obj))
    for c_src in sorted((LIBLAPSE_DIR / "t2c").glob("*.c")):
      obj = tmp / f"t2c_{c_src.stem}.o"
      subprocess.run(
          ["gcc", "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror",
           f"-I{LIBLAPSE_DIR / 'include'}", f"-I{LIBLAPSE_DIR / 't2c'}",
           "-c", str(c_src), "-o", str(obj)],
          check=True,
      )
      objs.append(str(obj))

    harness = tmp / "test_transports.cpp"
    harness.write_text(HARNESS_CPP)
    bin_path = tmp / "test_transports"
    subprocess.run(
        ["g++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
         f"-I{DAEMONS_DIR}", f"-I{LIBLAPSE_DIR / 'include'}",
         str(harness), *objs, "-o", str(bin_path)],
        check=True,
    )
    subprocess.run([str(bin_path), str(tmp)], check=True)


if __name__ == "__main__":
  try:
    main()
  except Exception as exc:
    print(f"[!] FAIL: {exc}", file=sys.stderr)
    sys.exit(1)
