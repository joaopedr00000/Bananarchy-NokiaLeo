// SPDX-License-Identifier: GPL-2.0-only
// Fullscreen Passcode Phone Locker DWM Plugin (240x320)
// Verifies numeric passcode against the current user's shadow password hash
// and blocks all keypad, softkey, and power-button bypasses while locked.

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/XF86keysym.h>
#ifndef _EVDEVK
#define _EVDEVK(_v) (0x10081000 + (_v))
#endif
#include <pango/pango.h>
#include <pango/pangoxft.h>

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <crypt.h>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../sxmo-dwm/dwm_plugin.h"
#include "phone_data.h"

namespace {

using namespace bananarchy;

constexpr const char* kLockFlagPath = "/tmp/bananarchy_screen_locked";

inline void wipeSecretString(std::string& s) {
  if (!s.empty()) {
    volatile char* p = &s[0];
    for (size_t i = 0; i < s.size(); ++i) {
      p[i] = 0;
    }
  }
  s.clear();
}

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  // Ignore termination signals while the phone is locked so the locker cannot be killed
  if (::access(kLockFlagPath, F_OK) == 0) {
    return;
  }
  gRunning = 0;
}

std::string readSmallFileTrimmed(const char* path) {
  int fd = ::open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return "";
  }
  char buf[256];
  ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
  ::close(fd);
  if (n <= 0) {
    return "";
  }
  while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
    --n;
  }
  buf[n] = '\0';
  return std::string(buf);
}

void writeSmallFileStr(const char* path, const char* val) {
  int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd >= 0) {
    (void)::write(fd, val, std::strlen(val));
    ::close(fd);
  }
}

void writeSysfsStr(const char* path, const char* val) {
  int fd = ::open(path, O_WRONLY | O_CLOEXEC);
  if (fd >= 0) {
    (void)::write(fd, val, std::strlen(val));
    ::close(fd);
  }
}

bool isLidClosed() {
  return readSmallFileTrimmed("/usr/share/bananarchy/lid-profile") == "flip" &&
         readSmallFileTrimmed("/run/bananarchy/lid-state") == "closed";
}

bool isRecentFlipOpen(long long windowMs = 2000) {
  if (readSmallFileTrimmed("/usr/share/bananarchy/lid-profile") != "flip" ||
      readSmallFileTrimmed("/run/bananarchy/lid-state") != "open") {
    return false;
  }
  std::string s = readSmallFileTrimmed("/run/bananarchy/lid-open-ms");
  if (s.empty()) {
    return false;
  }
  long long openMs = std::atoll(s.c_str());
  struct timespec ts;
  if (::clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return false;
  }
  long long nowMono = static_cast<long long>(ts.tv_sec) * 1000LL + ts.tv_nsec / 1000000LL;
  return (nowMono >= openMs) && ((nowMono - openMs) < windowMs);
}

bool isScreenBlanked() {
  if (isLidClosed()) {
    return true;
  }
  std::string br = readSmallFileTrimmed("/sys/class/backlight/backlight/brightness");
  return (!br.empty() && std::atoi(br.c_str()) <= 0);
}

void blankScreenBacklight() {
  if (isLidClosed() &&
      readSmallFileTrimmed("/run/bananarchy/cover-backlight") == "1") {
    writeSysfsStr("/sys/class/leds/white:kbd_backlight/brightness", "0");
    writeSysfsStr("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor",
                  isAudioPlaybackActive() ? "schedutil" : "powersave");
    writeSysfsStr("/sys/class/devfreq/1c00000.gpu/governor", "powersave");
    runAsyncArgv("/usr/bin/bananarchy-power-policy.sh", "screenoff");
    return;
  }
  std::string cur = readSmallFileTrimmed("/sys/class/backlight/backlight/brightness");
  if (!cur.empty() && std::atoi(cur.c_str()) >= 1) {
    std::string line = std::to_string(std::atoi(cur.c_str())) + "\n";
    writeSmallFileStr("/tmp/sxmo_saved_brightness", line.c_str());
  }
  writeSysfsStr("/sys/class/leds/white:kbd_backlight/brightness", "0");
  writeSysfsStr("/sys/class/backlight/backlight/brightness", "0");
  writeSysfsStr("/sys/class/backlight/backlight/bl_power", "4");
  writeSysfsStr("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor",
                isAudioPlaybackActive() ? "schedutil" : "powersave");
  writeSysfsStr("/sys/class/devfreq/1c00000.gpu/governor", "powersave");
  runAsyncArgv("/usr/bin/bananarchy-power-policy.sh", "screenoff");
}

void wakeScreenBacklight() {
  if (isLidClosed()) {
    runAsyncArgv("/usr/bin/bananarchy-lid-gate.sh", "wake");
    return;
  }
  writeSysfsStr("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", "schedutil");
  writeSysfsStr("/sys/class/devfreq/1c00000.gpu/governor", "simple_ondemand");
  runAsyncArgv("/usr/bin/bananarchy-power-policy.sh", "screenon");
  std::string cur = readSmallFileTrimmed("/tmp/sxmo_saved_brightness");
  int val = std::atoi(cur.c_str());
  if (val < 1) {
    std::string cfgPath = getHomeDir() + "/.config/sxmo/brightness";
    cur = readSmallFileTrimmed(cfgPath.c_str());
    val = std::atoi(cur.c_str());
  }
  if (val < 1) {
    val = 14;
  }
  std::string valStr = std::to_string(val);
  writeSysfsStr("/sys/class/backlight/backlight/bl_power", "0");
  writeSysfsStr("/sys/class/backlight/backlight/brightness", valStr.c_str());

  std::string kbd = readSmallFileTrimmed("/tmp/sxmo_saved_kbd_brightness");
  if (kbd.empty()) {
    std::string kbdCfg = getHomeDir() + "/.config/sxmo/kbd_brightness";
    kbd = readSmallFileTrimmed(kbdCfg.c_str());
  }
  writeSysfsStr("/sys/class/leds/white:kbd_backlight/brightness",
                kbd.empty() ? "255" : kbd.c_str());
}

