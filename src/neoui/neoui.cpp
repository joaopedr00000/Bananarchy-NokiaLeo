// SPDX-License-Identifier: GPL-2.0-only
// NeoUI - Bananarchy 240x320 X11 + Pango/Xft + .Xresources/.xth UI SDK

#include "neoui.h"
#include "neoui_kbd_tables.h"
#include "neoui_pinyin_data.h"

extern "C" void neoui_i18n_set_change_hook(void (*cb)(void));

#include <X11/XF86keysym.h>
#include <X11/keysym.h>
#ifndef _EVDEVK
#define _EVDEVK(_v) (0x10081000 + (_v))
#endif

#include <jpeglib.h>
#include <png.h>

#include <algorithm>
#include <cctype>
#include <clocale>
#include <cmath>
#include <csetjmp>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace bananarchy {

namespace {

int64_t monotonicMs() {
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

void popUtf8Char(std::string& s) {
  if (s.empty()) return;
  while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) {
    s.pop_back();
  }
  if (!s.empty()) s.pop_back();
}

size_t clampUtf8Cursor(const std::string& s, size_t pos) {
  if (pos > s.size()) pos = s.size();
  while (pos > 0 && pos < s.size() &&
         (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
    --pos;
  }
  return pos;
}

size_t prevUtf8Boundary(const std::string& s, size_t pos) {
  pos = clampUtf8Cursor(s, pos);
  if (pos == 0) return 0;
  --pos;
  while (pos > 0 &&
         (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
    --pos;
  }
  return pos;
}

size_t nextUtf8Boundary(const std::string& s, size_t pos) {
  pos = clampUtf8Cursor(s, pos);
  if (pos >= s.size()) return s.size();
  ++pos;
  while (pos < s.size() &&
         (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
    ++pos;
  }
  return pos;
}

std::vector<std::string> splitPipeList(const char* raw) {
  std::vector<std::string> out;
  if (!raw || !raw[0]) return out;
  std::string s(raw);
  size_t start = 0;
  while (start <= s.size()) {
    size_t bar = s.find('|', start);
    if (bar == std::string::npos) {
      out.push_back(s.substr(start));
      break;
    }
    out.push_back(s.substr(start, bar - start));
    start = bar + 1;
  }
  return out;
}

constexpr const char* kMultiTapPunct1 =
    ".,-_!?/@:;'\"+=*#$%^&()[]{}<>|\\~`1";
constexpr const char* kMultiTapStar =
    "*#+-=_/\\|~`@$%^&()[]{}<>'\".,!?:;";

int querySoftkeysMask(Display* d) {
  if (!d) return 0;
  char km[32];
  if (!XQueryKeymap(d, km)) return 0;
  int mask = 0;
  if (km[135 / 8] & (1 << (135 % 8))) mask |= 1;
  if (km[166 / 8] & (1 << (166 % 8))) mask |= 2;
  return mask;
}

void writeSoftkeySuppressFile(int64_t untilMs) {
  int fd = ::open("/tmp/sxmo_softkey_suppress",
                  O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd >= 0) {
    char buf[32];
    int len = std::snprintf(buf, sizeof(buf), "%lld\n",
                            static_cast<long long>(untilMs));
    (void)::write(fd, buf, len);
    ::close(fd);
  }
}

bool sendPluginFifoMsg(const char* name, const std::string& cmdLine) {
  if (!name || !name[0]) return false;
  std::string pidPath = std::string("/tmp/dwm_plugin_") + name + ".pid";
  int pfd = ::open(pidPath.c_str(), O_RDONLY | O_CLOEXEC);
  if (pfd < 0) return false;
  char pbuf[32];
  ssize_t n = ::read(pfd, pbuf, sizeof(pbuf) - 1);
  ::close(pfd);
  if (n <= 0) return false;
  pbuf[n] = '\0';
  int pid = std::atoi(pbuf);
  if (pid <= 0 || pid == static_cast<int>(::getpid()) || ::kill(pid, 0) != 0) {
    return false;
  }

  std::string fifoPath = std::string("/tmp/dwm_plugin_") + name + ".fifo";
  int fd = -1;
  for (int attempt = 0; attempt < 6; ++attempt) {
    fd = ::open(fifoPath.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) break;
    ::usleep(20000);
  }
  if (fd < 0) return false;
  std::string msg = cmdLine + "\n";
  ssize_t w = ::write(fd, msg.data(), msg.size());
  ::close(fd);
  return w == static_cast<ssize_t>(msg.size());
}

bool isLiveSxmoCallFileNeoui(const std::string& callsDir, const char* name) {
  if (!name || name[0] == '\0' || name[0] == '.') {
    return false;
  }
  const char* dot = std::strrchr(name, '.');
  if (!dot || dot == name || dot[1] == '\0') {
    return false;
  }
  const char* ext = dot + 1;
  static const char* const kLiveExts[] = {
    "pickedupcall", "initiatedcall", "ringing-in", "dialing",
    "ringing-out", "active", "held", "waiting",
  };
  for (const char* live : kLiveExts) {
    if (std::strcmp(ext, live) == 0) {
      return true;
    }
  }
  if (std::strcmp(ext, "monitoredcall") == 0) {
    std::string base(name, static_cast<size_t>(dot - name));
    static const char* const kTermExts[] = {
      "discardedcall", "hangedupcall", "terminated", "blockedcall",
    };
    for (const char* term : kTermExts) {
      std::string p = callsDir + "/" + base + "." + term;
      if (::access(p.c_str(), F_OK) == 0) {
        return false;
      }
    }
    return true;
  }
  return false;
}

bool isCallActiveOrRingingInNeoui() {
  if (::access("/tmp/sxmo_call_ringing", F_OK) == 0 ||
      ::access("/tmp/sxmo_active_call", F_OK) == 0) {
    return true;
  }
  const char* rdir = std::getenv("XDG_RUNTIME_DIR");
  std::string base = (rdir && rdir[0]) ? rdir : "/run/user/10000";
  if (::access((base + "/sxmo_jobs/ringing").c_str(), F_OK) == 0) {
    return true;
  }
  std::string callsDir = base + "/sxmo_calls";
  DIR* d = ::opendir(callsDir.c_str());
  if (d) {
    struct dirent* ent;
    while ((ent = ::readdir(d)) != nullptr) {
      if (isLiveSxmoCallFileNeoui(callsDir, ent->d_name)) {
        ::closedir(d);
        return true;
      }
    }
    ::closedir(d);
  }
  return false;
}

bool isPidFileAliveNeoui(const std::string& path) {
  int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  char buf[32];
  ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
  ::close(fd);
  if (n <= 0) return false;
  buf[n] = '\0';
  int pid = std::atoi(buf);
  return (pid > 0 && ::kill(pid, 0) == 0);
}

bool isRuntimePidAliveNeoui(const char* pidFile) {
  const char* envRdir = std::getenv("XDG_RUNTIME_DIR");
  if (envRdir && envRdir[0] &&
      isPidFileAliveNeoui(std::string(envRdir) + "/" + pidFile)) {
    return true;
  }
  char uidDir[64];
  std::snprintf(uidDir, sizeof(uidDir), "/run/user/%u/%s",
                static_cast<unsigned>(::getuid()), pidFile);
  if (isPidFileAliveNeoui(uidDir)) {
    return true;
  }
  return isPidFileAliveNeoui(std::string("/tmp/") + pidFile);
}

bool isExternalOverlayOrLockActive(const std::string& appName) {
  if (appName != "callscreen" && appName != "xcallscreen") {
    if (::access("/tmp/sxmo_call_ringing", F_OK) == 0 ||
        isRuntimePidAliveNeoui("xcallscreen.pid")) {
      return true;
    }
  }
  if (appName != "alarm" && appName != "xalarm") {
    if (isPidFileAliveNeoui("/tmp/xalarm_ringing.pid")) {
      return true;
    }
  }
  if (appName != "calendar" && appName != "xcalendar") {
    if (isPidFileAliveNeoui("/tmp/xcalendar_alarm.pid")) {
      return true;
    }
  }
  if (appName != "locker" && appName != "xlocker") {
    if (::access("/tmp/bananarchy_screen_locked", F_OK) == 0 ||
        isRuntimePidAliveNeoui("xlocker.pid")) {
      return true;
    }
  }
  if (appName != "xdrawer") {
    if (isRuntimePidAliveNeoui("xdrawer.pid")) {
      return true;
    }
  }
  if (appName != "dmenu" && appName != "xdmenu") {
    if (::access("/tmp/dwm_plugin_dmenu.active", F_OK) == 0) {
      return true;
    }
  }
  return false;
}

bool isExternalKeyboardActive() {
  static time_t lastDirSec = -1;
  static long lastDirNsec = -1;
  static bool cachedActive = false;

  struct stat st {};
  if (::stat("/dev/input", &st) == 0) {
    if (st.st_mtim.tv_sec == lastDirSec && st.st_mtim.tv_nsec == lastDirNsec) {
      return cachedActive;
    }
    lastDirSec = st.st_mtim.tv_sec;
    lastDirNsec = st.st_mtim.tv_nsec;
  }

  FILE* fp = std::fopen("/proc/bus/input/devices", "r");
  if (!fp) {
    cachedActive = false;
    return false;
  }
  bool extBus = false;
  bool found = false;
  char line[512];
  while (std::fgets(line, sizeof(line), fp)) {
    if (line[0] == '\n' || line[0] == '\r' || line[0] == '\0') {
      extBus = false;
      continue;
    }
    if (std::strncmp(line, "I: Bus=0005", 11) == 0 ||
        std::strncmp(line, "I: Bus=0003", 11) == 0) {
      extBus = true;
    } else if (extBus && std::strncmp(line, "B: KEY=", 7) == 0) {
      const char* p = line + 7;
      const char* lastToken = nullptr;
      while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
        if (!*p) break;
        lastToken = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') ++p;
      }
      if (lastToken) {
        unsigned long long mask = std::strtoull(lastToken, nullptr, 16);
        if ((mask & 0x03ff0000ULL) == 0x03ff0000ULL) {
          found = true;
          break;
        }
      }
    }
  }
  std::fclose(fp);
  cachedActive = found;
  return cachedActive;
}

int mapHardwareKey(KeySym sym, unsigned int keycode, unsigned int state) {
  if (keycode == 135 || sym == XK_Super_L || sym == XK_Menu ||
      sym == XF86XK_KbdLcdMenu1 || sym == XK_F1 ||
      static_cast<uint32_t>(sym) == _EVDEVK(0x8b) ||
      static_cast<uint32_t>(sym) == _EVDEVK(0x246)) {
    return NEO_KEY_SOFT_LEFT;
  }
  if (keycode == 166 || sym == XF86XK_Back || sym == XF86XK_KbdLcdMenu2 ||
      sym == XK_F2 || static_cast<uint32_t>(sym) == _EVDEVK(0x9e)) {
    return NEO_KEY_SOFT_RIGHT;
  }
  if (sym == XK_Up || sym == XK_KP_Up) return NEO_KEY_UP;
  if (sym == XK_Down || sym == XK_KP_Down) return NEO_KEY_DOWN;
  if (sym == XK_Left || sym == XK_KP_Left) return NEO_KEY_LEFT;
  if (sym == XK_Right || sym == XK_KP_Right) return NEO_KEY_RIGHT;
  if (sym == XK_Return || sym == XK_KP_Enter || sym == XK_ISO_Enter) {
    return NEO_KEY_OK;
  }
  if (sym == XK_BackSpace || sym == XK_Delete || sym == XK_KP_Delete) {
    return NEO_KEY_BACK;
  }
  if (keycode == 239 || keycode == 177 || keycode == 172 ||
      sym == XF86XK_Send || sym == XF86XK_Phone ||
#ifdef XF86XK_PickupPhone
      sym == XF86XK_PickupPhone ||
#endif
      sym == XF86XK_AudioPlay || sym == XK_F3 ||
      static_cast<uint32_t>(sym) == _EVDEVK(0xe7)) {
    return NEO_KEY_CALL;
  }
  if (sym == XK_Escape || sym == XF86XK_PowerOff || sym == XF86XK_HangupPhone ||
      sym == XK_F4 || static_cast<uint32_t>(sym) == _EVDEVK(0x6b)) {
    return NEO_KEY_END;
  }
  if (!(state & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask))) {
    if (sym == XK_space) {
      return NEO_KEY_SPACE;
    }
    if (keycode == 63 || keycode == 530 || sym == XK_asterisk ||
        sym == XK_KP_Multiply || static_cast<uint32_t>(sym) == 0x1008ffaa) {
      return NEO_KEY_STAR;
    }
    if (keycode == 106 || keycode == 531 || sym == XK_numbersign ||
        sym == XK_KP_Divide || static_cast<uint32_t>(sym) == 0x1008ffab) {
      return NEO_KEY_HASH;
    }
    if (sym == XK_plus || sym == XK_KP_Add) {
      return NEO_KEY_PLUS;
    }
    if (sym >= XK_0 && sym <= XK_9) {
      return static_cast<int>('0' + (sym - XK_0));
    }
    if (sym >= XK_KP_0 && sym <= XK_KP_9) {
      return static_cast<int>('0' + (sym - XK_KP_0));
    }
    if (keycode >= 10 && keycode <= 18) {
      return static_cast<int>('1' + (keycode - 10));
    }
    if (keycode == 19) {
      return static_cast<int>('0');
    }
  }
  return NEO_KEY_NONE;
}

}  // namespace

// ---------------------------------------------------------------------------
// ThemeSpec & PluginTheme implementation
// ---------------------------------------------------------------------------

std::string themeTrim(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) {
    ++b;
  }
  size_t e = s.size();
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) {
    --e;
  }
  if (e >= b + 2 &&
      ((s[b] == '"' && s[e - 1] == '"') || (s[b] == '\'' && s[e - 1] == '\''))) {
    return s.substr(b + 1, e - b - 2);
  }
  return s.substr(b, e - b);
}

int themeHexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

bool parseHexRgb(const std::string& raw, uint32_t* outRgb) {
  if (!outRgb) return false;
  std::string s = themeTrim(raw);
  if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) {
    s = "#" + s.substr(2);
  }
  if (s.size() == 7 && s[0] == '#') {
    uint32_t v = 0;
    for (int i = 1; i < 7; ++i) {
      int n = themeHexNibble(s[i]);
      if (n < 0) return false;
      v = (v << 4) | static_cast<uint32_t>(n);
    }
    *outRgb = v;
    return true;
  }
  if (s.size() == 4 && s[0] == '#') {
    int r = themeHexNibble(s[1]);
    int g = themeHexNibble(s[2]);
    int b = themeHexNibble(s[3]);
    if (r < 0 || g < 0 || b < 0) return false;
    *outRgb =
        static_cast<uint32_t>(((r * 17) << 16) | ((g * 17) << 8) | (b * 17));
    return true;
  }
  return false;
}

std::string formatHexRgb(uint32_t rgb) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "#%06x",
                static_cast<unsigned int>(rgb & 0xffffffu));
  return buf;
}

uint32_t adjustRgb(uint32_t rgb, int delta) {
  int r = std::clamp(static_cast<int>((rgb >> 16) & 0xff) + delta, 0, 255);
  int g = std::clamp(static_cast<int>((rgb >> 8) & 0xff) + delta, 0, 255);
  int b = std::clamp(static_cast<int>(rgb & 0xff) + delta, 0, 255);
  return static_cast<uint32_t>((r << 16) | (g << 8) | b);
}

uint32_t blendRgb(uint32_t c1, uint32_t c2, int weight2Pct) {
  int w2 = std::clamp(weight2Pct, 0, 100);
  int w1 = 100 - w2;
  int r = (((c1 >> 16) & 0xff) * w1 + ((c2 >> 16) & 0xff) * w2) / 100;
  int g = (((c1 >> 8) & 0xff) * w1 + ((c2 >> 8) & 0xff) * w2) / 100;
  int b = ((c1 & 0xff) * w1 + (c2 & 0xff) * w2) / 100;
  return static_cast<uint32_t>((std::clamp(r, 0, 255) << 16) |
                               (std::clamp(g, 0, 255) << 8) |
                               std::clamp(b, 0, 255));
}

std::string getHomeDirPath() {
  if (::access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
    return "/tmp/duress_home";
  }
  const char* h = std::getenv("HOME");
  return (h && h[0]) ? h : "/home/user";
}

std::string getXresourcesPath() {
  return getHomeDirPath() + "/.Xresources";
}

std::string getThemesDirPath() {
  return getHomeDirPath() + "/.xthemes";
}

int ThemeSpec::sizeSmall() const {
  return std::max(8, static_cast<int>(std::lround(baseFontSize * 12.0 / 15.0)));
}

int ThemeSpec::sizeMain() const {
  return std::clamp(baseFontSize, 10, 24);
}

int ThemeSpec::sizeIcon() const {
  return std::max(10, static_cast<int>(std::lround(baseFontSize * 16.0 / 15.0)));
}

int ThemeSpec::sizeLarge() const {
  return std::max(11, static_cast<int>(std::lround(baseFontSize * 18.0 / 15.0)));
}

std::string ThemeSpec::pangoMainFontStr() const {
  return fontFace +
         ", Droid Arabic Naskh, Droid Sans Hebrew, Droid Sans Fallback, " +
         iconFontFace + " " + std::to_string(sizeMain()) + "px";
}

std::string ThemeSpec::pangoSmallFontStr() const {
  return fontFace +
         ", Droid Arabic Naskh, Droid Sans Hebrew, Droid Sans Fallback, " +
         iconFontFace + " " + std::to_string(sizeSmall()) + "px";
}

std::string ThemeSpec::pangoIconFontStr() const {
  return iconFontFace + ", " + fontFace +
         ", Droid Arabic Naskh, Droid Sans Hebrew, Droid Sans Fallback " +
         std::to_string(sizeIcon()) + "px";
}

std::string ThemeSpec::pangoLargeBoldFontStr() const {
  return fontFace +
         ", Droid Arabic Naskh, Droid Sans Hebrew, Droid Sans Fallback, " +
         iconFontFace + " Bold " + std::to_string(sizeLarge()) + "px";
}

std::string ThemeSpec::xftFontStr(int pxSize) const {
  return fontFace + ":pixelsize=" + std::to_string(pxSize) +
         ":style=Regular:antialias=true:autohint=true";
}

std::string ThemeSpec::xftIconFontStr(int pxSize) const {
  return iconFontFace + ":pixelsize=" + std::to_string(pxSize) +
         ":style=Regular:antialias=true:autohint=true";
}

void ThemeSpec::recomputeDerivedFromCore() {
  int luma = (((bgMain >> 16) & 0xff) * 299 +
              ((bgMain >> 8) & 0xff) * 587 +
              (bgMain & 0xff) * 114) / 1000;
  int dir = (luma > 140) ? -1 : 1;

  bgBar = bgMain;
  bgHeader = adjustRgb(bgMain, -dir * 6);
  bgFooter = adjustRgb(bgMain, -dir * 10);
  bgOverlay = adjustRgb(bgMain, -dir * 12);
  bgAltEven = adjustRgb(bgMain, dir * 6);
  bgAltOdd = adjustRgb(bgMain, dir * 12);
  bgInput = adjustRgb(bgMain, -dir * 8);
  bgInputFocus = blendRgb(bgMain, selBg, 40);
  bgButton = adjustRgb(bgMain, dir * 8);
  bgSearch = adjustRgb(bgMain, dir * 22);
  bgBubbleIn = blendRgb(bgMain, success, 14);
  bgBubbleOut = blendRgb(bgMain, selBg, 26);
  bgToast = blendRgb(bgOverlay, selBg, 35);

  int fgLuma = (((fgMain >> 16) & 0xff) * 299 +
                ((fgMain >> 8) & 0xff) * 587 +
                (fgMain & 0xff) * 114) / 1000;
  fgBright = (fgLuma > 128) ? 0xffffff : 0x000000;
  fgMuted = blendRgb(fgMain, bgMain, 45);

  accentAlt = adjustRgb(selBg, 48);
  highlight = blendRgb(accent, 0xffffff, 30);
  border = adjustRgb(bgMain, dir * 34);
  divider = adjustRgb(bgMain, dir * 68);
}

void ThemeSpec::parseFromMap(
    const std::unordered_map<std::string, std::string>& kv) {
  auto getStr = [&](const char* k1, const char* k2 = nullptr,
                    const char* k3 = nullptr) -> std::string {
    auto it = kv.find(k1);
    if (it != kv.end() && !it->second.empty()) return it->second;
    if (k2) {
      it = kv.find(k2);
      if (it != kv.end() && !it->second.empty()) return it->second;
    }
    if (k3) {
      it = kv.find(k3);
      if (it != kv.end() && !it->second.empty()) return it->second;
    }
    return "";
  };

  std::string nm = getStr("theme.name", "*themeName");
  if (!nm.empty()) name = nm;

  std::string ff = getStr("theme.fontFace", "*fontFace");
  if (!ff.empty()) {
    fontFace = ff;
  } else {
    std::string dwmFont = getStr("dwm.font");
    if (!dwmFont.empty()) {
      size_t comma = dwmFont.find(',');
      if (comma != std::string::npos) {
        fontFace = themeTrim(dwmFont.substr(0, comma));
      }
    }
  }

  std::string iff = getStr("theme.iconFontFace", "*iconFontFace");
  if (!iff.empty()) iconFontFace = iff;

  std::string bfs = getStr("theme.baseFontSize", "*baseFontSize");
  if (!bfs.empty()) {
    int sz = std::atoi(bfs.c_str());
    if (sz >= 10 && sz <= 24) baseFontSize = sz;
  } else {
    std::string dwmFont = getStr("dwm.font");
    size_t pxPos = dwmFont.rfind("px");
    if (pxPos != std::string::npos && pxPos > 0) {
      size_t sp = pxPos;
      while (sp > 0 && std::isdigit(static_cast<unsigned char>(dwmFont[sp - 1]))) {
        --sp;
      }
      if (sp < pxPos) {
        int sz = std::atoi(dwmFont.substr(sp, pxPos - sp).c_str());
        if (sz >= 10 && sz <= 24) baseFontSize = sz;
      }
    }
  }

  auto getCol = [&](uint32_t* dst, const char* k1, const char* k2 = nullptr,
                    const char* k3 = nullptr) -> bool {
    std::string s = getStr(k1, k2, k3);
    if (s.empty()) return false;
    uint32_t v = 0;
    if (parseHexRgb(s, &v)) {
      *dst = v;
      return true;
    }
    return false;
  };

  (void)getCol(&bgMain, "theme.bgMain", "*background", "dmenu.background");
  (void)getCol(&fgMain, "theme.fgMain", "*foreground", "dwm.normfgcolor");
  (void)getCol(&selBg, "theme.selBg", "dmenu.selbackground", "dwm.selbgcolor");
  (void)getCol(&selFg, "theme.selFg", "dmenu.selforeground", "dwm.selfgcolor");
  (void)getCol(&accent, "theme.accent", "*accentColor", "st.cursorColor");

  recomputeDerivedFromCore();

  getCol(&bgBar, "theme.bgBar", "dwm.background", "dwm.normbgcolor");
  getCol(&bgHeader, "theme.bgHeader", "dmenu.background", "st.background");
  getCol(&bgFooter, "theme.bgFooter");
  getCol(&bgOverlay, "theme.bgOverlay");
  getCol(&bgAltEven, "theme.bgAltEven");
  getCol(&bgAltOdd, "theme.bgAltOdd");
  getCol(&bgInput, "theme.bgInput");
  getCol(&bgInputFocus, "theme.bgInputFocus");
  getCol(&bgButton, "theme.bgButton");
  getCol(&bgSearch, "theme.bgSearch", "dmenu.outbackground");
  getCol(&bgBubbleIn, "theme.bgBubbleIn");
  getCol(&bgBubbleOut, "theme.bgBubbleOut");
  getCol(&bgToast, "theme.bgToast");

  getCol(&fgBright, "theme.fgBright", "dmenu.selforeground");
  getCol(&fgMuted, "theme.fgMuted");

  getCol(&accentAlt, "theme.accentAlt");
  getCol(&highlight, "theme.highlight", "dmenu.highlight");
  getCol(&border, "theme.border", "dwm.border", "dwm.normbordercolor");
  getCol(&divider, "theme.divider");

  getCol(&success, "theme.success");
  getCol(&info, "theme.info");
  getCol(&warning, "theme.warning");
  getCol(&danger, "theme.danger");
  getCol(&dangerBg, "theme.dangerBg");
}

