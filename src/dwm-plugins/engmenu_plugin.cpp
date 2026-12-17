// SPDX-License-Identifier: GPL-2.0-only
// Bananarchy Engineering Menu DWM Plugin (240x320)
// Ports Qualcomm MSM8905/MSM8909 ("qualcommonly") and Nokia NVRAM ("imeionly")
// features from Wallace Toolbox into a zero-lag NeoUI resident daemon.

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/XF86keysym.h>
#include <pango/pango.h>
#include <pango/pangoxft.h>

#include <algorithm>
#include <cctype>
#include <clocale>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../sxmo-dwm/dwm_plugin.h"
#include "phone_data.h"

#ifdef None
#undef None
#endif

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

enum class EngModal {
  None,
  ConfirmImei1,
  ConfirmImei2,
  ConfirmReboot,
  EditTtl,
  EditImei1,
  EditImei2,
  EditWifiMac,
  EditBtMac
};

struct EngStatus {
  std::string codename = "nokia-argon";
  std::string modelName = "Nokia 8110 4G";
  std::string nvMethod = "tunning";
  int ttlOverride = 0;
  int ttlCurrent = 64;
  std::string imei1;
  std::string imei2;
  std::string tac1 = "35829909";
  std::string tac2 = "35829909";
  bool dsdsSupported = true;
  std::string wifiMac = "--";
  std::string btMac = "--";
  bool overclockActive = false;
  std::string cpuGov = "schedutil";
  int cpuCurMhz = 800;
  int cpuMaxMhz = 1094;
  bool diagActive = false;
  std::string usbPid = "18d1:d001";
  bool extLogging = false;
};

// Calculate 15th Luhn check digit from the first 14 digits (Wallace calcIMEIChecksum)
int calcImeiChecksum(const std::string& imei14) {
  if (imei14.size() < 14) return -1;
  static constexpr int kRevMap[10] = {0, 2, 4, 6, 8, 1, 3, 5, 7, 9};
  int oddSum = 0;
  int evenSum = 0;
  for (int i = 0; i < 14; ++i) {
    char c = imei14[static_cast<size_t>(i)];
    if (c < '0' || c > '9') return -1;
    int d = c - '0';
    if ((i % 2) == 0) {
      oddSum += d;
    } else {
      evenSum += kRevMap[d];
    }
  }
  int luhn = 10 - ((oddSum + evenSum) % 10);
  return (luhn > 9) ? 0 : luhn;
}

bool isValidImei15(const std::string& imei) {
  if (imei.size() != 15) return false;
  for (char c : imei) {
    if (c < '0' || c > '9') return false;
  }
  int expected = calcImeiChecksum(imei);
  return expected >= 0 && (imei[14] - '0') == expected;
}

// Generate a random 6-byte locally-administered unicast MAC address (Wallace generateRandomMAC)
std::string generateRandomMac(const std::string& prefix = "") {
  std::string hexPref;
  for (char c : prefix) {
    char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if ((lc >= '0' && lc <= '9') || (lc >= 'a' && lc <= 'f')) {
      if (hexPref.size() < 12) hexPref.push_back(lc);
    }
  }
  unsigned char rnd[12] {};
  int ufd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (ufd >= 0) {
    (void)::read(ufd, rnd, sizeof(rnd));
    ::close(ufd);
  }
  static constexpr char kHex[17] = "0123456789abcdef";
  std::string raw = hexPref;
  for (size_t i = hexPref.size(); i < 12; ++i) {
    unsigned int nib = rnd[i] & 0x0Fu;
    if (i == 1 && hexPref.size() < 2) {
      // Ensure locally-administered unicast MAC (bit 0 = 0, bit 1 = 1 -> 2, 6, a, e)
      nib = (nib & 0x0Cu) | 0x02u;
    }
    raw.push_back(kHex[nib]);
  }
  std::string out;
  for (size_t i = 0; i < 12; i += 2) {
    if (i > 0) out.push_back(':');
    out.push_back(raw[i]);
    out.push_back(raw[i + 1]);
  }
  return out;
}

std::string extractHexDigits(const std::string& s) {
  std::string hex;
  for (char c : s) {
    char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if ((lc >= '0' && lc <= '9') || (lc >= 'a' && lc <= 'f')) {
      if (hex.size() < 12) hex.push_back(lc);
    }
  }
  return hex;
}

std::string formatMacFromHex(const std::string& hex) {
  std::string out;
  for (size_t i = 0; i < hex.size() && i < 12; ++i) {
    if (i > 0 && (i % 2) == 0) {
      out.push_back(':');
    }
    out.push_back(hex[i]);
  }
  return out;
}

