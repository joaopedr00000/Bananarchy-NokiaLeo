// SPDX-License-Identifier: GPL-2.0-only
// Blackbox Security (LAPSE v2) DWM Configurator Plugin (blackbox.so / xblackbox)
// Zero-overflow 240x320 NeoUI applet replacing cramped dmenu parameter lists.

#include "phone_data.h"
#include "../sxmo-dwm/dwm_plugin.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <poll.h>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

std::string effectiveHomeDir() {
  struct stat st {};
  const char* duressEnv = std::getenv("BANANARCHY_DURESS");
  if (duressEnv && std::strcmp(duressEnv, "1") == 0) {
    return "/tmp/duress_home";
  }
  if ((::stat("/tmp/bananarchy_duress_mode", &st) == 0 ||
       ::stat("/tmp/bananarchy_duress", &st) == 0 ||
       ::stat("/tmp/duress_active", &st) == 0) &&
      ::stat("/tmp/duress_home", &st) == 0 && S_ISDIR(st.st_mode)) {
    return "/tmp/duress_home";
  }
  const char* bh = std::getenv("BANANARCHY_HOME");
  if (bh && bh[0]) return bh;
  const char* h = std::getenv("HOME");
  if (h && h[0] && std::strcmp(h, "/") != 0 && std::strcmp(h, "/root") != 0) {
    return h;
  }
  return "/home/user";
}

struct BlackboxUiConfig {
  std::string mode = "smart_auto";
  std::string maxGear = "3";
  bool widebandT2c = true;
  bool passiveRx = true;
  bool autoAcceptPeers = true;
  bool rememberPeers = true;
  bool strictMutePlain = false;
  int savedPeersCount = 0;
  bool q6VoiceReady = false;

  void parseConfFile(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return;
    std::string line;
    while (std::getline(ifs, line)) {
      std::string s = trimStr(line);
      if (s.empty() || s[0] == '#') continue;
      size_t eq = s.find('=');
      if (eq == std::string::npos) continue;
      std::string k = trimStr(s.substr(0, eq));
      std::string v = trimStr(s.substr(eq + 1));
      if (k == "mode") {
        if (v == "smart_auto" || v == "auto") mode = "smart_auto";
        else if (v == "manual" || v == "proactive" || v == "strict") mode = v;
      } else if (k == "max_gear") {
        if (v == "1" || v == "2" || v == "3") maxGear = v;
      } else if (k == "wideband_t2c") {
        widebandT2c = (std::atoi(v.c_str()) != 0);
      } else if (k == "passive_rx") {
        passiveRx = (std::atoi(v.c_str()) != 0);
      } else if (k == "auto_accept_peers") {
        autoAcceptPeers = (std::atoi(v.c_str()) != 0);
      } else if (k == "remember_peers") {
        rememberPeers = (std::atoi(v.c_str()) != 0);
      } else if (k == "strict_mute_plain") {
        strictMutePlain = (std::atoi(v.c_str()) != 0);
      }
    }
  }

  void reload() {
    mode = "smart_auto";
    maxGear = "3";
    widebandT2c = true;
    passiveRx = true;
    autoAcceptPeers = true;
    rememberPeers = true;
    strictMutePlain = false;
    parseConfFile("/etc/bananarchy/blackbox.conf");
    std::string home = effectiveHomeDir();
    parseConfFile(home + "/.config/bananarchy/blackbox.conf");

    savedPeersCount = 0;
    std::ifstream pifs(home + "/.config/bananarchy/blackbox_peers.tsv");
    if (pifs.is_open()) {
      std::string line;
      while (std::getline(pifs, line)) {
        std::string s = trimStr(line);
        if (!s.empty() && s[0] != '#') {
          savedPeersCount++;
        }
      }
    }
    q6VoiceReady = (::access("/dev/q6voice_pcm", F_OK) == 0);
  }
};

struct SelftestResult {
  bool passed = false;
  std::string gear = "3";
  int establishedMs = 0;
  int rms = 0;
  std::string sasWords;
  std::string pin;
};

std::string extractQuotedAttr(const std::string& line, const char* key) {
  std::string pat = std::string(key) + "=\"";
  size_t pos = line.find(pat);
  if (pos == std::string::npos) return "";
  pos += pat.size();
  size_t end = line.find('"', pos);
  if (end == std::string::npos) return "";
  return line.substr(pos, end - pos);
}