void ThemeSpec::parseLinesIntoMap(
    const std::string& content,
    std::unordered_map<std::string, std::string>& kv) {
  std::istringstream ss(content);
  std::string line;
  while (std::getline(ss, line)) {
    std::string t = themeTrim(line);
    if (t.empty() || t[0] == '!' || t[0] == '#') continue;
    size_t colon = t.find(':');
    if (colon == std::string::npos) continue;
    std::string key = themeTrim(t.substr(0, colon));
    std::string val = themeTrim(t.substr(colon + 1));
    if (!key.empty() && !val.empty()) {
      kv[key] = val;
    }
  }
}

bool ThemeSpec::loadFromFile(const std::string& path) {
  std::ifstream in(path);
  if (!in.is_open()) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  std::unordered_map<std::string, std::string> kv;
  parseLinesIntoMap(ss.str(), kv);
  parseFromMap(kv);
  return true;
}

void ThemeSpec::loadActive(Display* dpy, int screen) {
  std::unordered_map<std::string, std::string> kv;
  if (dpy) {
    Atom actualType = None;
    int actualFormat = 0;
    unsigned long nitems = 0, bytesAfter = 0;
    unsigned char* prop = nullptr;
    if (XGetWindowProperty(dpy, RootWindow(dpy, screen), XA_RESOURCE_MANAGER,
                           0L, 65536L, False, XA_STRING, &actualType,
                           &actualFormat, &nitems, &bytesAfter,
                           &prop) == Success &&
        prop) {
      if (actualType == XA_STRING && actualFormat == 8 && nitems > 0) {
        std::string resStr(reinterpret_cast<char*>(prop), nitems);
        parseLinesIntoMap(resStr, kv);
      }
      XFree(prop);
    }
  }
  std::ifstream in(getXresourcesPath());
  if (in.is_open()) {
    std::ostringstream ss;
    ss << in.rdbuf();
    parseLinesIntoMap(ss.str(), kv);
  }
  if (!kv.empty()) {
    parseFromMap(kv);
  }
}

std::string ThemeSpec::serializeXresources() const {
  std::ostringstream out;
  out << "! Space to setup configversion\n";
  out << "! configversion: 7bff124b2de16292fe6e7a7e5d3322ae\n";
  out << "! Bananarchy Unified Theme: " << name << "\n\n";

  out << "theme.name: " << name << "\n";
  out << "theme.fontFace: " << fontFace << "\n";
  out << "theme.iconFontFace: " << iconFontFace << "\n";
  out << "theme.baseFontSize: " << sizeMain() << "\n\n";

  out << "theme.bgMain: " << formatHexRgb(bgMain) << "\n";
  out << "theme.bgBar: " << formatHexRgb(bgBar) << "\n";
  out << "theme.bgHeader: " << formatHexRgb(bgHeader) << "\n";
  out << "theme.bgFooter: " << formatHexRgb(bgFooter) << "\n";
  out << "theme.bgOverlay: " << formatHexRgb(bgOverlay) << "\n";
  out << "theme.bgAltEven: " << formatHexRgb(bgAltEven) << "\n";
  out << "theme.bgAltOdd: " << formatHexRgb(bgAltOdd) << "\n";
  out << "theme.bgInput: " << formatHexRgb(bgInput) << "\n";
  out << "theme.bgInputFocus: " << formatHexRgb(bgInputFocus) << "\n";
  out << "theme.bgButton: " << formatHexRgb(bgButton) << "\n";
  out << "theme.bgSearch: " << formatHexRgb(bgSearch) << "\n";
  out << "theme.bgBubbleIn: " << formatHexRgb(bgBubbleIn) << "\n";
  out << "theme.bgBubbleOut: " << formatHexRgb(bgBubbleOut) << "\n";
  out << "theme.bgToast: " << formatHexRgb(bgToast) << "\n\n";

  out << "theme.fgMain: " << formatHexRgb(fgMain) << "\n";
  out << "theme.fgBright: " << formatHexRgb(fgBright) << "\n";
  out << "theme.fgMuted: " << formatHexRgb(fgMuted) << "\n\n";

  out << "theme.selBg: " << formatHexRgb(selBg) << "\n";
  out << "theme.selFg: " << formatHexRgb(selFg) << "\n";
  out << "theme.accent: " << formatHexRgb(accent) << "\n";
  out << "theme.accentAlt: " << formatHexRgb(accentAlt) << "\n";
  out << "theme.highlight: " << formatHexRgb(highlight) << "\n";
  out << "theme.border: " << formatHexRgb(border) << "\n";
  out << "theme.divider: " << formatHexRgb(divider) << "\n\n";

  out << "theme.success: " << formatHexRgb(success) << "\n";
  out << "theme.info: " << formatHexRgb(info) << "\n";
  out << "theme.warning: " << formatHexRgb(warning) << "\n";
  out << "theme.danger: " << formatHexRgb(danger) << "\n";
  out << "theme.dangerBg: " << formatHexRgb(dangerBg) << "\n\n";

  out << "dmenu.font: " << xftFontStr(sizeLarge()) << "\n";
  out << "dmenu.background: " << formatHexRgb(bgHeader) << "\n";
  out << "dmenu.foreground: " << formatHexRgb(fgBright) << "\n";
  out << "dmenu.selbackground: " << formatHexRgb(selBg) << "\n";
  out << "dmenu.selforeground: " << formatHexRgb(selFg) << "\n";
  out << "dmenu.outbackground: " << formatHexRgb(bgSearch) << "\n";
  out << "dmenu.outforeground: " << formatHexRgb(fgBright) << "\n";
  out << "dmenu.highlight: " << formatHexRgb(highlight) << "\n\n";

  out << "dwm.font: " << pangoMainFontStr() << "\n";
  out << "dwm.background: " << formatHexRgb(bgBar) << "\n";
  out << "dwm.foreground: " << formatHexRgb(fgMain) << "\n";
  out << "dwm.border: " << formatHexRgb(border) << "\n";
  out << "dwm.selbackground: " << formatHexRgb(selBg) << "\n";
  out << "dwm.selforeground: " << formatHexRgb(selFg) << "\n";
  out << "dwm.selborder: " << formatHexRgb(selBg) << "\n";
  out << "dwm.normbgcolor: " << formatHexRgb(bgBar) << "\n";
  out << "dwm.normbordercolor: " << formatHexRgb(border) << "\n";
  out << "dwm.normfgcolor: " << formatHexRgb(fgMain) << "\n";
  out << "dwm.selbgcolor: " << formatHexRgb(selBg) << "\n";
  out << "dwm.selbordercolor: " << formatHexRgb(selBg) << "\n";
  out << "dwm.selfgcolor: " << formatHexRgb(selFg) << "\n\n";

  out << "st.font: " << xftFontStr(sizeLarge()) << "\n";
  out << "st.termname: xterm-256color\n";
  out << "st.background: " << formatHexRgb(bgHeader) << "\n";
  out << "st.foreground: " << formatHexRgb(fgMain) << "\n";
  out << "st.cursorColor: " << formatHexRgb(accent) << "\n\n";

  out << "svkbd.font: " << fontFace << ":pixelsize=" << sizeSmall() << "\n";
  return out.str();
}

bool ThemeSpec::saveToFile(const std::string& path) const {
  std::ofstream out(path, std::ios::trunc);
  if (!out.is_open()) return false;
  out << serializeXresources();
  return true;
}

uint32_t ThemeSpec::colorById(int colorId) const {
  switch (colorId) {
    case NEO_COLOR_BG_MAIN: return bgMain;
    case NEO_COLOR_BG_BAR: return bgBar;
    case NEO_COLOR_BG_HEADER: return bgHeader;
    case NEO_COLOR_BG_FOOTER: return bgFooter;
    case NEO_COLOR_BG_OVERLAY: return bgOverlay;
    case NEO_COLOR_BG_ALT_EVEN: return bgAltEven;
    case NEO_COLOR_BG_ALT_ODD: return bgAltOdd;
    case NEO_COLOR_BG_INPUT: return bgInput;
    case NEO_COLOR_BG_INPUT_FOCUS: return bgInputFocus;
    case NEO_COLOR_BG_BUTTON: return bgButton;
    case NEO_COLOR_BG_SEARCH: return bgSearch;
    case NEO_COLOR_BG_BUBBLE_IN: return bgBubbleIn;
    case NEO_COLOR_BG_BUBBLE_OUT: return bgBubbleOut;
    case NEO_COLOR_BG_TOAST: return bgToast;
    case NEO_COLOR_FG_MAIN: return fgMain;
    case NEO_COLOR_FG_BRIGHT: return fgBright;
    case NEO_COLOR_FG_MUTED: return fgMuted;
    case NEO_COLOR_SEL_BG: return selBg;
    case NEO_COLOR_SEL_FG: return selFg;
    case NEO_COLOR_ACCENT: return accent;
    case NEO_COLOR_ACCENT_ALT: return accentAlt;
    case NEO_COLOR_HIGHLIGHT: return highlight;
    case NEO_COLOR_BORDER: return border;
    case NEO_COLOR_DIVIDER: return divider;
    case NEO_COLOR_SUCCESS: return success;
    case NEO_COLOR_INFO: return info;
    case NEO_COLOR_WARNING: return warning;
    case NEO_COLOR_DANGER: return danger;
    case NEO_COLOR_DANGER_BG: return dangerBg;
    default: return bgMain;
  }
}

ThemeSpec loadThemeSpec(Display* dpy, int screen) {
  ThemeSpec spec;
  spec.loadActive(dpy, screen);
  return spec;
}

void PluginTheme::allocXft(Display* dpy, Visual* visual, Colormap cmap,
                           uint32_t rgb, XftColor* dst) {
  std::string hex = formatHexRgb(rgb);
  XftColorAllocName(dpy, visual, cmap, hex.c_str(), dst);
}

void neoSyncPangoLocale(PangoContext* ctx) {
  if (!ctx) return;
  const char* loc = neoui_i18n_locale();
  if (loc && loc[0] && std::strcmp(loc, "C") != 0) {
    PangoLanguage* pl = pango_language_from_string(loc);
    if (pl) pango_context_set_language(ctx, pl);
  }
  pango_context_set_base_dir(
      ctx, neoui_i18n_is_rtl() ? PANGO_DIRECTION_RTL : PANGO_DIRECTION_LTR);
}

void PluginTheme::syncLocale() {
  if (pangoCtx) {
    neoSyncPangoLocale(pangoCtx);
  }
  if (layoutMain) pango_layout_context_changed(layoutMain);
  if (layoutSmall) pango_layout_context_changed(layoutSmall);
  if (layoutIcon) pango_layout_context_changed(layoutIcon);
  if (layoutNum) pango_layout_context_changed(layoutNum);
}

void PluginTheme::init(Display* dpy, int screen, Visual* visual, Colormap cmap,
                       Window win) {
  neoui_i18n_init("bananarchy", nullptr);
  dpy_ = dpy;
  screen_ = screen;
  visual_ = visual;
  cmap_ = cmap;
  win_ = win;
  if (!pangoCtx && dpy) {
    PangoFontMap* fontMap = pango_xft_get_font_map(dpy, screen);
    pangoCtx = pango_font_map_create_context(fontMap);
    neoSyncPangoLocale(pangoCtx);
    layoutMain = pango_layout_new(pangoCtx);
    layoutSmall = pango_layout_new(pangoCtx);
    layoutIcon = pango_layout_new(pangoCtx);
    layoutNum = pango_layout_new(pangoCtx);
  }
  reload();
}

void PluginTheme::reload() {
  if (dpy_ && visual_) {
    load(dpy_, screen_, visual_, cmap_, layoutMain, layoutSmall, layoutIcon,
         layoutNum, win_);
  }
}

void PluginTheme::load(Display* dpy, int screen, Visual* visual, Colormap cmap,
                       PangoLayout* lMain, PangoLayout* lSmall,
                       PangoLayout* lIcon, PangoLayout* lNum, Window win) {
  dpy_ = dpy;
  screen_ = screen;
  visual_ = visual;
  cmap_ = cmap;
  if (win != None) win_ = win;
  if (lMain) layoutMain = lMain;
  if (lSmall) layoutSmall = lSmall;
  if (lIcon) layoutIcon = lIcon;
  if (lNum) layoutNum = lNum;

  struct stat st {};
  if (::stat(getXresourcesPath().c_str(), &st) == 0) {
    lastXresMtime = st.st_mtim.tv_sec;
    lastXresSize = st.st_size;
  }

  spec = ThemeSpec{};
  spec.loadActive(dpy, screen);
  syncLocale();

  if (colorsAllocated) {
    XftColorFree(dpy, visual, cmap, &colWhite);
    XftColorFree(dpy, visual, cmap, &colLight);
    XftColorFree(dpy, visual, cmap, &colMuted);
    XftColorFree(dpy, visual, cmap, &colYellow);
    XftColorFree(dpy, visual, cmap, &colGreen);
    XftColorFree(dpy, visual, cmap, &colBlue);
    XftColorFree(dpy, visual, cmap, &colOrange);
    XftColorFree(dpy, visual, cmap, &colRed);
  }

  allocXft(dpy, visual, cmap, spec.fgBright, &colWhite);
  allocXft(dpy, visual, cmap, spec.fgMain, &colLight);
  allocXft(dpy, visual, cmap, spec.fgMuted, &colMuted);
  allocXft(dpy, visual, cmap, spec.accent, &colYellow);
  allocXft(dpy, visual, cmap, spec.success, &colGreen);
  allocXft(dpy, visual, cmap, spec.info, &colBlue);
  allocXft(dpy, visual, cmap, spec.warning, &colOrange);
  allocXft(dpy, visual, cmap, spec.danger, &colRed);
  colorsAllocated = true;

  if (layoutMain) {
    PangoFontDescription* d =
        pango_font_description_from_string(spec.pangoMainFontStr().c_str());
    pango_layout_set_font_description(layoutMain, d);
    pango_font_description_free(d);
  }
  if (layoutSmall) {
    PangoFontDescription* d =
        pango_font_description_from_string(spec.pangoSmallFontStr().c_str());
    pango_layout_set_font_description(layoutSmall, d);
    pango_font_description_free(d);
  }
  if (layoutIcon) {
    PangoFontDescription* d =
        pango_font_description_from_string(spec.pangoIconFontStr().c_str());
    pango_layout_set_font_description(layoutIcon, d);
    pango_font_description_free(d);
  }
  if (layoutNum) {
    PangoFontDescription* d = pango_font_description_from_string(
        spec.pangoLargeBoldFontStr().c_str());
    pango_layout_set_font_description(layoutNum, d);
    pango_font_description_free(d);
  }
  if (win_ != None) {
    XSetWindowBackground(dpy, win_, spec.bgMain);
    XSetWindowBorder(dpy, win_, spec.selBg);
  }
}

bool PluginTheme::checkAndReload() {
  if (!dpy_ || !visual_) return false;
  return checkAndReload(dpy_, screen_, visual_, cmap_, layoutMain, layoutSmall,
                        layoutIcon, layoutNum, win_);
}

bool PluginTheme::checkAndReload(Display* dpy, int screen, Visual* visual,
                                 Colormap cmap, PangoLayout* lMain,
                                 PangoLayout* lSmall, PangoLayout* lIcon,
                                 PangoLayout* lNum, Window win) {
  struct stat st {};
  if (::stat(getXresourcesPath().c_str(), &st) == 0) {
    if (st.st_mtim.tv_sec != lastXresMtime || st.st_size != lastXresSize) {
      load(dpy, screen, visual, cmap, lMain, lSmall, lIcon, lNum, win);
      return true;
    }
  }
  return false;
}

XftColor* PluginTheme::colorByRole(int role) {
  switch (role) {
    case NEO_TEXT_WHITE: return &colWhite;
    case NEO_TEXT_LIGHT: return &colLight;
    case NEO_TEXT_MUTED: return &colMuted;
    case NEO_TEXT_YELLOW: return &colYellow;
    case NEO_TEXT_GREEN: return &colGreen;
    case NEO_TEXT_BLUE: return &colBlue;
    case NEO_TEXT_ORANGE: return &colOrange;
    case NEO_TEXT_RED: return &colRed;
    default: return &colLight;
  }
}

PangoLayout* PluginTheme::layoutByRole(int role) {
  switch (role) {
    case NEO_FONT_SMALL: return layoutSmall;
    case NEO_FONT_MAIN: return layoutMain;
    case NEO_FONT_ICON: return layoutIcon;
    case NEO_FONT_LARGE: return layoutNum ? layoutNum : layoutMain;
    default: return layoutMain;
  }
}

// ---------------------------------------------------------------------------
// Shared Pango, Widget & Multi-Tap Helpers
// ---------------------------------------------------------------------------

int neoDrawPango(XftDraw* xftDraw, PangoLayout* layout, XftColor* color,
                 int x, int y, int h, const std::string& text, int maxW,
                 int align) {
  if (!xftDraw || !layout || !color) return 0;
  pango_layout_set_auto_dir(layout, TRUE);
  pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));
  int effAlign = align;
  if (effAlign == 0 && maxW > 0 &&
      (neoui_i18n_is_rtl() || neoui_text_is_rtl(text.c_str()))) {
    effAlign = 2;
  }
  if (maxW > 0) {
    pango_layout_set_width(layout, maxW * PANGO_SCALE);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    PangoAlignment pa = PANGO_ALIGN_LEFT;
    if (effAlign == 1) pa = PANGO_ALIGN_CENTER;
    else if (effAlign == 2) pa = PANGO_ALIGN_RIGHT;
    pango_layout_set_alignment(layout, pa);
  } else {
    pango_layout_set_width(layout, -1);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
  }
  PangoRectangle ink{}, logical{};
  pango_layout_get_pixel_extents(layout, &ink, &logical);
  int ty = y + (h - logical.height) / 2;
  pango_xft_render_layout(xftDraw, color, layout, x * PANGO_SCALE,
                          ty * PANGO_SCALE);
  pango_layout_set_width(layout, -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
  return logical.width;
}

int neoPangoWidth(PangoLayout* layout, const std::string& text) {
  if (!layout) return 0;
  pango_layout_set_auto_dir(layout, TRUE);
  pango_layout_set_width(layout, -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));
  PangoRectangle ink{}, logical{};
  pango_layout_get_pixel_extents(layout, &ink, &logical);
  return logical.width;
}

void neoDrawSoftbar(Display* dpy, Pixmap pix, GC gc, XftDraw* xftDraw,
                    PluginTheme& theme, int winW, int winH, int softbarH,
                    const std::string& leftLabel,
                    const std::string& centerLabel,
                    const std::string& rightLabel,
                    XftColor* centerCol) {
  if (!dpy || pix == None || !gc || !xftDraw) return;
  int sbY = winH - softbarH;
  XSetForeground(dpy, gc, theme.spec.bgFooter);
  XFillRectangle(dpy, pix, gc, 0, sbY, winW, softbarH);
  XSetForeground(dpy, gc, theme.spec.border);
  XFillRectangle(dpy, pix, gc, 0, sbY, winW, 1);

  const int cell = winW / 3;
  const int width = std::max(1, cell - 8);
  const auto sameLabel = [](const std::string& a, const std::string& b) {
    return !a.empty() && a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
             return std::tolower(x) == std::tolower(y);
           });
  };
  if (!leftLabel.empty())
    neoDrawPango(xftDraw, theme.layoutMain, &theme.colLight, 4, sbY+1,
                 softbarH-1, leftLabel, width, 0);
  if (!centerLabel.empty() && !sameLabel(leftLabel, centerLabel))
    neoDrawPango(xftDraw, theme.layoutMain, centerCol ? centerCol : &theme.colGreen,
                 cell+4, sbY+1, softbarH-1, centerLabel, width, 1);
  if (!rightLabel.empty() && !sameLabel(rightLabel, centerLabel) &&
      !sameLabel(rightLabel, leftLabel))
    neoDrawPango(xftDraw, theme.layoutMain, &theme.colLight, 2*cell+4, sbY+1,
                 softbarH-1, rightLabel, width, 2);
}

void neoDrawScrollbar(Display* dpy, Pixmap pix, GC gc, const PluginTheme& theme,
                      int x, int y, int h, int totalItems, int visibleItems,
                      int scrollOffset) {
  if (!dpy || pix == None || !gc || totalItems <= visibleItems ||
      visibleItems <= 0 || h <= 0) {
    return;
  }
  int sbH = std::max(14, (h * visibleItems) / totalItems);
  int maxOff = std::max(1, totalItems - visibleItems);
  int clampedOff = std::clamp(scrollOffset, 0, maxOff);
  int sbY = y + ((h - sbH) * clampedOff) / maxOff;
  XSetForeground(dpy, gc, theme.spec.divider);
  XFillRectangle(dpy, pix, gc, x, sbY, 3, sbH);
}

void neoDrawToast(Display* dpy, Pixmap pix, GC gc, XftDraw* xftDraw,
                  PluginTheme& theme, int winW, int winH, int softbarH,
                  const std::string& msg) {
  if (!dpy || pix == None || !gc || !xftDraw || msg.empty()) return;
  int ty = winH - softbarH - 26;
  XSetForeground(dpy, gc, theme.spec.bgToast);
  XFillRectangle(dpy, pix, gc, 6, ty, winW - 12, 22);
  XSetForeground(dpy, gc, theme.spec.accent);
  XDrawRectangle(dpy, pix, gc, 6, ty, winW - 13, 21);
  neoDrawPango(xftDraw, theme.layoutSmall, &theme.colWhite, 12, ty, 22, msg,
               winW - 24);
}

std::string formatMultiTapBarUtf8(const std::string& prefix,
                                  const char* utf8Table, int activeIdx,
                                  bool makeUpper, int maxItems,
                                  size_t maxChars) {
  if (!utf8Table || !utf8Table[0]) return "";
  std::vector<std::string> cps = bananarchy::kbd::splitUtf8Codepoints(utf8Table);
  int total = static_cast<int>(cps.size());
  if (total <= 0) return "";
  activeIdx = std::clamp(activeIdx, 0, total - 1);

  std::vector<std::string> labels;
  labels.reserve(total);
  for (int i = 0; i < total; ++i) {
    const std::string& cp = cps[i];
    if (cp == " ") {
      labels.push_back("SPC");
    } else if (cp == "\n") {
      labels.push_back("NL");
    } else if (cp == "\t") {
      labels.push_back("TAB");
    } else if (makeUpper && cp.size() == 1 &&
               std::isalpha(static_cast<unsigned char>(cp[0]))) {
      labels.emplace_back(
          1, static_cast<char>(std::toupper(static_cast<unsigned char>(cp[0]))));
    } else {
      labels.push_back(cp);
    }
  }

  int halfWin = std::max(1, maxItems / 2);
  int start = std::max(0, activeIdx - halfWin);
  int end = start;
  size_t width = 0;
  int count = 0;

  while (start <= activeIdx) {
    width = 0;
    count = 0;
    end = start;
    while (end < total && count < maxItems) {
      size_t iw = 1 + 2;
      if (labels[end] == "SPC" || labels[end] == "TAB" || labels[end] == "NL") {
        iw = labels[end].size() + 2;
      }
      if (count > 0 && width + iw > maxChars) break;
      width += iw;
      ++end;
      ++count;
    }
    if (activeIdx < end) break;
    ++start;
  }

  while (start > 0 && count < maxItems) {
    size_t iw = 1 + 2;
    if (labels[start - 1] == "SPC" || labels[start - 1] == "TAB" ||
        labels[start - 1] == "NL") {
      iw = labels[start - 1].size() + 2;
    }
    if (width + iw > maxChars) break;
    --start;
    width += iw;
    ++count;
  }

  std::string out = prefix;
  out += (start > 0) ? "<" : " ";
  for (int i = start; i < end; ++i) {
    if (i == activeIdx) {
      out += "[" + labels[i] + "]";
    } else {
      out += " " + labels[i] + " ";
    }
  }
  if (end < total) {
    out += ">";
  }
  return out;
}