const char* pickBatteryIcon(int pct, bool charging) {
  if (charging) {
    if (pct < 10) return "\xf3\xb0\xa2\x9f";
    if (pct < 20) return "\xf3\xb0\xa2\x9c";
    if (pct < 30) return "\xf3\xb0\x82\x86";
    if (pct < 40) return "\xf3\xb0\x82\x87";
    if (pct < 50) return "\xf3\xb0\x82\x88";
    if (pct < 60) return "\xf3\xb0\xa2\x9d";
    if (pct < 70) return "\xf3\xb0\x82\x89";
    if (pct < 80) return "\xf3\xb0\xa2\x9e";
    if (pct < 90) return "\xf3\xb0\x82\x8a";
    if (pct < 95) return "\xf3\xb0\x82\x8b";
    return "\xf3\xb0\x82\x85";
  }
  if (pct < 10) return "\xf3\xb1\x83\x8d";
  if (pct < 20) return "\xf3\xb0\x81\xba";
  if (pct < 30) return "\xf3\xb0\x81\xbb";
  if (pct < 40) return "\xf3\xb0\x81\xbc";
  if (pct < 50) return "\xf3\xb0\x81\xbd";
  if (pct < 60) return "\xf3\xb0\x81\xbe";
  if (pct < 70) return "\xf3\xb0\x81\xbf";
  if (pct < 80) return "\xf3\xb0\x82\x80";
  if (pct < 90) return "\xf3\xb0\x82\x81";
  if (pct < 95) return "\xf3\xb0\x82\x82";
  return "\xf3\xb0\x81\xb9";
}

void setSxmoStateFile(const char* st) {
  std::string path = getRuntimeFile("sxmo.state");
  std::string content = std::string(st) + "\n";
  writeSmallFileStr(path.c_str(), content.c_str());
}

bool constantTimeEq(const std::string& a, const std::string& b) {
  if (a.empty() || a.size() != b.size()) {
    return false;
  }
  unsigned char diff = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  }
  return diff == 0;
}

enum class VerifyResult {
  Invalid = 0,
  NormalUser = 1,
  DuressUser = 2,
};

class PasscodeVerifier {
 public:
  PasscodeVerifier() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    sessionSalt_ = (static_cast<uint64_t>(ts.tv_sec) << 32) ^
                   static_cast<uint64_t>(ts.tv_nsec) ^
                   (static_cast<uint64_t>(::getpid()) * 0x9e3779b97f4a7c15ULL);
    int ufd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (ufd >= 0) {
      uint64_t rnd = 0;
      if (::read(ufd, &rnd, sizeof(rnd)) == static_cast<ssize_t>(sizeof(rnd))) {
        sessionSalt_ ^= rnd;
      }
      ::close(ufd);
    }
  }

  void clearSessionCache() {
    hasVerifiedNormal_ = false;
    verifiedNormalLen_ = 0;
    verifiedNormalDigest_ = 0;
    hasVerifiedDuress_ = false;
    verifiedDuressLen_ = 0;
    verifiedDuressDigest_ = 0;
  }

  void forceRefresh() {
    shadowMtime_ = 0;
    shadowSize_ = 0;
    duressMtime_ = -1;
    cachedHash_.clear();
    cachedDuressHash_.clear();
    clearSessionCache();
    refreshIfNeeded();
  }

  void refreshIfNeeded() {
    struct stat st {};
    struct stat dst {};
    time_t curDuressMtime =
        (::stat("/etc/bananarchy_duress.hash", &dst) == 0) ? dst.st_mtim.tv_sec
                                                           : 0;
    if (::stat("/etc/shadow", &st) == 0) {
      if (!cachedHash_.empty() && st.st_mtim.tv_sec == shadowMtime_ &&
          st.st_size == shadowSize_ && curDuressMtime == duressMtime_) {
        return;
      }
      shadowMtime_ = st.st_mtim.tv_sec;
      shadowSize_ = st.st_size;
      duressMtime_ = curDuressMtime;
    }
    clearSessionCache();
    int pipefd[2];
    if (::pipe(pipefd) != 0) {
      return;
    }
    pid_t pid = ::fork();
    if (pid == 0) {
      ::close(pipefd[0]);
      ::dup2(pipefd[1], STDOUT_FILENO);
      int nullfd = ::open("/dev/null", O_RDWR);
      if (nullfd >= 0) {
        ::dup2(nullfd, STDIN_FILENO);
        ::dup2(nullfd, STDERR_FILENO);
        if (nullfd > 2) {
          ::close(nullfd);
        }
      }
      if (pipefd[1] > 2) {
        ::close(pipefd[1]);
      }
      ::execl("/usr/bin/doas", "doas", "-n",
              "/usr/bin/bananarchy-verify-passcode", "--print-hashes", "user",
              static_cast<char*>(nullptr));
      ::_exit(1);
    }
    ::close(pipefd[1]);
    char buf[512];
    ssize_t n = ::read(pipefd[0], buf, sizeof(buf) - 1);
    ::close(pipefd[0]);
    int status = 0;
    if (pid > 0) {
      ::waitpid(pid, &status, 0);
    }
    if (n > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
      buf[n] = '\0';
      cachedDuressHash_.clear();
      std::istringstream ss(buf);
      std::string line;
      while (std::getline(ss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
          line.pop_back();
        }
        if (line.rfind("USER_HASH=", 0) == 0) {
          std::string h = line.substr(10);
          if (!h.empty() && h[0] == '$') {
            cachedHash_ = h;
          }
        } else if (line.rfind("DURESS_HASH=", 0) == 0) {
          std::string h = line.substr(12);
          if (!h.empty() && h[0] == '$') {
            cachedDuressHash_ = h;
          }
        }
      }
    }
  }

  VerifyResult verifyFast(const std::string& candidate) {
    if (candidate.empty()) {
      return VerifyResult::Invalid;
    }
    refreshIfNeeded();
    uint64_t dig = computeSessionDigest(candidate);
    if (hasVerifiedNormal_ && candidate.size() == verifiedNormalLen_ &&
        dig == verifiedNormalDigest_) {
      return VerifyResult::NormalUser;
    }
    if (hasVerifiedDuress_ && candidate.size() == verifiedDuressLen_ &&
        dig == verifiedDuressDigest_) {
      return VerifyResult::DuressUser;
    }
    return VerifyResult::Invalid;
  }

  bool canSkipAutoVerifyLength(size_t len) const {
    if (hasVerifiedNormal_ && cachedDuressHash_.empty()) {
      return len != verifiedNormalLen_;
    }
    if (hasVerifiedNormal_ && hasVerifiedDuress_) {
      return len != verifiedNormalLen_ && len != verifiedDuressLen_;
    }
    return false;
  }

  VerifyResult verify(const std::string& candidate) {
    if (candidate.empty()) {
      return VerifyResult::Invalid;
    }
    VerifyResult fast = verifyFast(candidate);
    if (fast != VerifyResult::Invalid) {
      return fast;
    }
    writeSysfsStr("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor",
                  "schedutil");
    if (!cachedHash_.empty()) {
      char* res = ::crypt(candidate.c_str(), cachedHash_.c_str());
      if (res && constantTimeEq(res, cachedHash_)) {
        hasVerifiedNormal_ = true;
        verifiedNormalLen_ = candidate.size();
        verifiedNormalDigest_ = computeSessionDigest(candidate);
        return VerifyResult::NormalUser;
      }
      if (!cachedDuressHash_.empty()) {
        char* dres = ::crypt(candidate.c_str(), cachedDuressHash_.c_str());
        if (dres && constantTimeEq(dres, cachedDuressHash_)) {
          hasVerifiedDuress_ = true;
          verifiedDuressLen_ = candidate.size();
          verifiedDuressDigest_ = computeSessionDigest(candidate);
          return VerifyResult::DuressUser;
        }
      }
      return VerifyResult::Invalid;
    }
    // Fallback to helper binary via stdin
    int pipefd[2];
    if (::pipe(pipefd) != 0) {
      return VerifyResult::Invalid;
    }
    pid_t pid = ::fork();
    if (pid == 0) {
      ::close(pipefd[1]);
      ::dup2(pipefd[0], STDIN_FILENO);
      int nullfd = ::open("/dev/null", O_WRONLY);
      if (nullfd >= 0) {
        ::dup2(nullfd, STDOUT_FILENO);
        ::dup2(nullfd, STDERR_FILENO);
        if (nullfd > 2) {
          ::close(nullfd);
        }
      }
      if (pipefd[0] > 2) {
        ::close(pipefd[0]);
      }
      ::execl("/usr/bin/doas", "doas", "-n",
              "/usr/bin/bananarchy-verify-passcode", "user",
              static_cast<char*>(nullptr));
      ::_exit(1);
    }
    ::close(pipefd[0]);
    std::string line = candidate + "\n";
    (void)::write(pipefd[1], line.data(), line.size());
    ::close(pipefd[1]);
    int status = 0;
    if (pid > 0 && ::waitpid(pid, &status, 0) > 0 && WIFEXITED(status)) {
      int code = WEXITSTATUS(status);
      if (code == 0) {
        hasVerifiedNormal_ = true;
        verifiedNormalLen_ = candidate.size();
        verifiedNormalDigest_ = computeSessionDigest(candidate);
        return VerifyResult::NormalUser;
      }
      if (code == 10) {
        hasVerifiedDuress_ = true;
        verifiedDuressLen_ = candidate.size();
        verifiedDuressDigest_ = computeSessionDigest(candidate);
        return VerifyResult::DuressUser;
      }
    }
    return VerifyResult::Invalid;
  }

 private:
  uint64_t computeSessionDigest(const std::string& s) const {
    uint64_t h = 0xcbf29ce484222325ULL ^ sessionSalt_;
    for (unsigned char c : s) {
      h ^= static_cast<uint64_t>(c);
      h *= 0x100000001b3ULL;
      h ^= (h >> 32);
    }
    h ^= static_cast<uint64_t>(s.size()) * 0x9e3779b97f4a7c15ULL;
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ULL;
    h = (h ^ (h >> 27)) * 0x94d049bb133111ebULL;
    return h ^ (h >> 31);
  }

  std::string cachedHash_;
  std::string cachedDuressHash_;
  time_t shadowMtime_ = 0;
  off_t shadowSize_ = 0;
  time_t duressMtime_ = -1;
  uint64_t sessionSalt_ = 0;
  bool hasVerifiedNormal_ = false;
  size_t verifiedNormalLen_ = 0;
  uint64_t verifiedNormalDigest_ = 0;
  bool hasVerifiedDuress_ = false;
  size_t verifiedDuressLen_ = 0;
  uint64_t verifiedDuressDigest_ = 0;
};