std::string runEngCtlCapture(const std::vector<std::string>& args) {
  if (::access("/tmp/bananarchy_duress_mode", F_OK) == 0 ||
      isPhonePasscodeLocked()) {
    return "";
  }
  int pipefd[2];
  if (::pipe(pipefd) != 0) {
    return "";
  }
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipefd[0]);
    ::close(pipefd[1]);
    return "";
  }
  if (pid == 0) {
    ::close(pipefd[0]);
    ::dup2(pipefd[1], STDOUT_FILENO);
    if (pipefd[1] != STDOUT_FILENO) {
      ::close(pipefd[1]);
    }
    int nullfd = ::open("/dev/null", O_RDWR);
    if (nullfd >= 0) {
      ::dup2(nullfd, STDIN_FILENO);
      ::dup2(nullfd, STDERR_FILENO);
      if (nullfd > 2) {
        ::close(nullfd);
      }
    }
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>("doas"));
    argv.push_back(const_cast<char*>("-n"));
    argv.push_back(const_cast<char*>("/usr/bin/bananarchy-engmenu-ctl"));
    for (const auto& a : args) {
      argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);
    ::execvp("/usr/bin/doas", argv.data());

    // Fallback via suid bananarchy-engmenu-exec
    std::string cmdLine = "/usr/bin/bananarchy-engmenu-ctl";
    for (const auto& a : args) {
      cmdLine += " " + shellQuote(a);
    }
    ::execl("/usr/bin/bananarchy-engmenu-exec", "bananarchy-engmenu-exec",
            "--exec", cmdLine.c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }
  ::close(pipefd[1]);
  std::string out;
  char buf[512];
  ssize_t n;
  while ((n = ::read(pipefd[0], buf, sizeof(buf))) > 0) {
    out.append(buf, static_cast<size_t>(n));
  }
  ::close(pipefd[0]);
  int st = 0;
  (void)::waitpid(pid, &st, 0);
  return trimStr(out);
}

EngStatus queryEngStatus() {
  EngStatus st;
  std::string raw = runEngCtlCapture({"status"});
  std::istringstream ss(raw);
  std::string line;
  while (std::getline(ss, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq);
    std::string v = line.substr(eq + 1);
    if (k == "CODENAME") st.codename = v;
    else if (k == "MODEL_NAME") st.modelName = v;
    else if (k == "NV_METHOD") st.nvMethod = v;
    else if (k == "TTL_OVERRIDE") st.ttlOverride = std::atoi(v.c_str());
    else if (k == "TTL_CURRENT") st.ttlCurrent = std::atoi(v.c_str());
    else if (k == "IMEI1") st.imei1 = v;
    else if (k == "IMEI2") st.imei2 = v;
    else if (k == "TAC1" && v.size() >= 8) st.tac1 = v.substr(0, 8);
    else if (k == "TAC2" && v.size() >= 8) st.tac2 = v.substr(0, 8);
    else if (k == "DSDS_SUPPORTED") st.dsdsSupported = (v != "0");
    else if (k == "WIFI_MAC") st.wifiMac = v;
    else if (k == "BT_MAC") st.btMac = v;
    else if (k == "OVERCLOCK_ACTIVE") st.overclockActive = (v == "1");
    else if (k == "CPU_GOV") st.cpuGov = v;
    else if (k == "CPU_CUR_MHZ") st.cpuCurMhz = std::atoi(v.c_str());
    else if (k == "CPU_MAX_MHZ") st.cpuMaxMhz = std::atoi(v.c_str());
    else if (k == "DIAG_ACTIVE") st.diagActive = (v == "1");
    else if (k == "USB_PID") st.usbPid = v;
    else if (k == "EXT_LOGGING") st.extLogging = (v == "1");
  }
  if (st.imei1.empty() || st.imei2.empty()) {
    DeviceImeis devIm = queryDeviceImeis();
    if (st.imei1.empty()) st.imei1 = devIm.imei1;
    if (st.imei2.empty()) st.imei2 = devIm.imei2;
    if (st.imei1.size() >= 8) st.tac1 = st.imei1.substr(0, 8);
    if (st.imei2.size() >= 8) st.tac2 = st.imei2.substr(0, 8);
  }
  return st;
}