std::string formatMultiTapBar(const std::string& prefix, const char* table,
                              int activeIdx, bool makeUpper, int maxItems,
                              size_t maxChars) {
  return formatMultiTapBarUtf8(prefix, table, activeIdx, makeUpper, maxItems,
                               maxChars);
}

std::string neoKeysymToUtf8(KeySym sym) {
  return bananarchy::kbd::keysymToUtf8(static_cast<uint32_t>(sym));
}

std::string neoLookupEventUtf8(XKeyEvent* xkey, XIC xic, KeySym* outSym) {
  KeySym sym = NoSymbol;
  char buf[64] = {};
  int len = 0;
  if (xkey && xic) {
    Status status = 0;
    len = Xutf8LookupString(xic, xkey, buf, sizeof(buf) - 1, &sym, &status);
    if (status == XLookupNone) len = 0;
  }
  if (len <= 0 && xkey) {
    len = XLookupString(xkey, buf, sizeof(buf) - 1, &sym, nullptr);
  }
  if (sym == NoSymbol && xkey) {
    sym = XLookupKeysym(xkey, (xkey->state & ShiftMask) ? 1 : 0);
  }
  if (outSym) *outSym = sym;
  if (len > 0) {
    buf[len] = '\0';
    // Ignore ASCII control characters returned by XLookupString (Ctrl+*, Enter, Tab, Backspace)
    unsigned char b0 = static_cast<unsigned char>(buf[0]);
    if (len == 1 && (b0 < 0x20u || b0 == 0x7Fu)) {
      return "";
    }
    return std::string(buf, static_cast<size_t>(len));
  }
  return neoKeysymToUtf8(sym);
}

std::string tailFitPangoText(PangoLayout* layout, const std::string& text,
                             int maxWidthPx) {
  if (!layout || text.empty() || maxWidthPx <= 0) return text;
  pango_layout_set_width(layout, -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));
  int w = 0, h = 0;
  pango_layout_get_pixel_size(layout, &w, &h);
  if (w <= maxWidthPx) return text;

  size_t pos = 0;
  while (pos < text.size()) {
    pos++;
    while (pos < text.size() &&
           (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) {
      pos++;
    }
    std::string candidate = ".." + text.substr(pos);
    pango_layout_set_text(layout, candidate.c_str(),
                          static_cast<int>(candidate.size()));
    pango_layout_get_pixel_size(layout, &w, &h);
    if (w <= maxWidthPx) {
      return candidate;
    }
  }
  return text;
}

// ---------------------------------------------------------------------------
// Shared Image & Media Helpers
// ---------------------------------------------------------------------------

struct JpegErrMgr {
  struct jpeg_error_mgr pub;
  jmp_buf setjmpBuf;
};

static void jpegErrorExit(j_common_ptr cinfo) {
  JpegErrMgr* myerr = reinterpret_cast<JpegErrMgr*>(cinfo->err);
  longjmp(myerr->setjmpBuf, 1);
}

bool saveRgb24AsJpeg(const std::string& path, const uint8_t* rgb, int width,
                     int height, int quality) {
  if (!rgb || width <= 0 || height <= 0) return false;
  FILE* fp = std::fopen(path.c_str(), "wb");
  if (!fp) return false;

  struct jpeg_compress_struct cinfo {};
  JpegErrMgr jerr {};
  cinfo.err = jpeg_std_error(&jerr.pub);
  jerr.pub.error_exit = jpegErrorExit;
  if (setjmp(jerr.setjmpBuf)) {
    jpeg_destroy_compress(&cinfo);
    std::fclose(fp);
    return false;
  }

  jpeg_create_compress(&cinfo);
  jpeg_stdio_dest(&cinfo, fp);
  cinfo.image_width = static_cast<JDIMENSION>(width);
  cinfo.image_height = static_cast<JDIMENSION>(height);
  cinfo.input_components = 3;
  cinfo.in_color_space = JCS_RGB;

  jpeg_set_defaults(&cinfo);
  jpeg_set_quality(&cinfo, quality, TRUE);
  jpeg_start_compress(&cinfo, TRUE);

  int rowStride = width * 3;
  while (cinfo.next_scanline < cinfo.image_height) {
    JSAMPROW rowPtr =
        const_cast<JSAMPROW>(rgb + cinfo.next_scanline * rowStride);
    jpeg_write_scanlines(&cinfo, &rowPtr, 1);
  }

  jpeg_finish_compress(&cinfo);
  jpeg_destroy_compress(&cinfo);
  std::fclose(fp);
  return true;
}

bool loadJpegRgb24(const std::string& path, std::vector<uint8_t>* outRgb,
                   int* outW, int* outH) {
  if (!outRgb || !outW || !outH) return false;
  FILE* fp = std::fopen(path.c_str(), "rb");
  if (!fp) return false;

  struct jpeg_decompress_struct cinfo {};
  JpegErrMgr jerr {};
  cinfo.err = jpeg_std_error(&jerr.pub);
  jerr.pub.error_exit = jpegErrorExit;
  if (setjmp(jerr.setjmpBuf)) {
    jpeg_destroy_decompress(&cinfo);
    std::fclose(fp);
    return false;
  }

  jpeg_create_decompress(&cinfo);
  jpeg_stdio_src(&cinfo, fp);
  if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
    jpeg_destroy_decompress(&cinfo);
    std::fclose(fp);
    return false;
  }

  if (cinfo.image_width > 960 || cinfo.image_height > 960) {
    cinfo.scale_num = 1;
    cinfo.scale_denom = 2;
  }
  cinfo.out_color_space = JCS_RGB;
  jpeg_start_decompress(&cinfo);

  int w = static_cast<int>(cinfo.output_width);
  int h = static_cast<int>(cinfo.output_height);
  if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
    jpeg_destroy_decompress(&cinfo);
    std::fclose(fp);
    return false;
  }

  outRgb->resize(static_cast<size_t>(w) * h * 3);
  int rowStride = w * 3;
  while (cinfo.output_scanline < cinfo.output_height) {
    JSAMPROW rowPtr = outRgb->data() + cinfo.output_scanline * rowStride;
    jpeg_read_scanlines(&cinfo, &rowPtr, 1);
  }

  jpeg_finish_decompress(&cinfo);
  jpeg_destroy_decompress(&cinfo);
  std::fclose(fp);
  *outW = w;
  *outH = h;
  return true;
}

bool loadPngRgb24(const std::string& path, std::vector<uint8_t>* outRgb,
                  int* outW, int* outH) {
  if (!outRgb || !outW || !outH) return false;
  png_image image {};
  image.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_file(&image, path.c_str())) {
    return false;
  }
  image.format = PNG_FORMAT_RGB;
  int w = static_cast<int>(image.width);
  int h = static_cast<int>(image.height);
  if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
    png_image_free(&image);
    return false;
  }
  outRgb->resize(PNG_IMAGE_SIZE(image));
  if (!png_image_finish_read(&image, nullptr, outRgb->data(), 0, nullptr)) {
    png_image_free(&image);
    return false;
  }
  png_image_free(&image);
  *outW = w;
  *outH = h;
  return true;
}

bool loadFfmpegImageRgb24(const std::string& path, std::vector<uint8_t>* outRgb,
                          int* outW, int* outH) {
  if (!outRgb || !outW || !outH) return false;
  int pipefd[2];
  if (::pipe(pipefd) != 0) return false;
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipefd[0]);
    ::close(pipefd[1]);
    return false;
  }
  if (pid == 0) {
    ::close(pipefd[0]);
    ::dup2(pipefd[1], STDOUT_FILENO);
    if (pipefd[1] != STDOUT_FILENO) ::close(pipefd[1]);
    int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > 2) ::close(devnull);
    }
    ::execlp("ffmpeg", "ffmpeg", "-v", "error", "-i", path.c_str(),
             "-frames:v", "1", "-f", "image2pipe", "-vcodec", "png", "-",
             static_cast<char*>(nullptr));
    ::_exit(127);
  }
  ::close(pipefd[1]);
  std::vector<uint8_t> pngBuf;
  uint8_t chunk[4096];
  ssize_t n = 0;
  while ((n = ::read(pipefd[0], chunk, sizeof(chunk))) > 0) {
    if (pngBuf.size() + static_cast<size_t>(n) > 16 * 1024 * 1024) break;
    pngBuf.insert(pngBuf.end(), chunk, chunk + n);
  }
  ::close(pipefd[0]);
  int status = 0;
  ::waitpid(pid, &status, 0);
  if (pngBuf.empty()) return false;

  png_image image {};
  image.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_memory(&image, pngBuf.data(), pngBuf.size())) {
    return false;
  }
  image.format = PNG_FORMAT_RGB;
  int w = static_cast<int>(image.width);
  int h = static_cast<int>(image.height);
  if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
    png_image_free(&image);
    return false;
  }
  outRgb->resize(PNG_IMAGE_SIZE(image));
  if (!png_image_finish_read(&image, nullptr, outRgb->data(), 0, nullptr)) {
    png_image_free(&image);
    return false;
  }
  png_image_free(&image);
  *outW = w;
  *outH = h;
  return true;
}

bool loadImageRgb24(const std::string& path, std::vector<uint8_t>* outRgb,
                    int* outW, int* outH) {
  std::string low = path;
  for (char& c : low) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (low.size() >= 4 && low.substr(low.size() - 4) == ".png") {
    if (loadPngRgb24(path, outRgb, outW, outH)) return true;
  }
  if (loadJpegRgb24(path, outRgb, outW, outH)) return true;
  if (loadPngRgb24(path, outRgb, outW, outH)) return true;
  if (loadFfmpegImageRgb24(path, outRgb, outW, outH)) return true;
  return false;
}

void scaleRgb24ToBgrxCanvas(const uint8_t* srcRgb, int srcW, int srcH,
                            uint32_t* dstBgrx, int canvasW, int canvasH,
                            uint32_t bgPixel, int scaleMode) {
  for (int i = 0; i < canvasW * canvasH; ++i) {
    dstBgrx[i] = bgPixel;
  }
  if (!srcRgb || srcW <= 0 || srcH <= 0 || canvasW <= 0 || canvasH <= 0) {
    return;
  }

  if (scaleMode == NEO_SCALE_STRETCH) {
    for (int dy = 0; dy < canvasH; ++dy) {
      int sy = std::min(srcH - 1, (dy * srcH) / canvasH);
      const uint8_t* srow = srcRgb + static_cast<size_t>(sy) * srcW * 3;
      uint32_t* drow = dstBgrx + static_cast<size_t>(dy) * canvasW;
      for (int dx = 0; dx < canvasW; ++dx) {
        int sx = std::min(srcW - 1, (dx * srcW) / canvasW);
        const uint8_t* px = srow + sx * 3;
        drow[dx] = (static_cast<uint32_t>(px[0]) << 16) |
                   (static_cast<uint32_t>(px[1]) << 8) |
                   static_cast<uint32_t>(px[2]);
      }
    }
    return;
  }

  if (scaleMode == NEO_SCALE_FILL) {
    int cropW = srcW;
    int cropH = (srcW * canvasH) / canvasW;
    if (cropH > srcH) {
      cropH = srcH;
      cropW = (srcH * canvasW) / canvasH;
    }
    cropW = std::max(1, cropW);
    cropH = std::max(1, cropH);
    int startX = (srcW - cropW) / 2;
    int startY = (srcH - cropH) / 2;
    for (int dy = 0; dy < canvasH; ++dy) {
      int sy = std::min(srcH - 1, startY + (dy * cropH) / canvasH);
      const uint8_t* srow = srcRgb + static_cast<size_t>(sy) * srcW * 3;
      uint32_t* drow = dstBgrx + static_cast<size_t>(dy) * canvasW;
      for (int dx = 0; dx < canvasW; ++dx) {
        int sx = std::min(srcW - 1, startX + (dx * cropW) / canvasW);
        const uint8_t* px = srow + sx * 3;
        drow[dx] = (static_cast<uint32_t>(px[0]) << 16) |
                   (static_cast<uint32_t>(px[1]) << 8) |
                   static_cast<uint32_t>(px[2]);
      }
    }
    return;
  }

  int drawW = canvasW;
  int drawH = (srcH * canvasW) / srcW;
  if (drawH > canvasH) {
    drawH = canvasH;
    drawW = (srcW * canvasH) / srcH;
  }
  drawW = std::max(1, drawW);
  drawH = std::max(1, drawH);

  int offX = (canvasW - drawW) / 2;
  int offY = (canvasH - drawH) / 2;

  for (int dy = 0; dy < drawH; ++dy) {
    int sy = std::min(srcH - 1, (dy * srcH) / drawH);
    const uint8_t* srow = srcRgb + static_cast<size_t>(sy) * srcW * 3;
    uint32_t* drow = dstBgrx + static_cast<size_t>(offY + dy) * canvasW + offX;
    for (int dx = 0; dx < drawW; ++dx) {
      int sx = std::min(srcW - 1, (dx * srcW) / drawW);
      const uint8_t* px = srow + sx * 3;
      drow[dx] = (static_cast<uint32_t>(px[0]) << 16) |
                 (static_cast<uint32_t>(px[1]) << 8) |
                 static_cast<uint32_t>(px[2]);
    }
  }
}

void downscaleViewfinder800x600To240x180(const uint8_t* srcRgb,
                                         uint32_t* dstBgrx, int zoomFactor) {
  if (!srcRgb || !dstBgrx) return;
  zoomFactor = std::clamp(zoomFactor, 1, 4);
  // The GC2395 800x600 sensor is mounted 90 deg CCW relative to portrait phone
  // orientation. After a 90 deg CW rotation, the upright frame is 600x800;
  // take its centered 4:3 region (600x450) to fill the 240x180 viewfinder
  // without aspect-ratio distortion.
  int cropRotW = 600 / zoomFactor;
  int cropRotH = 450 / zoomFactor;
  int startRotX = (600 - cropRotW) / 2;
  int startRotY = (800 - cropRotH) / 2;

  for (int dy = 0; dy < 180; ++dy) {
    int rotY = std::clamp(startRotY + (dy * cropRotH) / 180, 0, 799);
    int sx = rotY;
    uint32_t* drow = dstBgrx + static_cast<size_t>(dy) * 240;
    for (int dx = 0; dx < 240; ++dx) {
      int rotX = std::clamp(startRotX + (dx * cropRotW) / 240, 0, 599);
      int sy = 599 - rotX;
      const uint8_t* px =
          srcRgb + (static_cast<size_t>(sy) * 800 + sx) * 3;
      drow[dx] = (static_cast<uint32_t>(px[0]) << 16) |
                 (static_cast<uint32_t>(px[1]) << 8) |
                 static_cast<uint32_t>(px[2]);
    }
  }
}

std::string formatFileSize(off_t bytes) {
  char buf[32];
  if (bytes >= 1024LL * 1024LL * 1024LL) {
    std::snprintf(buf, sizeof(buf), "%.1fG",
                  static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
  } else if (bytes >= 1024LL * 1024LL) {
    std::snprintf(buf, sizeof(buf), "%.1fM",
                  static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024LL) {
    std::snprintf(buf, sizeof(buf), "%.1fK",
                  static_cast<double>(bytes) / 1024.0);
  } else {
    std::snprintf(buf, sizeof(buf), "%lldB", static_cast<long long>(bytes));
  }
  return buf;
}

// ---------------------------------------------------------------------------
// NeoWindow C++ Class Implementation
// ---------------------------------------------------------------------------

NeoWindow::~NeoWindow() {
  destroy();
}

bool NeoWindow::create(const char* resName, const char* resClass,
                       const char* title, int winX, int winY, int winW,
                       int winH, bool overrideRedirect, long eventMask) {
  destroy();
  std::setlocale(LC_CTYPE, "");
  std::setlocale(LC_MESSAGES, "");
  std::setlocale(LC_NUMERIC, "C");
  XSetLocaleModifiers("");
  neoui_i18n_init("bananarchy", nullptr);

  dpy = XOpenDisplay(nullptr);
  if (!dpy) return false;

  screen = DefaultScreen(dpy);
  root = RootWindow(dpy, screen);
  visual = DefaultVisual(dpy, screen);
  cmap = DefaultColormap(dpy, screen);
  x = winX;
  y = winY;
  width = winW;
  height = winH;

  XSetWindowAttributes swa{};
  swa.override_redirect = overrideRedirect ? True : False;
  swa.background_pixel = 0x222222;
  swa.border_pixel = 0x005577;
  swa.event_mask = eventMask | VisibilityChangeMask | FocusChangeMask | ButtonPressMask;

  win = XCreateWindow(
      dpy, root, x, y, width, height, 0, DefaultDepth(dpy, screen),
      CopyFromParent, visual,
      CWOverrideRedirect | CWBackPixel | CWBorderPixel | CWEventMask, &swa);

  XClassHint ch{};
  std::string rName = (resName && resName[0]) ? resName : "neoui";
  std::string rClass = (resClass && resClass[0]) ? resClass : "NeoUI";
  ch.res_name = const_cast<char*>(rName.c_str());
  ch.res_class = const_cast<char*>(rClass.c_str());
  XSetClassHint(dpy, win, &ch);
  XStoreName(dpy, win, (title && title[0]) ? title : rClass.c_str());
  Atom wmDelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
  XSetWMProtocols(dpy, win, &wmDelete, 1);

  pix = XCreatePixmap(dpy, win, width, height, DefaultDepth(dpy, screen));
  gc = XCreateGC(dpy, pix, 0, nullptr);
  xftDraw = XftDrawCreate(dpy, pix, visual, cmap);

  xim = XOpenIM(dpy, nullptr, nullptr, nullptr);
  if (xim) {
    xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
                    XNClientWindow, win, XNFocusWindow, win, nullptr);
  }

  PangoFontMap* fontMap = pango_xft_get_font_map(dpy, screen);
  pangoCtx = pango_font_map_create_context(fontMap);
  neoSyncPangoLocale(pangoCtx);
  layoutMain = pango_layout_new(pangoCtx);
  layoutSmall = pango_layout_new(pangoCtx);
  layoutIcon = pango_layout_new(pangoCtx);
  layoutNum = pango_layout_new(pangoCtx);

  theme.load(dpy, screen, visual, cmap, layoutMain, layoutSmall, layoutIcon,
             layoutNum, win);
  bindAsActiveContext();
  return true;
}

std::string NeoWindow::lookupUtf8(XKeyEvent* ev, KeySym* outSym) {
  return neoLookupEventUtf8(ev, xic, outSym);
}

void NeoWindow::destroy() {
  if (!dpy) return;
  if (xic) {
    XDestroyIC(xic);
    xic = nullptr;
  }
  if (xim) {
    XCloseIM(xim);
    xim = nullptr;
  }
  if (layoutMain) {
    g_object_unref(layoutMain);
    layoutMain = nullptr;
  }
  if (layoutSmall) {
    g_object_unref(layoutSmall);
    layoutSmall = nullptr;
  }
  if (layoutIcon) {
    g_object_unref(layoutIcon);
    layoutIcon = nullptr;
  }
  if (layoutNum) {
    g_object_unref(layoutNum);
    layoutNum = nullptr;
  }
  if (pangoCtx) {
    g_object_unref(pangoCtx);
    pangoCtx = nullptr;
  }
  if (xftDraw) {
    XftDrawDestroy(xftDraw);
    xftDraw = nullptr;
  }
  if (gc) {
    XFreeGC(dpy, gc);
    gc = nullptr;
  }
  if (pix != None) {
    XFreePixmap(dpy, pix);
    pix = None;
  }
  if (win != None) {
    XDestroyWindow(dpy, win);
    win = None;
  }
  XCloseDisplay(dpy);
  dpy = nullptr;
}

}  // namespace bananarchy

// ---------------------------------------------------------------------------
// Internal C FFI Context State
// ---------------------------------------------------------------------------

struct NeoContext {
  bananarchy::NeoWindow ownedWin;
  bananarchy::NeoWindow* w = nullptr;
  std::string appName;
  std::string fifoPath;
  int fifoFd = -1;
  bool visible = false;
  bool chordXdrawer = true;

  // Softkey chord & startup debounce
  int64_t startupIgnoreUntilMs = 0;
  bool initialSoftkeysReleased = true;
  int softkeyPending = 0;
  int64_t softkeyDeadlineMs = 0;
  bool grabYielded = false;
  int64_t overlayGraceUntilMs = 0;

  // Last polled event
  int lastEventType = NEO_EV_NONE;
  int lastEventKey = NEO_KEY_NONE;
  int lastEventKeycode = 0;
  int lastEventKeysym = 0;
  unsigned int lastEventState = 0;
  std::string lastEventText;
  std::string lastEventCmd;
  std::vector<std::string> pendingFifoCmds;

  // Toast overlay
  std::string toastMsg;
  int64_t toastUntilMs = 0;

  // Multi-tap & Pinyin state machine
  std::string inputText;
  size_t inputCursor = 0;
  int inputMode = NEO_INPUT_ABC_TITLE;
  bool latinFallback = false;
  int cycleLayoutIdx = -1;
  int cycleStartLayoutIdx = -1;
  int lastTapKey = -1;
  int tapCycleIdx = 0;
  int64_t lastTapMs = 0;
  bool tapActive = false;
  std::string pinyinBuf;
  std::vector<std::string> pinyinCands;
  int pinyinCandIdx = 0;
  bool pinyinComposing = false;
  std::string retPinyinBuf;

  // Persistent string buffers for C / Yabasic FFI returns
  std::string retHexBuf;
  std::string retTailBuf;
  std::string retCandBuf;
  std::string retThemeNameBuf;
  std::string retFontFaceBuf;
  std::string retIconFontFaceBuf;
  std::string retKbdBuf;

  // Cached decoded image for neoui_draw_image_file
  std::string cachedImgPath;
  std::vector<uint8_t> cachedImgRgb;
  int cachedImgW = 0;
  int cachedImgH = 0;
};