int countNotifFiles() {
  std::string notifDir = getRuntimeFile("sxmo_notifications");
  DIR* d = ::opendir(notifDir.c_str());
  if (!d) {
    return 0;
  }
  int count = 0;
  struct dirent* ent;
  while ((ent = ::readdir(d)) != nullptr) {
    if (ent->d_name[0] != '.' && ent->d_name[0] != '\0') {
      ++count;
    }
  }
  ::closedir(d);
  return count;
}

int locker_run_main(int argc, char** argv) {
  gRunning = 1;
  bool isPreload = false;
  std::string initCmd = "LOCK";

  for (int i = 1; i < argc; ++i) {
    if (!argv[i]) {
      continue;
    }
    if (std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    } else if (strcasecmp(argv[i], "lock") == 0 ||
               strcasecmp(argv[i], "open") == 0) {
      initCmd = "LOCK";
    } else if (strcasecmp(argv[i], "screenoff") == 0 ||
               strcasecmp(argv[i], "blank") == 0) {
      initCmd = "LOCK_BLANK";
    } else if (strcasecmp(argv[i], "wake") == 0) {
      initCmd = "WAKE";
    } else if (strcasecmp(argv[i], "status") == 0 ||
               strcasecmp(argv[i], "islocked") == 0) {
      return (::access(kLockFlagPath, F_OK) == 0) ? 0 : 1;
    }
  }

  if (sendPluginCommand("locker", isPreload ? "NOP" : initCmd)) {
    return 0;
  }

  int daemonLockFd = acquirePluginDaemonLock("locker");
  if (daemonLockFd < 0) {
    for (int i = 0; i < 10; ++i) {
      ::usleep(30000);
      if (sendPluginCommand("locker", isPreload ? "NOP" : initCmd)) {
        return 0;
      }
    }
    return 0;
  }

  std::string daemonPidPath = getPluginDaemonPidPath("locker");
  std::string activePidPath = getRuntimeFile("xlocker.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("locker");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGHUP, &sa, nullptr);

  NeoWindow neo;
  if (!neo.create("xlocker", "XLocker", "Phone Lock",
                  0, 0, kScreenWidth, kScreenHeight, true,
                  ExposureMask | KeyPressMask | KeyReleaseMask |
                  VisibilityChangeMask | FocusChangeMask | StructureNotifyMask)) {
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
  PangoLayout* layoutNum = neo.layoutNum;
  PangoLayout* layoutMain = neo.layoutMain;
  PangoLayout* layoutSmall = neo.layoutSmall;
  PangoLayout* layoutIcon = neo.layoutIcon;
  PluginTheme& theme = neo.theme;
  initPluginI18n(&theme);

  // Create an extra-large clock layout
  PangoLayout* layoutClock = pango_layout_new(neo.pangoCtx);
  auto updateClockFont = [&]() {
    int clockPx = std::max(28, theme.spec.baseFontSize * 2 + 6);
    std::string fontDescStr =
        theme.spec.fontFace + " Bold " + std::to_string(clockPx) + "px";
    PangoFontDescription* fd =
        pango_font_description_from_string(fontDescStr.c_str());
    pango_layout_set_font_description(layoutClock, fd);
    pango_font_description_free(fd);
  };
  updateClockFont();

  PasscodeVerifier verifier;
  verifier.refreshIfNeeded();

  constexpr int64_t kLockerIdleBlankMs = 10000;
  bool visible = false;
  bool grabHeld = false;
  bool wasScreenBlanked = isScreenBlanked();
  std::string passcode;
  std::string statusMsg;
  bool statusIsError = false;
  int failedAttempts = 0;
  int64_t cooldownUntilMs = 0;
  int64_t statusClearAtMs = 0;
  int64_t lockActivatedMs = 0;
  int64_t lastActivityMs = 0;
  int64_t autoVerifyAtMs = 0;
  int lastRenderedMin = -1;

  int cachedPctVal = -1;
  bool cachedIsCharging = false;
  int cachedNotifCount = 0;
  int64_t lastStatusPollMs = 0;

  auto refreshStatusCache = [&](bool force) {
    int64_t now = nowMs();
    if (!force && lastStatusPollMs > 0 && (now - lastStatusPollMs) < 10000) {
      return;
    }
    lastStatusPollMs = now;
    std::string cap = readSmallFileTrimmed("/sys/class/power_supply/pm8916-bms-vm/capacity");
    if (cap.empty()) {
      cap = readSmallFileTrimmed("/sys/class/power_supply/battery/capacity");
    }
    std::string batStatus = readSmallFileTrimmed("/sys/class/power_supply/pm8916-bms-vm/status");
    if (batStatus.empty()) {
      batStatus = readSmallFileTrimmed("/sys/class/power_supply/battery/status");
    }
    std::string chgrOnline = readSmallFileTrimmed("/sys/class/power_supply/pm8916-lbc-chgr/online");
    cachedPctVal = cap.empty() ? -1 : std::clamp(std::atoi(cap.c_str()), 0, 100);
    cachedIsCharging = (batStatus == "Charging" || batStatus == "Full" || chgrOnline == "1");
    if (chgrOnline == "0") {
      cachedIsCharging = false;
    }
    cachedNotifCount = countNotifFiles();
  };

  auto isCallScreenVisible = [&]() -> bool {
    return isPidFileAlive(getRuntimeFile("xcallscreen.pid"));
  };

  auto isAlarmOverlayVisible = [&]() -> bool {
    return isPidFileAlive("/tmp/xalarm_ringing.pid") ||
           isPidFileAlive("/tmp/xcalendar_alarm.pid");
  };

  auto isPriorityOverlayVisible = [&]() -> bool {
    return isCallScreenVisible() || isAlarmOverlayVisible();
  };

  Atom lockReadyAtom = XInternAtom(dpy, "_BANANARCHY_LOCK_READY", False);
  auto setLockReady = [&](bool ready) {
    if (lockReadyAtom == None) {
      return;
    }
    if (ready) {
      uint32_t v = 1;
      XChangeProperty(dpy, DefaultRootWindow(dpy), lockReadyAtom, XA_CARDINAL, 32,
                      PropModeReplace, reinterpret_cast<const unsigned char*>(&v), 1);
      XChangeProperty(dpy, win, lockReadyAtom, XA_CARDINAL, 32,
                      PropModeReplace, reinterpret_cast<const unsigned char*>(&v), 1);
    } else {
      XDeleteProperty(dpy, DefaultRootWindow(dpy), lockReadyAtom);
      XDeleteProperty(dpy, win, lockReadyAtom);
    }
  };

  auto grabLockerInput = [&]() {
    if (!visible || isPriorityOverlayVisible()) {
      return;
    }
    if (!isLidClosed()) {
      XRaiseWindow(dpy, win);
    }
    XSetInputFocus(dpy, win, RevertToParent, CurrentTime);
    XFlush(dpy);
    grabHeld = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
      if (XGrabKeyboard(dpy, win, True, GrabModeAsync, GrabModeAsync,
                        CurrentTime) == GrabSuccess) {
        grabHeld = true;
        break;
      }
      ::usleep(3000);
    }
    XGrabPointer(dpy, win, True, ButtonPressMask | ButtonReleaseMask,
                 GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
    if (grabHeld) {
      setLockReady(true);
    }
    XFlush(dpy);
  };

  auto releaseLockerGrab = [&]() {
    if (grabHeld) {
      XUngrabKeyboard(dpy, CurrentTime);
      XUngrabPointer(dpy, CurrentTime);
      grabHeld = false;
      XFlush(dpy);
    }
  };

  auto closeOtherOverlays = [&](bool keepCallScreen = false) {
    closeOtherPlugins("locker", keepCallScreen ? "callscreen" : nullptr);
    sendPluginCommand("dmenu", "CLOSE");
    sendPluginCommand("xdrawer", "CLOSE");
    ::unlink("/tmp/dwm_plugin_dmenu.active");
  };

  auto render = [&]() {
    if (!visible || isScreenBlanked()) {
      return;
    }

    int64_t now = nowMs();
    if (statusClearAtMs > 0 && now >= statusClearAtMs && cooldownUntilMs <= now) {
      statusMsg.clear();
      statusIsError = false;
      statusClearAtMs = 0;
    }

    refreshStatusCache(false);

    // Background fill
    XSetForeground(dpy, gc, theme.spec.bgMain);
    XFillRectangle(dpy, pix, gc, 0, 0, kScreenWidth, kScreenHeight);

    // Top bar strip (24px)
    XSetForeground(dpy, gc, theme.spec.bgHeader);
    XFillRectangle(dpy, pix, gc, 0, 0, kScreenWidth, 24);
    XSetForeground(dpy, gc, theme.spec.border);
    XDrawLine(dpy, pix, gc, 0, 23, kScreenWidth, 23);

    neo.drawPango(layoutIcon, &theme.colYellow, 8, 0, 24, kIconLock);
    neo.drawPango(layoutSmall, &theme.colLight, 26, 0, 24, _("Locked"));

    int pctVal = cachedPctVal;
    bool isCharging = cachedIsCharging;
    if (pctVal >= 0) {
      std::string batText = std::string(pickBatteryIcon(pctVal, isCharging)) +
                            " " + std::to_string(pctVal) + "%";
      int bw = neo.pangoWidth(layoutSmall, batText);
      XftColor* batCol = &theme.colLight;
      if (isCharging && pctVal >= 95) {
        batCol = &theme.colGreen;
      } else if (!isCharging && pctVal < 20) {
        batCol = &theme.colRed;
      } else if (!isCharging && pctVal < 50) {
        batCol = &theme.colYellow;
      }
      neo.drawPango(layoutSmall, batCol, kScreenWidth - bw - 8, 0, 24, batText);
    }

    // Current time and date
    refreshLocalTimezone();
    std::time_t t = std::time(nullptr);
    struct tm tmNow {};
    localtime_r(&t, &tmNow);
    lastRenderedMin = tmNow.tm_hour * 60 + tmNow.tm_min;
    char timeBuf[32];
    std::strftime(timeBuf, sizeof(timeBuf), "%H:%M", &tmNow);
    const char* dateStr = neoui_format_date_short(
        tmNow.tm_wday, tmNow.tm_mday, tmNow.tm_mon, tmNow.tm_year + 1900);

    neo.drawPango(layoutClock, &theme.colWhite, 0, 34, 42, timeBuf,
                  kScreenWidth, 1);
    neo.drawPango(layoutMain, &theme.colMuted, 0, 78, 22,
                  dateStr ? dateStr : "", kScreenWidth, 1);

    // Notification badge (count only, no private content exposed on lockscreen)
    int notifCount = cachedNotifCount;
    if (notifCount > 0) {
      char nBuf[96];
      std::snprintf(nBuf, sizeof(nBuf),
                    P_("%d notification", "%d notifications", notifCount),
                    notifCount);
      std::string nstr = std::string(kIconBell) + "  " + nBuf;
      int pillW = std::min(200, neo.pangoWidth(layoutSmall, nstr) + 20);
      int pillX = (kScreenWidth - pillW) / 2;
      XSetForeground(dpy, gc, theme.spec.bgAltOdd);
      XFillRectangle(dpy, pix, gc, pillX, 105, pillW, 22);
      XSetForeground(dpy, gc, theme.spec.border);
      XDrawRectangle(dpy, pix, gc, pillX, 105, pillW - 1, 21);
      neo.drawPango(layoutSmall, &theme.colYellow, pillX, 105, 22, nstr,
                    pillW, 1);
    }

    // Passcode entry card
    int cardX = 18;
    int cardY = 136;
    int cardW = kScreenWidth - 36;
    int cardH = 54;
    bool inCooldown = (cooldownUntilMs > now);

    uint32_t boxBg = theme.spec.bgInput;
    uint32_t boxBorder = statusIsError ? theme.spec.danger
                                       : (passcode.empty() ? theme.spec.border
                                                           : theme.spec.selBg);
    XSetForeground(dpy, gc, boxBg);
    XFillRectangle(dpy, pix, gc, cardX, cardY, cardW, cardH);
    XSetForeground(dpy, gc, boxBorder);
    XDrawRectangle(dpy, pix, gc, cardX, cardY, cardW - 1, cardH - 1);
    if (!passcode.empty() || statusIsError) {
      XDrawRectangle(dpy, pix, gc, cardX + 1, cardY + 1, cardW - 3, cardH - 3);
    }

    std::string labelStr = std::string(kIconKey) + "  " + _("Enter Passcode");
    neo.drawPango(layoutSmall, &theme.colMuted, cardX, cardY + 4, 18,
                  labelStr, cardW, 1);

    if (inCooldown) {
      int remSec = static_cast<int>((cooldownUntilMs - now + 999) / 1000);
      char wBuf[64];
      std::snprintf(wBuf, sizeof(wBuf), _("Locked out (%ds)"), remSec);
      neo.drawPango(layoutMain, &theme.colRed, cardX + 6, cardY + 24, 24,
                    wBuf, cardW - 12, 1);
    } else if (!passcode.empty()) {
      std::string masked;
      for (size_t i = 0; i < passcode.size(); ++i) {
        if (i > 0) {
          masked += ' ';
        }
        masked += '*';
      }
      neo.drawPango(layoutNum, &theme.colYellow, cardX + 6, cardY + 22, 26,
                    masked, cardW - 12, 1);
    } else if (!statusMsg.empty()) {
      XftColor* stCol = statusIsError ? &theme.colRed : &theme.colLight;
      neo.drawPango(layoutMain, stCol, cardX + 6, cardY + 24, 24,
                    statusMsg, cardW - 12, 1);
    } else {
      neo.drawPango(layoutSmall, &theme.colMuted, cardX + 6, cardY + 25, 22,
                    _("Type 0-9 on keypad"), cardW - 12, 1);
    }

    // Visual keypad grid hint / status panel
    int infoX = 18;
    int infoY = 202;
    int infoW = kScreenWidth - 36;
    int infoH = 74;
    XSetForeground(dpy, gc, theme.spec.bgAltEven);
    XFillRectangle(dpy, pix, gc, infoX, infoY, infoW, infoH);
    XSetForeground(dpy, gc, theme.spec.border);
    XDrawRectangle(dpy, pix, gc, infoX, infoY, infoW - 1, infoH - 1);

    neo.drawPango(layoutSmall, &theme.colLight, infoX + 8, infoY + 8, 18,
                  std::string(kIconShield) + "  " + _("Device Protected"),
                  infoW - 16, 1);
    neo.drawPango(layoutSmall, &theme.colMuted, infoX + 8, infoY + 30, 18,
                  _("Enter user numeric password"), infoW - 16, 1);
    neo.drawPango(layoutSmall, &theme.colMuted, infoX + 8, infoY + 48, 18,
                  _("End/Power: turn screen off"), infoW - 16, 1);

    // Bottom softkey bar (Y=294..320)
    neo.drawSoftbar(_("Unlock"), _("OK"),
                    passcode.empty() ? _("Sleep") : _("Clear"),
                    &theme.colYellow);

    neo.present();
  };

  auto activateDuressMode = [&]() {
    writeSmallFileStr(kDuressModeFlagPath, "1\n");
    (void)std::system("/usr/bin/bananarchy-duress-activate >/dev/null 2>&1");
    neo.reloadTheme();
    updateClockFont();
  };

  auto unlockPhone = [&](bool isDuressUnlock) {
    if (isDuressUnlock) {
      activateDuressMode();
    }
    wipeSecretString(passcode);
    statusMsg.clear();
    statusIsError = false;
    failedAttempts = 0;
    cooldownUntilMs = 0;
    autoVerifyAtMs = 0;
    setLockReady(false);
    ::unlink(kLockFlagPath);
    ::unlink(activePidPath.c_str());
    releaseLockerGrab();
    if (visible) {
      XUnmapWindow(dpy, win);
      XFlush(dpy);
      visible = false;
    }
    writeSoftkeySuppress(nowMs() + 120);
    setSxmoStateFile("unlock");
    wakeScreenBacklight();
    wasScreenBlanked = false;
    runAsyncCmd("sxmo_hook_unlock.sh >/dev/null 2>&1");
  };

  auto lockPhone = [&](bool blankDisplay) {
    bool alreadyVisible = visible;
    bool alreadyClosedBlanked =
        blankDisplay && isLidClosed() && alreadyVisible && wasScreenBlanked;
    bool hadActiveCall = isCallActiveOrRingingFast() || isCallScreenVisible();
    bool keepCall = (!blankDisplay || alreadyClosedBlanked) && hadActiveCall;
    writeSmallFileStr(kLockFlagPath, "1\n");
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    if (blankDisplay && !alreadyClosedBlanked) {
      if (hadActiveCall) {
        sendPluginCommand("callscreen", "HANGUP_CLOSE");
        ::unlink("/tmp/sxmo_call_ringing");
        ::unlink("/tmp/sxmo_active_call");
        runAsyncArgv("sxmo_modemcall.sh", "hangup", "all");
      } else if (isCallScreenVisible()) {
        sendPluginCommand("callscreen", "CLOSE");
      }
    }
    closeOtherOverlays(keepCall);
    verifier.refreshIfNeeded();
    int64_t now = nowMs();
    lastActivityMs = now;
    autoVerifyAtMs = 0;
    if (!alreadyVisible || blankDisplay) {
      wipeSecretString(passcode);
      statusMsg.clear();
      statusIsError = false;
      lockActivatedMs = now;
      writeSoftkeySuppress(now + 120);
    }
    if (!visible) {
      XMapRaised(dpy, win);
      XMoveResizeWindow(dpy, win, 0, 0, kScreenWidth, kScreenHeight);
      XSync(dpy, False);
      visible = true;
    }
    if (keepCall && !isLidClosed()) {
      if (grabHeld) {
        XUngrabKeyboard(dpy, CurrentTime);
        XUngrabPointer(dpy, CurrentTime);
        XSync(dpy, False);
        grabHeld = false;
      }
    } else {
      grabLockerInput();
    }
    if (blankDisplay || isLidClosed()) {
      setSxmoStateFile("screenoff");
      blankScreenBacklight();
      wasScreenBlanked = true;
    } else {
      setSxmoStateFile("lock");
      wakeScreenBacklight();
      wasScreenBlanked = false;
      refreshStatusCache(true);
      render();
      if (keepCall) {
        sendPluginCommand("callscreen", "RAISE");
      }
    }
  };

  auto submitPasscode = [&](bool explicitSubmit) {
    autoVerifyAtMs = 0;
    int64_t now = nowMs();
    if (cooldownUntilMs > now) {
      render();
      return;
    }
    if (passcode.empty()) {
      if (explicitSubmit) {
        statusMsg = "Enter passcode";
        statusIsError = false;
        statusClearAtMs = now + 1500;
        render();
      }
      return;
    }
    VerifyResult vres = verifier.verify(passcode);
    if (vres == VerifyResult::NormalUser) {
      unlockPhone(false);
      return;
    }
    if (vres == VerifyResult::DuressUser) {
      unlockPhone(true);
      return;
    }
    if (explicitSubmit || passcode.size() >= 32) {
      wipeSecretString(passcode);
      ++failedAttempts;
      statusIsError = true;
      runAsyncCmd("sxmo_vibrate 80 >/dev/null 2>&1");
      if (failedAttempts >= 5) {
        cooldownUntilMs = now + 10000;
        statusMsg = _("Locked out (10s)");
        statusClearAtMs = cooldownUntilMs;
      } else {
        statusMsg = _("Wrong passcode");
        statusClearAtMs = now + 1800;
      }
      render();
    }
  };

  auto handleKeyInput = [&](unsigned int kc, unsigned int state, KeySym sym) {
    if (!visible || isLidClosed()) {
      return;
    }
    int64_t now = nowMs();
    lastActivityMs = now;
    if (isScreenBlanked()) {
      setSxmoStateFile("lock");
      wakeScreenBacklight();
      wasScreenBlanked = false;
      lockActivatedMs = now;
      refreshStatusCache(true);
      render();
      return;
    }
    if (now - lockActivatedMs < 40) {
      return;
    }

    // Power / End Call / Sleep button blanks the screen while remaining locked
    if (kc == 124 || sym == XF86XK_PowerOff || sym == XF86XK_Sleep ||
        sym == XF86XK_Standby || sym == XF86XK_Suspend ||
        sym == XF86XK_HangupPhone || sym == XK_Cancel ||
        sym == _EVDEVK(0x74) || sym == _EVDEVK(0x8e) ||
        sym == XK_Escape) {
      if (isCallActiveOrRingingFast() || isCallScreenVisible()) {
        sendPluginCommand("callscreen", "HANGUP_CLOSE");
        ::unlink("/tmp/sxmo_call_ringing");
        ::unlink("/tmp/sxmo_active_call");
        runAsyncArgv("sxmo_modemcall.sh", "hangup", "all");
      }
      wipeSecretString(passcode);
      statusMsg.clear();
      statusIsError = false;
      autoVerifyAtMs = 0;
      setSxmoStateFile("screenoff");
      blankScreenBacklight();
      wasScreenBlanked = true;
      return;
    }

    // Left softkey: explicit Unlock attempt
    if (isLeftSoftkey(sym, kc)) {
      submitPasscode(true);
      return;
    }

    // Right softkey: Clear last digit, or blank screen if empty
    if (isRightSoftkey(sym, kc)) {
      autoVerifyAtMs = 0;
      if (!passcode.empty()) {
        passcode.pop_back();
        render();
      } else {
        setSxmoStateFile("screenoff");
        blankScreenBacklight();
        wasScreenBlanked = true;
      }
      return;
    }

    // Backspace / Left arrow: delete last digit
    if (sym == XK_BackSpace || sym == XK_Delete ||
        sym == XK_Left || sym == XK_KP_Left) {
      autoVerifyAtMs = 0;
      if (!passcode.empty()) {
        passcode.pop_back();
        render();
      }
      return;
    }

    // Enter / Center OK / Call / Pound (#): explicit Unlock attempt
    if (sym == XK_Return || sym == XK_KP_Enter ||
        sym == XF86XK_Phone || sym == XF86XK_PickupPhone ||
        sym == XF86XK_Send || isPoundKey(sym, kc)) {
      submitPasscode(true);
      return;
    }

    // Numeric digits 0-9
    char ch = mapDialKey(sym, kc, state);
    if (ch >= '0' && ch <= '9') {
      if (cooldownUntilMs > now) {
        render();
        return;
      }
      if (passcode.size() < 32) {
        passcode.push_back(ch);
        statusMsg.clear();
        statusIsError = false;
        render();
        if (passcode.size() >= 4) {
          VerifyResult fastRes = verifier.verifyFast(passcode);
          if (fastRes == VerifyResult::NormalUser ||
              fastRes == VerifyResult::DuressUser) {
            autoVerifyAtMs = 0;
            unlockPhone(fastRes == VerifyResult::DuressUser);
            return;
          }
          if (!verifier.canSkipAutoVerifyLength(passcode.size())) {
            autoVerifyAtMs = nowMs() + 220;
          } else {
            autoVerifyAtMs = 0;
          }
        } else {
          autoVerifyAtMs = 0;
        }
      }
      return;
    }
  };

  if (!isPreload) {
    lockPhone(initCmd == "LOCK_BLANK");
  } else if (::access(kLockFlagPath, F_OK) == 0) {
    lockPhone(false);
  }

  int xfd = ConnectionNumber(dpy);
  bool callWasActive = false;

  while (gRunning) {
    bool blankNow = isScreenBlanked();
    if (wasScreenBlanked && !blankNow) {
      wasScreenBlanked = false;
      int64_t now = nowMs();
      lastActivityMs = now;
      refreshStatusCache(true);
    } else if (blankNow) {
      wasScreenBlanked = true;
    }

    if (fifoFd >= 0) {
      for (const std::string& cmd : readFifoLines(fifoFd)) {
        if (cmd == "NOP") {
          continue;
        }
        if (cmd == "RELOAD_HASH") {
          verifier.forceRefresh();
          continue;
        }
        if (cmd == "RELOAD_THEME") {
          neo.reloadTheme();
          updateClockFont();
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
        if (cmd == "LOCK" || cmd == "OPEN" || cmd.rfind("OPEN ", 0) == 0) {
          if (cmd == "OPEN screenoff" || cmd == "OPEN blank") {
            lockPhone(true);
          } else {
            lockPhone(false);
          }
          continue;
        }
        if (cmd == "LOCK_BLANK" || cmd == "SCREENOFF" || cmd == "BLANK") {
          if (isRecentFlipOpen()) {
            continue;
          }
          lockPhone(true);
          continue;
        }
        if (cmd == "WAKE") {
          if (isLidClosed()) {
            runAsyncArgv("/usr/bin/bananarchy-lid-gate.sh", "wake");
            continue;
          }
          if (::access(kLockFlagPath, F_OK) == 0 || visible) {
            bool keepCall = isCallActiveOrRingingFast() || isCallScreenVisible();
            bool keepAlarm = isAlarmOverlayVisible();
            if (!visible) {
              lockPhone(false);
            } else {
              bool wasBlank = wasScreenBlanked || isScreenBlanked();
              if (wasBlank) {
                closeOtherOverlays(keepCall);
              }
              setSxmoStateFile("lock");
              wakeScreenBacklight();
              wasScreenBlanked = false;
              lastActivityMs = nowMs();
              if (wasBlank) {
                refreshStatusCache(true);
              }
              if (keepCall || keepAlarm) {
                if (grabHeld) {
                  XUngrabKeyboard(dpy, CurrentTime);
                  XUngrabPointer(dpy, CurrentTime);
                  XSync(dpy, False);
                  grabHeld = false;
                }
              } else if (!grabHeld) {
                grabLockerInput();
              }
              render();
              if (keepCall) {
                sendPluginCommand("callscreen", "RAISE");
              } else if (keepAlarm) {
                if (isPidFileAlive("/tmp/xalarm_ringing.pid")) {
                  sendPluginCommand("alarm", "RAISE");
                }
                if (isPidFileAlive("/tmp/xcalendar_alarm.pid")) {
                  sendPluginCommand("calendar", "RAISE");
                }
              }
            }
          }
          continue;
        }
        if (cmd == "RAISE") {
          if (::access(kLockFlagPath, F_OK) == 0) {
            if (!visible) {
              lockPhone(false);
            } else if (!isPriorityOverlayVisible()) {
              XMapRaised(dpy, win);
              grabLockerInput();
              render();
            }
          }
          continue;
        }
        if (cmd == "REFRESH_TIME") {
          refreshLocalTimezone();
          lastRenderedMin = -1;
          if (visible && !isScreenBlanked() && !isLidClosed() && !isPriorityOverlayVisible()) {
            render();
            XFlush(dpy);
          }
          continue;
        }
        if (cmd == "UNGRAB") {
          if (grabHeld) {
            XUngrabKeyboard(dpy, CurrentTime);
            XUngrabPointer(dpy, CurrentTime);
            XSync(dpy, False);
            grabHeld = false;
          }
          continue;
        }
        if (cmd.rfind("KEY ", 0) == 0) {
          unsigned int kc = 0;
          unsigned int st = 0;
          if (std::sscanf(cmd.c_str() + 4, "%u %u", &kc, &st) >= 1 && kc > 0) {
            if (!grabHeld && visible && !isPriorityOverlayVisible()) {
              grabLockerInput();
            }
            KeySym sym = XKeycodeToKeysym(dpy, static_cast<KeyCode>(kc), 0);
            handleKeyInput(kc, st, sym);
          }
          continue;
        }
        if (cmd.rfind("VERIFY ", 0) == 0) {
          std::string code = trimStr(cmd.substr(7));
          VerifyResult vres =
              (cooldownUntilMs <= nowMs()) ? verifier.verify(code)
                                           : VerifyResult::Invalid;
          if (vres == VerifyResult::NormalUser ||
              vres == VerifyResult::DuressUser) {
            unlockPhone(vres == VerifyResult::DuressUser);
          } else {
            wipeSecretString(passcode);
            ++failedAttempts;
            statusIsError = true;
            if (failedAttempts >= 5) {
              cooldownUntilMs = nowMs() + 10000;
              statusMsg = "Locked out (10s)";
              statusClearAtMs = cooldownUntilMs;
            } else {
              statusMsg = "Wrong passcode";
              statusClearAtMs = nowMs() + 1800;
            }
            if (visible) {
              render();
            }
          }
          continue;
        }
        // A trusted unlock path removes the lock flag before sending CLOSE.
        // If the flag is gone, release any stale locker grab/window immediately;
        // otherwise ignore CLOSE so user scripts cannot dismiss the lockscreen.
        if(cmd == "CLOSE" || cmd == "UNLOCK") {
          if(::access(kLockFlagPath, F_OK) != 0 && (visible || grabHeld)) {
            unlockPhone(false);
          }
          continue;
        }
      }
    }

    if (visible) {
      if (neo.checkReloadTheme()) {
        updateClockFont();
        render();
      }
      bool callNow = isPriorityOverlayVisible();
      if (callNow && !callWasActive) {
        releaseLockerGrab();
      } else if (!callNow && callWasActive) {
        grabLockerInput();
        render();
      } else if (!callNow && !grabHeld &&
                 (!isScreenBlanked() || isLidClosed())) {
        grabLockerInput();
      }
      callWasActive = callNow;
    }

    while (XPending(dpy) > 0) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (ev.type == Expose) {
        if (visible && ev.xexpose.count == 0 && !isScreenBlanked()) {
          render();
        }
      } else if (ev.type == UnmapNotify) {
        if (visible && ::access(kLockFlagPath, F_OK) == 0 &&
            !isCallScreenVisible()) {
          XMapRaised(dpy, win);
          grabLockerInput();
          if (!isScreenBlanked()) {
            render();
          }
        }
      } else if (ev.type == VisibilityNotify) {
        if (visible && ev.xvisibility.state != VisibilityUnobscured &&
            ::access(kLockFlagPath, F_OK) == 0 && !isCallScreenVisible() &&
            !isScreenBlanked()) {
          XRaiseWindow(dpy, win);
          if (!grabHeld) {
            grabLockerInput();
          }
          render();
        }
      } else if (ev.type == FocusOut) {
        if (visible && ::access(kLockFlagPath, F_OK) == 0 &&
            !isCallScreenVisible() && !isScreenBlanked() &&
            ev.xfocus.mode == NotifyNormal) {
          grabLockerInput();
        }
      } else if (ev.type == KeyPress) {
        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        handleKeyInput(ev.xkey.keycode, ev.xkey.state, sym);
      }
    }

    if (visible && autoVerifyAtMs > 0 && !isScreenBlanked()) {
      int64_t now = nowMs();
      if (now >= autoVerifyAtMs) {
        autoVerifyAtMs = 0;
        if (passcode.size() >= 4) {
          submitPasscode(false);
        }
      }
    }

    if (visible && !isScreenBlanked()) {
      int64_t now = nowMs();
      bool callActive = isCallScreenVisible() || isCallActiveOrRingingFast();
      if (lastActivityMs <= 0 || callActive) {
        lastActivityMs = now;
      }
      if (!callActive && now - lastActivityMs >= kLockerIdleBlankMs) {
        passcode.clear();
        statusMsg.clear();
        statusIsError = false;
        autoVerifyAtMs = 0;
        setSxmoStateFile("screenoff");
        blankScreenBacklight();
        wasScreenBlanked = true;
      } else {
        if (callActive) {
          if (grabHeld) {
            XUngrabKeyboard(dpy, CurrentTime);
            XUngrabPointer(dpy, CurrentTime);
            XSync(dpy, False);
            grabHeld = false;
          }
        } else if (!grabHeld) {
          grabLockerInput();
        }
        refreshLocalTimezone();
        std::time_t t = std::time(nullptr);
        struct tm tmNow {};
        localtime_r(&t, &tmNow);
        int curMin = tmNow.tm_hour * 60 + tmNow.tm_min;
        if (curMin != lastRenderedMin || cooldownUntilMs > now ||
            (statusClearAtMs > 0 && now >= statusClearAtMs)) {
          if (curMin != lastRenderedMin) {
            refreshStatusCache(true);
          }
          render();
        }
      }
    }

    int timeoutMs = -1;
    if (visible && !isScreenBlanked() && !isCallScreenVisible() &&
        !grabHeld) {
      timeoutMs = 35;
    } else if (visible && !isScreenBlanked()) {
      int64_t now = nowMs();
      int64_t idleRemMs = std::max<int64_t>(50, (lastActivityMs + kLockerIdleBlankMs) - now);
      if (cooldownUntilMs > now) {
        timeoutMs = 250;
      } else if (statusClearAtMs > now) {
        timeoutMs = static_cast<int>(
            std::clamp<int64_t>(statusClearAtMs - now, 100, 5000));
      } else {
        std::time_t t = std::time(nullptr);
        struct tm tmNow {};
        localtime_r(&t, &tmNow);
        timeoutMs = std::max(1, 60 - tmNow.tm_sec) * 1000;
      }
      if (idleRemMs < timeoutMs) {
        timeoutMs = static_cast<int>(idleRemMs);
      }
      if (autoVerifyAtMs > 0) {
        int64_t autoRem = std::max<int64_t>(10, autoVerifyAtMs - now);
        if (autoRem < timeoutMs) {
          timeoutMs = static_cast<int>(autoRem);
        }
      }
    }

    struct pollfd pfds[2] {};
    pfds[0].fd = xfd;
    pfds[0].events = POLLIN;
    pfds[1].fd = fifoFd;
    pfds[1].events = POLLIN;
    int pr = ::poll(pfds, (fifoFd >= 0) ? 2 : 1, timeoutMs);
    if (pr < 0 && errno != EINTR) {
      break;
    }
    if (pfds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) {
      break;
    }
  }

  g_object_unref(layoutClock);
  releaseLockerGrab();
  if (fifoFd >= 0) {
    ::close(fifoFd);
  }
  if (daemonLockFd >= 0) {
    ::close(daemonLockFd);
  }
  ::unlink(getPluginFifoPath("locker").c_str());
  ::unlink(daemonPidPath.c_str());
  return 0;
}

int locker_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("locker", "--preload");
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "locker",
  "Fullscreen numeric passcode phone locker verified against shadow password",
  locker_plugin_init,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  locker_run_main
};