int engmenu_run_main(int argc, char** argv) {
  gRunning = 1;
  std::setlocale(LC_ALL, "");
  XSetLocaleModifiers("");

  bool isPreload = false;
  for (int i = 1; i < argc; ++i) {
    if (argv[i] && std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    }
  }

  if (!isPreload && ::access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    return 0;
  }

  if (sendPluginCommand("engmenu", isPreload ? "NOP" : "OPEN")) {
    return 0;
  }

  int daemonLockFd = acquirePluginDaemonLock("engmenu");
  if (daemonLockFd < 0) {
    for (int i = 0; i < 10; ++i) {
      ::usleep(30000);
      if (sendPluginCommand("engmenu", isPreload ? "NOP" : "OPEN")) {
        return 0;
      }
    }
    return 0;
  }

  std::string daemonPidPath = getPluginDaemonPidPath("engmenu");
  std::string activePidPath = getRuntimeFile("xengmenu.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("engmenu");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGHUP, &sa, nullptr);

  NeoWindow neo;
  if (!neo.create("xengmenu", "XEngMenu", "Engineering Menu",
                  kWinX, kWinY, kWinWidth, kWinHeight, true,
                  ExposureMask | KeyPressMask | KeyReleaseMask |
                  VisibilityChangeMask | StructureNotifyMask)) {
    if (fifoFd >= 0) {
      ::close(fifoFd);
    }
    ::unlink(daemonPidPath.c_str());
    return 1;
  }

  Display* dpy = neo.dpy;
  Window win = neo.win;
  Pixmap pix = neo.pix;
  GC gc = neo.gc;
  PangoLayout* layoutMain = neo.layoutMain;
  PangoLayout* layoutSmall = neo.layoutSmall;
  PluginTheme& theme = neo.theme;
  initPluginI18n(&theme);

  EngStatus status;
  EngModal modal = EngModal::None;
  std::string editBuf;
  size_t modalCursor = 0;
  std::string rebootPromptMsg;
  int lastHexKey = -1;
  int lastHexCycle = 0;
  int64_t lastHexMs = 0;

  std::string toastMsg;
  int64_t toastUntilMs = 0;

  bool visible = false;
  int selIdx = 0;
  int scrollIdx = 0;

  auto showToast = [&](const std::string& msg, int durationMs = 2400) {
    toastMsg = msg;
    toastUntilMs = nowMs() + durationMs;
  };

  auto refreshStatus = [&]() {
    status = queryEngStatus();
  };

  struct MenuRow {
    std::string keyTag;
    std::string title;
    std::string subtitle;
    std::string badge;
    int badgeStyle = 0; // 0 = muted, 1 = green, 2 = yellow, 3 = red
  };

  auto buildRows = [&]() -> std::vector<MenuRow> {
    std::vector<MenuRow> rows;

    bool isRfnv = (status.nvMethod == "rfnv");
    char buf[160];

    // 1. [1] Override TTL (qualcommonly)
    if (status.ttlOverride > 0) {
      std::snprintf(buf, sizeof(buf), _("Fixed at TTL %d until reboot"),
                    status.ttlOverride);
    } else {
      std::snprintf(buf, sizeof(buf), _("Default TTL %d (tether & wwan0)"),
                    status.ttlCurrent);
    }
    std::string ttlSub(buf);
    std::string ttlBadge;
    if (status.ttlOverride > 0) {
      std::snprintf(buf, sizeof(buf), _("TTL %d"), status.ttlOverride);
      ttlBadge = buf;
    } else {
      ttlBadge = _("Def 64");
    }
    rows.push_back({"1", _("1: Override TTL"), ttlSub, ttlBadge,
                    status.ttlOverride > 0 ? 1 : 0});

    // 2. [2] Edit IMEI1 (imeionly danger)
    std::snprintf(buf, sizeof(buf), _("SIM 1: %s"),
                  status.imei1.empty() ? "--" : status.imei1.c_str());
    std::string im1Sub(buf);
    rows.push_back({"2", _("2: Edit IMEI 1"), im1Sub,
                    isRfnv ? "rf_nv" : "NV 550", 3});

    // 3. [3] Edit IMEI2 (imeionly sim2only danger)
    std::snprintf(buf, sizeof(buf), _("SIM 2: %s"),
                  status.imei2.empty() ? "--" : status.imei2.c_str());
    std::string im2Sub(buf);
    rows.push_back({"3", _("3: Edit IMEI 2"), im2Sub,
                    isRfnv ? "rf_nv" : "Ctx 1", 3});

    // 4. [4] Run overclock script (qualcommonly)
    std::snprintf(buf, sizeof(buf), _("%s @ %d/%d MHz"),
                  status.cpuGov.c_str(), status.cpuCurMhz, status.cpuMaxMhz);
    std::string ocSub(buf);
    rows.push_back({"4", _("4: Run Overclock Script"), ocSub,
                    status.overclockActive ? _("ON") : _("OFF"),
                    status.overclockActive ? 1 : 0});

    // 5. [5] Toggle DIAG port (qualcommonly)
    std::snprintf(buf, sizeof(buf),
                  status.diagActive ? _("USB %s (DIAG+AT+NCM)")
                                    : _("USB %s (USB Net)"),
                  status.usbPid.c_str());
    std::string diagSub(buf);
    rows.push_back({"5", _("5: Toggle DIAG Port"), diagSub,
                    status.diagActive ? _("ON") : _("OFF"),
                    status.diagActive ? 1 : 0});

    // 6. [6] Edit Wi-Fi MAC (imeionly)
    std::string wmacSub = "wlan0: " + status.wifiMac;
    rows.push_back({"6", _("6: Edit Wi-Fi MAC"), wmacSub,
                    isRfnv ? "persist" : "NV 4678", 2});

    // 7. [7] Edit Bluetooth MAC (imeionly)
    std::string bmacSub = "hci0: " + status.btMac;
    rows.push_back({"7", _("7: Edit Bluetooth MAC"), bmacSub,
                    isRfnv ? "persist" : "NV 447", 2});

    // 8. [8] Extended logging (privacy)
    std::string logSub = status.extLogging
                             ? _("RAM logs active in /tmp")
                             : _("Disabled (zero idle logs)");
    rows.push_back({"8", _("8: Extended Logging"), logSub,
                    status.extLogging ? _("ON") : _("OFF"),
                    status.extLogging ? 2 : 1});

    return rows;
  };

  auto openWindow = [&]() {
    if (::access("/tmp/bananarchy_duress_mode", F_OK) == 0 ||
        isPhonePasscodeLocked()) {
      return;
    }
    closeOtherPlugins("engmenu");
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    modal = EngModal::None;
    refreshStatus();
    if (!visible) {
      XMapRaised(dpy, win);
      XMoveResizeWindow(dpy, win, kWinX, kWinY, kWinWidth, kWinHeight);
      visible = true;
    }
    grabPluginKeyboard(dpy, win);
  };

  auto closeWindow = [&]() {
    if (visible) {
      XUngrabKeyboard(dpy, CurrentTime);
      XUnmapWindow(dpy, win);
      XFlush(dpy);
      visible = false;
    }
    modal = EngModal::None;
    ::unlink(activePidPath.c_str());
  };

  auto triggerRowAction = [&](int idx) {
    if (idx == 0) {
      // 1: Override TTL
      editBuf = (status.ttlOverride > 0) ? std::to_string(status.ttlOverride) : "64";
      modalCursor = editBuf.size();
      modal = EngModal::EditTtl;
    } else if (idx == 1) {
      // 2: Edit IMEI 1
      modal = EngModal::ConfirmImei1;
    } else if (idx == 2) {
      // 3: Edit IMEI 2
      if (!status.dsdsSupported) {
        showToast(_("Error: single-SIM configuration"));
        return;
      }
      modal = EngModal::ConfirmImei2;
    } else if (idx == 3) {
      // 4: Run Overclock Script
      std::string res = runEngCtlCapture({"overclock", "toggle"});
      refreshStatus();
      showToast(status.overclockActive ? _("Overclocking until reboot")
                                       : _("Overclock disabled (schedutil)"));
    } else if (idx == 4) {
      // 5: Toggle DIAG Port
      std::string res = runEngCtlCapture({"diag", "toggle"});
      refreshStatus();
      showToast(status.diagActive ? _("Diagnostics port enabled")
                                  : _("Diagnostics port disabled"));
    } else if (idx == 5) {
      // 6: Edit Wi-Fi MAC
      editBuf = generateRandomMac();
      modalCursor = 12;
      lastHexKey = -1;
      modal = EngModal::EditWifiMac;
    } else if (idx == 6) {
      // 7: Edit Bluetooth MAC
      editBuf = generateRandomMac();
      modalCursor = 12;
      lastHexKey = -1;
      modal = EngModal::EditBtMac;
    } else if (idx == 7) {
      // 8: Extended Logging
      std::string res = runEngCtlCapture({"logging", "toggle"});
      refreshStatus();
      showToast(status.extLogging ? _("Extended logging enabled (/tmp)")
                                  : _("Extended logging disabled & purged"));
    }
  };

  auto render = [&]() {
    if (!visible) {
      return;
    }
    neo.clearBg();
    XSetForeground(dpy, gc, theme.spec.bgHeader);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 26);
    neo.drawPango(neo.layoutIcon, &theme.colYellow, 6, 0, 26, kIconSliders);
    neo.drawPango(layoutMain, &theme.colWhite, 28, 0, 26,
                  _("Engineering Menu"), 160);
    std::string hdrBadge = (status.nvMethod == "rfnv") ? "RFNV" : "TUN";
    int rbw = neo.pangoWidth(layoutSmall, hdrBadge);
    neo.drawPango(layoutSmall, &theme.colRed, kWinWidth - rbw - 8, 0, 26,
                  hdrBadge);
    XSetForeground(dpy, gc, theme.spec.border);
    XDrawLine(dpy, pix, gc, 0, 25, kWinWidth, 25);

    std::vector<MenuRow> rows = buildRows();
    constexpr int kRowY = 26;
    constexpr int kRowH = 40;
    constexpr int kMaxRows = 6;
    if (selIdx < scrollIdx) {
      scrollIdx = selIdx;
    } else if (selIdx >= scrollIdx + kMaxRows) {
      scrollIdx = selIdx - kMaxRows + 1;
    }

    for (int r = 0; r < kMaxRows; ++r) {
      int idx = scrollIdx + r;
      if (idx >= static_cast<int>(rows.size())) {
        break;
      }
      int ry = kRowY + r * kRowH;
      bool selected = (idx == selIdx);
      uint32_t rowBg = selected
                           ? theme.spec.selBg
                           : ((idx % 2 == 0) ? theme.spec.bgAltEven
                                             : theme.spec.bgAltOdd);
      XSetForeground(dpy, gc, rowBg);
      XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, kRowH);
      XSetForeground(dpy, gc, theme.spec.border);
      XDrawLine(dpy, pix, gc, 0, ry + kRowH - 1, kWinWidth, ry + kRowH - 1);

      const auto& it = rows[static_cast<size_t>(idx)];
      int badgeW = neo.pangoWidth(layoutSmall, it.badge) + 10;
      int badgeX = kWinWidth - badgeW - 8;
      int badgeY = ry + 4;
      int badgeH = 16;

      uint32_t badgeBg = theme.spec.bgButton;
      XftColor* badgeCol = &theme.colMuted;
      if (it.badgeStyle == 1) {
        badgeBg = blendRgb(theme.spec.bgButton, theme.spec.success, 35);
        badgeCol = &theme.colGreen;
      } else if (it.badgeStyle == 2) {
        badgeCol = &theme.colYellow;
      } else if (it.badgeStyle == 3) {
        badgeBg = theme.spec.dangerBg;
        badgeCol = &theme.colRed;
      }
      XSetForeground(dpy, gc, badgeBg);
      XFillRectangle(dpy, pix, gc, badgeX, badgeY, badgeW, badgeH);
      XSetForeground(dpy, gc, theme.spec.border);
      XDrawRectangle(dpy, pix, gc, badgeX, badgeY, badgeW - 1, badgeH - 1);
      neo.drawPango(layoutSmall, badgeCol, badgeX, badgeY, badgeH,
                    it.badge, badgeW, 1);

      neo.drawPango(layoutMain,
                    selected ? &theme.colWhite : &theme.colLight,
                    8, ry + 2, 20, it.title, badgeX - 12);
      neo.drawPango(layoutSmall,
                    selected ? &theme.colYellow : &theme.colMuted,
                    8, ry + 21, 16, it.subtitle, kWinWidth - 16);
    }

    neo.drawScrollbar(kWinWidth - 4, kRowY, kMaxRows * kRowH,
                      static_cast<int>(rows.size()), kMaxRows, scrollIdx);

    // Modal overlays
    if (modal == EngModal::ConfirmImei1 || modal == EngModal::ConfirmImei2 ||
        modal == EngModal::ConfirmReboot) {
      int mx = 10;
      int my = 58;
      int mw = kWinWidth - 20;
      int mh = 156;
      XSetForeground(dpy, gc, theme.spec.bgOverlay);
      XFillRectangle(dpy, pix, gc, mx, my, mw, mh);
      XSetForeground(dpy, gc, theme.spec.danger);
      XDrawRectangle(dpy, pix, gc, mx, my, mw - 1, mh - 1);
      XSetForeground(dpy, gc, theme.spec.dangerBg);
      XFillRectangle(dpy, pix, gc, mx + 1, my + 1, mw - 2, 24);

      if (modal == EngModal::ConfirmReboot) {
        std::string nvUpdStr = (status.nvMethod == "rfnv")
                                   ? _("rf_nv / persist & EFS updated.")
                                   : _("NVRAM tunning & EFS updated.");
        neo.drawPango(layoutMain, &theme.colYellow, mx + 8, my + 2, 22,
                      _("Reboot to Apply?"), mw - 16, 1);
        neo.drawPango(layoutSmall, &theme.colWhite, mx + 8, my + 36, 18,
                      rebootPromptMsg, mw - 16, 1);
        neo.drawPango(layoutSmall, &theme.colMuted, mx + 8, my + 66, 18,
                      nvUpdStr, mw - 16, 1);
        neo.drawPango(layoutSmall, &theme.colMuted, mx + 8, my + 88, 18,
                      _("Reboot now to reload baseband?"), mw - 16, 1);
        neo.drawSoftbar(_("Reboot"), _("Reboot"), _("Later"), &theme.colYellow);
      } else {
        std::string slotStr = (modal == EngModal::ConfirmImei1) ? "IMEI 1" : "IMEI 2";
        std::string nvLine1 = (status.nvMethod == "rfnv")
                                  ? _("Writes rf_nv (IEMI + CRC32) &")
                                  : _("Writes NV 550 in tunning &");
        char qBuf[96];
        std::snprintf(qBuf, sizeof(qBuf), _("Change %s?"), slotStr.c_str());
        neo.drawPango(layoutMain, &theme.colRed, mx + 8, my + 2, 22,
                      qBuf, mw - 16, 1);
        neo.drawPango(layoutSmall, &theme.colWhite, mx + 8, my + 34, 18,
                      _("Are you sure you really want"), mw - 16, 1);
        std::snprintf(qBuf, sizeof(qBuf), _("to change %s?"), slotStr.c_str());
        neo.drawPango(layoutSmall, &theme.colWhite, mx + 8, my + 54, 18,
                      qBuf, mw - 16, 1);
        neo.drawPango(layoutSmall, &theme.colYellow, mx + 8, my + 82, 16,
                      nvLine1, mw - 16, 1);
        neo.drawPango(layoutSmall, &theme.colYellow, mx + 8, my + 100, 16,
                      _("resets modemst1/modemst2 EFS."), mw - 16, 1);
        neo.drawSoftbar(_("Yes"), _("Confirm"), _("Cancel"), &theme.colRed);
      }
      neo.present();
      return;
    }

    if (modal == EngModal::EditTtl || modal == EngModal::EditImei1 ||
        modal == EngModal::EditImei2 || modal == EngModal::EditWifiMac ||
        modal == EngModal::EditBtMac) {
      int mx = 8;
      int my = 44;
      int mw = kWinWidth - 16;
      int mh = 186;
      XSetForeground(dpy, gc, theme.spec.bgOverlay);
      XFillRectangle(dpy, pix, gc, mx, my, mw, mh);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, mx, my, mw - 1, mh - 1);
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, mx + 1, my + 1, mw - 2, 24);

      std::string mTitle;
      std::string mHint1;
      std::string mHint2;
      XftColor* statusCol = &theme.colMuted;
      char hBuf[128];

      if (modal == EngModal::EditTtl) {
        mTitle = _("Override Outbound TTL");
        mHint1 = _("1..255 = fixed TTL (64 or 65)");
        mHint2 = _("0 = disable override | #: cycle");
        statusCol = &theme.colYellow;
      } else if (modal == EngModal::EditImei1 || modal == EngModal::EditImei2) {
        if (status.nvMethod == "rfnv") {
          mTitle = (modal == EngModal::EditImei1) ? _("New IMEI 1 (rf_nv)")
                                                  : _("New IMEI 2 (rf_nv)");
        } else {
          mTitle = (modal == EngModal::EditImei1) ? _("New IMEI 1 (NV 550)")
                                                  : _("New IMEI 2 (Ctx1/550)");
        }
        if (editBuf.size() == 15) {
          int chk = calcImeiChecksum(editBuf);
          if (chk >= 0 && (editBuf[14] - '0') == chk) {
            mHint1 = _("Luhn Checksum: VALID (15 digits)");
            statusCol = &theme.colGreen;
          } else {
            std::snprintf(hBuf, sizeof(hBuf),
                          _("Invalid Luhn (expected %d)"), chk);
            mHint1 = hBuf;
            statusCol = &theme.colRed;
          }
        } else if (editBuf.size() == 14) {
          int chk = calcImeiChecksum(editBuf);
          std::snprintf(hBuf, sizeof(hBuf),
                        _("14 digits (press # to add Luhn %d)"), chk);
          mHint1 = hBuf;
          statusCol = &theme.colYellow;
        } else {
          std::snprintf(hBuf, sizeof(hBuf), _("Digits: %zu/15"), editBuf.size());
          mHint1 = hBuf;
          statusCol = &theme.colYellow;
        }
        mHint2 = _("* : Backspace | #: Random / Luhn");
      } else {
        if (status.nvMethod == "rfnv") {
          mTitle = (modal == EngModal::EditWifiMac) ? _("New Wi-Fi MAC (persist)")
                                                    : _("New Bluetooth MAC (persist)");
        } else {
          mTitle = (modal == EngModal::EditWifiMac) ? _("New Wi-Fi MAC (NV 4678)")
                                                    : _("New Bluetooth MAC (NV 447)");
        }
        std::string hex = extractHexDigits(editBuf);
        if (hex.size() == 12) {
          mHint1 = _("Valid 6-byte MAC (12 hex digits)");
          statusCol = &theme.colGreen;
        } else {
          std::snprintf(hBuf, sizeof(hBuf),
                        _("Hex digits: %zu/12 (2=abc, 3=def)"), hex.size());
          mHint1 = hBuf;
          statusCol = &theme.colYellow;
        }
        mHint2 = _("*: Backspace | #: Random MAC");
      }

      neo.drawPango(layoutMain, &theme.colYellow, mx + 8, my + 2, 22,
                    mTitle, mw - 16);

      // Input box
      int ibx = mx + 8;
      int iby = my + 38;
      int ibw = mw - 16;
      int ibh = 34;
      XSetForeground(dpy, gc, theme.spec.bgMain);
      XFillRectangle(dpy, pix, gc, ibx, iby, ibw, ibh);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, ibx, iby, ibw - 1, ibh - 1);
      size_t dispCur = modalCursor;
      if (modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) {
        size_t hexLen = extractHexDigits(editBuf).size();
        size_t hc = std::min(modalCursor, hexLen);
        dispCur = std::min(editBuf.size(),
                           hc + (hc > 0 ? (hc - 1) / 2 : 0));
      }
      drawEditableSingleLine(dpy, pix, gc, neo.xftDraw, layoutMain,
                             &theme.colWhite, &theme.colMuted, ibx + 6,
                             iby + 5, ibw - 12, 24, editBuf, dispCur, true,
                             theme.spec.accent);

      neo.drawPango(layoutSmall, statusCol, mx + 8, my + 84, 18,
                    mHint1, mw - 16);
      neo.drawPango(layoutSmall, &theme.colMuted, mx + 8, my + 108, 16,
                    mHint2, mw - 16);
      neo.drawPango(layoutSmall, &theme.colMuted, mx + 8, my + 130, 16,
                    _("LSK/OK: Apply | RSK: Cancel"), mw - 16);

      neo.drawSoftbar(_("Apply"), _("Save"), _("Cancel"), &theme.colGreen);
      neo.present();
      return;
    }

    if (!toastMsg.empty() && nowMs() < toastUntilMs) {
      int ty = kWinHeight - 24 - 24;
      XSetForeground(dpy, gc, theme.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 4, ty, kWinWidth - 8, 22);
      XSetForeground(dpy, gc, theme.spec.accent);
      XDrawRectangle(dpy, pix, gc, 4, ty, kWinWidth - 9, 21);
      neo.drawPango(layoutSmall, &theme.colYellow, 8, ty + 2, 18,
                    toastMsg, kWinWidth - 16, 1);
    }

    std::string lskLabel = _("Select");
    if (selIdx == 0 || selIdx == 1 || selIdx == 2 || selIdx == 5 || selIdx == 6) {
      lskLabel = _("Edit");
    } else if (selIdx == 3 || selIdx == 4 || selIdx == 7) {
      lskLabel = _("Toggle");
    }
    neo.drawSoftbar(lskLabel, _("Run"), _("Close"), &theme.colYellow);
    neo.present();
  };

  if (!isPreload) {
    openWindow();
    render();
  }

  int xfd = ConnectionNumber(dpy);

  while (gRunning) {
    if (fifoFd >= 0) {
      for (const std::string& cmd : readFifoLines(fifoFd)) {
        if (cmd == "NOP") {
          continue;
        }
        if (cmd == "RELOAD_THEME") {
          neo.reloadTheme();
          if (visible) {
            render();
          }
          continue;
        }
        if (handlePluginCommonFifoCmd(cmd, &theme)) {
          if (visible) {
            render();
          }
          continue;
        }
        if (cmd == "OPEN" || cmd.rfind("OPEN ", 0) == 0) {
          openWindow();
          render();
          continue;
        }
        if (cmd == "CLOSE") {
          closeWindow();
          continue;
        }
      }
    }

    if (visible && neo.checkReloadTheme()) {
      render();
    }

    while (XPending(dpy) > 0) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (ev.type == Expose) {
        if (visible && ev.xexpose.count == 0) {
          render();
        }
      } else if (ev.type == VisibilityNotify && visible &&
                 ev.xvisibility.state != VisibilityUnobscured) {
        if (isAnotherPluginActive("engmenu")) {
          closeWindow();
        } else {
          XRaiseWindow(dpy, win);
          grabPluginKeyboard(dpy, win);
          render();
        }
      } else if (ev.type == KeyPress) {
        if (!visible) {
          continue;
        }
        unsigned int kc = ev.xkey.keycode;
        unsigned int kstate = ev.xkey.state;
        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        char dch = mapDialKey(sym, kc, kstate);

        if (querySoftkeysDown(dpy) == 3) {
          writeSoftkeySuppress(nowMs() + 400);
          closeWindow();
          sendPluginCommand("xdrawer", "OPEN");
          continue;
        }

        if (isPowerKey(sym, kc)) {
          closeWindow();
          openPowerMenuFromPlugin(dpy);
          continue;
        }

        // Handle confirmation modals
        if (modal == EngModal::ConfirmImei1 || modal == EngModal::ConfirmImei2 ||
            modal == EngModal::ConfirmReboot) {
          if (isRightSoftkey(sym, kc) || sym == XK_Escape ||
              sym == XK_BackSpace || sym == XF86XK_HangupPhone ||
              sym == XK_Cancel) {
            writeSoftkeySuppress(nowMs() + 250);
            modal = EngModal::None;
            render();
            continue;
          }
          if (isLeftSoftkey(sym, kc) || sym == XK_Return ||
              sym == XK_KP_Enter) {
            if (modal == EngModal::ConfirmImei1) {
              editBuf = generateRandomImeiFromTac(status.tac1);
              modalCursor = editBuf.size();
              modal = EngModal::EditImei1;
            } else if (modal == EngModal::ConfirmImei2) {
              editBuf = generateRandomImeiFromTac(status.tac2);
              modalCursor = editBuf.size();
              modal = EngModal::EditImei2;
            } else if (modal == EngModal::ConfirmReboot) {
              modal = EngModal::None;
              closeWindow();
              runEngCtlCapture({"reboot"});
              continue;
            }
            render();
            continue;
          }
          continue;
        }

        // Handle input editor modals
        if (modal == EngModal::EditTtl || modal == EngModal::EditImei1 ||
            modal == EngModal::EditImei2 || modal == EngModal::EditWifiMac ||
            modal == EngModal::EditBtMac) {
          if (isRightSoftkey(sym, kc) || sym == XK_Escape ||
              sym == XF86XK_HangupPhone || sym == XK_Cancel) {
            writeSoftkeySuppress(nowMs() + 250);
            modal = EngModal::None;
            render();
            continue;
          }

          if (isLeftSoftkey(sym, kc) || sym == XK_Return ||
              sym == XK_KP_Enter) {
            if (modal == EngModal::EditTtl) {
              int val = editBuf.empty() ? -1 : std::atoi(editBuf.c_str());
              if (val == 0) {
                runEngCtlCapture({"ttl", "0"});
                modal = EngModal::None;
                refreshStatus();
                showToast(_("TTL override disabled"));
              } else if (val >= 1 && val <= 255) {
                runEngCtlCapture({"ttl", std::to_string(val)});
                modal = EngModal::None;
                refreshStatus();
                char tBuf[96];
                std::snprintf(tBuf, sizeof(tBuf),
                              _("TTL fixed at %d until reboot"), val);
                showToast(tBuf);
              } else {
                showToast(_("Invalid TTL value (1..255)"));
              }
            } else if (modal == EngModal::EditImei1 || modal == EngModal::EditImei2) {
              std::string slot = (modal == EngModal::EditImei1) ? "1" : "2";
              if (!isValidImei15(editBuf)) {
                showToast(_("Error: invalid IMEI"));
              } else {
                std::string out = runEngCtlCapture({"set-imei", slot, editBuf});
                refreshStatus();
                if (out.rfind("OK:", 0) == 0) {
                  rebootPromptMsg = "IMEI" + slot + ": " + editBuf;
                  modal = EngModal::ConfirmReboot;
                } else {
                  modal = EngModal::None;
                  showToast(out.empty() ? _("Error setting IMEI") : out);
                }
              }
            } else if (modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) {
              std::string hex = extractHexDigits(editBuf);
              if (hex.size() != 12) {
                showToast(_("Error: invalid MAC"));
              } else {
                std::string formatted = formatMacFromHex(hex);
                std::string subcmd = (modal == EngModal::EditWifiMac)
                                         ? "set-wifi-mac"
                                         : "set-bt-mac";
                std::string out = runEngCtlCapture({subcmd, formatted});
                refreshStatus();
                if (out.rfind("OK:", 0) == 0) {
                  rebootPromptMsg = "MAC: " + formatted;
                  modal = EngModal::ConfirmReboot;
                } else {
                  modal = EngModal::None;
                  showToast(out.empty() ? _("Error setting MAC") : out);
                }
              }
            }
            render();
            continue;
          }

          // Cursor movement inside editor modals
          if (sym == XK_Left || sym == XK_KP_Left) {
            lastHexKey = -1;
            if (modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) {
              std::string hex = extractHexDigits(editBuf);
              TextCursor::moveLeft(hex, modalCursor);
            } else {
              TextCursor::moveLeft(editBuf, modalCursor);
            }
            render();
            continue;
          }
          if (sym == XK_Right || sym == XK_KP_Right) {
            lastHexKey = -1;
            if (modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) {
              std::string hex = extractHexDigits(editBuf);
              TextCursor::moveRight(hex, modalCursor);
            } else {
              TextCursor::moveRight(editBuf, modalCursor);
            }
            render();
            continue;
          }
          if (sym == XK_Home || sym == XK_KP_Home) {
            lastHexKey = -1;
            TextCursor::moveHome(modalCursor);
            render();
            continue;
          }
          if (sym == XK_End || sym == XK_KP_End) {
            lastHexKey = -1;
            if (modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) {
              std::string hex = extractHexDigits(editBuf);
              TextCursor::moveEnd(hex, modalCursor);
            } else {
              TextCursor::moveEnd(editBuf, modalCursor);
            }
            render();
            continue;
          }
          if (sym == XK_Delete || sym == XK_KP_Delete) {
            lastHexKey = -1;
            if (modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) {
              std::string hex = extractHexDigits(editBuf);
              if (TextCursor::deleteAt(hex, modalCursor)) {
                editBuf = formatMacFromHex(hex);
              }
            } else {
              TextCursor::deleteAt(editBuf, modalCursor);
            }
            render();
            continue;
          }

          // Backspace / '*' inside editor modals
          if (dch == '*' || sym == XK_BackSpace) {
            if (modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) {
              std::string hex = extractHexDigits(editBuf);
              if (TextCursor::backspaceAt(hex, modalCursor)) {
                editBuf = formatMacFromHex(hex);
              }
              lastHexKey = -1;
            } else {
              TextCursor::backspaceAt(editBuf, modalCursor);
            }
            render();
            continue;
          }

          // '#' action inside editor modals
          if (dch == '#') {
            if (modal == EngModal::EditTtl) {
              if (editBuf == "64") editBuf = "65";
              else if (editBuf == "65") editBuf = "128";
              else if (editBuf == "128") editBuf = "0";
              else editBuf = "64";
              modalCursor = editBuf.size();
            } else if (modal == EngModal::EditImei1 || modal == EngModal::EditImei2) {
              if (editBuf.size() == 14) {
                int chk = calcImeiChecksum(editBuf);
                if (chk >= 0) {
                  editBuf.push_back(static_cast<char>('0' + chk));
                }
              } else {
                const std::string& tac = (modal == EngModal::EditImei1)
                                             ? status.tac1
                                             : status.tac2;
                editBuf = generateRandomImeiFromTac(tac);
              }
              modalCursor = editBuf.size();
            } else if (modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) {
              editBuf = generateRandomMac();
              modalCursor = 12;
              lastHexKey = -1;
            }
            render();
            continue;
          }

          // Digit / hex entry inside editor modals
          if (dch >= '0' && dch <= '9') {
            if (modal == EngModal::EditTtl) {
              if (editBuf == "0") {
                editBuf.clear();
                modalCursor = 0;
              }
              TextCursor::insertAt(editBuf, modalCursor, std::string(1, dch), 3);
            } else if (modal == EngModal::EditImei1 || modal == EngModal::EditImei2) {
              TextCursor::insertAt(editBuf, modalCursor, std::string(1, dch), 15);
            } else if (modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) {
              static constexpr const char* kHexMap[10] = {
                "0", "1", "2abc", "3def", "4", "5", "6", "7", "8", "9"
              };
              int digit = dch - '0';
              const char* seq = kHexMap[digit];
              int seqLen = static_cast<int>(std::strlen(seq));
              int64_t now = nowMs();
              std::string hex = extractHexDigits(editBuf);
              if (modalCursor > hex.size()) modalCursor = hex.size();
              if (seqLen > 1 && digit == lastHexKey &&
                  (now - lastHexMs) <= 800 && modalCursor > 0) {
                lastHexCycle = (lastHexCycle + 1) % seqLen;
                hex[modalCursor - 1] = seq[lastHexCycle];
              } else if (hex.size() < 12) {
                lastHexKey = digit;
                lastHexCycle = 0;
                TextCursor::insertAt(hex, modalCursor, std::string(1, seq[0]), 12);
              }
              lastHexMs = now;
              editBuf = formatMacFromHex(hex);
            }
            render();
            continue;
          }

          // Direct hex letter keys a-f if typed via XIM or keyboard
          if ((modal == EngModal::EditWifiMac || modal == EngModal::EditBtMac) &&
              ((sym >= XK_a && sym <= XK_f) || (sym >= XK_A && sym <= XK_F))) {
            std::string hex = extractHexDigits(editBuf);
            char hch = static_cast<char>(std::tolower(static_cast<int>(sym)));
            if (TextCursor::insertAt(hex, modalCursor, std::string(1, hch), 12)) {
              editBuf = formatMacFromHex(hex);
              lastHexKey = -1;
              render();
            }
            continue;
          }
          continue;
        }

        // Main menu view key handling
        if (isRightSoftkey(sym, kc) || sym == XK_Escape ||
            sym == XK_BackSpace || sym == XF86XK_HangupPhone ||
            sym == XK_Cancel) {
          writeSoftkeySuppress(nowMs() + 300);
          closeWindow();
          continue;
        }

        constexpr int kNumItems = 8;
        if (sym == XK_Up || sym == XK_KP_Up) {
          selIdx = (selIdx > 0) ? (selIdx - 1) : (kNumItems - 1);
          render();
          continue;
        }
        if (sym == XK_Down || sym == XK_KP_Down) {
          selIdx = (selIdx + 1 < kNumItems) ? (selIdx + 1) : 0;
          render();
          continue;
        }

        if (isLeftSoftkey(sym, kc) || sym == XK_Return ||
            sym == XK_KP_Enter) {
          triggerRowAction(selIdx);
          render();
          continue;
        }

        // Direct hotkeys 1..8
        if (dch >= '1' && dch <= '8') {
          selIdx = dch - '1';
          triggerRowAction(selIdx);
          render();
          continue;
        }
      }
    }

    int timeoutMs = -1;
    if (visible && !toastMsg.empty() && nowMs() < toastUntilMs) {
      timeoutMs = static_cast<int>(std::max<int64_t>(50, toastUntilMs - nowMs()));
    }

    struct pollfd pfds[2] {};
    pfds[0].fd = xfd;
    pfds[0].events = POLLIN;
    pfds[1].fd = fifoFd;
    pfds[1].events = POLLIN;
    int pr = ::poll(pfds, (fifoFd >= 0) ? 2 : 1, timeoutMs);
    if (pr == 0 && visible && !toastMsg.empty() && nowMs() >= toastUntilMs) {
      toastMsg.clear();
      render();
    }
  }

  closeWindow();
  if (fifoFd >= 0) {
    ::close(fifoFd);
  }
  if (daemonLockFd >= 0) {
    ::close(daemonLockFd);
  }
  ::unlink(getPluginFifoPath("engmenu").c_str());
  ::unlink(daemonPidPath.c_str());
  return 0;
}

int engmenu_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("engmenu", "--preload");
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "engmenu",
  "Engineering menu plugin",
  engmenu_plugin_init,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  engmenu_run_main
};