namespace {

NeoContext* gCtx = nullptr;
bananarchy::kbd::KbdConfigState gKbdCfg;
uint32_t gKbdGen = 1;

void onNeouiLocaleHook() {
  if (gCtx && gCtx->w) {
    gCtx->w->theme.syncLocale();
  }
}

void ensureKbdLoaded() {
  if (gKbdCfg.reload(false)) {
    ++gKbdGen;
    if (gCtx) {
      gCtx->cycleLayoutIdx = -1;
      gCtx->cycleStartLayoutIdx = -1;
      gCtx->latinFallback = false;
    }
  }
}

const bananarchy::kbd::NeoKbdLayout* layoutAtIndex(int index) {
  if (gKbdCfg.layouts.empty()) return &bananarchy::kbd::kLayouts[0];
  int idx = std::clamp(index, 0, static_cast<int>(gKbdCfg.layouts.size()) - 1);
  return bananarchy::kbd::findLayout(gKbdCfg.layouts[idx]);
}

const bananarchy::kbd::NeoKbdLayout* currentInputLayout(NeoContext* ctx) {
  ensureKbdLoaded();
  if (ctx && ctx->cycleLayoutIdx >= 0 &&
      ctx->cycleLayoutIdx < static_cast<int>(gKbdCfg.layouts.size())) {
    return layoutAtIndex(ctx->cycleLayoutIdx);
  }
  return gKbdCfg.currentLayout();
}

NeoContext* ensureCtx() {
  if (!gCtx) {
    gCtx = new NeoContext();
    gCtx->w = &gCtx->ownedWin;
    neoui_i18n_set_change_hook(onNeouiLocaleHook);
    ensureKbdLoaded();
  }
  return gCtx;
}

const char* tapTableForKey(
    int inputMode, int key, bool latinFallback = false,
    const bananarchy::kbd::NeoKbdLayout* activeLayout = nullptr) {
  int idx = -1;
  if (key >= '0' && key <= '9') {
    idx = key - '0';
  } else if (key == '*') {
    idx = 10;
  }
  if (idx < 0 || idx > 10) return nullptr;
  if (inputMode == NEO_INPUT_SYM) {
    return bananarchy::kbd::kSymTapTable[idx];
  }
  ensureKbdLoaded();
  const auto* layout =
      latinFallback ? &bananarchy::kbd::kLayouts[0]
                    : (activeLayout ? activeLayout : gKbdCfg.currentLayout());
  return layout->lower[idx];
}

std::string toUpperSimpleUtf8(const std::string& cp) {
  if (cp.empty()) return "";
  if (cp.size() == 1) {
    unsigned char c = static_cast<unsigned char>(cp[0]);
    if (c >= 'a' && c <= 'z') {
      return std::string(1, static_cast<char>(c - ('a' - 'A')));
    }
    return cp;
  }
  // Common Latin-1/Latin-Ext/Cyrillic single codepoint uppercase via layout tables or UTF-8 decode
  const unsigned char* p = reinterpret_cast<const unsigned char*>(cp.data());
  uint32_t code = 0;
  if (cp.size() == 2 && (p[0] & 0xE0u) == 0xC0u) {
    code = ((uint32_t)(p[0] & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
  }
  if (code == 0x00DFu) return cp;  // German ß stays ß in single-char tap
  if ((code >= 0x00E0u && code <= 0x00F6u) || (code >= 0x00F8u && code <= 0x00FEu)) {
    code -= 0x20u;
  } else if (code >= 0x0101u && code <= 0x017Eu && (code & 1u) != 0u) {
    code -= 1u;
  } else if (code == 0x00FFu) {
    code = 0x0178u;
  } else if (code >= 0x0430u && code <= 0x044Fu) {
    code -= 0x20u;
  } else if (code >= 0x0451u && code <= 0x045Fu) {
    code -= 0x50u;
  } else if (code == 0x0491u) {
    code = 0x0490u;  // ґ -> Ґ
  } else {
    return cp;
  }
  std::string out;
  bananarchy::kbd::encodeUtf8Codepoint(code, out);
  return out;
}

bool isUtf8LetterCp(const std::string& cp) {
  if (cp.empty()) return false;
  if (cp.size() == 1) {
    unsigned char c = static_cast<unsigned char>(cp[0]);
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
  }
  return !cp.empty();
}

bool shouldCapitalizeNext(
    const std::string& text, int inputMode, int key,
    bool latinFallback = false,
    const bananarchy::kbd::NeoKbdLayout* activeLayout = nullptr) {
  if (key < '2' || key > '9') return false;
  ensureKbdLoaded();
  const auto* layout =
      latinFallback ? &bananarchy::kbd::kLayouts[0]
                    : (activeLayout ? activeLayout : gKbdCfg.currentLayout());
  if (!layout->isCased) return false;
  if (inputMode == NEO_INPUT_ABC_UPPER) return true;
  if (inputMode != NEO_INPUT_ABC_TITLE) return false;
  if (text.empty()) return true;
  for (size_t i = text.size(); i > 0; --i) {
    char prev = text[i - 1];
    if (prev == ' ' || prev == '\n' || prev == '\t' || prev == '-' ||
        prev == '.' || prev == '_' || prev == '/') {
      return true;
    }
    return false;
  }
  return true;
}

}  // namespace

namespace bananarchy {

void NeoWindow::bindAsActiveContext() {
  NeoContext* ctx = ensureCtx();
  ctx->w = this;
  if (ctx->appName.empty() && dpy && win != None) {
    XClassHint ch{};
    if (XGetClassHint(dpy, win, &ch)) {
      if (ch.res_name && ch.res_name[0]) {
        ctx->appName = ch.res_name;
      }
      if (ch.res_name) XFree(ch.res_name);
      if (ch.res_class) XFree(ch.res_class);
    }
  }
}

}  // namespace bananarchy

// ---------------------------------------------------------------------------
// Extern "C" FFI Implementation
// ---------------------------------------------------------------------------

extern "C" {

int neoui_init(const char* app_name, int preload_mode) {
  std::string name = (app_name && app_name[0]) ? app_name : "neoui";
  std::string resName = name;
  for (char& c : resName) {
    if (std::isalnum(static_cast<unsigned char>(c))) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    } else {
      c = '_';
    }
  }
  return neoui_init_ex(resName.c_str(), resName.c_str(), name.c_str(),
                       name.c_str(), NEO_WIN_X, NEO_WIN_Y, NEO_WIN_W,
                       NEO_WIN_H, 1, preload_mode);
}

int neoui_init_ex(const char* app_name, const char* res_name,
                  const char* res_class, const char* win_title,
                  int x, int y, int w, int h,
                  int override_redirect, int preload_mode) {
  NeoContext* ctx = ensureCtx();
  ctx->w = &ctx->ownedWin;
  ctx->appName = (app_name && app_name[0]) ? app_name : "neoui";

  if (!ctx->ownedWin.create(res_name, res_class, win_title, x, y, w, h,
                            override_redirect != 0)) {
    return 0;
  }

  if (ctx->fifoFd >= 0) {
    ::close(ctx->fifoFd);
    ctx->fifoFd = -1;
  }
  std::string fifoPath = "/tmp/dwm_plugin_" + ctx->appName + ".fifo";
  ::mkfifo(fifoPath.c_str(), 0666);
  ::chmod(fifoPath.c_str(), 0666);
  ctx->fifoFd = ::open(fifoPath.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);

  if (! preload_mode) {
    neoui_show();
  } else {
    ctx->visible = false;
  }
  return 1;
}

int neoui_shutdown(void) {
  if (!gCtx) return 1;
  if (gCtx->visible) {
    neoui_hide();
  }
  if (gCtx->fifoFd >= 0) {
    ::close(gCtx->fifoFd);
    gCtx->fifoFd = -1;
  }
  if (!gCtx->appName.empty()) {
    std::string fifoPath = "/tmp/dwm_plugin_" + gCtx->appName + ".fifo";
    ::unlink(fifoPath.c_str());
  }
  gCtx->ownedWin.destroy();
  delete gCtx;
  gCtx = nullptr;
  return 1;
}

int neoui_show(void) {
  NeoContext* ctx = ensureCtx();
  if (!ctx->w || !ctx->w->dpy || ctx->w->win == None) return 0;
  XMapRaised(ctx->w->dpy, ctx->w->win);
  XRaiseWindow(ctx->w->dpy, ctx->w->win);
  neoui_raise_and_grab();
  ctx->visible = true;
  ctx->startupIgnoreUntilMs = bananarchy::monotonicMs() + 180;
  ctx->initialSoftkeysReleased =
      (bananarchy::querySoftkeysMask(ctx->w->dpy) == 0);
  ctx->softkeyPending = 0;
  XFlush(ctx->w->dpy);
  return 1;
}

int neoui_hide(void) {
  NeoContext* ctx = ensureCtx();
  if (!ctx->w || !ctx->w->dpy || ctx->w->win == None) return 0;
  if (ctx->visible) {
    bananarchy::writeSoftkeySuppressFile(bananarchy::monotonicMs() + 450);
  }
  neoui_ungrab();
  XUnmapWindow(ctx->w->dpy, ctx->w->win);
  ctx->visible = false;
  ctx->softkeyPending = 0;
  XSync(ctx->w->dpy, True);
  return 1;
}

int neoui_is_visible(void) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy) return 0;
  return gCtx->visible ? 1 : 0;
}

int neoui_raise_and_grab(void) {
  NeoContext* ctx = ensureCtx();
  if (!ctx->w || !ctx->w->dpy || ctx->w->win == None) return 0;
  if (bananarchy::isExternalOverlayOrLockActive(ctx->appName)) {
    XUngrabKeyboard(ctx->w->dpy, CurrentTime);
    XFlush(ctx->w->dpy);
    ctx->grabYielded = true;
    return 0;
  }
  XRaiseWindow(ctx->w->dpy, ctx->w->win);
  XSetInputFocus(ctx->w->dpy, ctx->w->win, RevertToPointerRoot, CurrentTime);
  bool grabbed = false;
  for (int i = 0; i < 8; ++i) {
    if (XGrabKeyboard(ctx->w->dpy, ctx->w->win, True, GrabModeAsync,
                      GrabModeAsync, CurrentTime) == GrabSuccess) {
      grabbed = true;
      break;
    }
    ::usleep(12000);
  }
  ctx->grabYielded = !grabbed;
  XFlush(ctx->w->dpy);
  return grabbed ? 1 : 0;
}

int neoui_ungrab(void) {
  NeoContext* ctx = ensureCtx();
  if (!ctx->w || !ctx->w->dpy) return 0;
  XUngrabKeyboard(ctx->w->dpy, CurrentTime);
  XSetInputFocus(ctx->w->dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
  ctx->grabYielded = true;
  XFlush(ctx->w->dpy);
  return 1;
}

int neoui_width(void) {
  if (!gCtx || !gCtx->w) return NEO_WIN_W;
  return gCtx->w->width;
}

int neoui_height(void) {
  if (!gCtx || !gCtx->w) return NEO_WIN_H;
  return gCtx->w->height;
}

int neoui_begin_frame(void) {
  NeoContext* ctx = ensureCtx();
  if (!ctx->w || !ctx->w->dpy) return 0;
  ctx->w->checkReloadTheme();
  neoui_reset_clip();
  ctx->w->clearBg();
  return 1;
}

int neoui_end_frame(void) {
  NeoContext* ctx = ensureCtx();
  if (!ctx->w || !ctx->w->dpy) return 0;
  neoui_reset_clip();
  if (!ctx->toastMsg.empty() && bananarchy::monotonicMs() < ctx->toastUntilMs) {
    ctx->w->drawToast(ctx->toastMsg);
  }
  ctx->w->present();
  return 1;
}

int neoui_flush(void) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy) return 0;
  XFlush(gCtx->w->dpy);
  return 1;
}

// ---------------------------------------------------------------------------
// 2. Theme & Color Resolution
// ---------------------------------------------------------------------------

int neoui_reload_theme(void) {
  NeoContext* ctx = ensureCtx();
  if (!ctx->w || !ctx->w->dpy) return 0;
  ctx->w->reloadTheme();
  return 1;
}

int neoui_check_reload_theme(void) {
  NeoContext* ctx = ensureCtx();
  if (!ctx->w || !ctx->w->dpy) return 0;
  return ctx->w->checkReloadTheme() ? 1 : 0;
}

int neoui_apply_theme_file(const char* xth_path) {
  if (!xth_path || !xth_path[0]) return 0;
  bananarchy::ThemeSpec spec;
  if (!spec.loadFromFile(xth_path)) return 0;
  std::string xres = spec.serializeXresources();
  if (!spec.saveToFile(bananarchy::getXresourcesPath())) return 0;
  Display* dpy = (gCtx && gCtx->w && gCtx->w->dpy) ? gCtx->w->dpy
                                                   : XOpenDisplay(nullptr);
  if (dpy) {
    Window root = DefaultRootWindow(dpy);
    XChangeProperty(dpy, root, XA_RESOURCE_MANAGER, XA_STRING, 8,
                    PropModeReplace,
                    reinterpret_cast<const unsigned char*>(xres.data()),
                    static_cast<int>(xres.size()));
    XFlush(dpy);
    if (!gCtx || !gCtx->w || gCtx->w->dpy != dpy) {
      XCloseDisplay(dpy);
    }
  }
  if (gCtx && gCtx->w && gCtx->w->dpy) {
    gCtx->w->reloadTheme();
  }
  neoui_broadcast_theme_reload("");
  return 1;
}

static const char* const kAllBananarchyPlugins[] = {
  "dmenu", "locker", "xdrawer", "dialer", "calllog", "callscreen", "contacts",
  "sms", "files", "camera", "themes", "modem", "networks", "ringtones",
  "wallpapers", "music", "sip", "email", "irc", "tox", "smallweb", "webarchy",
  "gps", "passcode", "engmenu", "privacy", "quagr", "alarm", "calendar", "qr",
  "bauth", "rpn", "yab", "locale", "kbd", "blackbox"
};

int neoui_broadcast_theme_reload(const char* skip_plugin) {
  std::string skip = (skip_plugin && skip_plugin[0]) ? skip_plugin : "";
  for (const char* p : kAllBananarchyPlugins) {
    if (skip == p) continue;
    bananarchy::sendPluginFifoMsg(p, "RELOAD_THEME");
  }
  (void)std::system("/usr/bin/bananarchy-sync-dunst-theme >/dev/null 2>&1 &");
  return 1;
}

int neoui_broadcast_locale_reload(const char* skip_plugin) {
  std::string skip = (skip_plugin && skip_plugin[0]) ? skip_plugin : "";
  for (const char* p : kAllBananarchyPlugins) {
    if (skip == p) continue;
    bananarchy::sendPluginFifoMsg(p, "RELOAD_LOCALE");
  }
  Display* dpy = (gCtx && gCtx->w && gCtx->w->dpy) ? gCtx->w->dpy
                                                   : XOpenDisplay(nullptr);
  if (dpy) {
    const char* loc = neoui_i18n_locale();
    Atom locAtom = XInternAtom(dpy, "BANANARCHY_LOCALE", False);
    XChangeProperty(dpy, DefaultRootWindow(dpy), locAtom, XA_STRING, 8,
                    PropModeReplace,
                    reinterpret_cast<const unsigned char*>(loc),
                    static_cast<int>(std::strlen(loc)));
    XFlush(dpy);
    if (!gCtx || !gCtx->w || gCtx->w->dpy != dpy) {
      XCloseDisplay(dpy);
    }
  }
  (void)std::system("/usr/bin/bananarchy-sync-dunst-theme >/dev/null 2>&1 &");
  return 1;
}

int neoui_broadcast_kbd_reload(const char* skip_plugin) {
  std::string skip = (skip_plugin && skip_plugin[0]) ? skip_plugin : "";
  for (const char* p : kAllBananarchyPlugins) {
    if (skip == p) continue;
    bananarchy::sendPluginFifoMsg(p, "RELOAD_KBD");
  }
  return 1;
}

const char* neoui_theme_name(void) {
  NeoContext* ctx = ensureCtx();
  if (ctx->w && ctx->w->dpy) {
    ctx->retThemeNameBuf = ctx->w->theme.spec.name;
  } else {
    ctx->retThemeNameBuf = bananarchy::loadThemeSpec().name;
  }
  return ctx->retThemeNameBuf.c_str();
}

const char* neoui_font_face(void) {
  NeoContext* ctx = ensureCtx();
  if (ctx->w && ctx->w->dpy) {
    ctx->retFontFaceBuf = ctx->w->theme.spec.fontFace;
  } else {
    ctx->retFontFaceBuf = bananarchy::loadThemeSpec().fontFace;
  }
  return ctx->retFontFaceBuf.c_str();
}

const char* neoui_icon_font_face(void) {
  NeoContext* ctx = ensureCtx();
  if (ctx->w && ctx->w->dpy) {
    ctx->retIconFontFaceBuf = ctx->w->theme.spec.iconFontFace;
  } else {
    ctx->retIconFontFaceBuf = bananarchy::loadThemeSpec().iconFontFace;
  }
  return ctx->retIconFontFaceBuf.c_str();
}

int neoui_base_font_size(void) {
  if (gCtx && gCtx->w && gCtx->w->dpy) {
    return gCtx->w->theme.spec.sizeMain();
  }
  return bananarchy::loadThemeSpec().sizeMain();
}

int neoui_font_size(int font_role) {
  const bananarchy::ThemeSpec spec =
      (gCtx && gCtx->w && gCtx->w->dpy) ? gCtx->w->theme.spec
                                        : bananarchy::loadThemeSpec();
  switch (font_role) {
    case NEO_FONT_SMALL: return spec.sizeSmall();
    case NEO_FONT_MAIN: return spec.sizeMain();
    case NEO_FONT_ICON: return spec.sizeIcon();
    case NEO_FONT_LARGE: return spec.sizeLarge();
    default: return spec.sizeMain();
  }
}

uint32_t neoui_color(int color_id) {
  if (gCtx && gCtx->w && gCtx->w->dpy) {
    return gCtx->w->theme.spec.colorById(color_id);
  }
  return bananarchy::loadThemeSpec().colorById(color_id);
}

uint32_t neoui_adjust_rgb(uint32_t rgb, int delta) {
  return bananarchy::adjustRgb(rgb, delta);
}

uint32_t neoui_blend_rgb(uint32_t c1, uint32_t c2, int weight2_pct) {
  return bananarchy::blendRgb(c1, c2, weight2_pct);
}

uint32_t neoui_parse_hex_rgb(const char* hex_str, uint32_t fallback_rgb) {
  if (!hex_str || !hex_str[0]) return fallback_rgb;
  uint32_t v = fallback_rgb;
  if (bananarchy::parseHexRgb(hex_str, &v)) return v;
  return fallback_rgb;
}

const char* neoui_format_hex_rgb(uint32_t rgb) {
  NeoContext* ctx = ensureCtx();
  ctx->retHexBuf = bananarchy::formatHexRgb(rgb);
  return ctx->retHexBuf.c_str();
}

const char* neoui_icon(const char* icon_name) {
  if (!icon_name || !icon_name[0]) return "";
  struct IconPair {
    const char* key;
    const char* utf8;
  };
  static const IconPair kIcons[] = {
    {"phone", "\xef\x82\x95"},
    {"phonelog", "\xef\x82\x98"},
    {"user", "\xef\x80\x87"},
    {"book", "\xef\x83\x80"},
    {"contacts", "\xef\x83\x80"},
    {"clock", "\xef\x80\x97"},
    {"outcall", "\xef\x85\xb8"},
    {"incall", "\xef\x85\xb5"},
    {"missedcall", "\xef\x81\xb1"},
    {"warning", "\xef\x81\xb1"},
    {"backspace", "\xef\x86\x90"},
    {"search", "\xef\x80\x82"},
    {"plus", "\xef\x81\xa7"},
    {"add", "\xef\x81\xa7"},
    {"edit", "\xef\x81\x84"},
    {"trash", "\xef\x87\xb8"},
    {"delete", "\xef\x87\xb8"},
    {"sms", "\xef\x83\xa0"},
    {"mail", "\xef\x83\xa0"},
    {"list", "\xef\x80\xba"},
    {"check", "\xef\x80\x8c"},
    {"ok", "\xef\x80\x8c"},
    {"folder", "\xef\x81\xbb"},
    {"folder_open", "\xef\x81\xbc"},
    {"file", "\xef\x80\x96"},
    {"file_text", "\xef\x85\x9c"},
    {"image", "\xef\x80\xbe"},
    {"music", "\xef\x80\x81"},
    {"audio", "\xef\x80\x81"},
    {"term", "\xef\x84\xa0"},
    {"terminal", "\xef\x84\xa0"},
    {"camera", "\xef\x80\xb0"},
    {"flash", "\xef\x83\xa7"},
    {"bolt", "\xef\x83\xa7"},
    {"send", "\xef\x87\x98"},
    {"copy", "\xef\x83\x85"},
    {"info", "\xef\x81\x9a"},
    {"refresh", "\xef\x80\xa1"},
    {"sort", "\xef\x83\x9c"},
    {"eye", "\xef\x81\xae"},
    {"palette", "\xef\x87\xbc"},
    {"theme", "\xef\x87\xbc"},
    {"speaker", "\xef\x80\xa8"},
    {"earpiece", "\xef\x8a\xa0"},
    {"sound_on", "\xf3\xb0\x8e\x88"},
    {"sound_off", "\xef\x91\xa6"},
    {"mute", "\xef\x91\xa6"},
    {"mic_on", "\xf3\xb0\x8d\xac"},
    {"mic_off", "\xf3\xb0\x8d\xad"},
    {"record", "\xef\x84\x91"},
    {"lock", "\xef\x80\xa3"},
    {"unlock", "\xef\x82\x9c"},
    {"signal", "\xef\x80\x92"},
    {"wifi", "\xef\x87\xab"},
    {"bluetooth", "\xef\x8a\x94"},
    {"globe", "\xef\x82\xac"},
    {"network", "\xef\x82\xac"},
    {"sliders", "\xef\x87\x9e"},
    {"settings", "\xef\x87\x9e"},
    {"toggle_on", "\xef\x88\x85"},
    {"toggle_off", "\xef\x88\x84"},
    {"key", "\xef\x82\x84"},
    {"sim", "\xf3\xb0\x99\x95"},
    {"bell", "\xef\x83\xb3"},
    {"alarm", "\xef\x83\xb3"},
    {"calendar", "\xef\x81\xb3"},
    {"bell_slash", "\xef\x87\xb6"},
    {"ban", "\xef\x81\x9e"},
    {"shield", "\xef\x84\xb2"},
    {"gamepad", "\xef\x84\x9b"},
    {"flashlight", "\xf3\xb0\x89\x84"},
    {"brightness", "\xf3\xb0\x83\x9d"},
    {"keyboard", "\xef\x84\x9c"},
    // Telephony & messaging aliases
    {"hangup", "\xf3\xb0\x8f\xb2"},
    {"reply", "\xef\x84\x92"},
    {"in_call", "\xef\x85\xb5"},
    {"out_call", "\xef\x85\xb8"},
    {"missed_call", "\xef\x81\xb1"},
    {"ussd", "\xef\x8a\x92"},
    {"voicemail", "\xf3\xb0\x95\xbd"},
    // Connectivity & hardware aliases
    {"hotspot", "\xf3\xb0\x96\xa9"},
    {"usb", "\xef\x8a\x87"},
    {"torch", "\xf3\xb0\x89\x84"},
    {"sun", "\xf3\xb0\x83\x9d"},
    {"mic", "\xf3\xb0\x8d\xac"},
    {"vibrate", "\xf3\xb0\x95\xa6"},
    {"silent", "\xef\x87\xb6"},
    {"dnd", "\xef\x81\x96"},
    {"battery", "\xef\x89\x80"},
    // Files, editor & UI actions
    {"close", "\xef\x80\x8d"},
    {"exit", "\xef\x82\x8b"},
    {"quit", "\xef\x82\x8b"},
    {"power", "\xef\x80\x91"},
    {"star", "\xef\x80\x85"},
    {"save", "\xef\x83\x87"},
    {"play", "\xef\x81\x8b"},
    {"run", "\xef\x81\x8b"},
    {"undo", "\xef\x83\xa2"},
    {"code", "\xef\x84\xa1"},
    {"indent", "\xef\x80\xbc"},
    {"dedent", "\xef\x80\xbb"},
    {"outdent", "\xef\x80\xbb"},
    {"up", "\xef\x81\xa2"},
    {"down", "\xef\x81\xa3"},
    {"left", "\xef\x81\xa0"},
    {"right", "\xef\x81\xa1"},
  };
  for (const auto& item : kIcons) {
    if (strcasecmp(icon_name, item.key) == 0) {
      return item.utf8;
    }
  }
  return icon_name;
}

// ---------------------------------------------------------------------------
// 3. Drawing Primitives & Text Rendering
// ---------------------------------------------------------------------------

int neoui_clear(uint32_t rgb) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy) return 0;
  XSetForeground(gCtx->w->dpy, gCtx->w->gc, rgb);
  XFillRectangle(gCtx->w->dpy, gCtx->w->pix, gCtx->w->gc, 0, 0,
                 gCtx->w->width, gCtx->w->height);
  return 1;
}