std::string extractTokenAttr(const std::string& line, const char* key) {
  std::string pat = std::string(key) + "=";
  size_t pos = line.find(pat);
  if (pos == std::string::npos) return "";
  pos += pat.size();
  size_t end = pos;
  while (end < line.size() && line[end] != ' ' && line[end] != '\t' &&
         line[end] != '\r' && line[end] != '\n') {
    ++end;
  }
  return line.substr(pos, end - pos);
}

bool parseSelftestOutput(const std::string& text, SelftestResult& out) {
  out = SelftestResult{};
  size_t pos = text.find("SELFTEST ");
  if (pos == std::string::npos) return false;
  size_t eol = text.find('\n', pos);
  std::string line = (eol == std::string::npos)
                         ? text.substr(pos)
                         : text.substr(pos, eol - pos);
  out.passed = (line.find("SELFTEST PASS") != std::string::npos);
  std::string g = extractTokenAttr(line, "gear");
  if (g == "1" || g == "2" || g == "3") out.gear = g;
  std::string ms = extractTokenAttr(line, "established_ms");
  if (!ms.empty()) out.establishedMs = std::atoi(ms.c_str());
  std::string rms = extractTokenAttr(line, "rms");
  if (!rms.empty()) out.rms = std::atoi(rms.c_str());
  out.sasWords = extractQuotedAttr(line, "sas");
  out.pin = extractQuotedAttr(line, "pin");
  return true;
}

bool runBlackboxdSync(const std::vector<const char*>& args) {
  pid_t pid = ::fork();
  if (pid < 0) return false;
  if (pid == 0) {
    int nullfd = ::open("/dev/null", O_RDWR);
    if (nullfd >= 0) {
      ::dup2(nullfd, STDIN_FILENO);
      ::dup2(nullfd, STDOUT_FILENO);
      ::dup2(nullfd, STDERR_FILENO);
      if (nullfd > 2) ::close(nullfd);
    }
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>("bananarchy-blackboxd"));
    for (const char* a : args) {
      argv.push_back(const_cast<char*>(a));
    }
    argv.push_back(nullptr);
    ::execvp("bananarchy-blackboxd", argv.data());
    ::execv("/usr/bin/bananarchy-blackboxd", argv.data());
    ::_exit(127);
  }
  int st = 0;
  if (::waitpid(pid, &st, 0) < 0) return false;
  return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

const char* modeHeaderBadge(const std::string& mode, int* colorRoleOut) {
  if (mode == "manual") {
    if (colorRoleOut) *colorRoleOut = NEO_TEXT_BLUE;
    return _("MAN");
  }
  if (mode == "proactive") {
    if (colorRoleOut) *colorRoleOut = NEO_TEXT_YELLOW;
    return _("PRO");
  }
  if (mode == "strict") {
    if (colorRoleOut) *colorRoleOut = NEO_TEXT_RED;
    return _("STRICT");
  }
  if (colorRoleOut) *colorRoleOut = NEO_TEXT_GREEN;
  return _("AUTO");
}

const char* modeValueLabel(const std::string& mode) {
  if (mode == "manual") return _("Manual");
  if (mode == "proactive") return _("Proactive");
  if (mode == "strict") return _("Strict");
  return _("Auto");
}

const char* gearBadgeLabel(const std::string& gear) {
  if (gear == "1") return _("G1 267");
  if (gear == "2") return _("G2 500");
  return _("G3 1200");
}

const char* hintForSettingsRow(int row, const BlackboxUiConfig& cfg) {
  switch (row) {
    case 0:
      if (cfg.mode == "manual") {
        return _("Stays standard until you trigger Secure on screen.");
      }
      if (cfg.mode == "proactive") {
        return _("Automatically offers Blackbox on every call.");
      }
      if (cfg.mode == "strict") {
        return _("Requires Blackbox; blocks or mutes unencrypted audio.");
      }
      return _("Auto-upgrades if the peer initiates a Blackbox call.");
    case 1:
      if (cfg.maxGear == "1") {
        return _("Gear 1: 267 bps maximum survival on weak signal.");
      }
      if (cfg.maxGear == "2") {
        return _("Gear 2: 500 bps balanced for noisy channels.");
      }
      return _("Gear 3: 1200 bps wideband (recommended default).");
    case 2:
      return _("Enable 16 kHz Tier-2C NEON wideband voice RX.");
    case 3:
      return _("Monitor incoming calls silently for Blackbox sync.");
    case 4:
      return _("Accept incoming Blackbox upgrade requests automatically.");
    case 5:
      return _("Remember verified peer key hashes locally (no PII).");
    case 6:
    default:
      return _("Mute plaintext audio when Strict mode falls back.");
  }
}