int neoui_fill_rect(int x, int y, int w, int h, uint32_t rgb) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || w <= 0 || h <= 0) return 0;
  XSetForeground(gCtx->w->dpy, gCtx->w->gc, rgb);
  XFillRectangle(gCtx->w->dpy, gCtx->w->pix, gCtx->w->gc, x, y, w, h);
  return 1;
}

int neoui_draw_rect(int x, int y, int w, int h, uint32_t rgb) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || w <= 1 || h <= 1) return 0;
  XSetForeground(gCtx->w->dpy, gCtx->w->gc, rgb);
  XDrawRectangle(gCtx->w->dpy, gCtx->w->pix, gCtx->w->gc, x, y, w - 1, h - 1);
  return 1;
}

int neoui_draw_line(int x1, int y1, int x2, int y2, uint32_t rgb) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy) return 0;
  XSetForeground(gCtx->w->dpy, gCtx->w->gc, rgb);
  XDrawLine(gCtx->w->dpy, gCtx->w->pix, gCtx->w->gc, x1, y1, x2, y2);
  return 1;
}

int neoui_set_clip(int x, int y, int w, int h) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || w <= 0 || h <= 0) return 0;
  XRectangle r{};
  r.x = static_cast<short>(x);
  r.y = static_cast<short>(y);
  r.width = static_cast<unsigned short>(w);
  r.height = static_cast<unsigned short>(h);
  XSetClipRectangles(gCtx->w->dpy, gCtx->w->gc, 0, 0, &r, 1, YXBanded);
  XftDrawSetClipRectangles(gCtx->w->xftDraw, 0, 0, &r, 1);
  return 1;
}

int neoui_reset_clip(void) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy) return 0;
  XSetClipMask(gCtx->w->dpy, gCtx->w->gc, None);
  XftDrawSetClip(gCtx->w->xftDraw, nullptr);
  return 1;
}

int neoui_draw_text(int font_role, int color_role, int x, int y, int h,
                    const char* text, int max_w) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || !text || !text[0]) return 0;
  PangoLayout* layout = gCtx->w->theme.layoutByRole(font_role);
  XftColor* col = gCtx->w->theme.colorByRole(color_role);
  bananarchy::neoDrawPango(gCtx->w->xftDraw, layout, col, x, y, h, text, max_w);
  return 1;
}

int neoui_draw_text_centered(int font_role, int color_role, int x, int y,
                             int w, int h, const char* text) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || !text || !text[0]) return 0;
  PangoLayout* layout = gCtx->w->theme.layoutByRole(font_role);
  XftColor* col = gCtx->w->theme.colorByRole(color_role);
  bananarchy::neoDrawPango(gCtx->w->xftDraw, layout, col, x, y, h, text, w, 1);
  return 1;
}

int neoui_draw_text_right(int font_role, int color_role, int right_x, int y,
                          int h, const char* text, int max_w) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || !text || !text[0]) return 0;
  PangoLayout* layout = gCtx->w->theme.layoutByRole(font_role);
  XftColor* col = gCtx->w->theme.colorByRole(color_role);
  if (max_w > 0) {
    bananarchy::neoDrawPango(gCtx->w->xftDraw, layout, col, right_x - max_w, y,
                             h, text, max_w, 2);
  } else {
    int tw = bananarchy::neoPangoWidth(layout, text);
    bananarchy::neoDrawPango(gCtx->w->xftDraw, layout, col, right_x - tw, y, h,
                             text, -1, 0);
  }
  return 1;
}

int neoui_draw_text_wrapped(int font_role, int color_role, int x, int y,
                            int w, int h, const char* text, int scroll_line) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || !text || w <= 0 || h <= 0) return 0;
  PangoLayout* layout = gCtx->w->theme.layoutByRole(font_role);
  XftColor* col = gCtx->w->theme.colorByRole(color_role);
  if (!layout || !col) return 0;

  bool isRtl = (neoui_i18n_is_rtl() != 0) || (neoui_text_is_rtl(text) != 0);
  pango_layout_set_auto_dir(layout, TRUE);
  pango_layout_set_width(layout, w * PANGO_SCALE);
  pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_alignment(layout, isRtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
  pango_layout_set_text(layout, text, static_cast<int>(std::strlen(text)));

  int lineCount = pango_layout_get_line_count(layout);
  int startLine = std::clamp(scroll_line, 0, std::max(0, lineCount - 1));
  int curY = y;
  int maxY = y + h;
  for (int li = startLine; li < lineCount; ++li) {
    PangoLayoutLine* pl = pango_layout_get_line_readonly(layout, li);
    if (!pl) continue;
    PangoRectangle ink{}, logical{};
    pango_layout_line_get_pixel_extents(pl, &ink, &logical);
    int lineH = std::max(16, logical.height + 2);
    if (curY + lineH > maxY) break;
    int lineX = isRtl ? (x + std::max(0, w - logical.width)) : x;
    pango_xft_render_layout_line(gCtx->w->xftDraw, col, pl, lineX * PANGO_SCALE,
                                 (curY - logical.y) * PANGO_SCALE);
    curY += lineH;
  }
  pango_layout_set_width(layout, -1);
  pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
  return lineCount;
}

int neoui_text_width(int font_role, const char* text) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || !text || !text[0]) return 0;
  PangoLayout* layout = gCtx->w->theme.layoutByRole(font_role);
  return bananarchy::neoPangoWidth(layout, text);
}

const char* neoui_tail_fit_text(int font_role, const char* text, int max_w) {
  NeoContext* ctx = ensureCtx();
  if (!text) {
    ctx->retTailBuf.clear();
    return ctx->retTailBuf.c_str();
  }
  if (!ctx->w || !ctx->w->dpy) {
    ctx->retTailBuf = text;
    return ctx->retTailBuf.c_str();
  }
  PangoLayout* layout = ctx->w->theme.layoutByRole(font_role);
  ctx->retTailBuf = bananarchy::tailFitPangoText(layout, text, max_w);
  return ctx->retTailBuf.c_str();
}

int neoui_draw_image_file(const char* path, int x, int y, int w, int h,
                          int scale_mode) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || !path || !path[0] ||
      w <= 0 || h <= 0) {
    return 0;
  }
  if (gCtx->cachedImgPath != path || gCtx->cachedImgRgb.empty()) {
    gCtx->cachedImgRgb.clear();
    gCtx->cachedImgW = 0;
    gCtx->cachedImgH = 0;
    if (!bananarchy::loadImageRgb24(path, &gCtx->cachedImgRgb,
                                    &gCtx->cachedImgW, &gCtx->cachedImgH)) {
      return 0;
    }
    gCtx->cachedImgPath = path;
  }

  std::vector<uint32_t> canvas(static_cast<size_t>(w) * h);
  bananarchy::scaleRgb24ToBgrxCanvas(
      gCtx->cachedImgRgb.data(), gCtx->cachedImgW, gCtx->cachedImgH,
      canvas.data(), w, h, gCtx->w->theme.spec.bgMain, scale_mode);

  XImage* ximg = XCreateImage(
      gCtx->w->dpy, gCtx->w->visual,
      DefaultDepth(gCtx->w->dpy, gCtx->w->screen), ZPixmap, 0,
      reinterpret_cast<char*>(canvas.data()), w, h, 32, w * 4);
  if (!ximg) return 0;
  XPutImage(gCtx->w->dpy, gCtx->w->pix, gCtx->w->gc, ximg, 0, 0, x, y, w, h);
  ximg->data = nullptr;
  XDestroyImage(ximg);
  return 1;
}

// ---------------------------------------------------------------------------
// 4. Standardized OS Shell UI Components (Widgets)
// ---------------------------------------------------------------------------

int neoui_draw_header(const char* icon_str, int icon_color_role,
                      const char* title, const char* right_badge) {
  return neoui_draw_header_ex(NEO_HEADER_H, icon_str, icon_color_role, title,
                              NEO_TEXT_WHITE, right_badge, NEO_TEXT_YELLOW);
}

int neoui_draw_header_ex(int h, const char* icon_str, int icon_color_role,
                         const char* title, int title_color_role,
                         const char* right_badge, int right_color_role) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || h <= 0) return 0;
  int winW = gCtx->w->width;
  bool rtl = (neoui_i18n_is_rtl() != 0);
  neoui_fill_rect(0, 0, winW, h, gCtx->w->theme.spec.bgHeader);
  neoui_fill_rect(0, h - 1, winW, 1, gCtx->w->theme.spec.border);

  if (rtl) {
    int rightPad = 8;
    if (icon_str && icon_str[0]) {
      const char* resolved = neoui_icon(icon_str);
      int iw = std::max(14, neoui_text_width(NEO_FONT_ICON, resolved));
      neoui_draw_text(NEO_FONT_ICON, icon_color_role, winW - iw - 8, 0, h - 1,
                      resolved, -1);
      rightPad = 30;
    }
    int leftEdge = 6;
    if (right_badge && right_badge[0]) {
      int rw = neoui_text_width(NEO_FONT_SMALL, right_badge);
      neoui_draw_text(NEO_FONT_SMALL, right_color_role, 6, 0, h - 1,
                      right_badge, rw + 4);
      leftEdge = rw + 14;
    }
    if (title && title[0]) {
      int availW = std::max(20, winW - rightPad - leftEdge);
      bananarchy::neoDrawPango(gCtx->w->xftDraw, gCtx->w->theme.layoutMain,
                               gCtx->w->theme.colorByRole(title_color_role),
                               leftEdge, 0, h - 1, title, availW, 2);
    }
    return 1;
  }

  int titleX = 8;
  if (icon_str && icon_str[0]) {
    const char* resolved = neoui_icon(icon_str);
    neoui_draw_text(NEO_FONT_ICON, icon_color_role, 8, 0, h - 1, resolved, -1);
    titleX = 30;
  }

  int rightW = 0;
  if (right_badge && right_badge[0]) {
    rightW = neoui_text_width(NEO_FONT_SMALL, right_badge);
    neoui_draw_text(NEO_FONT_SMALL, right_color_role, winW - rightW - 6, 0,
                    h - 1, right_badge, rightW + 4);
    rightW += 10;
  }

  if (title && title[0]) {
    neoui_draw_text(NEO_FONT_MAIN, title_color_role, titleX, 0, h - 1, title,
                    std::max(20, winW - titleX - rightW - 6));
  }
  return 1;
}

int neoui_draw_tabs(const char* pipe_labels, int active_idx, int y, int h) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || h <= 0) return 0;
  std::vector<std::string> tabs = bananarchy::splitPipeList(pipe_labels);
  int count = static_cast<int>(tabs.size());
  if (count <= 0) return 0;

  int winW = gCtx->w->width;
  neoui_fill_rect(0, y, winW, h, gCtx->w->theme.spec.bgHeader);
  for (int i = 0; i < count; ++i) {
    int tx = (i * winW) / count;
    int tw = ((i + 1) * winW) / count - tx;
    bool active = (i == active_idx);
    if (active) {
      neoui_fill_rect(tx, y, tw, h - 1, gCtx->w->theme.spec.selBg);
      neoui_fill_rect(tx, y + h - 3, tw, 3, gCtx->w->theme.spec.accent);
    }
    neoui_draw_text_centered(NEO_FONT_SMALL,
                             active ? NEO_TEXT_WHITE : NEO_TEXT_MUTED, tx, y,
                             tw, h - 2, tabs[i].c_str());
  }
  neoui_fill_rect(0, y + h - 1, winW, 1, gCtx->w->theme.spec.border);
  return 1;
}

int neoui_draw_softkeys(const char* left_label, const char* center_label,
                        const char* right_label) {
  return neoui_draw_softkeys_ex(left_label, center_label, right_label,
                                NEO_TEXT_GREEN);
}

int neoui_draw_softkeys_ex(const char* left_label, const char* center_label,
                           const char* right_label, int center_color_role) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy) return 0;
  XftColor* cCol = gCtx->w->theme.colorByRole(center_color_role);
  gCtx->w->drawSoftbar(left_label ? left_label : "",
                       center_label ? center_label : "",
                       right_label ? right_label : "", cCol);
  return 1;
}

int neoui_draw_list_row(int row_index, int y, int h, int is_selected,
                        const char* icon_str, int icon_color_role,
                        const char* title, const char* subtitle,
                        const char* right_text) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || h <= 0) return 0;
  int winW = gCtx->w->width;
  const auto& spec = gCtx->w->theme.spec;
  bool rtl = (neoui_i18n_is_rtl() != 0);

  uint32_t bg = is_selected
                    ? spec.selBg
                    : ((row_index % 2 == 0) ? spec.bgAltEven : spec.bgAltOdd);
  neoui_fill_rect(0, y, winW, h, bg);
  if (is_selected) {
    neoui_fill_rect(rtl ? (winW - 4) : 0, y, 4, h, spec.accent);
  }

  if (rtl) {
    int rightPad = 8;
    if (icon_str && icon_str[0]) {
      const char* resolved = neoui_icon(icon_str);
      int iw = std::max(14, neoui_text_width(NEO_FONT_ICON, resolved));
      neoui_draw_text(NEO_FONT_ICON,
                      is_selected ? NEO_TEXT_YELLOW : icon_color_role,
                      winW - iw - 8, y, h, resolved, -1);
      rightPad = 30;
    }

    int leftEdge = 6;
    if (right_text && right_text[0]) {
      int rightW = neoui_text_width(NEO_FONT_SMALL, right_text);
      neoui_draw_text(NEO_FONT_SMALL,
                      is_selected ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED,
                      6, y, (subtitle && subtitle[0]) ? 20 : h,
                      right_text, rightW + 4);
      leftEdge = rightW + 14;
    }

    int textRightEdge = winW - rightPad;
    int availW = std::max(20, textRightEdge - leftEdge);
    if (subtitle && subtitle[0]) {
      int topH = std::max(18, (h * 55) / 100);
      int botH = std::max(14, h - topH);
      if (title && title[0]) {
        bananarchy::neoDrawPango(
            gCtx->w->xftDraw, gCtx->w->theme.layoutMain,
            gCtx->w->theme.colorByRole(is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT),
            leftEdge, y + 1, topH, title, availW, 2);
      }
      int subAvail = std::max(20, textRightEdge - 6);
      bananarchy::neoDrawPango(
          gCtx->w->xftDraw, gCtx->w->theme.layoutSmall,
          gCtx->w->theme.colorByRole(is_selected ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED),
          6, y + topH - 1, botH, subtitle, subAvail, 2);
    } else if (title && title[0]) {
      bananarchy::neoDrawPango(
          gCtx->w->xftDraw, gCtx->w->theme.layoutMain,
          gCtx->w->theme.colorByRole(is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT),
          leftEdge, y, h, title, availW, 2);
    }
    return 1;
  }

  int textX = 8;
  if (icon_str && icon_str[0]) {
    const char* resolved = neoui_icon(icon_str);
    neoui_draw_text(NEO_FONT_ICON,
                    is_selected ? NEO_TEXT_YELLOW : icon_color_role, 8, y, h,
                    resolved, -1);
    textX = 30;
  }

  int rightW = 0;
  if (right_text && right_text[0]) {
    rightW = neoui_text_width(NEO_FONT_SMALL, right_text);
    neoui_draw_text(NEO_FONT_SMALL,
                    is_selected ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED,
                    winW - rightW - 6, y, (subtitle && subtitle[0]) ? 20 : h,
                    right_text, rightW + 4);
    rightW += 8;
  }

  int availW = std::max(20, winW - textX - rightW - 6);
  if (subtitle && subtitle[0]) {
    int topH = std::max(18, (h * 55) / 100);
    int botH = std::max(14, h - topH);
    if (title && title[0]) {
      neoui_draw_text(NEO_FONT_MAIN,
                      is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT, textX,
                      y + 1, topH, title, availW);
    }
    neoui_draw_text(NEO_FONT_SMALL,
                    is_selected ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED, textX,
                    y + topH - 1, botH, subtitle, winW - textX - 6);
  } else if (title && title[0]) {
    neoui_draw_text(NEO_FONT_MAIN,
                    is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT, textX, y, h,
                    title, availW);
  }
  return 1;
}

int neoui_draw_slider_row(int row_index, int y, int h, int is_selected,
                          const char* icon_str, int icon_color_role,
                          const char* label, int pct, const char* value_text) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || h <= 0) return 0;
  int winW = gCtx->w->width;
  const auto& spec = gCtx->w->theme.spec;
  bool rtl = (neoui_i18n_is_rtl() != 0);

  uint32_t bg = is_selected
                    ? spec.selBg
                    : ((row_index % 2 == 0) ? spec.bgAltEven : spec.bgAltOdd);
  neoui_fill_rect(0, y, winW, h, bg);
  if (is_selected) {
    neoui_fill_rect(rtl ? (winW - 4) : 0, y, 4, h, spec.accent);
  }

  int clamped = std::clamp(pct, 0, 100);
  std::string vStr = (value_text && value_text[0]) ? value_text
                                                   : (std::to_string(clamped) + "%");
  int barW = 54;
  int barH = 8;
  int barY = y + (h - barH) / 2;

  if (rtl) {
    int rightPad = 8;
    if (icon_str && icon_str[0]) {
      const char* resolved = neoui_icon(icon_str);
      int iw = std::max(14, neoui_text_width(NEO_FONT_ICON, resolved));
      neoui_draw_text(NEO_FONT_ICON,
                      is_selected ? NEO_TEXT_YELLOW : icon_color_role,
                      winW - iw - 8, y, h, resolved, -1);
      rightPad = 28;
    }
    bananarchy::neoDrawPango(
        gCtx->w->xftDraw, gCtx->w->theme.layoutSmall,
        gCtx->w->theme.colorByRole(is_selected ? NEO_TEXT_YELLOW : NEO_TEXT_WHITE),
        6, y, h, vStr, 44, 0);
    int barX = 52;
    neoui_fill_rect(barX, barY, barW, barH, spec.bgInput);
    neoui_draw_rect(barX, barY, barW, barH, spec.border);
    int fillW = ((barW - 2) * clamped) / 100;
    if (fillW > 0) {
      neoui_fill_rect(barX + barW - 1 - fillW, barY + 1, fillW, barH - 2,
                      is_selected ? spec.accent : spec.success);
    }
    if (label && label[0]) {
      int availW = std::max(20, (winW - rightPad) - (barX + barW + 4));
      bananarchy::neoDrawPango(
          gCtx->w->xftDraw, gCtx->w->theme.layoutMain,
          gCtx->w->theme.colorByRole(is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT),
          barX + barW + 4, y, h, label, availW, 2);
    }
    return 1;
  }

  int textX = 8;
  if (icon_str && icon_str[0]) {
    const char* resolved = neoui_icon(icon_str);
    neoui_draw_text(NEO_FONT_ICON,
                    is_selected ? NEO_TEXT_YELLOW : icon_color_role, 8, y, h,
                    resolved, -1);
    textX = 28;
  }

  if (label && label[0]) {
    neoui_draw_text(NEO_FONT_MAIN,
                    is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT, textX, y, h,
                    label, 108);
  }

  int barX = 136;
  neoui_fill_rect(barX, barY, barW, barH, spec.bgInput);
  neoui_draw_rect(barX, barY, barW, barH, spec.border);

  int fillW = ((barW - 2) * clamped) / 100;
  if (fillW > 0) {
    neoui_fill_rect(barX + 1, barY + 1, fillW, barH - 2,
                    is_selected ? spec.accent : spec.success);
  }

  neoui_draw_text_right(NEO_FONT_SMALL,
                        is_selected ? NEO_TEXT_YELLOW : NEO_TEXT_WHITE,
                        winW - 6, y, h, vStr.c_str(), 44);
  return 1;
}

int neoui_draw_toggle_row(int row_index, int y, int h, int is_selected,
                          const char* icon_str, int icon_color_role,
                          const char* label, int is_on,
                          const char* state_text) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || h <= 0) return 0;
  int winW = gCtx->w->width;
  const auto& spec = gCtx->w->theme.spec;
  bool rtl = (neoui_i18n_is_rtl() != 0);

  uint32_t bg = is_selected
                    ? spec.selBg
                    : ((row_index % 2 == 0) ? spec.bgAltEven : spec.bgAltOdd);
  neoui_fill_rect(0, y, winW, h, bg);
  if (is_selected) {
    neoui_fill_rect(rtl ? (winW - 4) : 0, y, 4, h, spec.accent);
  }

  const char* tIcon = neoui_icon(is_on ? "toggle_on" : "toggle_off");
  std::string sTxt = (state_text && state_text[0])
                         ? state_text
                         : (is_on ? neoui_tr("ON") : neoui_tr("OFF"));

  if (rtl) {
    int rightPad = 8;
    if (icon_str && icon_str[0]) {
      const char* resolved = neoui_icon(icon_str);
      int iw = std::max(14, neoui_text_width(NEO_FONT_ICON, resolved));
      neoui_draw_text(NEO_FONT_ICON,
                      is_selected ? NEO_TEXT_YELLOW : icon_color_role,
                      winW - iw - 8, y, h, resolved, -1);
      rightPad = 30;
    }
    neoui_draw_text(NEO_FONT_ICON, is_on ? NEO_TEXT_GREEN : NEO_TEXT_MUTED,
                    8, y, h, tIcon, -1);
    int sw = neoui_text_width(NEO_FONT_SMALL, sTxt.c_str());
    int stateMax = std::min(46, sw + 4);
    bananarchy::neoDrawPango(
        gCtx->w->xftDraw, gCtx->w->theme.layoutSmall,
        gCtx->w->theme.colorByRole(is_on ? NEO_TEXT_GREEN : NEO_TEXT_MUTED),
        28, y, h, sTxt, stateMax, 0);
    if (label && label[0]) {
      int lx = 28 + stateMax + 4;
      int availW = std::max(20, winW - rightPad - lx);
      bananarchy::neoDrawPango(
          gCtx->w->xftDraw, gCtx->w->theme.layoutMain,
          gCtx->w->theme.colorByRole(is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT),
          lx, y, h, label, availW, 2);
    }
    return 1;
  }

  int textX = 8;
  if (icon_str && icon_str[0]) {
    const char* resolved = neoui_icon(icon_str);
    neoui_draw_text(NEO_FONT_ICON,
                    is_selected ? NEO_TEXT_YELLOW : icon_color_role, 8, y, h,
                    resolved, -1);
    textX = 30;
  }

  if (label && label[0]) {
    neoui_draw_text(NEO_FONT_MAIN,
                    is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT, textX, y, h,
                    label, 136);
  }

  neoui_draw_text(NEO_FONT_ICON, is_on ? NEO_TEXT_GREEN : NEO_TEXT_MUTED,
                  winW - 24, y, h, tIcon, -1);

  neoui_draw_text_right(NEO_FONT_SMALL,
                        is_on ? NEO_TEXT_GREEN : NEO_TEXT_MUTED, winW - 28, y,
                        h, sTxt.c_str(), 46);
  return 1;
}

int neoui_draw_button(int x, int y, int w, int h, int is_selected,
                      int is_danger, const char* icon_str, const char* label) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || w <= 0 || h <= 0) return 0;
  const auto& spec = gCtx->w->theme.spec;

  uint32_t bg = is_selected ? (is_danger ? spec.dangerBg : spec.selBg)
                            : spec.bgButton;
  uint32_t bdr = is_selected ? (is_danger ? spec.danger : spec.accent)
                             : spec.border;
  neoui_fill_rect(x, y, w, h, bg);
  neoui_draw_rect(x, y, w, h, bdr);

  std::string lbl = (label && label[0]) ? label : "";
  bool rtl = (neoui_i18n_is_rtl() != 0);
  if (icon_str && icon_str[0]) {
    const char* resolved = neoui_icon(icon_str);
    int iw = neoui_text_width(NEO_FONT_ICON, resolved);
    int lw = lbl.empty() ? 0 : neoui_text_width(NEO_FONT_MAIN, lbl.c_str());
    int totalW = iw + (lw > 0 ? (6 + lw) : 0);
    int startX = x + std::max(4, (w - totalW) / 2);
    if (rtl && !lbl.empty()) {
      int availLw = std::min(lw, std::max(10, w - iw - 14));
      int lx = x + std::max(4, (w - (availLw + 6 + iw)) / 2);
      neoui_draw_text(NEO_FONT_MAIN,
                      is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT, lx, y, h,
                      lbl.c_str(), availLw);
      neoui_draw_text(NEO_FONT_ICON,
                      is_selected ? NEO_TEXT_YELLOW
                                  : (is_danger ? NEO_TEXT_RED : NEO_TEXT_GREEN),
                      lx + availLw + 6, y, h, resolved, -1);
    } else {
      neoui_draw_text(NEO_FONT_ICON,
                      is_selected ? NEO_TEXT_YELLOW
                                  : (is_danger ? NEO_TEXT_RED : NEO_TEXT_GREEN),
                      startX, y, h, resolved, -1);
      if (!lbl.empty()) {
        neoui_draw_text(NEO_FONT_MAIN,
                        is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT,
                        startX + iw + 6, y, h, lbl.c_str(),
                        std::max(10, x + w - (startX + iw + 10)));
      }
    }
  } else if (!lbl.empty()) {
    neoui_draw_text_centered(NEO_FONT_MAIN,
                             is_selected ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT, x,
                             y, w, h, lbl.c_str());
  }
  return 1;
}

int neoui_draw_input_box(int x, int y, int w, int h, int is_focused,
                         const char* label, const char* value,
                         const char* placeholder, int password_mask) {
  std::string val = (value && value[0]) ? value : "";
  int cursorByte = static_cast<int>(val.size());
  if (is_focused && gCtx &&
      (value == gCtx->inputText.c_str() || val == gCtx->inputText)) {
    cursorByte = static_cast<int>(
        bananarchy::clampUtf8Cursor(val, gCtx->inputCursor));
  }
  return neoui_draw_input_box_ex(x, y, w, h, is_focused, label, value,
                                 placeholder, password_mask, cursorByte);
}

int neoui_draw_input_box_ex(int x, int y, int w, int h, int is_focused,
                            const char* label, const char* value,
                            const char* placeholder, int password_mask,
                            int cursor_byte) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || w <= 0 || h <= 0) return 0;
  w = std::min(w, neoui_width() - x);
  if (w < 16) return 0;
  if (is_focused) bananarchy::editingFrame() = true;
  const auto& spec = gCtx->w->theme.spec;

  int boxY = y;
  int boxH = h;
  if (label && label[0]) {
    neoui_draw_text(NEO_FONT_SMALL,
                    is_focused ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED, x, y, 16,
                    label, w);
    boxY += 17;
    boxH = std::max(22, h - 17);
  }

  neoui_fill_rect(x, boxY, w, boxH,
                  is_focused ? spec.bgInputFocus : spec.bgInput);
  neoui_draw_rect(x, boxY, w, boxH, is_focused ? spec.accent : spec.border);

  std::string val = (value && value[0]) ? value : "";
  size_t clampedCur = bananarchy::clampUtf8Cursor(
      val, cursor_byte < 0 ? val.size() : static_cast<size_t>(cursor_byte));
  bool composingHere =
      (is_focused && !password_mask && gCtx->pinyinComposing &&
       !gCtx->pinyinBuf.empty() &&
       (value == gCtx->inputText.c_str() || val == gCtx->inputText));

  if (val.empty() && !composingHere) {
    if (placeholder && placeholder[0]) {
      neoui_draw_text(NEO_FONT_MAIN, NEO_TEXT_MUTED, x + 6, boxY, boxH,
                      placeholder, w - 12);
    }
    if (is_focused) {
      bool phRtl = (neoui_i18n_is_rtl() != 0);
      int cx = phRtl ? (x + w - 7) : (x + 5);
      int ch = std::max(12, std::min(boxH - 8, 18));
      int cy = boxY + (boxH - ch) / 2;
      neoui_fill_rect(cx, cy, 2, ch, spec.accent);
    }
    return 1;
  }

  std::string disp;
  size_t dispCursor = 0;
  if (password_mask) {
    size_t totalCp = 0;
    size_t curCp = 0;
    for (size_t i = 0; i < val.size(); ++i) {
      if ((static_cast<unsigned char>(val[i]) & 0xC0u) != 0x80u) {
        ++totalCp;
        if (i < clampedCur) ++curCp;
      }
    }
    disp.assign(totalCp, '*');
    dispCursor = curCp;
  } else {
    disp = val;
    dispCursor = clampedCur;
    if (composingHere) {
      disp.insert(dispCursor, gCtx->pinyinBuf);
      dispCursor += gCtx->pinyinBuf.size();
    }
  }

  PangoLayout* layout = gCtx->w->theme.layoutMain;
  XftColor* col = gCtx->w->theme.colorByRole(NEO_TEXT_WHITE);
  if (!layout || !col) return 1;

  bool valRtl = !password_mask &&
                ((!val.empty() && neoui_text_is_rtl(val.c_str()) != 0) ||
                 (val.empty() && neoui_i18n_is_rtl() != 0));
  // Reserve the caret in addition to both six-pixel insets.
  int availW = w - 14;

  if (boxH >= 48 && !password_mask) {
    // Multi-line wrapped box with cursor tracking
    pango_layout_set_single_paragraph_mode(layout, FALSE);
    pango_layout_set_auto_dir(layout, TRUE);
    pango_layout_set_width(layout, availW * PANGO_SCALE);
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_alignment(layout, valRtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
    pango_layout_set_text(layout, disp.c_str(), static_cast<int>(disp.size()));

    PangoRectangle strongPos{};
    pango_layout_get_cursor_pos(layout, static_cast<int>(dispCursor), &strongPos, nullptr);
    int cRelX = strongPos.x / PANGO_SCALE;
    int cRelY = strongPos.y / PANGO_SCALE;
    int cH = std::min(boxH - 8, std::max(14, strongPos.height / PANGO_SCALE));

    int innerH = std::max(16, boxH - 8);
    int scrollY = 0;
    if (cRelY + cH > innerH) {
      scrollY = (cRelY + cH) - innerH;
    }

    neoui_set_clip(x + 4, boxY + 2, w - 8, boxH - 4);
    int renderX = x + 6;
    int renderY = boxY + 4 - scrollY;
    PangoLayoutIter* it = pango_layout_get_iter(layout);
    if (it) {
      int layoutW = pango_layout_get_width(layout);
      PangoAlignment pAlign = pango_layout_get_alignment(layout);
      do {
        PangoRectangle llog{};
        pango_layout_iter_get_line_extents(it, nullptr, &llog);
        int lTop = (llog.y / PANGO_SCALE) - scrollY;
        int lBot = ((llog.y + llog.height) / PANGO_SCALE) - scrollY;
        if (lBot <= 0) continue;
        if (lTop >= boxH - 4) break;
        PangoLayoutLine* pl = pango_layout_iter_get_line_readonly(it);
        int base = pango_layout_iter_get_baseline(it) / PANGO_SCALE;
        int lineX = renderX;
        if (layoutW > 0 && pAlign == PANGO_ALIGN_RIGHT) {
          lineX = renderX + std::max(0, (layoutW - llog.width) / PANGO_SCALE);
        }
        pango_xft_render_layout_line(gCtx->w->xftDraw, col, pl,
                                     lineX * PANGO_SCALE,
                                     (renderY + base) * PANGO_SCALE);
      } while (pango_layout_iter_next_line(it));
      pango_layout_iter_free(it);
    }
    if (is_focused) {
      int cx = std::clamp(renderX + cRelX, x + 5, x + w - 7);
      int cy = std::clamp(renderY + cRelY, boxY + 3, boxY + boxH - cH - 3);
      neoui_fill_rect(cx, cy, 2, cH, spec.accent);
    }
    neoui_reset_clip();
    pango_layout_set_width(layout, -1);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
    return 1;
  }

  // Single-line sliding window around cursor so cursor stays visible
  std::string visStr = disp;
  size_t visCursor = dispCursor;
  if (bananarchy::neoPangoWidth(layout, disp) > availW) {
    std::vector<size_t> bounds;
    bounds.reserve(disp.size() + 1);
    size_t curIdx = 0;
    for (size_t i = 0; i <= disp.size(); ++i) {
      if (i == disp.size() ||
          (static_cast<unsigned char>(disp[i]) & 0xC0u) != 0x80u) {
        if (i == dispCursor) curIdx = bounds.size();
        bounds.push_back(i);
      }
    }
    size_t numCp = bounds.size() - 1;
    size_t lo = curIdx;
    size_t hi = curIdx;
    auto makeSlice = [&](size_t l, size_t r) -> std::string {
      std::string s;
      if (l > 0) s = "..";
      s.append(disp, bounds[l], bounds[r] - bounds[l]);
      return s;
    };
    int rightTarget = availW / 3;
    while (hi < numCp) {
      std::string cand = disp.substr(bounds[lo], bounds[hi + 1] - bounds[lo]);
      if (bananarchy::neoPangoWidth(layout, cand) > rightTarget) break;
      ++hi;
    }
    while (lo > 0) {
      std::string cand = makeSlice(lo - 1, hi);
      if (bananarchy::neoPangoWidth(layout, cand) > availW) break;
      --lo;
    }
    while (hi < numCp) {
      std::string cand = makeSlice(lo, hi + 1);
      if (bananarchy::neoPangoWidth(layout, cand) > availW) break;
      ++hi;
    }
    visStr = makeSlice(lo, hi);
    visCursor = (lo > 0 ? 2 : 0) + (dispCursor - bounds[lo]);
  }

  pango_layout_set_auto_dir(layout, TRUE);
  pango_layout_set_width(layout, valRtl ? (availW * PANGO_SCALE) : -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_alignment(layout, valRtl ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
  pango_layout_set_text(layout, visStr.c_str(), static_cast<int>(visStr.size()));

  PangoRectangle ink{}, logical{}, strongPos{};
  pango_layout_get_pixel_extents(layout, &ink, &logical);
  pango_layout_index_to_pos(layout, static_cast<int>(visCursor), &strongPos);

  int ty = boxY + (boxH - logical.height) / 2;
  neoui_set_clip(x + 4, boxY + 2, w - 8, boxH - 4);
  pango_xft_render_layout(gCtx->w->xftDraw, col, layout,
                          (x + 6) * PANGO_SCALE, ty * PANGO_SCALE);
  if (is_focused) {
    int cH = std::max(12, std::min(boxH - 6, std::max(logical.height, strongPos.height / PANGO_SCALE)));
    int cx = std::clamp(x + 6 + (strongPos.x / PANGO_SCALE), x + 5, x + w - 7);
    int cy = boxY + (boxH - cH) / 2;
    neoui_fill_rect(cx, cy, 2, cH, spec.accent);
  }
  neoui_reset_clip();
  pango_layout_set_width(layout, -1);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
  return 1;
}

int neoui_draw_progress_bar(int x, int y, int w, int h, int pct,
                            uint32_t fill_rgb) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || w <= 2 || h <= 2) return 0;
  const auto& spec = gCtx->w->theme.spec;
  neoui_fill_rect(x, y, w, h, spec.bgInput);
  neoui_draw_rect(x, y, w, h, spec.border);

  int clamped = std::clamp(pct, 0, 100);
  int fw = ((w - 2) * clamped) / 100;
  if (fw > 0) {
    uint32_t col = (fill_rgb != 0) ? fill_rgb : spec.success;
    neoui_fill_rect(x + 1, y + 1, fw, h - 2, col);
  }
  return 1;
}

int neoui_draw_scrollbar(int x, int y, int h, int total_items,
                         int visible_items, int scroll_offset) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy) return 0;
  gCtx->w->drawScrollbar(x, y, h, total_items, visible_items, scroll_offset);
  return 1;
}

int neoui_draw_modal_box(int x, int y, int w, int h, const char* icon_str,
                         int icon_color_role, const char* title) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || w <= 0 || h <= 0) return 0;
  const auto& spec = gCtx->w->theme.spec;
  bool rtl = (neoui_i18n_is_rtl() != 0);

  neoui_fill_rect(x, y, w, h, spec.bgOverlay);
  neoui_draw_rect(x, y, w, h, spec.accent);

  if ((icon_str && icon_str[0]) || (title && title[0])) {
    if (rtl) {
      int rightPad = 8;
      if (icon_str && icon_str[0]) {
        const char* resolved = neoui_icon(icon_str);
        int iw = std::max(14, neoui_text_width(NEO_FONT_ICON, resolved));
        neoui_draw_text(NEO_FONT_ICON, icon_color_role, x + w - iw - 8, y + 3,
                        24, resolved, -1);
        rightPad = 30;
      }
      if (title && title[0]) {
        bananarchy::neoDrawPango(
            gCtx->w->xftDraw, gCtx->w->theme.layoutMain,
            gCtx->w->theme.colorByRole(NEO_TEXT_YELLOW), x + 8, y + 3, 24,
            title, std::max(20, w - rightPad - 8), 2);
      }
    } else {
      int tx = x + 8;
      if (icon_str && icon_str[0]) {
        const char* resolved = neoui_icon(icon_str);
        neoui_draw_text(NEO_FONT_ICON, icon_color_role, tx, y + 3, 24, resolved,
                        -1);
        tx += 22;
      }
      if (title && title[0]) {
        neoui_draw_text(NEO_FONT_MAIN, NEO_TEXT_YELLOW, tx, y + 3, 24, title,
                        std::max(20, x + w - tx - 8));
      }
    }
    neoui_fill_rect(x + 6, y + 28, w - 12, 1, spec.divider);
  }
  return 1;
}

int neoui_draw_confirm_dialog(const char* title, const char* line1,
                              const char* line2, const char* no_label,
                              const char* yes_label, int selected_yes) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy) return 0;
  int winW = gCtx->w->width;
  int boxX = 12;
  int boxY = 54;
  int boxW = winW - 24;
  int boxH = 154;

  neoui_draw_modal_box(boxX, boxY, boxW, boxH, "warning", NEO_TEXT_RED,
                       (title && title[0]) ? title : neoui_tr("Confirm"));

  if (line1 && line1[0]) {
    neoui_draw_text_centered(NEO_FONT_MAIN, NEO_TEXT_WHITE, boxX + 6, boxY + 38,
                             boxW - 12, 24, line1);
  }
  if (line2 && line2[0]) {
    neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, boxX + 6,
                             boxY + 64, boxW - 12, 22, line2);
  }

  int btnW = (boxW - 24) / 2;
  int btnY = boxY + boxH - 42;
  neoui_draw_button(boxX + 8, btnY, btnW, 30, selected_yes == 0, 0, nullptr,
                    (no_label && no_label[0]) ? no_label : neoui_tr("Cancel"));
  neoui_draw_button(boxX + 16 + btnW, btnY, btnW, 30, selected_yes != 0, 1,
                    nullptr,
                    (yes_label && yes_label[0]) ? yes_label
                                                : neoui_tr("Confirm"));
  return 1;
}

int neoui_draw_menu_popup(const char* pipe_items, const char* pipe_icons,
                          int selected_idx, int max_visible_rows) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy) return 0;
  std::vector<std::string> items = bananarchy::splitPipeList(pipe_items);
  std::vector<std::string> icons = bananarchy::splitPipeList(pipe_icons);
  int optCount = static_cast<int>(items.size());
  if (optCount <= 0) return 0;

  int winW = gCtx->w->width;
  int winH = gCtx->w->height;
  int rowH = 34;
  int maxFitRows = std::max(1, (winH - NEO_HEADER_H - NEO_SOFTBAR_H - 4) / rowH);
  int maxVis = std::min((max_visible_rows > 0) ? max_visible_rows : 6, maxFitRows);
  int visCount = std::min(optCount, maxVis);
  int optScroll = 0;
  if (selected_idx >= visCount) {
    optScroll = selected_idx - visCount + 1;
  }
  if (optScroll > std::max(0, optCount - visCount)) {
    optScroll = std::max(0, optCount - visCount);
  }

  int menuH = visCount * rowH + 4;
  int menuY = std::max(static_cast<int>(NEO_HEADER_H), winH - NEO_SOFTBAR_H - menuH);
  const auto& spec = gCtx->w->theme.spec;
  bool rtl = (neoui_i18n_is_rtl() != 0);

  neoui_fill_rect(6, menuY, winW - 12, menuH, spec.bgFooter);
  neoui_draw_rect(6, menuY, winW - 12, menuH, spec.selBg);

  bool hasScroll = (optCount > visCount);
  int rowW = hasScroll ? (winW - 24) : (winW - 16);
  int rowX = (rtl && hasScroll) ? 14 : 8;

  for (int i = 0; i < visCount; ++i) {
    int idx = optScroll + i;
    if (idx >= optCount) break;
    int ry = menuY + 2 + i * rowH;
    bool isSel = (idx == selected_idx);
    if (isSel) {
      neoui_fill_rect(rowX, ry, rowW, rowH, spec.selBg);
      neoui_fill_rect(rtl ? (rowX + rowW - 4) : rowX, ry, 4, rowH, spec.accent);
    }
    if (rtl) {
      int rightPad = 14;
      if (idx < static_cast<int>(icons.size()) && !icons[idx].empty()) {
        const char* ic = neoui_icon(icons[idx].c_str());
        int iw = std::max(14, neoui_text_width(NEO_FONT_ICON, ic));
        neoui_draw_text(NEO_FONT_ICON, isSel ? NEO_TEXT_YELLOW : NEO_TEXT_GREEN,
                        winW - iw - 16, ry, rowH, ic, -1);
        rightPad = 38;
      }
      int leftEdge = hasScroll ? 16 : 12;
      int textMaxW = std::max(20, winW - rightPad - leftEdge);
      bananarchy::neoDrawPango(
          gCtx->w->xftDraw, gCtx->w->theme.layoutMain,
          gCtx->w->theme.colorByRole(isSel ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT),
          leftEdge, ry, rowH, items[idx], textMaxW, 2);
    } else {
      int tx = 14;
      if (idx < static_cast<int>(icons.size()) && !icons[idx].empty()) {
        const char* ic = neoui_icon(icons[idx].c_str());
        neoui_draw_text(NEO_FONT_ICON, isSel ? NEO_TEXT_YELLOW : NEO_TEXT_GREEN,
                        16, ry, rowH, ic, -1);
        tx = 38;
      }
      int textMaxW = hasScroll ? (winW - tx - 14) : (winW - tx - 10);
      neoui_draw_text(NEO_FONT_MAIN, isSel ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT,
                      tx, ry, rowH, items[idx].c_str(), textMaxW);
    }
  }

  if (hasScroll) {
    neoui_draw_scrollbar(rtl ? 8 : (winW - 11), menuY + 2, menuH - 4, optCount,
                         visCount, optScroll);
  }
  return 1;
}

int neoui_draw_toast(const char* message) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || !message || !message[0]) return 0;
  gCtx->w->drawToast(message);
  return 1;
}

int neoui_show_toast(const char* message, int duration_ms) {
  NeoContext* ctx = ensureCtx();
  if (!message || !message[0]) {
    ctx->toastMsg.clear();
    ctx->toastUntilMs = 0;
    return 0;
  }
  ctx->toastMsg = message;
  ctx->toastUntilMs =
      bananarchy::monotonicMs() + ((duration_ms > 0) ? duration_ms : 1800);
  return 1;
}

int neoui_clear_toast(void) {
  if (!gCtx) return 0;
  gCtx->toastMsg.clear();
  gCtx->toastUntilMs = 0;
  return 1;
}

// ---------------------------------------------------------------------------
// 5. Event Loop, Keypad & Multi-Tap Input Management
// ---------------------------------------------------------------------------

int neoui_next_timeout_ms(int default_timeout_ms) {
  NeoContext* ctx = ensureCtx();
  int waitMs = default_timeout_ms;
  int64_t now = bananarchy::monotonicMs();
  if (ctx->visible && ctx->grabYielded) {
    if (waitMs < 0 || waitMs > 100) waitMs = 100;
  }
  if (ctx->softkeyPending != 0) {
    int rem = static_cast<int>(
        std::max<int64_t>(1, ctx->softkeyDeadlineMs - now));
    if (waitMs < 0 || rem < waitMs) waitMs = rem;
  }
  if (ctx->tapActive) {
    int rem = static_cast<int>(
        std::max<int64_t>(1, (ctx->lastTapMs + 850) - now));
    if (waitMs < 0 || rem < waitMs) waitMs = rem;
  }
  if (ctx->toastUntilMs > 0) {
    int rem = static_cast<int>(
        std::max<int64_t>(1, ctx->toastUntilMs - now));
    if (waitMs < 0 || rem < waitMs) waitMs = rem;
  }
  return waitMs;
}