int blackboxRunMain(int argc, char* argv[]) {
  gRunning = 1;
  bool preloadMode = false;
  std::string cliCmd;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--preload") == 0) {
      preloadMode = true;
    } else if (std::strcmp(argv[i], "close") == 0) {
      cliCmd = "CLOSE";
    } else if (std::strcmp(argv[i], "open") == 0) {
      cliCmd = "OPEN";
    } else if (std::strcmp(argv[i], "tools") == 0) {
      cliCmd = "TOOLS";
    } else {
      cliCmd = argv[i];
    }
  }

  int lockFd = acquirePluginDaemonLock("blackbox");
  if (lockFd < 0) {
    sendPluginCommand("blackbox", cliCmd.empty() ? "OPEN" : cliCmd);
    return 0;
  }
  if (!preloadMode && cliCmd == "CLOSE") {
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
    return 0;
  }

  std::signal(SIGPIPE, SIG_IGN);
  std::signal(SIGTERM, handleSignal);
  std::signal(SIGINT, handleSignal);

  const std::string daemonPidPath = getPluginDaemonPidPath("blackbox");
  const std::string activePidPath = getRuntimeFile("xblackbox.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("blackbox");

  std::unique_ptr<NeoWindow> neo = std::make_unique<NeoWindow>();
  if (!neo->create("xblackbox", "XBlackbox", "Blackbox")) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(getPluginFifoPath("blackbox").c_str());
    ::unlink(daemonPidPath.c_str());
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
    return 1;
  }
  neo->bindAsActiveContext();
  initPluginI18n(&neo->theme);
  neoui_set_chord_xdrawer(1);

  BlackboxUiConfig cfg;
  cfg.reload();

  constexpr int kSettingsCount = 7;
  constexpr int kToolsCount = 2;

  int activeTab = (cliCmd == "TOOLS") ? 1 : 0;
  int settingsSel = 0;
  int settingsScroll = 0;
  int toolSel = 0;
  bool confirmForget = false;
  bool confirmYes = false;
  bool visible = false;

  bool selftestRunning = false;
  bool selftestRan = false;
  pid_t selftestPid = -1;
  int selftestPipeFd = -1;
  std::string selftestBuf;
  SelftestResult selftestRes;

  auto stopSelftestChild = [&]() {
    if (selftestPipeFd >= 0) {
      ::close(selftestPipeFd);
      selftestPipeFd = -1;
    }
    if (selftestPid > 0) {
      ::kill(selftestPid, SIGTERM);
      ::waitpid(selftestPid, nullptr, 0);
      selftestPid = -1;
    }
    selftestRunning = false;
  };

  auto startSelftest = [&]() {
    if (selftestRunning) return;
    int pfd[2] = {-1, -1};
    if (::pipe(pfd) != 0) {
      neoui_show_toast(_("Failed to start self-test"), 1600);
      return;
    }
    ::fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    ::fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    std::string gearArg = std::string("--gear=") + cfg.maxGear;
    pid_t pid = ::fork();
    if (pid < 0) {
      ::close(pfd[0]);
      ::close(pfd[1]);
      neoui_show_toast(_("Failed to fork self-test"), 1600);
      return;
    }
    if (pid == 0) {
      ::close(pfd[0]);
      int nullfd = ::open("/dev/null", O_RDWR);
      if (nullfd >= 0) {
        ::dup2(nullfd, STDIN_FILENO);
        ::dup2(nullfd, STDERR_FILENO);
        if (nullfd > 2) ::close(nullfd);
      }
      ::dup2(pfd[1], STDOUT_FILENO);
      if (pfd[1] > 2) ::close(pfd[1]);
      char* argvChild[] = {
          const_cast<char*>("bananarchy-blackboxd"),
          const_cast<char*>("--selftest"),
          const_cast<char*>("--play"),
          const_cast<char*>(gearArg.c_str()),
          nullptr,
      };
      ::execvp("bananarchy-blackboxd", argvChild);
      ::execv("/usr/bin/bananarchy-blackboxd", argvChild);
      ::_exit(127);
    }
    ::close(pfd[1]);
    selftestPid = pid;
    selftestPipeFd = pfd[0];
    selftestBuf.clear();
    selftestRunning = true;
    neoui_vibrate(15);
  };

  auto pollSelftestPipe = [&]() -> bool {
    if (!selftestRunning || selftestPipeFd < 0) return false;
    bool finished = false;
    char tmp[512];
    while (true) {
      ssize_t r = ::read(selftestPipeFd, tmp, sizeof(tmp));
      if (r > 0) {
        selftestBuf.append(tmp, static_cast<size_t>(r));
        continue;
      }
      if (r == 0) {
        finished = true;
        break;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      finished = true;
      break;
    }
    if (finished) {
      ::close(selftestPipeFd);
      selftestPipeFd = -1;
      int st = 0;
      if (selftestPid > 0) {
        ::waitpid(selftestPid, &st, 0);
        selftestPid = -1;
      }
      selftestRunning = false;
      selftestRan = true;
      bool parsed = parseSelftestOutput(selftestBuf, selftestRes);
      if (!parsed) {
        selftestRes = SelftestResult{};
        selftestRes.gear = cfg.maxGear;
        selftestRes.passed = (WIFEXITED(st) && WEXITSTATUS(st) == 0);
      }
      if (selftestRes.passed) {
        neoui_vibrate(25);
        neoui_show_toast(_("Self-test passed"), 1500);
      } else {
        neoui_vibrate(50);
        neoui_show_toast(_("Self-test failed"), 1800);
      }
      return true;
    }
    return false;
  };

  auto applySetting = [&](const char* key, const char* val) {
    if (runBlackboxdSync({"--config-set", key, val})) {
      cfg.reload();
      neoui_vibrate(15);
    } else {
      neoui_show_toast(_("Failed to save setting"), 1500);
    }
  };

  auto activateSettingsRow = [&]() {
    switch (settingsSel) {
      case 0: {
        const char* nextMode = "smart_auto";
        if (cfg.mode == "smart_auto") nextMode = "manual";
        else if (cfg.mode == "manual") nextMode = "proactive";
        else if (cfg.mode == "proactive") nextMode = "strict";
        else nextMode = "smart_auto";
        applySetting("mode", nextMode);
        break;
      }
      case 1: {
        const char* nextGear = "3";
        if (cfg.maxGear == "3") nextGear = "2";
        else if (cfg.maxGear == "2") nextGear = "1";
        else nextGear = "3";
        applySetting("max_gear", nextGear);
        break;
      }
      case 2:
        applySetting("wideband_t2c", cfg.widebandT2c ? "0" : "1");
        break;
      case 3:
        applySetting("passive_rx", cfg.passiveRx ? "0" : "1");
        break;
      case 4:
        applySetting("auto_accept_peers", cfg.autoAcceptPeers ? "0" : "1");
        break;
      case 5:
        applySetting("remember_peers", cfg.rememberPeers ? "0" : "1");
        break;
      case 6:
        applySetting("strict_mute_plain", cfg.strictMutePlain ? "0" : "1");
        break;
      default:
        break;
    }
  };

  auto showWindow = [&]() {
    cfg.reload();
    confirmForget = false;
    confirmYes = false;
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    visible = true;
    neoui_show();
    neoui_raise_and_grab();
  };

  auto closeOrHide = [&]() {
    neoui_clear_toast();
    stopSelftestChild();
    confirmForget = false;
    ::unlink(activePidPath.c_str());
    if (preloadMode) {
      visible = false;
      neoui_ungrab();
      neoui_hide();
    } else {
      gRunning = 0;
    }
  };

  auto render = [&]() {
    if (!visible || !neo || !neo->dpy) return;
    neo->bindAsActiveContext();
    neoui_begin_frame();

    int hdrCol = NEO_TEXT_GREEN;
    const char* hdrBadge = modeHeaderBadge(cfg.mode, &hdrCol);
    neoui_draw_header(neoui_icon("shield"), hdrCol, _("Blackbox"), hdrBadge);
    neoui_draw_tabs(_("Settings|Tools"), activeTab, NEO_HEADER_H, 24);

    constexpr int kBodyY = NEO_HEADER_H + 24;
    constexpr int kRowH = 42;
    const bool isRtl = (neoui_i18n_is_rtl() != 0);

    if (activeTab == 0) {
      constexpr int kMaxVis = 4;
      constexpr int kListH = kMaxVis * kRowH;
      settingsSel = std::clamp(settingsSel, 0, kSettingsCount - 1);
      if (settingsScroll > settingsSel) settingsScroll = settingsSel;
      if (settingsSel >= settingsScroll + kMaxVis) {
        settingsScroll = settingsSel - kMaxVis + 1;
      }
      settingsScroll = std::clamp(settingsScroll, 0, kSettingsCount - kMaxVis);

      for (int i = 0; i < kMaxVis && (settingsScroll + i) < kSettingsCount; ++i) {
        int idx = settingsScroll + i;
        int y = kBodyY + i * kRowH;
        bool sel = (idx == settingsSel);
        switch (idx) {
          case 0:
            neoui_draw_list_row(idx, y, kRowH, sel ? 1 : 0, "shield", hdrCol,
                                _("Call Mode"), nullptr, modeValueLabel(cfg.mode));
            break;
          case 1:
            neoui_draw_list_row(idx, y, kRowH, sel ? 1 : 0, "flash",
                                NEO_TEXT_YELLOW, _("Max Speed"), nullptr,
                                gearBadgeLabel(cfg.maxGear));
            break;
          case 2:
            neoui_draw_toggle_row(idx, y, kRowH, sel ? 1 : 0, "speaker",
                                  cfg.widebandT2c ? NEO_TEXT_GREEN : NEO_TEXT_MUTED,
                                  _("16 kHz Voice"), cfg.widebandT2c ? 1 : 0,
                                  nullptr);
            break;
          case 3:
            neoui_draw_toggle_row(idx, y, kRowH, sel ? 1 : 0, "earpiece",
                                  cfg.passiveRx ? NEO_TEXT_GREEN : NEO_TEXT_MUTED,
                                  _("Passive Listen"), cfg.passiveRx ? 1 : 0,
                                  nullptr);
            break;
          case 4:
            neoui_draw_toggle_row(idx, y, kRowH, sel ? 1 : 0, "check",
                                  cfg.autoAcceptPeers ? NEO_TEXT_GREEN : NEO_TEXT_MUTED,
                                  _("Auto-Accept"),
                                  cfg.autoAcceptPeers ? 1 : 0, nullptr);
            break;
          case 5:
            neoui_draw_toggle_row(idx, y, kRowH, sel ? 1 : 0, "key",
                                  cfg.rememberPeers ? NEO_TEXT_GREEN : NEO_TEXT_MUTED,
                                  _("Save Peers"), cfg.rememberPeers ? 1 : 0,
                                  nullptr);
            break;
          case 6:
            neoui_draw_toggle_row(idx, y, kRowH, sel ? 1 : 0, "mute",
                                  cfg.strictMutePlain ? NEO_TEXT_RED : NEO_TEXT_MUTED,
                                  _("Strict Mute"),
                                  cfg.strictMutePlain ? 1 : 0, nullptr);
            break;
          default:
            break;
        }
      }

      neoui_draw_scrollbar(isRtl ? 2 : (NEO_WIN_W - 4), kBodyY, kListH,
                           kSettingsCount, kMaxVis, settingsScroll);

      // Wrapped 2-line explanation card for focused option (never overflows)
      constexpr int kHintY = kBodyY + kListH + 2;
      constexpr int kHintH = NEO_WIN_H - NEO_SOFTBAR_H - kHintY - 2;
      neoui_fill_rect(6, kHintY, NEO_WIN_W - 12, kHintH,
                      neoui_color(NEO_COLOR_BG_OVERLAY));
      neoui_draw_rect(6, kHintY, NEO_WIN_W - 12, kHintH,
                      neoui_color(NEO_COLOR_BORDER));
      neoui_draw_text_wrapped(NEO_FONT_SMALL, NEO_TEXT_LIGHT, 10, kHintY + 3,
                              NEO_WIN_W - 20, kHintH - 6,
                              hintForSettingsRow(settingsSel, cfg), 0);

      neoui_draw_softkeys((settingsSel < 2) ? _("Cycle") : _("Toggle"),
                          nullptr, _("Close"));
    } else {
      // Tools tab: engine summary card + 2 actions + live self-test result card
      constexpr int kCardX = 6;
      constexpr int kCardW = NEO_WIN_W - 12;
      constexpr int kStatY = kBodyY + 4;
      constexpr int kStatH = 62;
      neoui_fill_rect(kCardX, kStatY, kCardW, kStatH,
                      neoui_color(NEO_COLOR_BG_OVERLAY));
      neoui_draw_rect(kCardX, kStatY, kCardW, kStatH,
                      neoui_color(NEO_COLOR_BORDER));

      if (isRtl) {
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_YELLOW, kCardX + 6, kStatY + 4,
                        18, gearBadgeLabel(cfg.maxGear), 78);
        neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_GREEN,
                              kCardX + kCardW - 6, kStatY + 4, 18,
                              "LAPSE v2.1 NEON", 142);
      } else {
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_GREEN, kCardX + 6, kStatY + 4,
                        18, "LAPSE v2.1 NEON", 142);
        neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_YELLOW,
                              kCardX + kCardW - 6, kStatY + 4, 18,
                              gearBadgeLabel(cfg.maxGear), 78);
      }
      std::string q6Line = trFmt("%s: %s · T2C %s", _("Q6 PCM"),
                                 cfg.q6VoiceReady ? _("Ready") : _("Offline"),
                                 cfg.widebandT2c ? _("ON") : _("OFF"));
      neoui_draw_text(NEO_FONT_SMALL,
                      cfg.q6VoiceReady ? NEO_TEXT_LIGHT : NEO_TEXT_YELLOW,
                      kCardX + 6, kStatY + 23, 18, q6Line.c_str(), kCardW - 12);
      std::string peersLine = trFmt(_("Saved peers: %d"), cfg.savedPeersCount);
      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, kCardX + 6, kStatY + 41,
                      18, peersLine.c_str(), kCardW - 12);

      constexpr int kActY = kStatY + kStatH + 4;
      toolSel = std::clamp(toolSel, 0, kToolsCount - 1);
      neoui_draw_list_row(0, kActY, kRowH, toolSel == 0 ? 1 : 0, "play",
                          NEO_TEXT_GREEN, _("Audio Self-Test"),
                          _("3 s loopback & speaker check"),
                          selftestRunning ? _("Busy") : _("Run"));
      std::string peerCntStr = std::to_string(cfg.savedPeersCount);
      neoui_draw_list_row(1, kActY + kRowH, kRowH, toolSel == 1 ? 1 : 0,
                          "trash", NEO_TEXT_RED, _("Forget Peers"),
                          _("Erase saved verification keys"),
                          peerCntStr.c_str());

      constexpr int kResY = kActY + 2 * kRowH + 4;
      constexpr int kResH = NEO_WIN_H - NEO_SOFTBAR_H - kResY - 2;
      neoui_fill_rect(kCardX, kResY, kCardW, kResH,
                      neoui_color(NEO_COLOR_BG_OVERLAY));
      uint32_t resBorder = neoui_color(NEO_COLOR_BORDER);
      if (selftestRan) {
        resBorder = neoui_color(selftestRes.passed ? NEO_COLOR_SUCCESS
                                                   : NEO_COLOR_DANGER);
      } else if (selftestRunning) {
        resBorder = neoui_color(NEO_COLOR_WARNING);
      }
      neoui_draw_rect(kCardX, kResY, kCardW, kResH, resBorder);

      if (selftestRunning) {
        int phase = (neoui_now_ms() / 250) % 4;
        std::string dots(static_cast<size_t>(phase), '.');
        std::string line1 = trFmt(_("Testing Gear %s"), cfg.maxGear.c_str()) + dots;
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_YELLOW, kCardX + 6, kResY + 4,
                        18, line1.c_str(), kCardW - 12);
        neoui_draw_text_wrapped(NEO_FONT_SMALL, NEO_TEXT_MUTED, kCardX + 6,
                                kResY + 22, kCardW - 12, kResH - 24,
                                _("Running 3 s LAPSE v2.1 loopback..."), 0);
      } else if (selftestRan) {
        if (selftestRes.passed) {
          std::string line1 = trFmt(_("PASS G%s · %d ms · RMS %d"),
                                    selftestRes.gear.c_str(),
                                    selftestRes.establishedMs,
                                    selftestRes.rms);
          neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_GREEN, kCardX + 6, kResY + 3,
                          18, line1.c_str(), kCardW - 12);
          if (!selftestRes.sasWords.empty()) {
            std::string isoSas = "\xE2\x81\xA6" + selftestRes.sasWords + "\xE2\x81\xA9";
            neoui_draw_text_wrapped(NEO_FONT_SMALL, NEO_TEXT_YELLOW, kCardX + 6,
                                    kResY + 21, kCardW - 12, kResH - 23,
                                    isoSas.c_str(), 0);
          }
        } else {
          std::string line1 = trFmt(_("FAIL G%s (%d ms)"),
                                    selftestRes.gear.c_str(),
                                    selftestRes.establishedMs);
          neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_RED, kCardX + 6, kResY + 3,
                          18, line1.c_str(), kCardW - 12);
          neoui_draw_text_wrapped(NEO_FONT_SMALL, NEO_TEXT_MUTED, kCardX + 6,
                                  kResY + 21, kCardW - 12, kResH - 23,
                                  _("No sync established"), 0);
        }
      } else {
        neoui_draw_text_wrapped(
            NEO_FONT_SMALL, NEO_TEXT_MUTED, kCardX + 6, kResY + 4, kCardW - 12,
            kResH - 8,
            _("Press OK on Audio Self-Test to verify LAPSE v2.1 and speaker."),
            0);
      }

      if (confirmForget) {
        neoui_draw_confirm_dialog(_("Forget Peers?"),
                                  _("Erase all saved Blackbox"),
                                  _("peer key hashes?"), _("No"), _("Yes"),
                                  confirmYes ? 1 : 0);
        neoui_draw_softkeys(_("OK"), nullptr, _("Back"));
      } else {
        neoui_draw_softkeys(
            (toolSel == 0) ? (selftestRunning ? _("Wait") : _("Run"))
                           : _("Forget"),
            nullptr, _("Close"));
      }
    }

    neoui_end_frame();
  };

  if (!preloadMode && cliCmd != "CLOSE") {
    showWindow();
    render();
  }

  while (gRunning) {
    std::vector<std::string> fifoCmds = readFifoLines(fifoFd);
    for (const auto& cmd : fifoCmds) {
      if (cmd == "NOP") continue;
      if (cmd == "CLOSE" || cmd == "HIDE" || cmd == "QUIT" || cmd == "EXIT" ||
          cmd == "OPEN CLOSE" || cmd == "OPEN close") {
        closeOrHide();
        break;
      } else if (cmd == "RELOAD_THEME") {
        neo->reloadTheme();
        render();
      } else if (handlePluginCommonFifoCmd(cmd, &neo->theme)) {
        cfg.reload();
        render();
      } else if (cmd == "OPEN TOOLS" || cmd == "OPEN tools" || cmd == "TOOLS") {
        activeTab = 1;
        showWindow();
        render();
      } else if (cmd == "OPEN" || cmd == "SHOW" ||
                 cmd == "OPEN OPEN" || cmd == "OPEN open") {
        showWindow();
        render();
      }
    }
    if (!gRunning) break;

    if (pollSelftestPipe() && visible) {
      render();
    }

    if (visible && neo) {
      neo->bindAsActiveContext();
      int ev = neoui_poll_event(0);
      while (ev != NEO_EV_NONE && visible && gRunning) {
        if (ev == NEO_EV_EXPOSE || ev == NEO_EV_THEME_RELOAD ||
            ev == NEO_EV_LOCALE_RELOAD || ev == NEO_EV_KBD_RELOAD) {
          if (ev == NEO_EV_THEME_RELOAD || ev == NEO_EV_LOCALE_RELOAD) {
            cfg.reload();
          }
          render();
        } else if (ev == NEO_EV_CLOSE_REQ) {
          closeOrHide();
          break;
        } else if (ev == NEO_EV_SOFTKEY_CHORD) {
          confirmForget = false;
          stopSelftestChild();
          ::unlink(activePidPath.c_str());
          if (preloadMode) {
            visible = false;
            neoui_ungrab();
            neoui_hide();
          } else {
            gRunning = 0;
          }
          runAsyncArgv("xdrawer");
          break;
        } else if (confirmForget) {
          if (ev == NEO_EV_SOFTKEY_RIGHT) {
            confirmForget = false;
            render();
          } else if (ev == NEO_EV_SOFTKEY_LEFT) {
            if (confirmYes) {
              if (runBlackboxdSync({"--forget-peers"})) {
                cfg.reload();
                neoui_vibrate(25);
                neoui_show_toast(_("Saved peers cleared"), 1600);
              } else {
                neoui_show_toast(_("Failed to clear peers"), 1600);
              }
            }
            confirmForget = false;
            render();
          } else if (ev == NEO_EV_KEY_PRESS) {
            int k = neoui_event_key();
            if (k == NEO_KEY_BACK || k == NEO_KEY_END) {
              confirmForget = false;
              render();
            } else if (k == NEO_KEY_LEFT || k == NEO_KEY_RIGHT ||
                       k == NEO_KEY_UP || k == NEO_KEY_DOWN) {
              confirmYes = !confirmYes;
              render();
            } else if (k == NEO_KEY_OK) {
              if (confirmYes) {
                if (runBlackboxdSync({"--forget-peers"})) {
                  cfg.reload();
                  neoui_vibrate(25);
                  neoui_show_toast(_("Saved peers cleared"), 1600);
                } else {
                  neoui_show_toast(_("Failed to clear peers"), 1600);
                }
              }
              confirmForget = false;
              render();
            }
          }
        } else {
          if (ev == NEO_EV_SOFTKEY_RIGHT) {
            closeOrHide();
            break;
          } else if (ev == NEO_EV_SOFTKEY_LEFT) {
            if (activeTab == 0) {
              activateSettingsRow();
            } else if (toolSel == 0) {
              startSelftest();
            } else {
              confirmYes = false;
              confirmForget = true;
            }
            render();
          } else if (ev == NEO_EV_KEY_PRESS) {
            int k = neoui_event_key();
            int ks = neoui_event_keysym();
            if (k == NEO_KEY_BACK || k == NEO_KEY_END) {
              closeOrHide();
              break;
            } else if (k == NEO_KEY_LEFT || k == NEO_KEY_RIGHT ||
                       ks == XK_Tab || ks == XK_ISO_Left_Tab) {
              activeTab = (activeTab == 0) ? 1 : 0;
              if (activeTab == 1) cfg.reload();
              render();
            } else if (k == NEO_KEY_UP) {
              if (activeTab == 0) {
                settingsSel = (settingsSel - 1 + kSettingsCount) % kSettingsCount;
              } else {
                toolSel = (toolSel - 1 + kToolsCount) % kToolsCount;
              }
              render();
            } else if (k == NEO_KEY_DOWN) {
              if (activeTab == 0) {
                settingsSel = (settingsSel + 1) % kSettingsCount;
              } else {
                toolSel = (toolSel + 1) % kToolsCount;
              }
              render();
            } else if (k == NEO_KEY_OK) {
              if (activeTab == 0) {
                activateSettingsRow();
              } else if (toolSel == 0) {
                startSelftest();
              } else {
                confirmYes = false;
                confirmForget = true;
              }
              render();
            }
          }
        }
        if (visible && gRunning) ev = neoui_poll_event(0);
        else break;
      }
    } else if (neo && neo->dpy) {
      while (XPending(neo->dpy) > 0) {
        XEvent xev;
        XNextEvent(neo->dpy, &xev);
      }
    }

    if (!gRunning) break;

    std::vector<struct pollfd> pfds;
    if (neo && neo->dpy) pfds.push_back({ConnectionNumber(neo->dpy), POLLIN, 0});
    if (fifoFd >= 0) pfds.push_back({fifoFd, POLLIN, 0});
    if (selftestRunning && selftestPipeFd >= 0) {
      pfds.push_back({selftestPipeFd, POLLIN, 0});
    }
    if (pfds.empty()) break;

    int timeoutMs = visible ? neoui_next_timeout_ms(selftestRunning ? 120 : -1) : -1;
    if (selftestRunning && (timeoutMs < 0 || timeoutMs > 120)) {
      timeoutMs = 120;
    }
    int pr = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeoutMs);
    if (pr > 0) {
      if (pollSelftestPipe() && visible) {
        render();
      }
    } else if (pr == 0 && visible) {
      if (selftestRunning) {
        (void)pollSelftestPipe();
      }
      render();
    }
  }

  stopSelftestChild();
  neo.reset();
  if (fifoFd >= 0) ::close(fifoFd);
  ::unlink(activePidPath.c_str());
  ::unlink(getPluginFifoPath("blackbox").c_str());
  ::unlink(daemonPidPath.c_str());
  ::flock(lockFd, LOCK_UN);
  ::close(lockFd);
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin
    dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "blackbox",
  "Blackbox Mode (LAPSE v2) security settings and audio self-test",
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  blackboxRunMain,
};

extern "C" int main(int argc, char* argv[]) {
  return blackboxRunMain(argc, argv);
}