int neoui_poll_event(int timeout_ms) {
  NeoContext* ctx = ensureCtx();
  ctx->lastEventType = NEO_EV_NONE;
  ctx->lastEventKey = NEO_KEY_NONE;
  ctx->lastEventKeycode = 0;
  ctx->lastEventKeysym = 0;
  ctx->lastEventState = 0;
  ctx->lastEventText.clear();
  ctx->lastEventCmd.clear();

  if (!ctx->w || !ctx->w->dpy) return NEO_EV_NONE;
  Display* dpy = ctx->w->dpy;

  int64_t now = bananarchy::monotonicMs();

  auto syncOverlayGrabState = [&]() -> int {
    int64_t tNow = bananarchy::monotonicMs();
    bool overlayActive =
        ctx->visible &&
        (bananarchy::isExternalOverlayOrLockActive(ctx->appName) ||
         tNow < ctx->overlayGraceUntilMs);
    if (overlayActive) {
      if (!ctx->grabYielded) {
        XUngrabKeyboard(dpy, CurrentTime);
        XFlush(dpy);
        ctx->grabYielded = true;
      }
      ctx->softkeyPending = 0;
      return NEO_EV_NONE;
    }
    if (ctx->visible && ctx->grabYielded) {
      neoui_raise_and_grab();
      if (!ctx->grabYielded) {
        ctx->startupIgnoreUntilMs = tNow + 200;
        ctx->initialSoftkeysReleased =
            (bananarchy::querySoftkeysMask(dpy) == 0);
        ctx->softkeyPending = 0;
        ctx->lastEventType = NEO_EV_EXPOSE;
        return NEO_EV_EXPOSE;
      }
    }
    return NEO_EV_NONE;
  };

  int ovEv = syncOverlayGrabState();
  if (ovEv != NEO_EV_NONE) return ovEv;

  // Check if multi-tap timer expired
  if (ctx->tapActive && (now - ctx->lastTapMs >= 850)) {
    ctx->tapActive = false;
    ctx->lastTapKey = -1;
    ctx->tapCycleIdx = 0;
    ctx->lastEventType = NEO_EV_EXPOSE;
    return NEO_EV_EXPOSE;
  }

  // Check if toast expired
  if (ctx->toastUntilMs > 0 && now >= ctx->toastUntilMs) {
    ctx->toastUntilMs = 0;
    ctx->toastMsg.clear();
    ctx->lastEventType = NEO_EV_EXPOSE;
    return NEO_EV_EXPOSE;
  }

  // Check if pending softkey chord timer expired -> emit single softkey
  if (ctx->softkeyPending != 0 && now >= ctx->softkeyDeadlineMs) {
    int pend = ctx->softkeyPending;
    ctx->softkeyPending = 0;
    if (pend == 1) {
      ctx->lastEventType = NEO_EV_SOFTKEY_LEFT;
      ctx->lastEventKey = NEO_KEY_SOFT_LEFT;
      return NEO_EV_SOFTKEY_LEFT;
    }
    if (pend == 2) {
      ctx->lastEventType = NEO_EV_SOFTKEY_RIGHT;
      ctx->lastEventKey = NEO_KEY_SOFT_RIGHT;
      return NEO_EV_SOFTKEY_RIGHT;
    }
  }

  // Drain any queued FIFO commands first
  if (!ctx->pendingFifoCmds.empty()) {
    ctx->lastEventCmd = ctx->pendingFifoCmds.front();
    ctx->pendingFifoCmds.erase(ctx->pendingFifoCmds.begin());
    if (ctx->lastEventCmd == "RELOAD_THEME") {
      ctx->w->reloadTheme();
      ctx->lastEventType = NEO_EV_THEME_RELOAD;
      return NEO_EV_THEME_RELOAD;
    }
    if (ctx->lastEventCmd == "RELOAD_LOCALE") {
      neoui_i18n_reload();
      ctx->w->theme.syncLocale();
      ctx->lastEventType = NEO_EV_LOCALE_RELOAD;
      return NEO_EV_LOCALE_RELOAD;
    }
    if (ctx->lastEventCmd == "RELOAD_KBD") {
      neoui_kbd_reload();
      ctx->lastEventType = NEO_EV_KBD_RELOAD;
      return NEO_EV_KBD_RELOAD;
    }
    if (ctx->lastEventCmd == "CLOSE") {
      ctx->lastEventType = NEO_EV_CLOSE_REQ;
      return NEO_EV_CLOSE_REQ;
    }
    ctx->lastEventType = NEO_EV_FIFO_CMD;
    return NEO_EV_FIFO_CMD;
  }

  auto processNextXEvent = [&]() -> int {
    while (XPending(dpy) > 0) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (ctx->w->xic && (bananarchy::isExternalKeyboardActive() || ev.type != KeyPress) &&
          ev.type != KeyRelease && XFilterEvent(&ev, None)) {
        continue;
      }
      if (ctx->w->xic && ev.type == KeyPress &&
          (bananarchy::isExternalKeyboardActive() || ev.xkey.keycode == 0)) {
        if (XFilterEvent(&ev, None)) continue;
      }
      if (ev.type == Expose) {
        while (XCheckTypedWindowEvent(dpy, ctx->w->win, Expose, &ev)) {}
        if (ctx->visible && ctx->grabYielded &&
            !bananarchy::isExternalOverlayOrLockActive(ctx->appName) &&
            bananarchy::monotonicMs() >= ctx->overlayGraceUntilMs) {
          neoui_raise_and_grab();
        }
        ctx->lastEventType = NEO_EV_EXPOSE;
        return NEO_EV_EXPOSE;
      }
      if (ev.type == ClientMessage) {
        Atom wmDelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
        if (static_cast<Atom>(ev.xclient.data.l[0]) == wmDelete) {
          ctx->lastEventType = NEO_EV_CLOSE_REQ;
          return NEO_EV_CLOSE_REQ;
        }
        continue;
      }
      if (ev.type == VisibilityNotify && ctx->visible) {
        if (bananarchy::isExternalOverlayOrLockActive(ctx->appName) ||
            bananarchy::monotonicMs() < ctx->overlayGraceUntilMs) {
          XUngrabKeyboard(dpy, CurrentTime);
          XFlush(dpy);
          ctx->grabYielded = true;
        } else if (ev.xvisibility.state != VisibilityUnobscured) {
          XRaiseWindow(dpy, ctx->w->win);
          XFlush(dpy);
        } else if (ctx->grabYielded) {
          neoui_raise_and_grab();
          ctx->startupIgnoreUntilMs = bananarchy::monotonicMs() + 200;
          ctx->initialSoftkeysReleased =
              (bananarchy::querySoftkeysMask(dpy) == 0);
          ctx->softkeyPending = 0;
          ctx->lastEventType = NEO_EV_EXPOSE;
          return NEO_EV_EXPOSE;
        }
        continue;
      }
      if (ev.type == FocusOut && ctx->visible) {
        if (bananarchy::isExternalOverlayOrLockActive(ctx->appName) ||
            bananarchy::monotonicMs() < ctx->overlayGraceUntilMs) {
          XUngrabKeyboard(dpy, CurrentTime);
          XFlush(dpy);
          ctx->grabYielded = true;
        }
        continue;
      }
      if (ev.type == ButtonPress && ctx->visible) {
        if (ev.xbutton.button == Button4) {
          ctx->lastEventKey = NEO_KEY_UP;
          ctx->lastEventKeysym = XK_Up;
          ctx->lastEventType = NEO_EV_KEY_PRESS;
          return NEO_EV_KEY_PRESS;
        }
        if (ev.xbutton.button == Button5) {
          ctx->lastEventKey = NEO_KEY_DOWN;
          ctx->lastEventKeysym = XK_Down;
          ctx->lastEventType = NEO_EV_KEY_PRESS;
          return NEO_EV_KEY_PRESS;
        }
        if (ev.xbutton.button == Button3) {
          ctx->lastEventKey = NEO_KEY_SOFT_RIGHT;
          ctx->lastEventKeysym = XK_F2;
          ctx->lastEventType = NEO_EV_SOFTKEY_RIGHT;
          return NEO_EV_SOFTKEY_RIGHT;
        }
        if (ev.xbutton.button == Button1) {
          int winW = ctx->w ? ctx->w->width : NEO_WIN_W;
          int winH = ctx->w ? ctx->w->height : NEO_WIN_H;
          int sbH = NEO_SOFTBAR_H;
          if (ev.xbutton.y >= winH - sbH) {
            if (ev.xbutton.x < winW / 3) {
              ctx->lastEventKey = NEO_KEY_SOFT_LEFT;
              ctx->lastEventKeysym = XK_F1;
              ctx->lastEventType = NEO_EV_SOFTKEY_LEFT;
              return NEO_EV_SOFTKEY_LEFT;
            }
            if (ev.xbutton.x > (winW * 2) / 3) {
              ctx->lastEventKey = NEO_KEY_SOFT_RIGHT;
              ctx->lastEventKeysym = XK_F2;
              ctx->lastEventType = NEO_EV_SOFTKEY_RIGHT;
              return NEO_EV_SOFTKEY_RIGHT;
            }
          }
          ctx->lastEventKey = NEO_KEY_OK;
          ctx->lastEventKeysym = XK_Return;
          ctx->lastEventType = NEO_EV_KEY_PRESS;
          return NEO_EV_KEY_PRESS;
        }
        continue;
      }
      if (ev.type == KeyPress || ev.type == KeyRelease) {
        if (bananarchy::isExternalOverlayOrLockActive(ctx->appName) ||
            bananarchy::monotonicMs() < ctx->overlayGraceUntilMs) {
          XUngrabKeyboard(dpy, CurrentTime);
          XFlush(dpy);
          ctx->grabYielded = true;
          continue;
        }
        KeySym sym = NoSymbol;
        ctx->lastEventText = ctx->w->lookupUtf8(&ev.xkey, &sym);
        unsigned int kc = ev.xkey.keycode;
        int nkey = bananarchy::mapHardwareKey(sym, kc, ev.xkey.state);
        ctx->lastEventKey = nkey;
        ctx->lastEventKeycode = static_cast<int>(kc);
        ctx->lastEventKeysym = static_cast<int>(sym);
        ctx->lastEventState = ev.xkey.state;

        int64_t tNow = bananarchy::monotonicMs();
        if (!ctx->initialSoftkeysReleased) {
          if (bananarchy::querySoftkeysMask(dpy) == 0) {
            ctx->initialSoftkeysReleased = true;
          } else if (nkey == NEO_KEY_SOFT_LEFT || nkey == NEO_KEY_SOFT_RIGHT) {
            continue;
          }
        }
        if (tNow < ctx->startupIgnoreUntilMs &&
            (nkey == NEO_KEY_SOFT_LEFT || nkey == NEO_KEY_SOFT_RIGHT)) {
          continue;
        }

        if (ev.type == KeyPress) {
          if (sym == XF86XK_PowerOff || kc == 124) {
            if (bananarchy::isCallActiveOrRingingInNeoui()) {
              bananarchy::sendPluginFifoMsg("callscreen", "HANGUP");
              continue;
            }
            if (::access("/tmp/bananarchy_screen_locked", F_OK) != 0) {
              neoui_ungrab();
              ctx->overlayGraceUntilMs = tNow + 250;
              XFlush(dpy);
              bananarchy::sendPluginFifoMsg("dmenu", "OPEN power");
              continue;
            }
          }
          if (ctx->chordXdrawer &&
              (nkey == NEO_KEY_SOFT_LEFT || nkey == NEO_KEY_SOFT_RIGHT)) {
            int curBit = (nkey == NEO_KEY_SOFT_LEFT) ? 1 : 2;
            int otherBit = (curBit == 1) ? 2 : 1;
            int kmMask = bananarchy::querySoftkeysMask(dpy);
            if (ctx->softkeyPending == otherBit || (kmMask & otherBit)) {
              ctx->softkeyPending = 0;
              neoui_ungrab();
              ctx->overlayGraceUntilMs = tNow + 250;
              bananarchy::sendPluginFifoMsg("xdrawer", "TOGGLE");
              ctx->lastEventType = NEO_EV_SOFTKEY_CHORD;
              return NEO_EV_SOFTKEY_CHORD;
            }
            ctx->softkeyPending = curBit;
            ctx->softkeyDeadlineMs = tNow + 35;
            continue;
          }
          ctx->lastEventType = NEO_EV_KEY_PRESS;
          return NEO_EV_KEY_PRESS;
        } else {
          if (ctx->chordXdrawer &&
              (nkey == NEO_KEY_SOFT_LEFT || nkey == NEO_KEY_SOFT_RIGHT)) {
            int curBit = (nkey == NEO_KEY_SOFT_LEFT) ? 1 : 2;
            if (ctx->softkeyPending == curBit) {
              ctx->softkeyPending = 0;
              ctx->lastEventType = (curBit == 1) ? NEO_EV_SOFTKEY_LEFT
                                                 : NEO_EV_SOFTKEY_RIGHT;
              return ctx->lastEventType;
            }
            continue;
          }
          continue;
        }
      }
    }
    return NEO_EV_NONE;
  };

  int imm = processNextXEvent();
  if (imm != NEO_EV_NONE) return imm;

  // Calculate effective poll timeout
  int waitMs = (timeout_ms == 0) ? 0 : neoui_next_timeout_ms(timeout_ms);

  struct pollfd pfds[2];
  int nfds = 0;
  pfds[nfds++] = {ConnectionNumber(dpy), POLLIN, 0};
  if (ctx->fifoFd >= 0) {
    pfds[nfds++] = {ctx->fifoFd, POLLIN, 0};
  }

  int pr = ::poll(pfds, nfds, waitMs);
  if (pr > 0 && ctx->fifoFd >= 0 && (pfds[1].revents & POLLIN)) {
    char buf[512];
    ssize_t n = ::read(ctx->fifoFd, buf, sizeof(buf) - 1);
    if (n > 0) {
      buf[n] = '\0';
      std::stringstream ss(buf);
      std::string line;
      while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) ctx->pendingFifoCmds.push_back(line);
      }
    }
  }

  if (!ctx->pendingFifoCmds.empty()) {
    ctx->lastEventCmd = ctx->pendingFifoCmds.front();
    ctx->pendingFifoCmds.erase(ctx->pendingFifoCmds.begin());
    if (ctx->lastEventCmd == "RELOAD_THEME") {
      ctx->w->reloadTheme();
      ctx->lastEventType = NEO_EV_THEME_RELOAD;
      return NEO_EV_THEME_RELOAD;
    }
    if (ctx->lastEventCmd == "RELOAD_LOCALE") {
      neoui_i18n_reload();
      ctx->w->theme.syncLocale();
      ctx->lastEventType = NEO_EV_LOCALE_RELOAD;
      return NEO_EV_LOCALE_RELOAD;
    }
    if (ctx->lastEventCmd == "RELOAD_KBD") {
      neoui_kbd_reload();
      ctx->lastEventType = NEO_EV_KBD_RELOAD;
      return NEO_EV_KBD_RELOAD;
    }
    if (ctx->lastEventCmd == "CLOSE") {
      ctx->lastEventType = NEO_EV_CLOSE_REQ;
      return NEO_EV_CLOSE_REQ;
    }
    ctx->lastEventType = NEO_EV_FIFO_CMD;
    return NEO_EV_FIFO_CMD;
  }

  now = bananarchy::monotonicMs();
  if (ctx->softkeyPending != 0 && now >= ctx->softkeyDeadlineMs) {
    int pend = ctx->softkeyPending;
    ctx->softkeyPending = 0;
    ctx->lastEventKey =
        (pend == 1) ? NEO_KEY_SOFT_LEFT : NEO_KEY_SOFT_RIGHT;
    ctx->lastEventType =
        (pend == 1) ? NEO_EV_SOFTKEY_LEFT : NEO_EV_SOFTKEY_RIGHT;
    return ctx->lastEventType;
  }

  if (ctx->tapActive && (now - ctx->lastTapMs >= 850)) {
    ctx->tapActive = false;
    ctx->lastTapKey = -1;
    ctx->tapCycleIdx = 0;
    ctx->lastEventType = NEO_EV_EXPOSE;
    return NEO_EV_EXPOSE;
  }

  if (ctx->toastUntilMs > 0 && now >= ctx->toastUntilMs) {
    ctx->toastUntilMs = 0;
    ctx->toastMsg.clear();
    ctx->lastEventType = NEO_EV_EXPOSE;
    return NEO_EV_EXPOSE;
  }

  ovEv = syncOverlayGrabState();
  int postEv = processNextXEvent();
  if (postEv != NEO_EV_NONE) return postEv;
  return ovEv;
}

int neoui_event_key(void) {
  return gCtx ? gCtx->lastEventKey : NEO_KEY_NONE;
}

int neoui_event_keycode(void) {
  return gCtx ? gCtx->lastEventKeycode : 0;
}

int neoui_event_keysym(void) {
  return gCtx ? gCtx->lastEventKeysym : 0;
}

const char* neoui_event_command(void) {
  NeoContext* ctx = ensureCtx();
  return ctx->lastEventCmd.c_str();
}

const char* neoui_event_text(void) {
  NeoContext* ctx = ensureCtx();
  return ctx->lastEventText.c_str();
}

int neoui_set_chord_xdrawer(int enabled) {
  NeoContext* ctx = ensureCtx();
  ctx->chordXdrawer = (enabled != 0);
  return 1;
}

// ---------------------------------------------------------------------------
// Multi-Layout Keypad, UTF-8 External Keyboard & Pinyin Engine
// ---------------------------------------------------------------------------

int neoui_kbd_reload(void) {
  gKbdCfg.reload(true);
  ++gKbdGen;
  if (gCtx) {
    gCtx->tapActive = false;
    gCtx->lastTapKey = -1;
    gCtx->tapCycleIdx = 0;
    gCtx->latinFallback = false;
    gCtx->cycleLayoutIdx = -1;
    gCtx->cycleStartLayoutIdx = -1;
    gCtx->pinyinBuf.clear();
    gCtx->pinyinCands.clear();
    gCtx->pinyinCandIdx = 0;
    gCtx->pinyinComposing = false;
  }
  return 1;
}

unsigned int neoui_kbd_generation(void) {
  ensureCtx();
  ensureKbdLoaded();
  return static_cast<unsigned int>(gKbdGen);
}

int neoui_kbd_active_index(void) {
  ensureCtx();
  ensureKbdLoaded();
  if (gKbdCfg.layouts.empty()) return 0;
  return std::clamp(gKbdCfg.activeIdx, 0,
                    static_cast<int>(gKbdCfg.layouts.size()) - 1);
}

const char* neoui_kbd_layout(void) {
  ensureCtx();
  ensureKbdLoaded();
  return gKbdCfg.currentLayout()->id;
}

const char* neoui_kbd_layout_at(int index) {
  ensureCtx();
  ensureKbdLoaded();
  return layoutAtIndex(index)->id;
}

const char* neoui_kbd_layout_label(void) {
  ensureCtx();
  ensureKbdLoaded();
  return gKbdCfg.currentLayout()->nativeName;
}

const char* neoui_kbd_layout_badge_at(int index) {
  ensureCtx();
  ensureKbdLoaded();
  return layoutAtIndex(index)->shortBadge;
}

const char* neoui_kbd_xkb_at(int index) {
  ensureCtx();
  ensureKbdLoaded();
  return layoutAtIndex(index)->xkbLayout;
}

int neoui_kbd_layout_is_rtl(void) {
  ensureCtx();
  ensureKbdLoaded();
  return gKbdCfg.currentLayout()->isRtl ? 1 : 0;
}

int neoui_kbd_is_rtl_at(int index) {
  ensureCtx();
  ensureKbdLoaded();
  return layoutAtIndex(index)->isRtl ? 1 : 0;
}

int neoui_kbd_layout_count(void) {
  ensureCtx();
  ensureKbdLoaded();
  return static_cast<int>(gKbdCfg.layouts.size());
}

int neoui_kbd_cycle_layout(void) {
  ensureCtx();
  ensureKbdLoaded();
  if (gKbdCfg.layouts.size() > 1) {
    int nxt = (gKbdCfg.activeIdx + 1) % static_cast<int>(gKbdCfg.layouts.size());
    gKbdCfg.saveActiveIndex(nxt);
  }
  ++gKbdGen;
  if (gCtx) {
    gCtx->latinFallback = false;
    gCtx->cycleLayoutIdx = -1;
    gCtx->cycleStartLayoutIdx = -1;
    gCtx->tapActive = false;
    gCtx->lastTapKey = -1;
    gCtx->tapCycleIdx = 0;
    gCtx->pinyinBuf.clear();
    gCtx->pinyinCands.clear();
    gCtx->pinyinCandIdx = 0;
    gCtx->pinyinComposing = false;
  }
  return gKbdCfg.activeIdx;
}

int neoui_kbd_set_layout(const char* layout_id) {
  ensureCtx();
  ensureKbdLoaded();
  if (!layout_id || !layout_id[0]) return 0;
  const auto* l = bananarchy::kbd::findLayout(layout_id);
  bool found = false;
  for (size_t i = 0; i < gKbdCfg.layouts.size(); ++i) {
    if (gKbdCfg.layouts[i] == l->id) {
      gKbdCfg.saveActiveIndex(static_cast<int>(i));
      found = true;
      break;
    }
  }
  if (!found) {
    gKbdCfg.layouts.push_back(l->id);
    gKbdCfg.saveActiveIndex(static_cast<int>(gKbdCfg.layouts.size() - 1));
  }
  ++gKbdGen;
  if (gCtx) {
    gCtx->latinFallback = false;
    gCtx->cycleLayoutIdx = -1;
    gCtx->cycleStartLayoutIdx = -1;
    gCtx->tapActive = false;
    gCtx->lastTapKey = -1;
    gCtx->tapCycleIdx = 0;
    gCtx->pinyinBuf.clear();
    gCtx->pinyinCands.clear();
    gCtx->pinyinCandIdx = 0;
    gCtx->pinyinComposing = false;
  }
  return 1;
}

const char* neoui_kbd_tap_chars(int key_digit_0_to_10, int upper) {
  ensureCtx();
  ensureKbdLoaded();
  if (key_digit_0_to_10 < 0 || key_digit_0_to_10 > 10) return "";
  const auto* l = gKbdCfg.currentLayout();
  return (upper && l->isCased) ? l->upper[key_digit_0_to_10]
                                 : l->lower[key_digit_0_to_10];
}

const char* neoui_kbd_tap_chars_at(int index, int key_digit_0_to_10, int upper) {
  ensureCtx();
  ensureKbdLoaded();
  if (key_digit_0_to_10 < 0 || key_digit_0_to_10 > 10) return "";
  const auto* l = layoutAtIndex(index);
  return (upper && l->isCased) ? l->upper[key_digit_0_to_10]
                                 : l->lower[key_digit_0_to_10];
}

int neoui_kbd_is_cased(void) {
  ensureCtx();
  ensureKbdLoaded();
  return gKbdCfg.currentLayout()->isCased ? 1 : 0;
}

int neoui_kbd_is_cased_at(int index) {
  ensureCtx();
  ensureKbdLoaded();
  return layoutAtIndex(index)->isCased ? 1 : 0;
}

int neoui_kbd_is_pinyin(void) {
  ensureCtx();
  ensureKbdLoaded();
  return gKbdCfg.currentLayout()->isPinyin ? 1 : 0;
}

int neoui_kbd_is_pinyin_at(int index) {
  ensureCtx();
  ensureKbdLoaded();
  return layoutAtIndex(index)->isPinyin ? 1 : 0;
}

int neoui_kbd_keysym_to_utf8(unsigned long keysym, char* out, int out_sz) {
  std::string u = bananarchy::kbd::keysymToUtf8(static_cast<uint32_t>(keysym));
  if (u.empty()) {
    if (out && out_sz > 0) out[0] = '\0';
    return 0;
  }
  if (!out || out_sz <= static_cast<int>(u.size())) {
    if (out && out_sz > 0) out[0] = '\0';
    return 0;
  }
  std::memcpy(out, u.data(), u.size());
  out[u.size()] = '\0';
  return static_cast<int>(u.size());
}

int neoui_input_reset(const char* initial_text) {
  NeoContext* ctx = ensureCtx();
  ctx->inputText = (initial_text && initial_text[0]) ? initial_text : "";
  ctx->inputCursor = ctx->inputText.size();
  ctx->latinFallback = false;
  ctx->cycleLayoutIdx = -1;
  ctx->cycleStartLayoutIdx = -1;
  ctx->lastTapKey = -1;
  ctx->tapCycleIdx = 0;
  ctx->lastTapMs = 0;
  ctx->tapActive = false;
  ctx->pinyinBuf.clear();
  ctx->pinyinCands.clear();
  ctx->pinyinCandIdx = 0;
  ctx->pinyinComposing = false;
  return 1;
}

int neoui_input_set_text(const char* text) {
  NeoContext* ctx = ensureCtx();
  ctx->inputText = (text && text[0]) ? text : "";
  ctx->inputCursor = ctx->inputText.size();
  ctx->tapActive = false;
  ctx->lastTapKey = -1;
  ctx->tapCycleIdx = 0;
  ctx->pinyinBuf.clear();
  ctx->pinyinCands.clear();
  ctx->pinyinCandIdx = 0;
  ctx->pinyinComposing = false;
  return 1;
}

const char* neoui_input_get_text(void) {
  NeoContext* ctx = ensureCtx();
  return ctx->inputText.c_str();
}

int neoui_input_set_mode(int mode) {
  NeoContext* ctx = ensureCtx();
  ctx->latinFallback = false;
  ctx->inputMode = std::clamp(mode, 0, 5);
  ctx->tapActive = false;
  ctx->lastTapKey = -1;
  ctx->pinyinBuf.clear();
  ctx->pinyinCands.clear();
  ctx->pinyinCandIdx = 0;
  ctx->pinyinComposing = false;
  return ctx->inputMode;
}

int neoui_input_get_mode(void) {
  if (!gCtx) return NEO_INPUT_ABC_TITLE;
  const auto* layout = currentInputLayout(gCtx);
  if (layout->isPinyin && !gCtx->latinFallback &&
      gCtx->inputMode != NEO_INPUT_123 && gCtx->inputMode != NEO_INPUT_SYM) {
    return NEO_INPUT_PINYIN;
  }
  return gCtx->inputMode;
}

int neoui_input_cycle_mode(void) {
  NeoContext* ctx = ensureCtx();
  ctx->tapActive = false;
  ctx->lastTapKey = -1;
  ctx->pinyinBuf.clear();
  ctx->pinyinCands.clear();
  ctx->pinyinCandIdx = 0;
  ctx->pinyinComposing = false;

  ensureKbdLoaded();
  int n = std::max(1, static_cast<int>(gKbdCfg.layouts.size()));
  int start = (ctx->cycleStartLayoutIdx >= 0 && ctx->cycleStartLayoutIdx < n)
                  ? ctx->cycleStartLayoutIdx
                  : std::clamp(gKbdCfg.activeIdx, 0, n - 1);
  int cur = (ctx->cycleLayoutIdx >= 0 && ctx->cycleLayoutIdx < n)
                ? ctx->cycleLayoutIdx
                : start;
  ctx->cycleStartLayoutIdx = start;
  ctx->cycleLayoutIdx = cur;

  const auto* layout = layoutAtIndex(cur);
  const auto* startLay = layoutAtIndex(start);

  auto advanceLayoutOr123 = [&]() {
    int nxt = (cur + 1) % n;
    if (n > 1 && nxt != start) {
      ctx->cycleLayoutIdx = nxt;
      const auto* nxtLay = layoutAtIndex(nxt);
      ctx->inputMode = (nxtLay->isCased && !nxtLay->isPinyin)
                           ? NEO_INPUT_ABC_TITLE
                           : NEO_INPUT_ABC_LOWER;
    } else if (n == 1 && (!layout->isCased || layout->isPinyin ||
                          std::strcmp(layout->id, "ru") == 0 ||
                          std::strcmp(layout->id, "ua") == 0)) {
      ctx->latinFallback = true;
      ctx->inputMode = NEO_INPUT_ABC_LOWER;
    } else {
      ctx->cycleLayoutIdx = start;
      ctx->inputMode = NEO_INPUT_123;
    }
  };

  if (ctx->inputMode == NEO_INPUT_123) {
    ctx->latinFallback = false;
    ctx->inputMode = NEO_INPUT_SYM;
  } else if (ctx->inputMode == NEO_INPUT_SYM) {
    ctx->cycleLayoutIdx = start;
    ctx->latinFallback = false;
    ctx->inputMode = (startLay->isCased && !startLay->isPinyin)
                         ? NEO_INPUT_ABC_TITLE
                         : NEO_INPUT_ABC_LOWER;
  } else if (ctx->latinFallback) {
    ctx->latinFallback = false;
    ctx->cycleLayoutIdx = start;
    ctx->inputMode = NEO_INPUT_123;
  } else if (layout->isCased && !layout->isPinyin) {
    if (ctx->inputMode == NEO_INPUT_ABC_TITLE) {
      ctx->inputMode = NEO_INPUT_ABC_LOWER;
    } else if (ctx->inputMode == NEO_INPUT_ABC_LOWER) {
      ctx->inputMode = NEO_INPUT_ABC_UPPER;
    } else {
      advanceLayoutOr123();
    }
  } else {
    advanceLayoutOr123();
  }
  return ctx->inputMode;
}

const char* neoui_input_mode_badge(void) {
  NeoContext* ctx = ensureCtx();
  const auto* layout = currentInputLayout(ctx);
  if (bananarchy::isExternalKeyboardActive()) {
    if (std::strcmp(layout->id, "us") == 0) return "[KBD]";
    ctx->retKbdBuf = std::string("[KBD:") + layout->shortBadge + "]";
    return ctx->retKbdBuf.c_str();
  }
  int mode = ctx->inputMode;
  if (mode == NEO_INPUT_123) return "[123]";
  if (mode == NEO_INPUT_SYM) return "[Sym]";
  if (ctx->latinFallback) return "[EN:abc]";
  if (layout->isPinyin) return "[拼]";
  if (layout->isRtl || !layout->isCased) {
    ctx->retKbdBuf = std::string("[") + layout->shortBadge + "]";
    return ctx->retKbdBuf.c_str();
  }
  std::string caseTag = "Abc";
  if (mode == NEO_INPUT_ABC_LOWER) caseTag = "abc";
  else if (mode == NEO_INPUT_ABC_UPPER) caseTag = "ABC";
  if (std::strcmp(layout->id, "us") == 0) {
    ctx->retKbdBuf = "[" + caseTag + "]";
  } else {
    ctx->retKbdBuf = std::string("[") + layout->shortBadge + ":" + caseTag + "]";
  }
  return ctx->retKbdBuf.c_str();
}

int neoui_input_commit_tap(void) {
  if (!gCtx) return 0;
  gCtx->tapActive = false;
  gCtx->lastTapKey = -1;
  gCtx->tapCycleIdx = 0;
  return 1;
}

int neoui_input_backspace(void) {
  NeoContext* ctx = ensureCtx();
  ctx->tapActive = false;
  ctx->lastTapKey = -1;
  ctx->tapCycleIdx = 0;
  if (ctx->pinyinComposing && !ctx->pinyinBuf.empty()) {
    ctx->pinyinBuf.pop_back();
    ctx->pinyinCands = bananarchy::pinyin::lookupCandidates(ctx->pinyinBuf);
    ctx->pinyinCandIdx = 0;
    if (ctx->pinyinBuf.empty()) ctx->pinyinComposing = false;
    return 1;
  }
  ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
  if (ctx->inputCursor == 0) return 0;
  size_t prev = bananarchy::prevUtf8Boundary(ctx->inputText, ctx->inputCursor);
  ctx->inputText.erase(prev, ctx->inputCursor - prev);
  ctx->inputCursor = prev;
  return 1;
}

int neoui_input_delete_forward(void) {
  NeoContext* ctx = ensureCtx();
  ctx->tapActive = false;
  ctx->lastTapKey = -1;
  ctx->tapCycleIdx = 0;
  if (ctx->pinyinComposing && !ctx->pinyinBuf.empty()) {
    ctx->pinyinBuf.clear();
    ctx->pinyinCands.clear();
    ctx->pinyinCandIdx = 0;
    ctx->pinyinComposing = false;
    return 1;
  }
  ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
  if (ctx->inputCursor >= ctx->inputText.size()) return 0;
  size_t nxt = bananarchy::nextUtf8Boundary(ctx->inputText, ctx->inputCursor);
  ctx->inputText.erase(ctx->inputCursor, nxt - ctx->inputCursor);
  return 1;
}

int neoui_input_get_cursor(void) {
  NeoContext* ctx = ensureCtx();
  ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
  return static_cast<int>(ctx->inputCursor);
}

int neoui_input_set_cursor(int byte_pos) {
  NeoContext* ctx = ensureCtx();
  ctx->tapActive = false;
  ctx->lastTapKey = -1;
  ctx->tapCycleIdx = 0;
  if (ctx->pinyinComposing && !ctx->pinyinBuf.empty()) {
    std::string chosen = (!ctx->pinyinCands.empty() &&
                          ctx->pinyinCandIdx >= 0 &&
                          ctx->pinyinCandIdx < static_cast<int>(ctx->pinyinCands.size()))
                             ? ctx->pinyinCands[ctx->pinyinCandIdx]
                             : ctx->pinyinBuf;
    ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
    ctx->inputText.insert(ctx->inputCursor, chosen);
    ctx->inputCursor += chosen.size();
    ctx->pinyinBuf.clear();
    ctx->pinyinCands.clear();
    ctx->pinyinCandIdx = 0;
    ctx->pinyinComposing = false;
  }
  size_t target = (byte_pos <= 0) ? 0 : static_cast<size_t>(byte_pos);
  ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, target);
  return static_cast<int>(ctx->inputCursor);
}

int neoui_input_move_left(void) {
  NeoContext* ctx = ensureCtx();
  ensureKbdLoaded();
  if (ctx->pinyinComposing && !ctx->pinyinBuf.empty() &&
      !ctx->pinyinCands.empty()) {
    int n = static_cast<int>(ctx->pinyinCands.size());
    ctx->pinyinCandIdx = ((ctx->pinyinCandIdx - 1) % n + n) % n;
    ctx->tapActive = false;
    ctx->lastTapKey = -1;
    return 1;
  }
  ctx->tapActive = false;
  ctx->lastTapKey = -1;
  ctx->tapCycleIdx = 0;
  ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
  if (ctx->inputCursor == 0) return 0;
  ctx->inputCursor = bananarchy::prevUtf8Boundary(ctx->inputText, ctx->inputCursor);
  return 1;
}

int neoui_input_move_right(void) {
  NeoContext* ctx = ensureCtx();
  ensureKbdLoaded();
  if (ctx->pinyinComposing && !ctx->pinyinBuf.empty() &&
      !ctx->tapActive && !ctx->pinyinCands.empty()) {
    int n = static_cast<int>(ctx->pinyinCands.size());
    ctx->pinyinCandIdx = (ctx->pinyinCandIdx + 1) % n;
    return 1;
  }
  if (ctx->tapActive) {
    return neoui_input_commit_tap();
  }
  ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
  if (ctx->inputCursor >= ctx->inputText.size()) return 0;
  ctx->inputCursor = bananarchy::nextUtf8Boundary(ctx->inputText, ctx->inputCursor);
  return 1;
}

int neoui_input_move_home(void) {
  NeoContext* ctx = ensureCtx();
  bool hadCompose = ctx->tapActive || (ctx->pinyinComposing && !ctx->pinyinBuf.empty());
  size_t prev = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
  neoui_input_set_cursor(0);
  return (hadCompose || prev != 0) ? 1 : 0;
}

int neoui_input_move_end(void) {
  NeoContext* ctx = ensureCtx();
  bool hadCompose = ctx->tapActive || (ctx->pinyinComposing && !ctx->pinyinBuf.empty());
  size_t prev = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
  neoui_input_set_cursor(static_cast<int>(ctx->inputText.size() + ctx->pinyinBuf.size() + 64));
  return (hadCompose || prev != ctx->inputCursor) ? 1 : 0;
}

int neoui_input_insert_utf8(const char* utf8) {
  return neoui_input_feed_utf8(utf8);
}

int neoui_input_is_tap_active(void) {
  if (!gCtx) return 0;
  if (gCtx->pinyinComposing) return 1;
  if (!gCtx->tapActive) return 0;
  if (bananarchy::monotonicMs() - gCtx->lastTapMs >= 850) {
    gCtx->tapActive = false;
    gCtx->lastTapKey = -1;
    return 0;
  }
  return 1;
}

int neoui_input_feed_utf8(const char* utf8) {
  NeoContext* ctx = ensureCtx();
  if (!utf8 || !utf8[0]) return 0;
  if (ctx->pinyinComposing && !ctx->pinyinBuf.empty()) {
    neoui_input_set_cursor(static_cast<int>(ctx->inputCursor));
  }
  ctx->tapActive = false;
  ctx->lastTapKey = -1;
  ctx->tapCycleIdx = 0;
  ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
  size_t len = std::strlen(utf8);
  ctx->inputText.insert(ctx->inputCursor, utf8, len);
  ctx->inputCursor += len;
  return 1;
}

int neoui_input_pinyin_active(void) {
  return (gCtx && gCtx->pinyinComposing) ? 1 : 0;
}

const char* neoui_input_pinyin_buffer(void) {
  NeoContext* ctx = ensureCtx();
  return ctx->pinyinBuf.c_str();
}

const char* neoui_input_pinyin_candidates(void) {
  NeoContext* ctx = ensureCtx();
  if (!ctx->pinyinComposing || ctx->pinyinBuf.empty()) return "";
  std::string out = "[" + ctx->pinyinBuf + "]";
  int total = static_cast<int>(ctx->pinyinCands.size());
  if (total == 0) {
    ctx->retPinyinBuf = out + " " + neoui_tr("(no match)");
    return ctx->retPinyinBuf.c_str();
  }
  int start = std::max(0, ctx->pinyinCandIdx - 2);
  int end = std::min(total, start + 6);
  for (int i = start; i < end; ++i) {
    if (i == ctx->pinyinCandIdx) {
      out += "[" + ctx->pinyinCands[i] + "]";
    } else {
      out += " " + ctx->pinyinCands[i];
    }
  }
  ctx->retPinyinBuf = out;
  return ctx->retPinyinBuf.c_str();
}

int neoui_input_feed_key(int neo_key) {
  NeoContext* ctx = ensureCtx();
  ensureKbdLoaded();
  int64_t now = bananarchy::monotonicMs();
  if (ctx->tapActive && (now - ctx->lastTapMs >= 850)) {
    ctx->tapActive = false;
    ctx->lastTapKey = -1;
    ctx->tapCycleIdx = 0;
  }

  if (neo_key == NEO_KEY_BACK) {
    return neoui_input_backspace();
  }
  if (neo_key == NEO_KEY_LEFT) {
    return neoui_input_move_left();
  }
  if (neo_key == NEO_KEY_RIGHT) {
    return neoui_input_move_right();
  }

  if (bananarchy::isExternalKeyboardActive()) {
    ctx->tapActive = false;
    ctx->lastTapKey = -1;
    if (!ctx->lastEventText.empty()) {
      return neoui_input_feed_utf8(ctx->lastEventText.c_str());
    }
    if (ctx->lastEventKeysym >= 0x20) {
      std::string u = bananarchy::neoKeysymToUtf8(
          static_cast<KeySym>(ctx->lastEventKeysym));
      if (!u.empty()) {
        return neoui_input_feed_utf8(u.c_str());
      }
    }
    if (neo_key >= 0x20 && neo_key <= 0x7e) {
      char ch[2] = {static_cast<char>(neo_key), '\0'};
      return neoui_input_feed_utf8(ch);
    }
    return 0;
  }

  if (neo_key == NEO_KEY_HASH) {
    neoui_input_cycle_mode();
    return 1;
  }

  const auto* activeLay = currentInputLayout(ctx);
  bool inPinyin = activeLay->isPinyin && !ctx->latinFallback &&
                  ctx->inputMode != NEO_INPUT_123 &&
                  ctx->inputMode != NEO_INPUT_SYM;

  if (inPinyin && ctx->pinyinComposing && !ctx->pinyinBuf.empty()) {
    if (neo_key == NEO_KEY_OK || neo_key == NEO_KEY_0 ||
        neo_key == NEO_KEY_SPACE) {
      std::string chosen =
          (!ctx->pinyinCands.empty() &&
           ctx->pinyinCandIdx < static_cast<int>(ctx->pinyinCands.size()))
              ? ctx->pinyinCands[ctx->pinyinCandIdx]
              : ctx->pinyinBuf;
      ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
      ctx->inputText.insert(ctx->inputCursor, chosen);
      ctx->inputCursor += chosen.size();
      if (neo_key == NEO_KEY_SPACE) {
        ctx->inputText.insert(ctx->inputCursor, 1, ' ');
        ctx->inputCursor += 1;
      }
      ctx->pinyinBuf.clear();
      ctx->pinyinCands.clear();
      ctx->pinyinCandIdx = 0;
      ctx->pinyinComposing = false;
      ctx->tapActive = false;
      ctx->lastTapKey = -1;
      return 1;
    }
  }

  if (neo_key == NEO_KEY_SPACE) {
    return neoui_input_feed_utf8(" ");
  }
  if (neo_key == NEO_KEY_NONE && !ctx->lastEventText.empty()) {
    return neoui_input_feed_utf8(ctx->lastEventText.c_str());
  }
  if (neo_key == NEO_KEY_NONE && ctx->lastEventKeysym >= 0x20) {
    std::string u = bananarchy::neoKeysymToUtf8(
        static_cast<KeySym>(ctx->lastEventKeysym));
    if (!u.empty()) {
      return neoui_input_feed_utf8(u.c_str());
    }
  }

  if (ctx->inputMode == NEO_INPUT_123) {
    if ((neo_key >= '0' && neo_key <= '9') || neo_key == '*' ||
        neo_key == '+') {
      ctx->tapActive = false;
      ctx->lastTapKey = -1;
      ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
      ctx->inputText.insert(ctx->inputCursor, 1, static_cast<char>(neo_key));
      ctx->inputCursor += 1;
      return 1;
    }
    return 0;
  }

  if (inPinyin && neo_key >= '2' && neo_key <= '9') {
    const char* table = tapTableForKey(NEO_INPUT_ABC_LOWER, neo_key, true, activeLay);
    if (!table || !table[0]) return 0;
    std::vector<std::string> cps = bananarchy::kbd::splitUtf8Codepoints(table);
    int tlen = static_cast<int>(cps.size());
    if (tlen <= 0) return 0;

    if (ctx->tapActive && ctx->lastTapKey == neo_key && !ctx->pinyinBuf.empty()) {
      ctx->tapCycleIdx = (ctx->tapCycleIdx + 1) % tlen;
      ctx->pinyinBuf.pop_back();
    } else {
      ctx->lastTapKey = neo_key;
      ctx->tapCycleIdx = 0;
    }
    const std::string& chosen = cps[ctx->tapCycleIdx];
    if (chosen.size() == 1 &&
        std::isalpha(static_cast<unsigned char>(chosen[0]))) {
      ctx->pinyinBuf.push_back(chosen[0]);
      ctx->pinyinComposing = true;
      ctx->pinyinCands = bananarchy::pinyin::lookupCandidates(ctx->pinyinBuf);
      ctx->pinyinCandIdx = 0;
    } else {
      if (!ctx->pinyinCands.empty() && !ctx->pinyinBuf.empty()) {
        std::string pick = ctx->pinyinCands[ctx->pinyinCandIdx];
        ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
        ctx->inputText.insert(ctx->inputCursor, pick);
        ctx->inputCursor += pick.size();
      }
      ctx->pinyinBuf.clear();
      ctx->pinyinCands.clear();
      ctx->pinyinCandIdx = 0;
      ctx->pinyinComposing = false;
      ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
      ctx->inputText.insert(ctx->inputCursor, chosen);
      ctx->inputCursor += chosen.size();
    }
    ctx->lastTapMs = now;
    ctx->tapActive = (tlen > 1);
    return 1;
  }

  const char* table =
      tapTableForKey(ctx->inputMode, neo_key, ctx->latinFallback, activeLay);
  if (!table || !table[0]) return 0;
  std::vector<std::string> cps = bananarchy::kbd::splitUtf8Codepoints(table);
  int tlen = static_cast<int>(cps.size());
  if (tlen <= 0) return 0;

  ctx->inputCursor = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
  if (ctx->tapActive && ctx->lastTapKey == neo_key && ctx->inputCursor > 0) {
    ctx->tapCycleIdx = (ctx->tapCycleIdx + 1) % tlen;
    size_t prev = bananarchy::prevUtf8Boundary(ctx->inputText, ctx->inputCursor);
    std::string prior = ctx->inputText.substr(0, prev);
    std::string ch = cps[ctx->tapCycleIdx];
    if (shouldCapitalizeNext(prior, ctx->inputMode, neo_key,
                             ctx->latinFallback, activeLay) &&
        isUtf8LetterCp(ch)) {
      ch = toUpperSimpleUtf8(ch);
    }
    ctx->inputText.replace(prev, ctx->inputCursor - prev, ch);
    ctx->inputCursor = prev + ch.size();
  } else {
    ctx->lastTapKey = neo_key;
    ctx->tapCycleIdx = 0;
    std::string prior = ctx->inputText.substr(0, ctx->inputCursor);
    std::string ch = cps[ctx->tapCycleIdx];
    if (shouldCapitalizeNext(prior, ctx->inputMode, neo_key,
                             ctx->latinFallback, activeLay) &&
        isUtf8LetterCp(ch)) {
      ch = toUpperSimpleUtf8(ch);
    }
    ctx->inputText.insert(ctx->inputCursor, ch);
    ctx->inputCursor += ch.size();
  }
  ctx->lastTapMs = now;
  ctx->tapActive = (tlen > 1);
  return 1;
}

int neoui_input_handle_key_event(void) {
  NeoContext* ctx = ensureCtx();
  KeySym ks = static_cast<KeySym>(ctx->lastEventKeysym);
  if ((ctx->lastEventState & ControlMask) && (ks == XK_a || ks == XK_A)) {
    (void)neoui_input_set_text("");
    return 1;
  }
  if (ks == XK_Delete || ks == XK_KP_Delete) {
    (void)neoui_input_delete_forward();
    return 1;
  }
  if (ks == XK_Home || ks == XK_KP_Home) {
    (void)neoui_input_move_home();
    return 1;
  }
  if (ks == XK_End || ks == XK_KP_End) {
    (void)neoui_input_move_end();
    return 1;
  }
  return neoui_input_feed_key(ctx->lastEventKey);
}

const char* neoui_input_candidate_bar(const char* idle_hint) {
  NeoContext* ctx = ensureCtx();
  const auto* activeLay = currentInputLayout(ctx);
  if (ctx->pinyinComposing && !ctx->pinyinBuf.empty()) {
    ctx->retCandBuf = std::string(neoui_input_mode_badge()) + " " +
                      neoui_input_pinyin_candidates();
    return ctx->retCandBuf.c_str();
  }
  if (neoui_input_is_tap_active()) {
    const char* table =
        tapTableForKey(ctx->inputMode, ctx->lastTapKey, ctx->latinFallback, activeLay);
    if (table && table[0]) {
      std::string prefix = std::string(neoui_input_mode_badge()) + " ";
      size_t cur = bananarchy::clampUtf8Cursor(ctx->inputText, ctx->inputCursor);
      size_t prev = bananarchy::prevUtf8Boundary(ctx->inputText, cur);
      std::string preTap = ctx->inputText.substr(0, prev);
      bool up = shouldCapitalizeNext(preTap, ctx->inputMode, ctx->lastTapKey,
                                     ctx->latinFallback, activeLay);
      ctx->retCandBuf = bananarchy::formatMultiTapBarUtf8(
          prefix, table, ctx->tapCycleIdx, up, 7, 21);
      return ctx->retCandBuf.c_str();
    }
  }
  std::string hint = (idle_hint && idle_hint[0])
                         ? idle_hint
                         : neoui_tr("0-9 Type | *:Sym | #:Mode | Back:Del");
  ctx->retCandBuf = std::string(neoui_input_mode_badge()) + " " + hint;
  return ctx->retCandBuf.c_str();
}

int neoui_draw_multitap_bar(int x, int y, int w, int h, const char* idle_hint) {
  if (!gCtx || !gCtx->w || !gCtx->w->dpy || w <= 0 || h <= 0) return 0;
  const auto& spec = gCtx->w->theme.spec;
  bool active = (neoui_input_is_tap_active() != 0);
  neoui_fill_rect(x, y, w, h, active ? spec.bgInputFocus : spec.bgHeader);
  neoui_draw_rect(x, y, w, h, active ? spec.accent : spec.border);
  const char* barStr = neoui_input_candidate_bar(idle_hint);
  neoui_draw_text(NEO_FONT_SMALL, active ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED,
                  x + 6, y, h, barStr, w - 12);
  return 1;
}

// ---------------------------------------------------------------------------
// 6. System & IPC Utilities
// ---------------------------------------------------------------------------

int neoui_send_plugin_cmd(const char* plugin_name, const char* cmd) {
  if (!plugin_name || !plugin_name[0] || !cmd) return 0;
  return bananarchy::sendPluginFifoMsg(plugin_name, cmd) ? 1 : 0;
}

int neoui_vibrate(int duration_ms) {
  int ms = std::clamp(duration_ms, 10, 2000);
  pid_t pid = ::fork();
  if (pid == 0) {
    if (::fork() == 0) {
      ::setsid();
      int nullfd = ::open("/dev/null", O_RDWR);
      if (nullfd >= 0) {
        ::dup2(nullfd, STDIN_FILENO);
        ::dup2(nullfd, STDOUT_FILENO);
        ::dup2(nullfd, STDERR_FILENO);
        if (nullfd > 2) ::close(nullfd);
      }
      char buf[16];
      std::snprintf(buf, sizeof(buf), "%d", ms);
      ::execlp("sxmo_vibrate", "sxmo_vibrate", buf,
               static_cast<char*>(nullptr));
      ::_exit(0);
    }
    ::_exit(0);
  } else if (pid > 0) {
    int st = 0;
    (void)::waitpid(pid, &st, 0);
  }
  return 1;
}

int neoui_now_ms(void) {
  return static_cast<int>(bananarchy::monotonicMs() & 0x7fffffffLL);
}

}  // extern "C"
