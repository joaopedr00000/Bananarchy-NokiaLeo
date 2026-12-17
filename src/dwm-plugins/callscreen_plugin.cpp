// SPDX-License-Identifier: GPL-2.0-only
// CallScreen DWM Plugin - Unified X11 Incoming & In-Call UI for Bananarchy (240x320)

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/XF86keysym.h>
#ifndef _EVDEVK
#define _EVDEVK(_v) (0x10081000 + (_v))
#endif
#include <alsa/asoundlib.h>
#include <pango/pango.h>
#include <pango/pangoxft.h>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "../sxmo-dwm/dwm_plugin.h"
#include "phone_data.h"
#include "plugin_i18n.h"

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

class AlsaCallControl {
 public:
  AlsaCallControl() {
    if (snd_ctl_open(&ctl_, "hw:0", 0) < 0) {
      ctl_ = nullptr;
    }
  }

  ~AlsaCallControl() {
    if (ctl_) {
      snd_ctl_close(ctl_);
    }
  }

  long getInteger(const char* name, long fallback = 0) const {
    if (!ctl_) {
      return fallback;
    }
    snd_ctl_elem_id_t* id = nullptr;
    snd_ctl_elem_value_t* val = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);
    snd_ctl_elem_value_set_id(val, id);
    if (snd_ctl_elem_read(ctl_, val) < 0) {
      return fallback;
    }
    return snd_ctl_elem_value_get_integer(val, 0);
  }

  bool setInteger(const char* name, long v) {
    if (!ctl_) {
      return false;
    }
    snd_ctl_elem_id_t* id = nullptr;
    snd_ctl_elem_value_t* val = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);
    snd_ctl_elem_value_set_id(val, id);
    snd_ctl_elem_value_set_integer(val, 0, v);
    return snd_ctl_elem_write(ctl_, val) >= 0;
  }

  bool getBoolean(const char* name, bool fallback = true) const {
    if (!ctl_) {
      return fallback;
    }
    snd_ctl_elem_id_t* id = nullptr;
    snd_ctl_elem_value_t* val = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);
    snd_ctl_elem_value_set_id(val, id);
    if (snd_ctl_elem_read(ctl_, val) < 0) {
      return fallback;
    }
    return snd_ctl_elem_value_get_boolean(val, 0) != 0;
  }

  bool setBoolean(const char* name, bool v) {
    if (!ctl_) {
      return false;
    }
    snd_ctl_elem_id_t* id = nullptr;
    snd_ctl_elem_value_t* val = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);
    snd_ctl_elem_value_set_id(val, id);
    snd_ctl_elem_value_set_boolean(val, 0, v ? 1 : 0);
    return snd_ctl_elem_write(ctl_, val) >= 0;
  }

  unsigned int getEnum(const char* name, unsigned int fallback = 0) const {
    if (!ctl_) {
      return fallback;
    }
    snd_ctl_elem_id_t* id = nullptr;
    snd_ctl_elem_value_t* val = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);
    snd_ctl_elem_value_set_id(val, id);
    if (snd_ctl_elem_read(ctl_, val) < 0) {
      return fallback;
    }
    return snd_ctl_elem_value_get_enumerated(val, 0);
  }

  bool setEnum(const char* name, unsigned int v) {
    if (!ctl_) {
      return false;
    }
    snd_ctl_elem_id_t* id = nullptr;
    snd_ctl_elem_value_t* val = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);
    snd_ctl_elem_value_set_id(val, id);
    snd_ctl_elem_value_set_enumerated(val, 0, v);
    return snd_ctl_elem_write(ctl_, val) >= 0;
  }

 private:
  snd_ctl_t* ctl_ = nullptr;
};

enum class CallState {
  Idle = 0,
  Incoming = 1,
  Outgoing = 2,
  Active = 3,
  Ended = 4,
  SelectSim = 5,
};

std::string formatTimerSec(int totalSec) {
  if (totalSec < 0) {
    totalSec = 0;
  }
  char buf[32];
  if (totalSec >= 3600) {
    std::snprintf(buf, sizeof(buf), "%d:%02d:%02d",
                  totalSec / 3600, (totalSec % 3600) / 60, totalSec % 60);
  } else {
    std::snprintf(buf, sizeof(buf), "%02d:%02d",
                  totalSec / 60, totalSec % 60);
  }
  return buf;
}

std::string sanitizeForFilename(const std::string& raw) {
  std::string out;
  for (unsigned char c : raw) {
    if (std::isalnum(c) || c == '+' || c == '-' || c == '_') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ') {
      out.push_back('_');
    }
  }
  if (out.empty()) {
    return "voice";
  }
  if (out.size() > 10 && out[0] == '+') {
    out = out.substr(out.size() - 10);
  } else if (out.size() > 10) {
    out = out.substr(0, 10);
  }
  return out;
}

std::string getRecordingsDir() {
  const char* home = std::getenv("HOME");
  std::string dir = std::string(home && home[0] ? home : "/home/user") + "/Recordings";
  ::mkdir(dir.c_str(), 0755);
  return dir;
}

void finalizeWavHeader(const std::string& path) {
  if (path.empty()) return;
  int fd = ::open(path.c_str(), O_RDWR);
  if (fd < 0) return;
  struct stat st {};
  if (::fstat(fd, &st) != 0 || st.st_size <= 44) {
    ::close(fd);
    return;
  }
  uint8_t hdr[64] = {0};
  ssize_t n = ::pread(fd, hdr, sizeof(hdr), 0);
  if (n < 44 || std::memcmp(hdr, "RIFF", 4) != 0 ||
      std::memcmp(hdr + 8, "WAVE", 4) != 0) {
    ::close(fd);
    return;
  }
  uint32_t riffLen = static_cast<uint32_t>(st.st_size - 8);
  uint32_t curRiff = static_cast<uint32_t>(hdr[4]) |
                     (static_cast<uint32_t>(hdr[5]) << 8) |
                     (static_cast<uint32_t>(hdr[6]) << 16) |
                     (static_cast<uint32_t>(hdr[7]) << 24);
  if (curRiff == 0 || curRiff != riffLen) {
    uint8_t b[4] = {
      static_cast<uint8_t>(riffLen & 0xff),
      static_cast<uint8_t>((riffLen >> 8) & 0xff),
      static_cast<uint8_t>((riffLen >> 16) & 0xff),
      static_cast<uint8_t>((riffLen >> 24) & 0xff),
    };
    (void)::pwrite(fd, b, 4, 4);
  }
  ssize_t dataOff = -1;
  uint32_t dataBytes = 0;
  uint16_t audioFmt = static_cast<uint16_t>(hdr[20]) |
                      (static_cast<uint16_t>(hdr[21]) << 8);
  uint16_t bitsPerSample = static_cast<uint16_t>(hdr[34]) |
                           (static_cast<uint16_t>(hdr[35]) << 8);
  for (ssize_t off = 12; off + 8 <= n;) {
    uint32_t chunkLen = static_cast<uint32_t>(hdr[off + 4]) |
                        (static_cast<uint32_t>(hdr[off + 5]) << 8) |
                        (static_cast<uint32_t>(hdr[off + 6]) << 16) |
                        (static_cast<uint32_t>(hdr[off + 7]) << 24);
    if (std::memcmp(hdr + off, "data", 4) == 0) {
      uint32_t expectedData = static_cast<uint32_t>(st.st_size - (off + 8));
      dataOff = off + 8;
      dataBytes = expectedData;
      if (chunkLen == 0 || chunkLen != expectedData) {
        uint8_t b[4] = {
          static_cast<uint8_t>(expectedData & 0xff),
          static_cast<uint8_t>((expectedData >> 8) & 0xff),
          static_cast<uint8_t>((expectedData >> 16) & 0xff),
          static_cast<uint8_t>((expectedData >> 24) & 0xff),
        };
        (void)::pwrite(fd, b, 4, off + 4);
      }
      break;
    }
    if (chunkLen == 0) break;
    off += 8 + static_cast<ssize_t>((chunkLen + 1) & ~1u);
  }
  // Peak-normalize quiet 16-bit signed PCM recordings so playback is clearly audible
  if (audioFmt == 1 && bitsPerSample == 16 && dataOff >= 44 &&
      dataBytes >= 2 && dataBytes <= 32 * 1024 * 1024) {
    size_t numSamples = dataBytes / 2;
    std::vector<int16_t> pcm(numSamples);
    ssize_t rd = ::pread(fd, pcm.data(), numSamples * sizeof(int16_t), dataOff);
    if (rd == static_cast<ssize_t>(numSamples * sizeof(int16_t))) {
      int maxAbs = 0;
      size_t skip = std::min<size_t>(numSamples / 4, 400);
      for (size_t i = skip; i < numSamples; ++i) {
        int v = std::abs(static_cast<int>(pcm[i]));
        if (v > maxAbs) {
          maxAbs = v;
        }
      }
      if (maxAbs >= 32 && maxAbs < 18000) {
        double gain = std::min(24.0, 24000.0 / static_cast<double>(maxAbs));
        if (gain > 1.15) {
          for (size_t i = 0; i < numSamples; ++i) {
            int scaled = static_cast<int>(std::lround(pcm[i] * gain));
            pcm[i] = static_cast<int16_t>(std::clamp(scaled, -32767, 32767));
          }
          (void)::pwrite(fd, pcm.data(), numSamples * sizeof(int16_t), dataOff);
        }
      }
    }
  }
  ::fsync(fd);
  ::close(fd);
}

bool isFlipDevice() {
  int profFd = ::open("/usr/share/bananarchy/lid-profile", O_RDONLY | O_CLOEXEC);
  if (profFd < 0) {
    return false;
  }
  char profBuf[16] {};
  ssize_t pn = ::read(profFd, profBuf, sizeof(profBuf) - 1);
  ::close(profFd);
  return (pn >= 4 && std::strncmp(profBuf, "flip", 4) == 0 &&
          (profBuf[4] == '\0' || profBuf[4] == '\n' || profBuf[4] == '\r'));
}

bool isFlipClosed() {
  if (!isFlipDevice()) {
    return false;
  }
  int lidFd = ::open("/run/bananarchy/lid-state", O_RDONLY | O_CLOEXEC);
  if (lidFd < 0) {
    return false;
  }
  char lidBuf[32] {};
  ssize_t n = ::read(lidFd, lidBuf, sizeof(lidBuf) - 1);
  ::close(lidFd);
  return (n >= 6 && std::strncmp(lidBuf, "closed", 6) == 0);
}

std::string sanitizeCoverField(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  for (char c : raw) {
    if (c == '|' || c == '\n' || c == '\r' || c == '\t') {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

void notifyCoverCall(const char* status, const std::string& number,
                     const std::string& name, int simSlot,
                     const std::string& bbTag = "") {
  if (!isFlipDevice() || !status || !*status) {
    return;
  }
  int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0) {
    return;
  }
  struct sockaddr_un addr {};
  addr.sun_family = AF_UNIX;
  std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s",
                "/run/bananarchy/cover.sock");
  std::string safeNum = sanitizeCoverField(number);
  std::string safeName = sanitizeCoverField(name);
  std::string safeBb = sanitizeCoverField(bbTag);
  char simBuf[16] {};
  if (simSlot == 1 || simSlot == 2) {
    std::snprintf(simBuf, sizeof(simBuf), "SIM%d", simSlot);
  }
  char msg[448];
  int len = safeBb.empty()
                ? std::snprintf(msg, sizeof(msg), "CALL %s|%s|%s|%s\n",
                                status, safeNum.c_str(), safeName.c_str(), simBuf)
                : std::snprintf(msg, sizeof(msg), "CALL %s|%s|%s|%s|%s\n",
                                status, safeNum.c_str(), safeName.c_str(),
                                simBuf, safeBb.c_str());
  if (len > 0) {
    size_t sendLen = static_cast<size_t>(len) < sizeof(msg)
                         ? static_cast<size_t>(len)
                         : sizeof(msg) - 1;
    (void)::sendto(fd, msg, sendLen, MSG_DONTWAIT | MSG_NOSIGNAL,
                   reinterpret_cast<const struct sockaddr*>(&addr),
                   sizeof(addr));
  }
  ::close(fd);
}

enum class BbUiState {
  Bypass = 0,
  Passive = 1,
  Handshake = 2,
  Established = 3,
  Verified = 4,
  Downgrading = 5,
  LinkLost = 6,
};

bool isEmergencyCallNum(const std::string& raw) {
  std::string num = normalizePhone(raw);
  return num == "112" || num == "911" || num == "999" ||
         num == "000" || num == "110" || num == "118" ||
         num == "119" || num == "998";
}

std::string resolveBlackboxSockPath() {
  const char* envSock = std::getenv("BANANARCHY_BLACKBOX_SOCK");
  if (envSock && envSock[0]) {
    return envSock;
  }
  const char* xdg = std::getenv("XDG_RUNTIME_DIR");
  if (xdg && xdg[0]) {
    return std::string(xdg) + "/bananarchy-blackbox.sock";
  }
  return "/tmp/bananarchy-blackbox.sock";
}

bool sendBlackboxSockCmd(const std::string& subcmd) {
  std::string sp = resolveBlackboxSockPath();
  struct sockaddr_un addr {};
  if (sp.size() >= sizeof(addr.sun_path)) {
    return false;
  }
  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return false;
  }
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, sp.c_str(), sp.size() + 1);
  if (::connect(fd, reinterpret_cast<const struct sockaddr*>(&addr),
                sizeof(addr)) != 0) {
    if (errno != EINPROGRESS) {
      ::close(fd);
      return false;
    }
    struct pollfd pfd { fd, POLLOUT, 0 };
    int soerr = 0;
    socklen_t sl = sizeof(soerr);
    if (::poll(&pfd, 1, 200) <= 0 ||
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0 ||
        soerr != 0) {
      ::close(fd);
      return false;
    }
  }
  std::string msg = subcmd + "\n";
  ssize_t w = ::write(fd, msg.data(), msg.size());
  ::close(fd);
  return w == static_cast<ssize_t>(msg.size());
}

std::string gearUpperLabel(const std::string& g) {
  if (g == "3") return "G3";
  if (g == "1") return "G1";
  return "G2";
}

std::string upperAsciiWord(const std::string& w) {
  std::string out = w;
  for (char& c : out) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return out;
}

void wakeDisplayHardware(Display* dpy) {
  if (isFlipClosed()) {
    runAsyncArgv("/usr/bin/bananarchy-lid-gate.sh", "wake");
    return;
  }
  int saved = readIntFile("/tmp/sxmo_saved_brightness", -1);
  if (saved <= 1) {
    saved = readIntFile("/sys/class/backlight/backlight/max_brightness", 14);
    if (saved <= 1) {
      saved = 14;
    }
  }
  writeIntFile("/sys/class/backlight/backlight/bl_power", 0);
  writeIntFile("/sys/class/backlight/backlight/brightness", saved);
  writeIntFile("/sys/class/leds/white:kbd_backlight/brightness", 255);
  if (dpy) {
    XForceScreenSaver(dpy, ScreenSaverReset);
  }
}

int callscreen_run_main(int argc, char** argv) {
  gRunning = 1;
  bool isPreload = false;
  std::string initCmd;

  for (int i = 1; i < argc; ++i) {
    if (!argv[i] || !argv[i][0]) {
      continue;
    }
    if (std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    } else {
      if (!initCmd.empty()) {
        initCmd.push_back(' ');
      }
      initCmd += argv[i];
    }
  }

  auto buildFifoCmdFromArgs = [&]() -> std::string {
    if (isPreload) {
      return "NOP";
    }
    if (argc >= 2 && argv[1]) {
      std::string v = toLowerStr(argv[1]);
      std::string a1 = (argc >= 3 && argv[2]) ? argv[2] : "-";
      std::string a2 = (argc >= 4 && argv[3]) ? argv[3] : "";
      if (v == "incoming") {
        return "INCOMING " + a1 + (a2.empty() ? "" : (" " + a2));
      } else if (v == "outgoing") {
        return "OUTGOING " + a1 + (a2.empty() ? "" : (" " + a2));
      } else if (v == "active") {
        return "ACTIVE " + a1 + (a2.empty() ? "" : (" " + a2));
      } else if (v == "accept" || v == "pickup") {
        return "ACCEPT";
      } else if (v == "hangup" || v == "reject") {
        return "HANGUP";
      } else if (v == "mute" || v == "mute_ring" || v == "ignore") {
        return "MUTE_RING";
      } else if (v == "ended" || v == "end") {
        return a1 != "-" ? ("ENDED " + a1) : "ENDED";
      } else if (v == "close") {
        return "CLOSE";
      } else if (v == "record" || v == "toggle_rec") {
        return "TOGGLE_REC";
      } else if (v == "mic" || v == "toggle_mic") {
        return "TOGGLE_MIC";
      }
    }
    return initCmd.empty() ? "OPEN" : ("OPEN " + initCmd);
  };

  std::string forwardedCmd = buildFifoCmdFromArgs();
  if (sendPluginCommand("callscreen", forwardedCmd)) {
    return 0;
  }

  std::string daemonPidPath = getPluginDaemonPidPath("callscreen");
  std::string activePidPath = getRuntimeFile("xcallscreen.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("callscreen");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);

  struct sigaction saChld {};
  saChld.sa_handler = SIG_DFL;
  sigemptyset(&saChld.sa_mask);
  saChld.sa_flags = SA_NOCLDSTOP;
  sigaction(SIGCHLD, &saChld, nullptr);

  NeoWindow neo;
  if (!neo.create("xcallscreen", "XCallScreen", "Call Screen")) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(daemonPidPath.c_str());
    return 1;
  }

  Display* dpy = neo.dpy;
  int screen = neo.screen;
  Visual* visual = neo.visual;
  Colormap cmap = neo.cmap;
  Window win = neo.win;
  Pixmap pix = neo.pix;
  GC gc = neo.gc;
  PangoLayout* layoutNum = neo.layoutNum;
  PangoLayout* layoutMain = neo.layoutMain;
  PangoLayout* layoutSmall = neo.layoutSmall;
  PangoLayout* layoutIcon = neo.layoutIcon;
  PluginTheme& theme = neo.theme;
  initPluginI18n(&theme);
  XftColor& colWhite = theme.colWhite;
  XftColor& colLight = theme.colLight;
  XftColor& colMuted = theme.colMuted;
  XftColor& colYellow = theme.colYellow;
  XftColor& colGreen = theme.colGreen;
  XftColor& colRed = theme.colRed;
  XftColor& colBlue = theme.colBlue;

  ContactBook book;
  FileStamp contactsStamp;
  bool contactsLoadedOnce = false;

  auto reloadContactsIfNeeded = [&]() {
    if (contactsStamp.checkAndUpdate(getContactsFilePath()) || !contactsLoadedOnce) {
      contactsLoadedOnce = true;
      book.load();
    }
  };
  reloadContactsIfNeeded();

  AlsaCallControl alsa;
  unsigned int savedMicMux = 1;

  CallState callState = CallState::Idle;
  std::string callId;
  std::string callNumber;
  std::string contactName;
  int activeSimSlot = 0;
  std::string sipZrtpSas;
  DualSimInfo simInfo = queryDualSimInfo();
  std::string endReason = "CALL ENDED";
  std::string statusNotice;
  int64_t statusNoticeUntilMs = 0;
  std::string dtmfSent;
  bool dtmfMode = false;
  bool ringMuted = false;
  bool micMuted = false;
  bool speakerOn = false;
  bool btAudioOn = false;
  int callVolumePct = 85;
  int selectedRow = 0;

  auto hasBtAudioCard = []() -> bool {
    bool hciConnected = false;
    DIR* bd = ::opendir("/sys/class/bluetooth");
    if (bd) {
      struct dirent* ent;
      while ((ent = ::readdir(bd)) != nullptr) {
        if (std::strncmp(ent->d_name, "hci", 3) == 0 &&
            std::strchr(ent->d_name, ':') != nullptr) {
          hciConnected = true;
          break;
        }
      }
      ::closedir(bd);
    }
    if (!hciConnected) {
      return false;
    }
    FILE* fp = ::popen("pactl list short cards 2>/dev/null", "r");
    if (!fp) return false;
    char line[256];
    bool found = false;
    while (std::fgets(line, sizeof(line), fp)) {
      if (std::strstr(line, "bluez_card.") != nullptr) {
        found = true;
        break;
      }
    }
    ::pclose(fp);
    return found;
  };

  int64_t callStartMs = 0;
  int64_t endedAtMs = 0;
  int64_t lastHangupMs = 0;
  std::string lastRejectedCallId;
  int lastFinalDurationSec = 0;
  int64_t lastModemPollMs = 0;

  pid_t recordPid = -1;
  int64_t recordStartMs = 0;
  std::string recordFilePath;
  std::string recordFileName;
  int lastRecordedSec = 0;
  int recordedClipCount = 0;
  std::string imsCallTech;
  pid_t ringbackPid = -1;
  int64_t nextRingbackMs = 0;

  BbUiState bbState = BbUiState::Bypass;
  std::string bbGear = "3";
  int bbChunks = 0;
  std::string bbWords[4];
  std::string bbPin;
  bool bbVerified = false;
  bool bbTimedOut = false;
  bool bbPeerDowngrade = false;
  bool bbForceNext = false;
  bool bbModalOpen = false;
  int bbModalSel = 0;
  bool callIsIncoming = false;
  pid_t bbDaemonPid = -1;

  bool visible = false;
  int64_t openStartMs = 0;
  int64_t startupIgnoreUntilMs = 0;
  bool initialSoftkeysReleased = true;
  int softkeyPending = 0;
  int64_t softkeyDeadlineMs = 0;

  auto pctToHwVol = [](int pct, bool /*spk*/, bool hp = false) -> long {
    int c = std::clamp(pct, 5, 100);
    if (hp) return 51 + (c * 32 + 50) / 100;
    return 52 + (c * 32 + 50) / 100;
  };

  auto refreshHardwareAudioState = [&]() {
    unsigned int dec1 = alsa.getEnum("DEC1 MUX", 1);
    if (dec1 > 0) {
      savedMicMux = dec1;
      writeIntFile("/tmp/xdrawer_mic_mux", static_cast<int>(savedMicMux));
      micMuted = false;
    } else {
      savedMicMux = static_cast<unsigned int>(std::max(1, readIntFile("/tmp/xdrawer_mic_mux", 1)));
      micMuted = true;
    }
    int savedVol = readIntFile("/tmp/sxmo_call_vol", -1);
    if (savedVol >= 5 && savedVol <= 100) {
      callVolumePct = savedVol;
    }
  };

  auto setMicMuted = [&](bool mute) {
    micMuted = mute;
    alsa.setEnum("DEC1 MUX", mute ? 0 : (savedMicMux > 0 ? savedMicMux : 1));
    alsa.setInteger("ADC1 Volume", mute ? 0 : 8);
    alsa.setInteger("ADC3 Volume", mute ? 0 : 8);
    alsa.setInteger("TX1 Digital Volume", mute ? 0 : 88);
    if (btAudioOn) {
      alsa.setBoolean("VoiceMMode1 Capture Mixer TERT_MI2S_TX", false);
      alsa.setBoolean("MultiMedia2 Mixer TERT_MI2S_TX", false);
      alsa.setBoolean("VoiceMMode1 Capture Mixer INT_BT_SCO_TX", !mute);
      alsa.setBoolean("MultiMedia2 Mixer INT_BT_SCO_TX", !mute);
    } else {
      alsa.setBoolean("VoiceMMode1 Capture Mixer INT_BT_SCO_TX", false);
      alsa.setBoolean("MultiMedia2 Mixer INT_BT_SCO_TX", false);
      alsa.setBoolean("VoiceMMode1 Capture Mixer TERT_MI2S_TX", !mute);
      alsa.setBoolean("MultiMedia2 Mixer TERT_MI2S_TX", !mute);
    }
    runAsyncCmd(mute ? "pactl set-source-mute @DEFAULT_SOURCE@ 1 >/dev/null 2>&1"
                     : "pactl set-source-mute @DEFAULT_SOURCE@ 0 >/dev/null 2>&1");
    if (callId.rfind("vowifi:", 0) == 0 || callId.rfind("ims:", 0) == 0 ||
        callId.rfind("vowifi_", 0) == 0 || callId.rfind("ims_", 0) == 0) {
      char mcmd[128];
      std::snprintf(mcmd, sizeof(mcmd),
                    "/usr/bin/bananarchy-imsctl call-mute %d >/dev/null 2>&1",
                    mute ? 1 : 0);
      runAsyncCmd(mcmd);
    }
    statusNotice = mute ? _("Microphone muted") : _("Microphone unmuted");
    statusNoticeUntilMs = nowMs() + 2000;
  };

  auto isImsUserspaceCall = [](const std::string& cid) -> bool {
    return cid.rfind("vowifi:", 0) == 0 || cid.rfind("ims:", 0) == 0 ||
           cid.rfind("vowifi_", 0) == 0 || cid.rfind("ims_", 0) == 0;
  };

  auto isImsStateActiveFlag = [](const char* key) -> bool {
    const char* stPath = std::getenv("BANANARCHY_IMS_STATE_PATH");
    std::ifstream in((stPath && stPath[0]) ? stPath : "/run/bananarchy/ims/state.env");
    if (!in.is_open()) return false;
    std::string line;
    std::string prefix = std::string(key) + "=1";
    while (std::getline(in, line)) {
      if (line == prefix) return true;
    }
    return false;
  };

  auto stopComfortRingback = [&]() {
    if (ringbackPid > 0) {
      ::kill(ringbackPid, SIGTERM);
      ::waitpid(ringbackPid, nullptr, WNOHANG);
      ringbackPid = -1;
    }
    nextRingbackMs = 0;
  };

  auto tickComfortRingback = [&]() {
    if (callState != CallState::Outgoing) {
      if (ringbackPid > 0 || nextRingbackMs > 0) stopComfortRingback();
      return;
    }
    bool needRingback = isImsUserspaceCall(callId) || isImsStateActiveFlag("VOLTE_ACTIVE");
    if (!needRingback) return;
    if (ringbackPid > 0) {
      int st = 0;
      pid_t w = ::waitpid(ringbackPid, &st, WNOHANG);
      if (w == 0) return;
      ringbackPid = -1;
    }
    int64_t now = nowMs();
    if (nextRingbackMs > now) return;
    nextRingbackMs = now + 4000;
    int pfd[2] = {-1, -1};
    if (::pipe(pfd) != 0) return;
    pid_t pid = ::fork();
    if (pid == 0) {
      ::close(pfd[1]);
      ::dup2(pfd[0], STDIN_FILENO);
      ::close(pfd[0]);
      int dn = ::open("/dev/null", O_RDWR);
      if (dn >= 0) {
        ::dup2(dn, STDOUT_FILENO);
        ::dup2(dn, STDERR_FILENO);
        if (dn > 2) ::close(dn);
      }
      ::execlp("aplay", "aplay", "-q", "-f", "S16_LE", "-r", "8000", "-c", "1", "-t", "raw",
               static_cast<char*>(nullptr));
      ::_exit(0);
    }
    ::close(pfd[0]);
    if (pid > 0) {
      ringbackPid = pid;
      int16_t tone[8000];
      for (int i = 0; i < 8000; ++i) {
        double phase = 2.0 * 3.14159265358979 * 425.0 * static_cast<double>(i) / 8000.0;
        tone[i] = static_cast<int16_t>(3800.0 * std::sin(phase));
      }
      ssize_t w = ::write(pfd[1], tone, sizeof(tone));
      (void)w;
    }
    ::close(pfd[1]);
  };

  auto isVoipCallId = [&](const std::string& cid) -> bool {
    return cid.rfind("sip:", 0) == 0 || cid.rfind("tox:", 0) == 0 ||
           isImsUserspaceCall(cid) ||
           activeSimSlot == 3 || activeSimSlot == 4;
  };

  auto currentCoverBbTag = [&]() -> std::string {
    switch (bbState) {
      case BbUiState::Verified:    return "BB:VERIFIED";
      case BbUiState::Established: return "BB:SECURE";
      case BbUiState::Handshake:   return "BB:SYNC";
      case BbUiState::LinkLost:    return "BB:LOST";
      default:                     return "";
    }
  };

  auto resetBlackboxUiState = [&]() {
    bbState = BbUiState::Bypass;
    bbGear = "3";
    bbChunks = 0;
    for (int k = 0; k < 4; ++k) bbWords[k].clear();
    bbPin.clear();
    bbVerified = false;
    bbTimedOut = false;
    bbPeerDowngrade = false;
    bbModalOpen = false;
    bbModalSel = 0;
  };

  auto stopCellularBlackboxDaemon = [&]() {
    if (bbDaemonPid > 0) {
      (void)sendBlackboxSockCmd("STOP");
      ::kill(bbDaemonPid, SIGTERM);
      ::waitpid(bbDaemonPid, nullptr, WNOHANG);
      bbDaemonPid = -1;
    }
  };

  auto startCellularBlackboxDaemon = [&](bool incoming, const std::string& num,
                                         bool force) {
    if (isVoipCallId(callId) || isEmergencyCallNum(num)) {
      return;
    }
    if (bbDaemonPid > 0) {
      if (::waitpid(bbDaemonPid, nullptr, WNOHANG) == 0) {
        return;
      }
      bbDaemonPid = -1;
    }
    if (::access("/usr/bin/bananarchy-blackboxd", X_OK) != 0) {
      return;
    }
    pid_t pid = ::fork();
    if (pid == 0) {
      ::setsid();
      int dn = ::open("/dev/null", O_RDWR);
      if (dn >= 0) {
        ::dup2(dn, STDIN_FILENO);
        ::dup2(dn, STDOUT_FILENO);
        ::dup2(dn, STDERR_FILENO);
        if (dn > 2) ::close(dn);
      }
      std::string roleArg = incoming ? "--role=callee" : "--role=caller";
      std::string peerArg = "--peer=" + num;
      const char* argvChild[8];
      int ac = 0;
      argvChild[ac++] = "bananarchy-blackboxd";
      argvChild[ac++] = "--cellular";
      argvChild[ac++] = roleArg.c_str();
      if (!num.empty()) {
        argvChild[ac++] = peerArg.c_str();
      }
      if (force) {
        argvChild[ac++] = "--force";
      }
      argvChild[ac++] = nullptr;
      ::execv("/usr/bin/bananarchy-blackboxd", const_cast<char* const*>(argvChild));
      ::_exit(1);
    }
    if (pid > 0) {
      bbDaemonPid = pid;
    }
  };

  auto sendBlackboxControl = [&](const std::string& subcmd) {
    if (callId.rfind("tox:", 0) == 0 || activeSimSlot == 4) {
      return;
    }
    if (callId.rfind("sip:", 0) == 0 || activeSimSlot == 3) {
      sendPluginCommand("sip", "BLACKBOX " + subcmd);
      return;
    }
    if (isImsUserspaceCall(callId)) {
      std::istringstream iss(subcmd);
      std::string tok1, tok2;
      iss >> tok1 >> tok2;
      if (!tok1.empty()) {
        if (!tok2.empty()) {
          runAsyncArgv("/usr/bin/bananarchy-imsctl", "blackbox",
                       tok1.c_str(), tok2.c_str());
        } else {
          runAsyncArgv("/usr/bin/bananarchy-imsctl", "blackbox", tok1.c_str());
        }
      }
      return;
    }
    if (bbDaemonPid <= 0 || ::waitpid(bbDaemonPid, nullptr, WNOHANG) != 0) {
      bbDaemonPid = -1;
      if (subcmd == "UPGRADE") {
        startCellularBlackboxDaemon(callIsIncoming, callNumber, true);
        return;
      }
    }
    (void)sendBlackboxSockCmd(subcmd);
  };

  auto setSpeakerRoute = [&](bool toSpeaker, bool toBt = false) {
    speakerOn = toBt ? false : toSpeaker;
    btAudioOn = toBt;
    bool jackPlugged = (readIntFile("/tmp/sxmo_jack_plugged", 0) == 1);
    long hwVol = pctToHwVol(callVolumePct, speakerOn, !speakerOn && jackPlugged);
    bool voip = isVoipCallId(callId);
    auto setOutDevFile = [](const char* devName) {
      std::ofstream out("/tmp/sxmo_audio_out_device", std::ios::trunc);
      if (out.is_open()) out << devName << "\n";
    };

    if (toBt) {
      alsa.setBoolean("SPK DAC Switch", false);
      alsa.setEnum("EAR_S", 0);
      alsa.setEnum("HPHL", 0);
      alsa.setEnum("HPHR", 0);
      alsa.setEnum("RX1 MIX1 INP1", 0);
      alsa.setEnum("RX2 MIX1 INP1", 0);
      alsa.setEnum("RX3 MIX1 INP1", 0);
      alsa.setInteger("RX1 Digital Volume", 0);
      alsa.setInteger("RX2 Digital Volume", 0);
      alsa.setInteger("RX3 Digital Volume", 0);
      if (!voip) {
        alsa.setBoolean("PRI_MI2S_RX Voice Mixer VoiceMMode1", false);
        alsa.setBoolean("VoiceMMode1 Capture Mixer TERT_MI2S_TX", false);
        alsa.setBoolean("INT_BT_SCO_RX Voice Mixer VoiceMMode1", true);
        alsa.setBoolean("VoiceMMode1 Capture Mixer INT_BT_SCO_TX", true);
      } else {
        alsa.setBoolean("PRI_MI2S_RX Audio Mixer MultiMedia1", false);
        alsa.setBoolean("MultiMedia2 Mixer TERT_MI2S_TX", false);
        alsa.setBoolean("INT_BT_SCO_RX Audio Mixer MultiMedia1", true);
        alsa.setBoolean("MultiMedia2 Mixer INT_BT_SCO_TX", !micMuted);
      }
      setOutDevFile("Bluetooth");
      statusNotice = _("Audio routed to Bluetooth");
      runAsyncCmd(
          "bt_card=$(pactl list short cards 2>/dev/null | awk '$2 ~ /^bluez_card\\./ { print $2; exit }'); "
          "if [ -n \"$bt_card\" ]; then "
          "  pactl set-card-profile \"$bt_card\" headset-head-unit-cvsd >/dev/null 2>&1 || "
          "  pactl set-card-profile \"$bt_card\" headset-head-unit >/dev/null 2>&1 || "
          "  pactl set-card-profile \"$bt_card\" headset-head-unit-msbc >/dev/null 2>&1 || true; "
          "fi; "
          "sxmo_audio.sh device set Bluetooth >/dev/null 2>&1; "
          "sxmo_audio.sh device setinput Bluetooth >/dev/null 2>&1; "
          "PATH=\"$HOME/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:$PATH\" "
          "sxmo_hook_statusbar.sh volume >/dev/null 2>&1");
      statusNoticeUntilMs = nowMs() + 2000;
      return;
    }

    if (!voip) {
      alsa.setBoolean("INT_BT_SCO_RX Voice Mixer VoiceMMode1", false);
      alsa.setBoolean("VoiceMMode1 Capture Mixer INT_BT_SCO_TX", false);
      alsa.setBoolean("PRI_MI2S_RX Voice Mixer VoiceMMode1", true);
      alsa.setBoolean("VoiceMMode1 Capture Mixer TERT_MI2S_TX", true);
    } else {
      alsa.setBoolean("INT_BT_SCO_RX Audio Mixer MultiMedia1", false);
      alsa.setBoolean("MultiMedia2 Mixer INT_BT_SCO_TX", false);
      alsa.setBoolean("PRI_MI2S_RX Audio Mixer MultiMedia1", true);
      alsa.setBoolean("MultiMedia2 Mixer TERT_MI2S_TX", !micMuted);
    }
    alsa.setEnum("CIC1 MUX", 0);
    if (!micMuted) {
      alsa.setEnum("DEC1 MUX", savedMicMux > 0 ? savedMicMux : 1);
      alsa.setInteger("ADC1 Volume", 8);
      alsa.setInteger("TX1 Digital Volume", 88);
    }
    if (toSpeaker) {
      alsa.setEnum("EAR_S", 0);
      alsa.setEnum("HPHL", 0);
      alsa.setEnum("HPHR", 0);
      alsa.setEnum("RX1 MIX1 INP1", 0);
      alsa.setEnum("RX2 MIX1 INP1", 0);
      alsa.setBoolean("SPK DAC Switch", true);
      alsa.setEnum("RX3 MIX1 INP1", 3);
      alsa.setInteger("RX3 Digital Volume", hwVol);
      setOutDevFile("Speaker");
      statusNotice = _("Audio routed to Speaker");
    } else if (jackPlugged) {
      alsa.setBoolean("SPK DAC Switch", false);
      alsa.setEnum("RX3 MIX1 INP1", 0);
      alsa.setInteger("RX3 Digital Volume", 0);
      alsa.setEnum("EAR_S", 0);
      alsa.setEnum("RX1 MIX1 INP1", 3);
      alsa.setEnum("RX2 MIX1 INP1", 4);
      alsa.setEnum("RDAC2 MUX", 1);
      alsa.setEnum("HPHL", 1);
      alsa.setEnum("HPHR", 1);
      alsa.setBoolean("RX1 Mute Switch", false);
      alsa.setInteger("RX1 Digital Volume", hwVol);
      alsa.setInteger("RX2 Digital Volume", hwVol);
      setOutDevFile("Headphones");
      statusNotice = _("Audio routed to Headphones");
    } else {
      alsa.setBoolean("SPK DAC Switch", false);
      alsa.setEnum("RX3 MIX1 INP1", 0);
      alsa.setInteger("RX3 Digital Volume", 0);
      alsa.setEnum("HPHL", 0);
      alsa.setEnum("HPHR", 0);
      alsa.setEnum("RX2 MIX1 INP1", 0);
      alsa.setEnum("RX1 MIX1 INP1", 3);
      alsa.setEnum("RDAC2 MUX", 0);
      alsa.setEnum("EAR_S", 1);
      alsa.setBoolean("RX1 Mute Switch", false);
      alsa.setInteger("RX1 Digital Volume", hwVol);
      setOutDevFile("Earpiece");
      statusNotice = _("Audio routed to Earpiece");
    }
    if (voip) {
      runAsyncCmd("pactl set-sink-mute @DEFAULT_SINK@ 0 >/dev/null 2>&1; "
                  "pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1; "
                  "PATH=\"$HOME/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:$PATH\" "
                  "sxmo_hook_statusbar.sh volume >/dev/null 2>&1");
    } else {
      runAsyncCmd("PATH=\"$HOME/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:$PATH\" "
                  "sxmo_hook_statusbar.sh volume >/dev/null 2>&1");
    }
    if (callState == CallState::Active || callState == CallState::Outgoing) {
      sendBlackboxControl(speakerOn ? "SPEAKER 1" : "SPEAKER 0");
    }
    statusNoticeUntilMs = nowMs() + 2000;
  };

  auto cycleAudioRoute = [&]() {
    if (hasBtAudioCard()) {
      if (btAudioOn) {
        setSpeakerRoute(true, false);
      } else if (speakerOn) {
        setSpeakerRoute(false, false);
      } else {
        setSpeakerRoute(false, true);
      }
    } else {
      setSpeakerRoute(!speakerOn, false);
    }
  };

  auto adjustVolume = [&](int deltaPct) {
    callVolumePct = std::clamp(callVolumePct + deltaPct, 5, 100);
    writeIntFile("/tmp/sxmo_call_vol", callVolumePct);
    bool jackPlugged = (readIntFile("/tmp/sxmo_jack_plugged", 0) == 1);
    if (!btAudioOn) {
      if (speakerOn) {
        alsa.setInteger("RX3 Digital Volume", pctToHwVol(callVolumePct, true, false));
      } else if (jackPlugged) {
        long hw = pctToHwVol(callVolumePct, false, true);
        alsa.setInteger("RX1 Digital Volume", hw);
        alsa.setInteger("RX2 Digital Volume", hw);
      } else {
        alsa.setInteger("RX1 Digital Volume", pctToHwVol(callVolumePct, false, false));
      }
    }
    char cmd[128];
    std::snprintf(cmd, sizeof(cmd),
                  "sxmo_audio.sh vol set %d >/dev/null 2>&1",
                  callVolumePct);
    runAsyncCmd(cmd);
  };

  auto finishRecordingFile = [&]() {
    if (btAudioOn) {
      alsa.setBoolean("MultiMedia2 Mixer TERT_MI2S_TX", false);
      alsa.setBoolean("MultiMedia2 Mixer INT_BT_SCO_TX", !micMuted);
    } else {
      alsa.setBoolean("MultiMedia2 Mixer INT_BT_SCO_TX", false);
      alsa.setBoolean("MultiMedia2 Mixer TERT_MI2S_TX", !micMuted);
    }
    finalizeWavHeader(recordFilePath);
    struct stat st {};
    if (!recordFilePath.empty() && ::stat(recordFilePath.c_str(), &st) == 0 &&
        st.st_size > 44) {
      int durFromBytes = static_cast<int>((st.st_size - 44 + 8000) / 16000);
      int durFromWall = static_cast<int>((nowMs() - recordStartMs + 500) / 1000);
      lastRecordedSec = std::max(1, std::max(durFromBytes, durFromWall));
      ++recordedClipCount;
      statusNotice = std::string(_("SAVED")) + " (" + formatTimerSec(lastRecordedSec) + ") " + recordFileName;
      statusNoticeUntilMs = nowMs() + 8000;
    } else if (!recordFileName.empty()) {
      statusNotice = _("Recording failed");
      statusNoticeUntilMs = nowMs() + 4000;
    }
  };

  auto checkRecordingAlive = [&]() -> bool {
    if (recordPid <= 0) {
      return false;
    }
    int status = 0;
    pid_t r = ::waitpid(recordPid, &status, WNOHANG);
    if (r == recordPid || (r < 0 && ::kill(recordPid, 0) != 0)) {
      recordPid = -1;
      finishRecordingFile();
      return false;
    }
    return true;
  };

  auto stopRecording = [&]() {
    if (recordPid <= 0) {
      return;
    }
    ::kill(recordPid, SIGINT);
    for (int i = 0; i < 150; ++i) {
      int status = 0;
      if (::waitpid(recordPid, &status, WNOHANG) == recordPid) {
        recordPid = -1;
        break;
      }
      usleep(10000);
    }
    if (recordPid > 0) {
      ::kill(recordPid, SIGTERM);
      for (int i = 0; i < 20; ++i) {
        if (::waitpid(recordPid, nullptr, WNOHANG) == recordPid) {
          break;
        }
        usleep(10000);
      }
      recordPid = -1;
    }
    finishRecordingFile();
  };

  auto startRecording = [&]() -> bool {
    if (checkRecordingAlive()) {
      return true;
    }
    std::string dir = getRecordingsDir();
    refreshLocalTimezone();
    time_t nowSec = ::time(nullptr);
    struct tm tmNow {};
    localtime_r(&nowSec, &tmNow);
    char tsBuf[32];
    std::strftime(tsBuf, sizeof(tsBuf), "%H%M%S", &tmNow);

    std::string tag = sanitizeForFilename(
        !contactName.empty() ? contactName : (!callNumber.empty() ? callNumber : "voice"));
    recordFileName = std::string("rec_") + tsBuf + "_" + tag + ".wav";
    recordFilePath = dir + "/" + recordFileName;

    // Enable MultiMedia2 capture mixer at 8 kHz mono to match active VoiceMMode1 AFE port
    alsa.setEnum("CIC1 MUX", 0);
    if (!micMuted) {
      alsa.setEnum("DEC1 MUX", savedMicMux > 0 ? savedMicMux : 1);
      alsa.setInteger("ADC1 Volume", 8);
      alsa.setInteger("TX1 Digital Volume", 88);
    }
    if (btAudioOn) {
      alsa.setBoolean("MultiMedia2 Mixer TERT_MI2S_TX", false);
      alsa.setBoolean("MultiMedia2 Mixer INT_BT_SCO_TX", true);
    } else {
      alsa.setBoolean("MultiMedia2 Mixer INT_BT_SCO_TX", false);
      alsa.setBoolean("MultiMedia2 Mixer TERT_MI2S_TX", true);
    }

    pid_t pid = ::fork();
    if (pid < 0) {
      return false;
    }
    if (pid == 0) {
      ::setsid();
      int nullfd = ::open("/dev/null", O_RDWR);
      if (nullfd >= 0) {
        ::dup2(nullfd, STDIN_FILENO);
        ::dup2(nullfd, STDOUT_FILENO);
        ::dup2(nullfd, STDERR_FILENO);
        if (nullfd > 2) {
          ::close(nullfd);
        }
      }
      execlp("arecord", "arecord", "-q", "-D", "hw:0,1", "-f", "S16_LE",
             "-r", "8000", "-c", "1", recordFilePath.c_str(),
             static_cast<char*>(nullptr));
      execlp("arecord", "arecord", "-q", "-f", "S16_LE", "-r", "8000", "-c", "1",
             recordFilePath.c_str(), static_cast<char*>(nullptr));
      _exit(1);
    }
    recordPid = pid;
    recordStartMs = nowMs();
    statusNotice = std::string(_("REC")) + " -> " + recordFileName;
    statusNoticeUntilMs = nowMs() + 3000;
    return true;
  };

  auto toggleRecording = [&]() {
    if (checkRecordingAlive()) {
      stopRecording();
    } else if (startRecording()) {
      if (bbState == BbUiState::Established || bbState == BbUiState::Verified) {
        statusNotice = _("Recording decrypted local audio");
        statusNoticeUntilMs = nowMs() + 4000;
      }
    }
  };

  auto updateCallerDetails = [&](const std::string& rawId, const std::string& rawNum) {
    reloadContactsIfNeeded();
    if (!rawId.empty() && rawId != "-") {
      callId = trimStr(rawId);
    } else if (callId.empty()) {
      callId = "-";
    }
    if (!rawNum.empty() && rawNum != "-") {
      callNumber = trimStr(rawNum);
    }
    if (!callNumber.empty()) {
      contactName = book.resolveName(callNumber);
    } else {
      contactName.clear();
    }
  };

  auto writeActiveStateFiles = [&]() {
    if (callState == CallState::Incoming) {
      writeIntFile("/tmp/sxmo_call_ringing", 1);
      writeIntFile("/tmp/sxmo_active_call", 1);
    } else if (callState == CallState::SelectSim ||
               callState == CallState::Outgoing ||
               callState == CallState::Active) {
      ::unlink("/tmp/sxmo_call_ringing");
      writeIntFile("/tmp/sxmo_active_call", 2);
    } else {
      ::unlink("/tmp/sxmo_call_ringing");
      ::unlink("/tmp/sxmo_active_call");
    }
  };

  auto drawPango = [&](PangoLayout* layout, XftColor* color, int x, int y, int h,
                       const std::string& text, int maxW = -1) {
    neo.drawPango(layout, color, x, y, h, text, maxW);
  };

  auto pangoWidth = [&](PangoLayout* layout, const std::string& text) -> int {
    return neo.pangoWidth(layout, text);
  };

  constexpr int kHeaderH = 116;
  constexpr int kSoftbarH = 26;
  constexpr int kBodyY = kHeaderH;
  constexpr int kBodyH = kWinHeight - kHeaderH - kSoftbarH; // 154px

  auto render = [&]() {
    int64_t now = nowMs();
    bool isRec = checkRecordingAlive();

    XSetForeground(dpy, gc, theme.spec.bgMain);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kWinHeight);

    // 1. Top Caller Card (0..kHeaderH)
    XSetForeground(dpy, gc, theme.spec.bgHeader);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kHeaderH);

    // Top Status Strip (0..26)
    const char* stateIcon = kIconPhone;
    std::string stateBadge = _("READY");
    XftColor* stateCol = &colBlue;
    unsigned long stateAccentPx = theme.spec.accent;

    std::string simTag;
    if (activeSimSlot == 3 || callId.rfind("sip:", 0) == 0) {
      simTag = sipZrtpSas.empty() ? " [SIP]" : (" [ZRTP:" + sipZrtpSas + "]");
    } else if (activeSimSlot == 4 || callId.rfind("tox:", 0) == 0) {
      simTag = " [TOX]";
    } else if (!imsCallTech.empty()) {
      int dispSim = (activeSimSlot == 1 || activeSimSlot == 2) ? activeSimSlot : 1;
      simTag = " [" + std::string(_("SIM")) + " " + std::to_string(dispSim) + " " + imsCallTech + "]";
    } else if (activeSimSlot == 1 || activeSimSlot == 2) {
      simTag = " [" + std::string(_("SIM")) + " " + std::to_string(activeSimSlot) + "]";
    }
    if (callState == CallState::SelectSim) {
      stateIcon = kIconOutCall;
      stateBadge = _("SELECT SIM CARD");
      stateCol = &colYellow;
      stateAccentPx = theme.spec.accent;
    } else if (callState == CallState::Incoming) {
      stateIcon = ringMuted ? kIconSoundOff : kIconInCall;
      stateBadge = (ringMuted ? _("RING SILENCED") : _("INCOMING")) + simTag;
      stateCol = ringMuted ? &colYellow : &colGreen;
      stateAccentPx = theme.spec.accent;
    } else if (callState == CallState::Outgoing) {
      stateIcon = kIconOutCall;
      stateBadge = std::string(_("DIALING")) + simTag + "...";
      stateCol = &colYellow;
      stateAccentPx = theme.spec.accent;
    } else if (callState == CallState::Active) {
      if (bbState == BbUiState::Verified) {
        stateIcon = kIconShield;
        stateBadge = std::string(_("VERIFIED")) + " [" + gearUpperLabel(bbGear) + "]";
        stateCol = &colGreen;
      } else if (bbState == BbUiState::Established) {
        stateIcon = kIconLock;
        stateBadge = std::string(_("BLACKBOX")) + " [" + gearUpperLabel(bbGear) + "]";
        stateCol = &colYellow;
      } else if (bbState == BbUiState::Handshake) {
        stateIcon = kIconKey;
        stateBadge = _("SECURING...");
        stateCol = &colYellow;
      } else if (bbState == BbUiState::LinkLost) {
        stateIcon = kIconLock;
        stateBadge = _("LINK LOST");
        stateCol = &colRed;
      } else if (bbState == BbUiState::Downgrading) {
        stateIcon = kIconLock;
        stateBadge = _("PLAIN...");
        stateCol = &colYellow;
      } else {
        stateIcon = kIconPhone;
        stateBadge = std::string(_("IN CALL")) + simTag;
        stateCol = &colGreen;
      }
      stateAccentPx = theme.spec.accent;
    } else if (callState == CallState::Ended) {
      stateIcon = kIconMissedCall;
      stateBadge = _(endReason.c_str());
      stateCol = &colRed;
      stateAccentPx = theme.spec.border;
    }

    drawPango(layoutIcon, stateCol, 8, 3, 22, stateIcon);
    drawPango(layoutSmall, stateCol, 28, 3, 22, stateBadge, 148);

    int elapsedSec = 0;
    if (callState == CallState::Ended) {
      elapsedSec = lastFinalDurationSec;
    } else if (callStartMs > 0 && callState != CallState::Idle &&
               callState != CallState::SelectSim) {
      elapsedSec = static_cast<int>((now - callStartMs) / 1000);
    }
    if ((callState != CallState::Idle && callState != CallState::SelectSim) ||
        elapsedSec > 0) {
      std::string timerStr = formatTimerSec(elapsedSec);
      int tw = pangoWidth(layoutMain, timerStr);
      drawPango(layoutMain,
                (callState == CallState::Active) ? &colWhite : stateCol,
                kWinWidth - tw - 8, 2, 24, timerStr);
    }

    // Caller Avatar Box + Name + Number (28..88)
    XSetForeground(dpy, gc, theme.spec.bgAltOdd);
    XFillRectangle(dpy, pix, gc, 8, 32, 42, 42);
    XSetForeground(dpy, gc, stateAccentPx);
    XDrawRectangle(dpy, pix, gc, 8, 32, 41, 41);

    const char* avatarIcon = contactName.empty() ? kIconPhone : kIconUser;
    int aw = pangoWidth(layoutIcon, avatarIcon);
    drawPango(layoutIcon, stateCol, 8 + (42 - aw) / 2, 32, 42, avatarIcon);

    std::string primaryTitle;
    std::string secondarySub;
    if (!contactName.empty()) {
      primaryTitle = contactName;
      secondarySub = callNumber.empty() ? _("Saved Contact") : callNumber;
    } else if (!callNumber.empty()) {
      primaryTitle = callNumber;
      secondarySub = (callState == CallState::Idle) ? _("Ready") : _("Unknown Caller");
    } else {
      primaryTitle = _("Voice Call");
      secondarySub = (callState == CallState::Idle) ? _("No active call") : _("Private Number");
    }

    drawPango(layoutNum, &colWhite, 58, 30, 26, primaryTitle, 174);
    drawPango(layoutMain, &colYellow, 58, 56, 22, secondarySub, 174);

    // Sub-header Banner (88..114)
    XSetForeground(dpy, gc, theme.spec.bgAltEven);
    XFillRectangle(dpy, pix, gc, 0, 88, kWinWidth, 26);

    if (isRec) {
      int recSec = static_cast<int>((now - recordStartMs) / 1000);
      std::string recStr = std::string(_("REC")) + " " + formatTimerSec(recSec);
      drawPango(layoutIcon, &colRed, 8, 88, 26, kIconRecord);
      drawPango(layoutSmall, &colRed, 26, 88, 26, recStr);
      int fnW = pangoWidth(layoutSmall, recordFileName);
      drawPango(layoutSmall, &colLight, std::max(96, kWinWidth - fnW - 8), 88, 26,
                recordFileName, 136);
    } else if (now < statusNoticeUntilMs && !statusNotice.empty()) {
      drawPango(layoutSmall, &colGreen, 8, 88, 26, statusNotice, 224);
    } else if (dtmfMode) {
      std::string dtmfLabel = std::string(_("DTMF (0-9/*/#): ")) + (dtmfSent.empty() ? "_" : dtmfSent);
      drawPango(layoutSmall, &colYellow, 8, 88, 26, dtmfLabel, 224);
    } else if (callState == CallState::SelectSim) {
      drawPango(layoutSmall, &colYellow, 8, 88, 26,
                _("[1/2] Choose SIM  [OK/Call] Dial"), 224);
    } else if (callState == CallState::Incoming) {
      drawPango(layoutSmall, &colLight, 8, 88, 26,
                _("[Call] Answer [*] Mute [End] Reject"), 224);
    } else if (callState == CallState::Ended) {
      if (recordedClipCount > 0 && !recordFileName.empty()) {
        std::string savedStr = std::string(_("SAVED")) + " (" +
                               formatTimerSec(lastRecordedSec) + ") " +
                               recordFileName;
        drawPango(layoutSmall, &colGreen, 8, 88, 26, savedStr, 224);
      } else {
        drawPango(layoutSmall, &colMuted, 8, 88, 26, _("Call finished"), 224);
      }
    } else if ((callState == CallState::Active || callState == CallState::Outgoing) &&
               bbState == BbUiState::Handshake) {
      int bbTotalChunks = (bbGear == "1") ? 6 : 3;
      int segW = (bbTotalChunks == 3) ? 10 : 5;
      int step = (bbTotalChunks == 3) ? 13 : 7;
      int filled = std::clamp(bbChunks, 0, bbTotalChunks);
      for (int b = 0; b < bbTotalChunks; ++b) {
        int bx = 8 + b * step;
        XSetForeground(dpy, gc,
                       (b < filled) ? colYellow.pixel : theme.spec.bgMain);
        XFillRectangle(dpy, pix, gc, bx, 97, segW, 8);
        XSetForeground(dpy, gc, theme.spec.border);
        XDrawRectangle(dpy, pix, gc, bx, 97, segW - 1, 7);
      }
      drawPango(layoutSmall, &colYellow, 52, 88, 26, _("Securing voice..."), 180);
    } else if ((callState == CallState::Active || callState == CallState::Outgoing) &&
               bbState == BbUiState::Established) {
      drawPango(layoutSmall, &colYellow, 8, 88, 26,
                _("Verify 4 words with peer [OK]"), 224);
    } else if ((callState == CallState::Active || callState == CallState::Outgoing) &&
               bbState == BbUiState::Verified) {
      drawPango(layoutSmall, &colGreen, 8, 88, 26,
                _("End-to-end encrypted (Verified)"), 224);
    } else if ((callState == CallState::Active || callState == CallState::Outgoing) &&
               bbState == BbUiState::LinkLost) {
      drawPango(layoutSmall, &colRed, 8, 88, 26,
                _("Encrypted link lost - Audio muted"), 224);
    } else if ((callState == CallState::Active || callState == CallState::Outgoing) &&
               bbState == BbUiState::Downgrading) {
      drawPango(layoutSmall, &colYellow, 8, 88, 26,
                _("Returning to plaintext..."), 224);
    } else if (recordedClipCount > 0 && !recordFileName.empty()) {
      std::string savedStr = std::string(_("SAVED")) + " (" +
                             formatTimerSec(lastRecordedSec) + ") " +
                             recordFileName;
      drawPango(layoutSmall, &colGreen, 8, 88, 26, savedStr, 224);
    } else if ((callState == CallState::Active || callState == CallState::Outgoing) &&
               !(callId.rfind("tox:", 0) == 0 || activeSimSlot == 4)) {
      drawPango(layoutSmall, &colMuted, 8, 88, 26,
                _("[1] Mic [2] Rec [3] Out [4] BB"), 224);
    } else {
      drawPango(layoutSmall, &colMuted, 8, 88, 26,
                _("[1] Mic [2] Rec [3] Route [0] DTMF"), 224);
    }

    XSetForeground(dpy, gc, stateAccentPx);
    XFillRectangle(dpy, pix, gc, 0, kHeaderH - 2, kWinWidth, 2);

    // 2. Body Area (kBodyY..kBodyY+kBodyH)
    if (callState == CallState::SelectSim) {
      constexpr int kSimRows = 2;
      for (int i = 0; i < kSimRows; ++i) {
        int slotNum = i + 1;
        int ry = kBodyY + (i * kBodyH) / kSimRows;
        int nextRy = kBodyY + ((i + 1) * kBodyH) / kSimRows;
        int rowH = nextRy - ry;
        bool isSel = (selectedRow == i);
        bool isPref = (simInfo.preferredSlot == slotNum);

        XSetForeground(dpy, gc,
                       isSel ? theme.spec.selBg
                             : ((i % 2 == 0) ? theme.spec.bgAltEven : theme.spec.bgAltOdd));
        XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);
        if (isSel) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 4, rowH);
        }

        std::string op = (slotNum == 1) ? simInfo.slot1Operator : simInfo.slot2Operator;
        std::string rat = (slotNum == 1) ? simInfo.slot1Rat : simInfo.slot2Rat;
        std::string msisdn = (slotNum == 1) ? simInfo.slot1Number : simInfo.slot2Number;

        std::string title = "[" + std::to_string(slotNum) + "] " +
                            std::string(_("SIM")) + " " + std::to_string(slotNum);
        if (!op.empty()) {
          title += " - " + op;
        }
        if (!rat.empty()) {
          title += " (" + rat + ")";
        }
        std::string subLine = msisdn.empty()
                                  ? (isPref ? _("Primary / Default SIM") : _("Standby SIM"))
                                  : msisdn;
        std::string badge = isPref ? _("DEFAULT") : _("STANDBY");
        int bw = pangoWidth(layoutSmall, badge);

        drawPango(layoutIcon, isSel ? &colGreen : &colBlue, 10, ry, rowH, kIconPhone);
        drawPango(layoutMain, isSel ? &colWhite : &colLight, 34, ry + 12, 24,
                  title, std::max(80, kWinWidth - bw - 48));
        drawPango(layoutSmall, isSel ? &colYellow : &colMuted, 34, ry + 38, 20,
                  subLine, std::max(80, kWinWidth - 44));
        drawPango(layoutSmall, isPref ? &colGreen : &colMuted,
                  kWinWidth - bw - 8, ry + 12, 24, badge);
      }
    } else if (callState == CallState::Incoming) {
      struct IncomingAction {
        const char* icon;
        const char* title;
        const char* hint;
        const char* badge;
        XftColor* color;
      };
      IncomingAction actions[3] = {
        {kIconPhone, _("Answer Call"), _("Green Call or OK key"), _("ACCEPT"), &colGreen},
        {kIconSoundOff, ringMuted ? _("Ringtone Muted") : _("Silence Ring"),
         _("Press * or 0 key"), ringMuted ? _("MUTED") : _("SILENCE"), &colYellow},
        {kIconMissedCall, _("Reject Call"), _("Red End or Right Soft"), _("REJECT"), &colRed},
      };
      constexpr int kIncRows = 3;
      for (int i = 0; i < kIncRows; ++i) {
        int ry = kBodyY + (i * kBodyH) / kIncRows;
        int nextRy = kBodyY + ((i + 1) * kBodyH) / kIncRows;
        int rowH = nextRy - ry;
        bool isSel = (selectedRow == i);

        XSetForeground(dpy, gc,
                       isSel ? theme.spec.selBg
                             : ((i % 2 == 0) ? theme.spec.bgAltEven : theme.spec.bgAltOdd));
        XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);
        if (isSel) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, ry, 4, rowH);
        }

        int bw = pangoWidth(layoutSmall, actions[i].badge);
        int textMaxW = std::max(80, kWinWidth - bw - 48);
        drawPango(layoutIcon, actions[i].color, 10, ry, rowH, actions[i].icon);
        drawPango(layoutMain, isSel ? &colWhite : &colLight, 34, ry + 4, 22,
                  actions[i].title, textMaxW);
        drawPango(layoutSmall, isSel ? &colYellow : &colMuted, 34, ry + 25, 18,
                  actions[i].hint, textMaxW);
        drawPango(layoutSmall, actions[i].color, kWinWidth - bw - 8, ry, rowH,
                  actions[i].badge);
      }
    } else {
      bool isToxCall = (callId.rfind("tox:", 0) == 0 || activeSimSlot == 4);
      bool bbSasCard = !isToxCall &&
                       (callState == CallState::Active || callState == CallState::Outgoing) &&
                       (bbState == BbUiState::Established ||
                        bbState == BbUiState::Verified ||
                        bbState == BbUiState::LinkLost);
      if (bbSasCard) {
        // 4-Word Verification Card (119..203)
        XftColor* cardCol = (bbState == BbUiState::Verified)
                                ? &colGreen
                                : ((bbState == BbUiState::LinkLost) ? &colRed : &colYellow);
        XSetForeground(dpy, gc, theme.spec.bgOverlay);
        XFillRectangle(dpy, pix, gc, 6, 119, kWinWidth - 12, 84);
        XSetForeground(dpy, gc, cardCol->pixel);
        XDrawRectangle(dpy, pix, gc, 6, 119, kWinWidth - 13, 83);
        XDrawRectangle(dpy, pix, gc, 7, 120, kWinWidth - 15, 81);

        const char* cIcon = (bbState == BbUiState::Verified) ? kIconShield : kIconLock;
        std::string cTitle = (bbState == BbUiState::Verified)
                                 ? _("VERIFIED E2EE")
                                 : ((bbState == BbUiState::LinkLost)
                                        ? _("LINK LOST (MUTED)")
                                        : _("VERIFY PHRASE"));
        std::string gPill = gearUpperLabel(bbGear);
        int gpw = pangoWidth(layoutSmall, gPill);
        drawPango(layoutIcon, cardCol, 12, 121, 20, cIcon);
        drawPango(layoutSmall, cardCol, 30, 121, 20, cTitle, kWinWidth - 52 - gpw);
        drawPango(layoutSmall, &colBlue, kWinWidth - gpw - 12, 121, 20, gPill);

        XSetForeground(dpy, gc, theme.spec.divider);
        XFillRectangle(dpy, pix, gc, 10, 142, kWinWidth - 20, 1);

        auto wrapLtr = [](const std::string& s) -> std::string {
          return "\xE2\x81\xA6" + s + "\xE2\x81\xA9";
        };
        std::string w0 = wrapLtr(bbWords[0].empty() ? "----" : upperAsciiWord(bbWords[0]));
        std::string w1 = wrapLtr(bbWords[1].empty() ? "----" : upperAsciiWord(bbWords[1]));
        std::string w2 = wrapLtr(bbWords[2].empty() ? "----" : upperAsciiWord(bbWords[2]));
        std::string w3 = wrapLtr(bbWords[3].empty() ? "----" : upperAsciiWord(bbWords[3]));
        drawPango(layoutMain, &colWhite, 14, 144, 19, w0, 102);
        drawPango(layoutMain, &colWhite, 122, 144, 19, w1, 104);
        drawPango(layoutMain, &colWhite, 14, 164, 19, w2, 102);
        drawPango(layoutMain, &colWhite, 122, 164, 19, w3, 104);

        std::string pinDisp = "PIN: ";
        if (bbPin.size() == 6) {
          pinDisp += bbPin.substr(0, 3) + " " + bbPin.substr(3);
        } else {
          pinDisp += bbPin.empty() ? "---" : bbPin;
        }
        pinDisp = wrapLtr(pinDisp);
        std::string footHint = (bbState == BbUiState::Verified)
                                   ? _("Peer saved")
                                   : ((bbState == BbUiState::LinkLost)
                                          ? _("OK: Rekey")
                                          : _("Match? Press OK"));
        XftColor* fhCol = (bbState == BbUiState::Verified)
                              ? &colGreen
                              : ((bbState == BbUiState::LinkLost) ? &colRed : &colYellow);
        int fhw = pangoWidth(layoutSmall, footHint);
        drawPango(layoutSmall, &colBlue, 14, 185, 16, pinDisp,
                  std::max(70, kWinWidth - 30 - fhw));
        drawPango(layoutSmall, fhCol, kWinWidth - fhw - 12, 185, 16, footHint);

        // Primary Action Row (207..237)
        bool sel0 = (selectedRow == 0);
        XSetForeground(dpy, gc, sel0 ? theme.spec.selBg : theme.spec.bgAltEven);
        XFillRectangle(dpy, pix, gc, 0, 207, kWinWidth, 30);
        if (sel0) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, 207, 4, 30);
        }
        const char* actIcon = (bbState == BbUiState::Established)
                                  ? kIconShield
                                  : ((bbState == BbUiState::LinkLost) ? kIconKey : kIconLock);
        std::string actLbl = (bbState == BbUiState::Established)
                                 ? _("[OK] Confirm Phrase Match")
                                 : ((bbState == BbUiState::LinkLost)
                                        ? _("[OK] Rekey Session")
                                        : _("[4] Blackbox Options"));
        std::string actBadge = (bbState == BbUiState::Established)
                                   ? _("VERIFY")
                                   : ((bbState == BbUiState::LinkLost)
                                          ? _("REKEY")
                                          : _("MENU"));
        XftColor* abCol = (bbState == BbUiState::Established)
                              ? &colGreen
                              : ((bbState == BbUiState::LinkLost) ? &colYellow : &colBlue);
        int abw = pangoWidth(layoutSmall, actBadge);
        drawPango(layoutIcon, abCol, 10, 207, 30, actIcon);
        drawPango(layoutMain, sel0 ? &colWhite : &colLight, 32, 207, 30, actLbl,
                  std::max(80, kWinWidth - abw - 44));
        drawPango(layoutSmall, abCol, kWinWidth - abw - 8, 207, 30, actBadge);

        // Compact Hardware Telemetry Row (238..268)
        bool sel1 = (selectedRow == 1);
        XSetForeground(dpy, gc, sel1 ? theme.spec.selBg : theme.spec.bgAltOdd);
        XFillRectangle(dpy, pix, gc, 0, 238, kWinWidth, 30);
        if (sel1) {
          XSetForeground(dpy, gc, theme.spec.accent);
          XFillRectangle(dpy, pix, gc, 0, 238, 4, 30);
        }
        std::string outShort = btAudioOn ? "BT" : (speakerOn ? "SPK" : "EAR");
        char hwBuf[128];
        std::snprintf(hwBuf, sizeof(hwBuf), "[1]%s [2]%s [3]%s V:%d%%",
                      micMuted ? "MUTE" : "MIC",
                      isRec ? "REC" : "off",
                      outShort.c_str(),
                      callVolumePct);
        drawPango(layoutIcon, micMuted ? &colRed : &colGreen, 10, 238, 30,
                  micMuted ? kIconMicOff : kIconMicOn);
        drawPango(layoutSmall, sel1 ? &colWhite : &colLight, 32, 238, 30,
                  hwBuf, kWinWidth - 40);
      } else {
        const int kCtrlRows =
            (!isToxCall && (callState == CallState::Active ||
                            callState == CallState::Outgoing))
                ? 5
                : 4;
        for (int i = 0; i < kCtrlRows; ++i) {
          int ry = kBodyY + (i * kBodyH) / kCtrlRows;
          int nextRy = kBodyY + ((i + 1) * kBodyH) / kCtrlRows;
          int rowH = nextRy - ry;
          bool isSel = (selectedRow == i);

          XSetForeground(dpy, gc,
                         isSel ? theme.spec.selBg
                               : ((i % 2 == 0) ? theme.spec.bgAltEven : theme.spec.bgAltOdd));
          XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);
          if (isSel) {
            XSetForeground(dpy, gc, theme.spec.accent);
            XFillRectangle(dpy, pix, gc, 0, ry, 4, rowH);
          }

          if (i == 0) {
            const char* ic = micMuted ? kIconMicOff : kIconMicOn;
            XftColor* icCol = micMuted ? &colRed : &colGreen;
            std::string valStr = micMuted ? _("MUTED") : _("ON");
            int vw = pangoWidth(layoutMain, valStr);
            drawPango(layoutIcon, icCol, 10, ry, rowH, ic);
            drawPango(layoutMain, isSel ? &colWhite : &colLight, 34, ry, rowH,
                      _("[1] Microphone"), std::max(80, kWinWidth - vw - 48));
            drawPango(layoutMain, icCol, kWinWidth - vw - 8, ry, rowH, valStr);
          } else if (i == 1) {
            XftColor* icCol = isRec ? &colRed
                                    : (recordedClipCount > 0 ? &colGreen : &colMuted);
            std::string valStr;
            if (isRec) {
              valStr = std::string(_("REC")) + " " +
                       formatTimerSec(static_cast<int>((now - recordStartMs) / 1000));
            } else if (recordedClipCount > 0) {
              valStr = std::string(_("SAVED")) + " " + formatTimerSec(lastRecordedSec);
            } else {
              valStr = _("OFF");
            }
            int vw = pangoWidth(layoutMain, valStr);
            drawPango(layoutIcon, icCol, 10, ry, rowH, kIconRecord);
            drawPango(layoutMain, isSel ? &colWhite : &colLight, 34, ry, rowH,
                      _("[2] Record"), std::max(72, kWinWidth - vw - 44));
            drawPango(layoutMain, icCol, kWinWidth - vw - 8, ry, rowH, valStr);
          } else if (i == 2) {
            bool jackPlugged = (readIntFile("/tmp/sxmo_jack_plugged", 0) == 1);
            const char* ic = speakerOn ? kIconSpeaker : kIconEarpiece;
            XftColor* icCol = btAudioOn ? &colGreen : (speakerOn ? &colYellow : &colBlue);
            std::string valStr = btAudioOn ? _("BLUETOOTH")
                               : (speakerOn ? _("SPEAKER")
                               : (jackPlugged ? _("HEADPHONES") : _("EARPIECE")));
            int vw = pangoWidth(layoutMain, valStr);
            drawPango(layoutIcon, icCol, 10, ry, rowH, ic);
            drawPango(layoutMain, isSel ? &colWhite : &colLight, 34, ry, rowH,
                      _("[3] Audio Out"), std::max(80, kWinWidth - vw - 48));
            drawPango(layoutMain, icCol, kWinWidth - vw - 8, ry, rowH, valStr);
          } else if (kCtrlRows == 5 && i == 3) {
            const char* bbIc = (bbState == BbUiState::Handshake) ? kIconKey : kIconLock;
            XftColor* bbCol = (bbState == BbUiState::Handshake || bbState == BbUiState::Downgrading)
                                  ? &colYellow
                                  : ((bbState == BbUiState::Passive) ? &colBlue : &colMuted);
            int bbTotalChunks = (bbGear == "1") ? 6 : 3;
            std::string valStr = (bbState == BbUiState::Handshake)
                                     ? ("SYNC " + std::to_string(std::clamp(bbChunks, 0, bbTotalChunks)) +
                                        "/" + std::to_string(bbTotalChunks))
                                     : ((bbState == BbUiState::Downgrading)
                                            ? _("ENDING")
                                            : ((bbState == BbUiState::Passive)
                                                   ? _("AUTO")
                                                   : _("OFF")));
            int vw = pangoWidth(layoutMain, valStr);
            drawPango(layoutIcon, bbCol, 10, ry, rowH, bbIc);
            drawPango(layoutMain, isSel ? &colWhite : &colLight, 34, ry, rowH,
                      _("[4] Blackbox"), std::max(80, kWinWidth - vw - 48));
            drawPango(layoutMain, bbCol, kWinWidth - vw - 8, ry, rowH, valStr);
          } else {
            drawPango(layoutIcon, &colLight, 10, ry, rowH, kIconSpeaker);
            drawPango(layoutMain, isSel ? &colWhite : &colLight, 34, ry, rowH,
                      _("Volume"), 70);

            int barX = 104;
            int barW = 82;
            int barH = 10;
            int barY = ry + (rowH - barH) / 2;
            XSetForeground(dpy, gc, theme.spec.bgMain);
            XFillRectangle(dpy, pix, gc, barX, barY, barW, barH);
            XSetForeground(dpy, gc, theme.spec.border);
            XDrawRectangle(dpy, pix, gc, barX, barY, barW - 1, barH - 1);

            int fillW = ((barW - 2) * std::clamp(callVolumePct, 0, 100)) / 100;
            if (fillW > 0) {
              XSetForeground(dpy, gc, isSel ? theme.spec.accent : theme.spec.selBg);
              XFillRectangle(dpy, pix, gc, barX + 1, barY + 1, fillW, barH - 2);
            }

            char pctBuf[16];
            std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", callVolumePct);
            int pw = pangoWidth(layoutSmall, pctBuf);
            drawPango(layoutSmall, isSel ? &colYellow : &colLight,
                      kWinWidth - pw - 8, ry, rowH, pctBuf);
          }
        }
      }

      if (bbModalOpen && (callState == CallState::Active || callState == CallState::Outgoing)) {
        XSetForeground(dpy, gc, theme.spec.bgOverlay);
        XFillRectangle(dpy, pix, gc, 10, 118, kWinWidth - 20, 150);
        XSetForeground(dpy, gc, theme.spec.accent);
        XDrawRectangle(dpy, pix, gc, 10, 118, kWinWidth - 21, 149);

        drawPango(layoutIcon, &colGreen, 18, 121, 22, kIconShield);
        drawPango(layoutMain, &colYellow, 36, 121, 22, _("Blackbox Options"),
                  kWinWidth - 48);
        XSetForeground(dpy, gc, theme.spec.divider);
        XFillRectangle(dpy, pix, gc, 16, 143, kWinWidth - 32, 1);

        const char* mIcons[4] = {kIconShield, kIconKey, kIconLock, kIconMissedCall};
        std::string mLabels[4] = {
          bbVerified ? _("Phrase Verified") : _("Confirm Phrase Match"),
          _("Rekey Session"),
          _("Audio Gear"),
          _("Return to Plaintext")
        };
        std::string mBadges[4] = {
          bbVerified ? _("OK") : "",
          "",
          gearUpperLabel(bbGear),
          ""
        };
        XftColor* mCols[4] = {&colGreen, &colYellow, &colBlue, &colRed};
        for (int mi = 0; mi < 4; ++mi) {
          int mry = 145 + mi * 30;
          bool isMsel = (bbModalSel == mi);
          XSetForeground(dpy, gc, isMsel ? theme.spec.selBg : theme.spec.bgAltEven);
          XFillRectangle(dpy, pix, gc, 16, mry, kWinWidth - 32, 28);
          if (isMsel) {
            XSetForeground(dpy, gc, theme.spec.accent);
            XFillRectangle(dpy, pix, gc, 16, mry, 4, 28);
          }
          int bw = mBadges[mi].empty() ? 0 : pangoWidth(layoutSmall, mBadges[mi]);
          drawPango(layoutIcon, mCols[mi], 22, mry, 28, mIcons[mi]);
          drawPango(layoutMain, isMsel ? &colWhite : &colLight, 42, mry, 28,
                    mLabels[mi], std::max(70, kWinWidth - 68 - bw));
          if (bw > 0) {
            drawPango(layoutSmall, mCols[mi], kWinWidth - bw - 20, mry, 28,
                      mBadges[mi]);
          }
        }
      }
    }

    // 3. Softkey Footer Bar
    int sbY = kWinHeight - kSoftbarH;
    XSetForeground(dpy, gc, theme.spec.bgFooter);
    XFillRectangle(dpy, pix, gc, 0, sbY, kWinWidth, kSoftbarH);
    XSetForeground(dpy, gc, theme.spec.border);
    XFillRectangle(dpy, pix, gc, 0, sbY, kWinWidth, 1);

    std::string leftLabel;
    std::string centerLabel;
    std::string rightLabel;
    XftColor* leftCol = &colLight;
    XftColor* centerCol = &colGreen;
    XftColor* rightCol = &colRed;

    if (callState == CallState::SelectSim) {
      leftLabel = _("Dial");
      centerLabel = (selectedRow == 1) ? _("CALL SIM 2") : _("CALL SIM 1");
      rightLabel = _("Cancel");
      leftCol = &colGreen;
      centerCol = &colGreen;
      rightCol = &colRed;
    } else if (callState == CallState::Incoming) {
      leftLabel = _("Accept");
      centerLabel = _("ANSWER");
      rightLabel = _("Reject");
      leftCol = &colGreen;
      centerCol = &colGreen;
      rightCol = &colRed;
    } else if (callState == CallState::Outgoing || callState == CallState::Active) {
      if (bbModalOpen) {
        leftLabel = _("Select");
        centerLabel = _("OK");
        rightLabel = _("Back");
        leftCol = &colLight;
        centerCol = &colGreen;
        rightCol = &colLight;
      } else if (dtmfMode) {
        leftLabel = _("Controls");
        centerLabel = _("TONE");
        rightLabel = _("Hangup");
        leftCol = &colYellow;
        centerCol = &colYellow;
        rightCol = &colRed;
      } else if (bbState == BbUiState::Established) {
        leftLabel = _("Options");
        centerLabel = _("VERIFY");
        rightLabel = _("Hangup");
        leftCol = &colLight;
        centerCol = &colGreen;
        rightCol = &colRed;
      } else if (bbState == BbUiState::Handshake) {
        leftLabel = _("Cancel BB");
        centerLabel = _("TOGGLE");
        rightLabel = _("Hangup");
        leftCol = &colYellow;
        centerCol = &colYellow;
        rightCol = &colRed;
      } else if (bbState == BbUiState::Verified) {
        leftLabel = _("DTMF");
        centerLabel = _("BB MENU");
        rightLabel = _("Hangup");
        leftCol = &colLight;
        centerCol = &colBlue;
        rightCol = &colRed;
      } else if (bbState == BbUiState::LinkLost) {
        leftLabel = _("Options");
        centerLabel = _("REKEY");
        rightLabel = _("Hangup");
        leftCol = &colLight;
        centerCol = &colYellow;
        rightCol = &colRed;
      } else {
        leftLabel = _("DTMF");
        centerLabel = _("TOGGLE");
        rightLabel = _("Hangup");
        leftCol = &colLight;
        centerCol = &colYellow;
        rightCol = &colRed;
      }
    } else if (callState == CallState::Ended) {
      leftLabel = _("Call Log");
      centerLabel = _("CLOSE");
      rightLabel = _("Close");
      leftCol = &colLight;
      centerCol = &colLight;
      rightCol = &colLight;
    } else {
      leftLabel = _("Dialer");
      centerLabel = _("TOGGLE");
      rightLabel = _("Close");
      leftCol = &colLight;
      centerCol = &colGreen;
      rightCol = &colLight;
    }

    drawPango(layoutMain, leftCol, 6, sbY + 1, kSoftbarH - 1, leftLabel);
    int cw = pangoWidth(layoutMain, centerLabel);
    drawPango(layoutMain, centerCol, (kWinWidth - cw) / 2, sbY + 1,
              kSoftbarH - 1, centerLabel);
    int rw = pangoWidth(layoutMain, rightLabel);
    drawPango(layoutMain, rightCol, kWinWidth - rw - 6, sbY + 1,
              kSoftbarH - 1, rightLabel);

    if (visible) {
      XCopyArea(dpy, pix, win, gc, 0, 0, kWinWidth, kWinHeight, 0, 0);
      XFlush(dpy);
    }
  };

  // Pre-warm glyph cache into offscreen Pixmap at startup
  render();
  drawPango(layoutIcon, &colGreen, 0, 0, 20,
            std::string(kIconPhone) + kIconInCall + kIconOutCall + kIconMissedCall +
            kIconMicOn + kIconMicOff + kIconSpeaker + kIconEarpiece + kIconRecord +
            kIconSoundOff + kIconUser + kIconLock + kIconShield + kIconKey);
  render();
  XSync(dpy, False);

  auto showWindow = [&]() {
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("callscreen", "locker");
    if (isFlipClosed()) {
      runAsyncArgv("/usr/bin/bananarchy-lid-gate.sh", "wake");
      return;
    }
    wakeDisplayHardware(dpy);
    sendPluginCommand("locker", "UNGRAB");
    theme.checkAndReload(dpy, screen, visual, cmap, layoutMain, layoutSmall,
                         layoutIcon, layoutNum, win);
    reloadContactsIfNeeded();
    refreshHardwareAudioState();

    if (!visible) {
      openStartMs = nowMs();
      startupIgnoreUntilMs = openStartMs + 70;
      initialSoftkeysReleased = (querySoftkeysDown(dpy) == 0);
      softkeyPending = 0;
      softkeyDeadlineMs = 0;
      visible = true;
      XMapRaised(dpy, win);
      render();
      grabPluginKeyboard(dpy, win);
      XFlush(dpy);
    } else {
      XMapRaised(dpy, win);
      grabPluginKeyboard(dpy, win);
      render();
    }
  };

  auto hideWindow = [&](bool drainSoftkeys) {
    if (!visible) {
      return;
    }
    int xfd = ConnectionNumber(dpy);
    if (drainSoftkeys) {
      int64_t drainDeadline = nowMs() + 180;
      while (nowMs() < drainDeadline && querySoftkeysDown(dpy) != 0) {
        while (XPending(dpy)) {
          XEvent ev;
          XNextEvent(dpy, &ev);
        }
        struct pollfd pfd {};
        pfd.fd = xfd;
        pfd.events = POLLIN;
        ::poll(&pfd, 1, 10);
      }
      writeSoftkeySuppress(nowMs() + 300);
    }
    XUngrabKeyboard(dpy, CurrentTime);
    XUnmapWindow(dpy, win);
    XFlush(dpy);
    ::unlink(activePidPath.c_str());
    visible = false;
    softkeyPending = 0;
    softkeyDeadlineMs = 0;
  };

  auto resolveActiveModemCallId = [&]() -> std::string {
    if (!callId.empty() && callId != "-" && callId != "sim" && callId != "test") {
      return callId;
    }
    std::string callsDir = getRuntimeFile("sxmo_calls");
    DIR* d = ::opendir(callsDir.c_str());
    if (d) {
      struct dirent* ent;
      while ((ent = ::readdir(d)) != nullptr) {
        if (!isLiveSxmoCallFile(callsDir, ent->d_name)) {
          continue;
        }
        std::string name = ent->d_name;
        size_t dot = name.find('.');
        if (dot != std::string::npos && dot > 0) {
          std::string candidate = name.substr(0, dot);
          bool validId = (candidate.rfind("sub1_", 0) == 0 ||
                          candidate.rfind("sub0_", 0) == 0);
          if (!validId) {
            validId = !candidate.empty();
            for (char c : candidate) {
              if (!std::isdigit(static_cast<unsigned char>(c))) {
                validId = false;
                break;
              }
            }
          }
          if (validId) {
            ::closedir(d);
            callId = candidate;
            return callId;
          }
        }
      }
      ::closedir(d);
    }
    return callId;
  };

  auto stopRingingJobs = [&]() {
    stopComfortRingback();
    ::unlink("/tmp/sxmo_call_ringing");
    runAsyncCmd("sxmo_jobs.sh stop ringing >/dev/null 2>&1; "
                "killall -q -TERM bananarchy-melody pw-play mpv sxmo_vibrate >/dev/null 2>&1; "
                "pids=\"$(pgrep -f '[s]xmo_hook_ring\\.sh|[p]w-play.*ring|[m]pv.*ring' 2>/dev/null)\"; "
                "[ -n \"$pids\" ] && kill -TERM $pids >/dev/null 2>&1 || true");
  };

  auto acceptIncomingCall = [&]() {
    if (callState != CallState::Incoming) {
      return;
    }
    std::string cid = resolveActiveModemCallId();
    callState = CallState::Active;
    callStartMs = nowMs();
    ringMuted = false;
    dtmfMode = false;
    dtmfSent.clear();
    selectedRow = 0;
    writeActiveStateFiles();
    stopRingingJobs();
    notifyCoverCall("active", callNumber, contactName, activeSimSlot,
                    currentCoverBbTag());
    if (!isVoipCallId(cid)) {
      writeIntFile("/tmp/sxmo_in_call", 1);
    }
    setSpeakerRoute(false, hasBtAudioCard());
    startCellularBlackboxDaemon(callIsIncoming, callNumber, bbForceNext);
    bbForceNext = false;
    render();

    if (cid.rfind("sip:", 0) == 0) {
      sendPluginCommand("sip", "CALL_ACCEPT " + cid);
    } else if (cid.rfind("tox:", 0) == 0) {
      sendPluginCommand("tox", "CALL_ACCEPT " + cid);
    } else if (isImsUserspaceCall(cid)) {
      runAsyncArgv("/usr/bin/bananarchy-imsctl", "call-accept", cid.c_str());
    } else if (!cid.empty() && cid != "-" && cid != "sim" && cid != "test") {
      runAsyncArgv("sxmo_modemcall.sh", "pickup", cid.c_str());
    }
  };

  auto silenceRing = [&]() {
    if (callState != CallState::Incoming || ringMuted) {
      return;
    }
    ringMuted = true;
    stopRingingJobs();
    notifyCoverCall("muted", callNumber, contactName, activeSimSlot);
    std::string cid = resolveActiveModemCallId();
    if (cid.rfind("sip:", 0) == 0) {
      sendPluginCommand("sip", "CALL_MUTE_RING " + cid);
    } else if (cid.rfind("tox:", 0) == 0) {
      sendPluginCommand("tox", "CALL_MUTE_RING " + cid);
    } else if (!cid.empty() && cid != "-" && cid != "sim" && cid != "test" &&
               !isImsUserspaceCall(cid)) {
      runAsyncArgv("sxmo_modemcall.sh", "mute", cid.c_str());
    }
    statusNotice = _("Ringtone silenced");
    statusNoticeUntilMs = nowMs() + 2500;
    render();
  };

  auto transitionToEnded = [&](const std::string& reason) {
    bool wasIncoming = (callState == CallState::Incoming);
    stopCellularBlackboxDaemon();
    resetBlackboxUiState();
    bbForceNext = false;
    stopComfortRingback();
    stopRecording();
    if (micMuted) {
      setMicMuted(false);
    }
    if (callStartMs > 0 &&
        (callState == CallState::Active || callState == CallState::Outgoing)) {
      lastFinalDurationSec = static_cast<int>((nowMs() - callStartMs) / 1000);
    } else {
      lastFinalDurationSec = 0;
    }
    endReason = reason.empty() ? "CALL ENDED" : reason;
    callState = CallState::Ended;
    callId.clear();
    endedAtMs = nowMs();
    dtmfMode = false;
    ringMuted = false;
    writeActiveStateFiles();
    stopRingingJobs();
    if (wasIncoming && endReason == "CALL ENDED") {
      notifyCoverCall("missed", callNumber, contactName, activeSimSlot);
    } else {
      notifyCoverCall("none", "", "", 0);
    }
    btAudioOn = false;
    runAsyncCmd("sxmo_modemaudio.sh disable_call_audio_mode >/dev/null 2>&1");
    render();
  };

  int missingModemPolls = 0;

  auto resetToIdleAndClose = [&]() {
    stopCellularBlackboxDaemon();
    resetBlackboxUiState();
    bbForceNext = false;
    stopRecording();
    if (micMuted) {
      setMicMuted(false);
    }
    stopRingingJobs();
    notifyCoverCall("none", "", "", 0);
    btAudioOn = false;
    dtmfMode = false;
    ringMuted = false;
    sipZrtpSas.clear();
    callState = CallState::Idle;
    callId.clear();
    callNumber.clear();
    contactName.clear();
    endedAtMs = 0;
    missingModemPolls = 0;
    writeActiveStateFiles();
    hideWindow(false);
    runAsyncCmd("sxmo_modemaudio.sh disable_call_audio_mode >/dev/null 2>&1");
  };

  auto hangupQmiVoiceCallsNow = [&]() {
    constexpr int kAfQipcrtr = 42;
    constexpr uint32_t kQrtrPortCtrl = 0xfffffffeu;
    constexpr uint32_t kQrtrTypeNewServer = 4;
    constexpr uint32_t kQrtrTypeNewLookup = 10;
    constexpr uint32_t kQmiServiceVoice = 9;

    struct SockAddrQrtr {
      unsigned short sq_family;
      uint32_t sq_node;
      uint32_t sq_port;
    };
    struct QrtrCtrlPkt {
      uint32_t cmd;
      uint32_t service;
      uint32_t instance;
      uint32_t node;
      uint32_t port;
    } __attribute__((packed));

    int lfd = ::socket(kAfQipcrtr, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) {
      return;
    }
    SockAddrQrtr localSq {};
    socklen_t sl = sizeof(localSq);
    if (::getsockname(lfd, reinterpret_cast<struct sockaddr*>(&localSq), &sl) < 0) {
      ::close(lfd);
      return;
    }
    SockAddrQrtr ctrlSq { kAfQipcrtr, localSq.sq_node, kQrtrPortCtrl };
    QrtrCtrlPkt lookup { kQrtrTypeNewLookup, kQmiServiceVoice, 0, 0, 0 };
    if (::sendto(lfd, &lookup, sizeof(lookup), 0,
                 reinterpret_cast<const struct sockaddr*>(&ctrlSq),
                 sizeof(ctrlSq)) < 0) {
      ::close(lfd);
      return;
    }
    uint32_t vNode = 0, vPort = 0;
    bool foundSrv = false;
    for (int i = 0; i < 8; ++i) {
      struct pollfd pfd { lfd, POLLIN, 0 };
      if (::poll(&pfd, 1, 30) <= 0) break;
      QrtrCtrlPkt pkt {};
      ssize_t n = ::recv(lfd, &pkt, sizeof(pkt), 0);
      if (n >= static_cast<ssize_t>(sizeof(pkt)) && pkt.cmd == kQrtrTypeNewServer) {
        if (pkt.service == kQmiServiceVoice && pkt.port != 0) {
          vNode = pkt.node;
          vPort = pkt.port;
          foundSrv = true;
          break;
        }
        if (pkt.service == 0 && pkt.node == 0 && pkt.port == 0) break;
      }
    }
    ::close(lfd);
    if (!foundSrv) {
      return;
    }

    SockAddrQrtr vSq { kAfQipcrtr, vNode, vPort };
    for (int sub : {1, 0}) {
      int sfd = ::socket(kAfQipcrtr, SOCK_DGRAM | SOCK_CLOEXEC, 0);
      if (sfd < 0) continue;
      uint8_t bindReq[11] = {
        0x00, 0x01, 0x00, 0x44, 0x00, 0x04, 0x00,
        0x01, 0x01, 0x00, static_cast<uint8_t>(sub)
      };
      ::sendto(sfd, bindReq, sizeof(bindReq), 0,
               reinterpret_cast<const struct sockaddr*>(&vSq), sizeof(vSq));
      struct pollfd pfd { sfd, POLLIN, 0 };
      int64_t bindDeadline = nowMs() + 60;
      while (nowMs() < bindDeadline) {
        int waitMs = static_cast<int>(std::max<int64_t>(2, bindDeadline - nowMs()));
        if (::poll(&pfd, 1, waitMs) <= 0) break;
        uint8_t tmp[512];
        ssize_t rlen = ::recv(sfd, tmp, sizeof(tmp), 0);
        if (rlen >= 7 && tmp[0] == 0x02 && tmp[1] == 0x01 && tmp[2] == 0x00 &&
            tmp[3] == 0x44 && tmp[4] == 0x00) {
          break;
        }
      }

      uint8_t infoReq[7] = { 0x00, 0x02, 0x00, 0x2F, 0x00, 0x00, 0x00 };
      ::sendto(sfd, infoReq, sizeof(infoReq), 0,
               reinterpret_cast<const struct sockaddr*>(&vSq), sizeof(vSq));
      std::vector<uint8_t> cidsToHangup;
      bool gotCallInfo = false;
      int64_t infoDeadline = nowMs() + 80;
      while (nowMs() < infoDeadline) {
        int waitMs = static_cast<int>(std::max<int64_t>(2, infoDeadline - nowMs()));
        if (::poll(&pfd, 1, waitMs) <= 0) break;
        uint8_t buf[1024];
        ssize_t rlen = ::recv(sfd, buf, sizeof(buf), 0);
        if (rlen >= 7 && buf[0] == 0x02 && buf[1] == 0x02 && buf[2] == 0x00 &&
            buf[3] == 0x2F && buf[4] == 0x00) {
          gotCallInfo = true;
          const uint8_t* rawCi01 = nullptr;
          uint16_t lenCi01 = 0;
          const uint8_t* rawCi10 = nullptr;
          uint16_t lenCi10 = 0;
          size_t pos = 7;
          while (pos + 3 <= static_cast<size_t>(rlen)) {
            uint8_t tt = buf[pos];
            uint16_t tl = static_cast<uint16_t>(buf[pos + 1]) |
                          (static_cast<uint16_t>(buf[pos + 2]) << 8);
            pos += 3;
            if (pos + tl > static_cast<size_t>(rlen)) break;
            if (tt == 0x01) {
              rawCi01 = buf + pos;
              lenCi01 = tl;
            } else if (tt == 0x10) {
              rawCi10 = buf + pos;
              lenCi10 = tl;
            }
            pos += tl;
          }
          const uint8_t* rawCi = rawCi01 ? rawCi01 : rawCi10;
          uint16_t lenCi = rawCi01 ? lenCi01 : lenCi10;
          if (rawCi && lenCi >= 1) {
            uint8_t cnt = rawCi[0];
            size_t off = 1;
            for (uint8_t i = 0; i < cnt && off + 7 <= lenCi; ++i, off += 7) {
              uint8_t cid = rawCi[off];
              uint8_t cstate = rawCi[off + 1];
              if (cstate != 8 && cstate != 9 && cid > 0) {
                cidsToHangup.push_back(cid);
              }
            }
          }
          break;
        }
      }
      if (!gotCallInfo && cidsToHangup.empty()) {
        cidsToHangup.push_back(1);
      }
      uint8_t txn = 3;
      for (uint8_t cid : cidsToHangup) {
        uint8_t endReq[11] = {
          0x00, txn, 0x00, 0x21, 0x00, 0x04, 0x00,
          0x01, 0x01, 0x00, cid
        };
        ::sendto(sfd, endReq, sizeof(endReq), 0,
                 reinterpret_cast<const struct sockaddr*>(&vSq), sizeof(vSq));
        int64_t endDeadline = nowMs() + 50;
        while (nowMs() < endDeadline) {
          int waitMs = static_cast<int>(std::max<int64_t>(2, endDeadline - nowMs()));
          if (::poll(&pfd, 1, waitMs) <= 0) break;
          uint8_t tmp[512];
          ssize_t rlen = ::recv(sfd, tmp, sizeof(tmp), 0);
          if (rlen >= 7 && tmp[0] == 0x02 && tmp[1] == txn && tmp[2] == 0x00 &&
              tmp[3] == 0x21 && tmp[4] == 0x00) {
            break;
          }
        }
        ++txn;
      }
      ::close(sfd);
    }
  };

  auto hangupCall = [&](bool closeImmediately = false) {
    lastHangupMs = nowMs();
    writeIntFile("/tmp/sxmo_hangup_requested", 1);
    std::string cid = resolveActiveModemCallId();
    if (!cid.empty() && cid != "-" && cid != "sim" && cid != "test") {
      lastRejectedCallId = cid;
    } else {
      lastRejectedCallId.clear();
    }
    bool wasIncoming = (callState == CallState::Incoming);
    stopRingingJobs();
    if (cid.rfind("sip:", 0) == 0 || activeSimSlot == 3) {
      sendPluginCommand("sip", "CALL_HANGUP " + cid);
    } else if (cid.rfind("tox:", 0) == 0 || activeSimSlot == 4) {
      sendPluginCommand("tox", "CALL_HANGUP " + cid);
    } else if (isImsUserspaceCall(cid)) {
      runAsyncArgv("/usr/bin/bananarchy-imsctl", "call-hangup", cid.c_str());
      runAsyncArgv("sxmo_modemcall.sh", "hangup", cid.c_str());
    } else {
      hangupQmiVoiceCallsNow();
      std::string callsDir = getRuntimeFile("sxmo_calls");
      DIR* d = ::opendir(callsDir.c_str());
      if (d) {
        struct dirent* ent;
        while ((ent = ::readdir(d)) != nullptr) {
          if (ent->d_name[0] != '.' && ent->d_name[0] != '\0') {
            std::string fn(ent->d_name);
            if (fn.rfind("sub", 0) == 0 ||
                fn.find(".ringing-in") != std::string::npos ||
                fn.find(".dialing") != std::string::npos ||
                fn.find(".ringing-out") != std::string::npos ||
                fn.find(".active") != std::string::npos ||
                fn.find(".held") != std::string::npos ||
                fn.find(".waiting") != std::string::npos) {
              std::string fpPath = callsDir + "/" + fn;
              ::unlink(fpPath.c_str());
            }
          }
        }
        ::closedir(d);
      }
      if (!cid.empty() && cid != "-" && cid != "sim" && cid != "test") {
        runAsyncArgv("sxmo_modemcall.sh", "hangup", cid.c_str());
      } else {
        runAsyncArgv("sxmo_modemcall.sh", "hangup", "all");
        sendPluginCommand("sip", "CALL_HANGUP");
        sendPluginCommand("tox", "CALL_HANGUP");
      }
    }
    if (closeImmediately || !visible || callState == CallState::Idle ||
        callState == CallState::SelectSim || callState == CallState::Ended) {
      resetToIdleAndClose();
    } else {
      transitionToEnded(wasIncoming ? N_("CALL REJECTED") : N_("CALL ENDED"));
    }
  };

  auto sendDtmfTone = [&](char ch) {
    dtmfSent.push_back(ch);
    if (dtmfSent.size() > 16) {
      dtmfSent.erase(0, dtmfSent.size() - 16);
    }
    std::string cid = resolveActiveModemCallId();
    if (cid.rfind("sip:", 0) == 0) {
      sendPluginCommand("sip", std::string("CALL_DTMF ") + ch);
    } else if (isImsUserspaceCall(cid)) {
      char chStr[2] = {ch, '\0'};
      runAsyncArgv("/usr/bin/bananarchy-imsctl", "call-dtmf", chStr, cid.c_str());
    } else if (!cid.empty() && cid != "-" && cid != "sim" && cid != "test" &&
               cid.rfind("tox:", 0) != 0) {
      if (cid.rfind("sub", 0) == 0) {
        char cmd[160];
        std::snprintf(cmd, sizeof(cmd),
                      "doas -n /usr/libexec/msm-modem-uim-selection call-dtmf '%c' >/dev/null 2>&1",
                      ch);
        runAsyncCmd(cmd);
      } else {
        char cmd[160];
        std::snprintf(cmd, sizeof(cmd),
                      "mmcli -m any -o '%s' --send-dtmf='%c' >/dev/null 2>&1",
                      cid.c_str(), ch);
        runAsyncCmd(cmd);
      }
    }
    render();
  };

  auto queryQmiVoiceCalls = [&](std::string& outId, std::string& outDir,
                                std::string& outState, std::string& outNum,
                                bool& outSawTerminated) -> bool {
    constexpr int kAfQipcrtr = 42;
    constexpr uint32_t kQrtrPortCtrl = 0xfffffffeu;
    constexpr uint32_t kQrtrTypeNewServer = 4;
    constexpr uint32_t kQrtrTypeNewLookup = 10;
    constexpr uint32_t kQmiServiceVoice = 9;

    struct SockAddrQrtr {
      unsigned short sq_family;
      uint32_t sq_node;
      uint32_t sq_port;
    };
    struct QrtrCtrlPkt {
      uint32_t cmd;
      uint32_t service;
      uint32_t instance;
      uint32_t node;
      uint32_t port;
    } __attribute__((packed));

    int lfd = ::socket(kAfQipcrtr, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) {
      return false;
    }
    SockAddrQrtr localSq {};
    socklen_t sl = sizeof(localSq);
    if (::getsockname(lfd, reinterpret_cast<struct sockaddr*>(&localSq), &sl) < 0) {
      ::close(lfd);
      return false;
    }
    SockAddrQrtr ctrlSq { kAfQipcrtr, localSq.sq_node, kQrtrPortCtrl };
    QrtrCtrlPkt lookup { kQrtrTypeNewLookup, kQmiServiceVoice, 0, 0, 0 };
    if (::sendto(lfd, &lookup, sizeof(lookup), 0,
                 reinterpret_cast<const struct sockaddr*>(&ctrlSq),
                 sizeof(ctrlSq)) < 0) {
      ::close(lfd);
      return false;
    }
    uint32_t vNode = 0, vPort = 0;
    bool foundSrv = false;
    for (int i = 0; i < 8; ++i) {
      struct pollfd pfd { lfd, POLLIN, 0 };
      if (::poll(&pfd, 1, 40) <= 0) break;
      QrtrCtrlPkt pkt {};
      ssize_t n = ::recv(lfd, &pkt, sizeof(pkt), 0);
      if (n >= static_cast<ssize_t>(sizeof(pkt)) && pkt.cmd == kQrtrTypeNewServer) {
        if (pkt.service == kQmiServiceVoice && pkt.port != 0) {
          vNode = pkt.node;
          vPort = pkt.port;
          foundSrv = true;
          break;
        }
        if (pkt.service == 0 && pkt.node == 0 && pkt.port == 0) break;
      }
    }
    ::close(lfd);
    if (!foundSrv) {
      return false;
    }

    SockAddrQrtr vSq { kAfQipcrtr, vNode, vPort };
    bool gotValidReply = false;
    for (int sub : {1, 0}) {
      int sfd = ::socket(kAfQipcrtr, SOCK_DGRAM | SOCK_CLOEXEC, 0);
      if (sfd < 0) continue;
      uint8_t bindReq[11] = {
        0x00, 0x01, 0x00, 0x44, 0x00, 0x04, 0x00,
        0x01, 0x01, 0x00, static_cast<uint8_t>(sub)
      };
      ::sendto(sfd, bindReq, sizeof(bindReq), 0,
               reinterpret_cast<const struct sockaddr*>(&vSq), sizeof(vSq));
      struct pollfd pfd { sfd, POLLIN, 0 };
      int64_t bindDeadline = nowMs() + 150;
      while (nowMs() < bindDeadline) {
        int waitMs = static_cast<int>(std::max<int64_t>(5, bindDeadline - nowMs()));
        if (::poll(&pfd, 1, waitMs) <= 0) break;
        uint8_t tmp[512];
        ssize_t rlen = ::recv(sfd, tmp, sizeof(tmp), 0);
        if (rlen >= 7 && tmp[0] == 0x02 && tmp[1] == 0x01 && tmp[2] == 0x00 &&
            tmp[3] == 0x44 && tmp[4] == 0x00) {
          break;
        }
      }
      uint8_t infoReq[7] = { 0x00, 0x02, 0x00, 0x2F, 0x00, 0x00, 0x00 };
      ::sendto(sfd, infoReq, sizeof(infoReq), 0,
               reinterpret_cast<const struct sockaddr*>(&vSq), sizeof(vSq));
      int64_t infoDeadline = nowMs() + 200;
      while (nowMs() < infoDeadline) {
        int waitMs = static_cast<int>(std::max<int64_t>(5, infoDeadline - nowMs()));
        if (::poll(&pfd, 1, waitMs) <= 0) break;
        uint8_t buf[1024];
        ssize_t rlen = ::recv(sfd, buf, sizeof(buf), 0);
        if (rlen >= 7 && buf[0] == 0x02 && buf[1] == 0x02 && buf[2] == 0x00 &&
            buf[3] == 0x2F && buf[4] == 0x00) {
          gotValidReply = true;
          const uint8_t* rawCi01 = nullptr;
          uint16_t lenCi01 = 0;
          const uint8_t* rawCi10 = nullptr;
          uint16_t lenCi10 = 0;
          const uint8_t* rawNum11 = nullptr;
          uint16_t lenNum11 = 0;
          size_t pos = 7;
          while (pos + 3 <= static_cast<size_t>(rlen)) {
            uint8_t tt = buf[pos];
            uint16_t tl = static_cast<uint16_t>(buf[pos + 1]) |
                          (static_cast<uint16_t>(buf[pos + 2]) << 8);
            pos += 3;
            if (pos + tl > static_cast<size_t>(rlen)) break;
            if (tt == 0x01) {
              rawCi01 = buf + pos;
              lenCi01 = tl;
            } else if (tt == 0x10) {
              rawCi10 = buf + pos;
              lenCi10 = tl;
            } else if (tt == 0x11) {
              rawNum11 = buf + pos;
              lenNum11 = tl;
            }
            pos += tl;
          }
          const uint8_t* rawCi = rawCi01 ? rawCi01 : rawCi10;
          uint16_t lenCi = rawCi01 ? lenCi01 : lenCi10;
          const uint8_t* rawNum = rawCi01 ? rawCi10 : rawNum11;
          uint16_t lenNum = rawCi01 ? lenCi10 : lenNum11;
          if (rawCi && lenCi >= 1) {
            uint8_t cnt = rawCi[0];
            size_t off = 1;
            for (uint8_t i = 0; i < cnt && off + 7 <= lenCi; ++i, off += 7) {
              uint8_t cid = rawCi[off];
              uint8_t cstate = rawCi[off + 1];
              uint8_t cdir = rawCi[off + 3];
              if (cstate == 8 || cstate == 9) {
                outSawTerminated = true;
                continue;
              }
              std::string st;
              if (cstate == 3) st = "active";
              else if (cstate == 2 || cstate == 7) st = "ringing-in";
              else if (cstate == 5) st = "ringing-out";
              else if (cstate == 1 || cstate == 4 || cstate == 10) st = "dialing";
              else if (cstate == 6) st = "held";
              if (!st.empty() && outId.empty()) {
                outId = (sub == 1) ? ("sub1_" + std::to_string(cid))
                                   : ("sub0_" + std::to_string(cid));
                outState = st;
                outDir = (cdir == 2) ? "incoming" : "outgoing";
                if (rawNum && lenNum >= 1) {
                  uint8_t ncnt = rawNum[0];
                  size_t noff = 1;
                  for (uint8_t ni = 0; ni < ncnt && noff + 3 <= lenNum; ++ni) {
                    uint8_t ncid = rawNum[noff];
                    uint8_t nlen = rawNum[noff + 2];
                    noff += 3;
                    if (noff + nlen > lenNum) break;
                    if (ncid == cid && nlen > 0) {
                      outNum.assign(reinterpret_cast<const char*>(rawNum + noff), nlen);
                      outNum = trimStr(outNum);
                    }
                    noff += nlen;
                  }
                }
              }
            }
          }
          break;
        }
      }
      ::close(sfd);
    }
    return gotValidReply;
  };

  auto syncModemCalls = [&]() {
    if (callId == "sim" || callId == "test" || isVoipCallId(callId)) {
      return;
    }
    if (lastHangupMs > 0 && nowMs() - lastHangupMs < 4000 &&
        ::access("/tmp/sxmo_hangup_requested", F_OK) == 0) {
      return;
    }
    std::string foundId;
    std::string foundDir;
    std::string foundState;
    std::string foundNum;
    bool sawTerminated = false;

    if (callId.rfind("sub1_", 0) != 0) {
      FILE* fp = ::popen("mmcli -m any --voice-list-calls -a 2>/dev/null", "r");
      if (fp) {
        char line[512];
        while (std::fgets(line, sizeof(line), fp)) {
          std::string s(line);
          if (s.find("No calls") != std::string::npos) {
            continue;
          }
          if (s.find("terminated") != std::string::npos) {
            sawTerminated = true;
            continue;
          }
          size_t callPos = s.find("/Call/");
          if (callPos == std::string::npos) {
            continue;
          }
          size_t idStart = callPos + 6;
          size_t idEnd = idStart;
          while (idEnd < s.size() && std::isdigit(static_cast<unsigned char>(s[idEnd]))) {
            ++idEnd;
          }
          if (idEnd == idStart) {
            continue;
          }
          foundId = s.substr(idStart, idEnd - idStart);
          if (s.find("incoming") != std::string::npos) {
            foundDir = "incoming";
          } else if (s.find("outgoing") != std::string::npos) {
            foundDir = "outgoing";
          }
          size_t lp = s.find('(');
          size_t rp = s.find(')', lp == std::string::npos ? 0 : lp);
          if (lp != std::string::npos && rp != std::string::npos && rp > lp + 1) {
            foundState = s.substr(lp + 1, rp - lp - 1);
          }
          break;
        }
        ::pclose(fp);
      }
    }

    if (sawTerminated) {
      runAsyncCmd("sxmo_modem.sh checkforfinishedcalls >/dev/null 2>&1");
    }

    bool qmiOk = true;
    if (foundId.empty()) {
      qmiOk = queryQmiVoiceCalls(foundId, foundDir, foundState, foundNum, sawTerminated);
    }

    if (!foundId.empty()) {
      missingModemPolls = 0;
      if (callId.empty() || callId == "-") {
        callId = foundId;
      }
      if (callNumber.empty()) {
        if (!foundNum.empty()) {
          updateCallerDetails(foundId, foundNum);
        } else {
          char numCmd[160];
          std::snprintf(numCmd, sizeof(numCmd),
                        "sxmo_modemcall.sh vid_to_number '%s' 2>/dev/null",
                        foundId.c_str());
          FILE* nfp = ::popen(numCmd, "r");
          if (nfp) {
            char nbuf[128];
            if (std::fgets(nbuf, sizeof(nbuf), nfp)) {
              updateCallerDetails(foundId, trimStr(nbuf));
            }
            ::pclose(nfp);
          }
        }
      }
      if (foundState == "active" && callState != CallState::Active) {
        if (callState != CallState::Outgoing) {
          speakerOn = false;
          btAudioOn = hasBtAudioCard();
          if (!isVoipCallId(callId)) {
            writeIntFile("/tmp/sxmo_in_call", 1);
            if (!callId.empty() && callId != "-") {
              std::string callsDir = getRuntimeFile("sxmo_calls");
              ::mkdir(callsDir.c_str(), 0755);
              std::string pickPath = callsDir + "/" + callId + ".pickedupcall";
              int pfd = ::open(pickPath.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
              if (pfd >= 0) ::close(pfd);
            }
          }
        } else if (!isVoipCallId(callId) && ::access("/tmp/sxmo_in_call", F_OK) != 0) {
          writeIntFile("/tmp/sxmo_in_call", 1);
        }
        callState = CallState::Active;
        callStartMs = nowMs();
        ringMuted = false;
        writeActiveStateFiles();
        stopRingingJobs();
        notifyCoverCall("active", callNumber, contactName, activeSimSlot,
                        currentCoverBbTag());
        setSpeakerRoute(speakerOn, btAudioOn);
        startCellularBlackboxDaemon(callIsIncoming, callNumber, bbForceNext);
        bbForceNext = false;
        render();
      } else if (foundState == "ringing-in" && callState == CallState::Idle) {
        callState = CallState::Incoming;
        callStartMs = nowMs();
        selectedRow = 0;
        writeActiveStateFiles();
        notifyCoverCall("incoming", callNumber, contactName, activeSimSlot);
        render();
      } else if ((foundState == "dialing" || foundState == "ringing-out") &&
                 callState == CallState::Idle) {
        callState = CallState::Outgoing;
        callStartMs = nowMs();
        selectedRow = 0;
        writeActiveStateFiles();
        render();
      }
    } else if (callState == CallState::Active || callState == CallState::Incoming ||
               sawTerminated ||
               (callState == CallState::Outgoing &&
                ((!callId.empty() && callId != "-") || nowMs() - callStartMs > 3500))) {
      if (!sawTerminated && (!qmiOk || ++missingModemPolls < 2)) {
        return;
      }
      missingModemPolls = 0;
      std::string callsDir = getRuntimeFile("sxmo_calls");
      DIR* d = ::opendir(callsDir.c_str());
      if (d) {
        struct dirent* ent;
        while ((ent = ::readdir(d)) != nullptr) {
          if (ent->d_name[0] != '.' && ent->d_name[0] != '\0') {
            std::string fn(ent->d_name);
            if (fn.rfind("sub", 0) == 0 ||
                fn.find(".ringing-in") != std::string::npos ||
                fn.find(".dialing") != std::string::npos ||
                fn.find(".ringing-out") != std::string::npos ||
                fn.find(".active") != std::string::npos ||
                fn.find(".held") != std::string::npos ||
                fn.find(".waiting") != std::string::npos) {
              std::string fpPath = callsDir + "/" + fn;
              ::unlink(fpPath.c_str());
            }
          }
        }
        ::closedir(d);
      }
      transitionToEnded("CALL ENDED");
    }
  };

  auto handleFifoCommand = [&](const std::string& rawLine) {
    std::string line = trimStr(rawLine);
    if (line.empty() || line == "NOP") {
      return;
    }
    if (line == "CLOSE") {
      if (callState == CallState::SelectSim || callState == CallState::Ended) {
        callState = CallState::Idle;
        callId.clear();
        callNumber.clear();
        contactName.clear();
        endedAtMs = 0;
        writeActiveStateFiles();
      }
      hideWindow(false);
      return;
    }
    if (handlePluginCommonFifoCmd(line, &theme)) {
      if (visible) {
        render();
      }
      return;
    }
    if (line == "RELOAD_THEME") {
      theme.load(dpy, screen, visual, cmap, layoutMain, layoutSmall,
                 layoutIcon, layoutNum, win);
      render();
      return;
    }
    if (line == "ACCEPT") {
      if (callState == CallState::Incoming) {
        acceptIncomingCall();
        showWindow();
      }
      return;
    }
    if (line == "HANGUP_CLOSE" || line.rfind("HANGUP_CLOSE ", 0) == 0) {
      if (callState == CallState::Idle && !isCallActiveOrRingingFast()) {
        hideWindow(false);
        return;
      }
      hangupCall(true);
      return;
    }
    if (line == "HANGUP" || line.rfind("HANGUP ", 0) == 0) {
      hangupCall(!visible);
      return;
    }
    if (line == "MUTE_RING") {
      silenceRing();
      return;
    }
    if (line == "TOGGLE_MIC") {
      setMicMuted(!micMuted);
      render();
      return;
    }
    if (line == "TOGGLE_REC") {
      toggleRecording();
      render();
      return;
    }
    if (line.rfind("NOTICE ", 0) == 0) {
      statusNotice = trimStr(line.substr(7));
      statusNoticeUntilMs = nowMs() + 12000;
      render();
      return;
    }
    if (line == "ENDED" || line.rfind("ENDED ", 0) == 0) {
      std::string reason = (line.size() > 6) ? trimStr(line.substr(6)) : "CALL ENDED";
      sipZrtpSas.clear();
      if (callState != CallState::Idle && callState != CallState::Ended) {
        transitionToEnded(reason);
      } else if (callState == CallState::Idle) {
        stopCellularBlackboxDaemon();
        resetBlackboxUiState();
        hideWindow(false);
      }
      return;
    }

    if (line.rfind("BLACKBOX ", 0) == 0) {
      std::istringstream biss(line);
      std::string bVerb, bStateStr, bGearStr, bWordsDash, bPinStr;
      int bChunks = 0, bVer = 0, bTout = 0, bDown = 0;
      if (biss >> bVerb >> bStateStr >> bGearStr >> bChunks >> bWordsDash >>
          bPinStr >> bVer >> bTout >> bDown) {
        BbUiState prevState = bbState;
        bool prevTout = bbTimedOut;
        bool prevDown = bbPeerDowngrade;

        if (bStateStr == "PASSIVE") bbState = BbUiState::Passive;
        else if (bStateStr == "HANDSHAKE") bbState = BbUiState::Handshake;
        else if (bStateStr == "ESTABLISHED") bbState = BbUiState::Established;
        else if (bStateStr == "VERIFIED") bbState = BbUiState::Verified;
        else if (bStateStr == "DOWNGRADING") bbState = BbUiState::Downgrading;
        else if (bStateStr == "LINK_LOST") bbState = BbUiState::LinkLost;
        else bbState = BbUiState::Bypass;

        if (prevState == BbUiState::Bypass && bbState != BbUiState::Bypass &&
            speakerOn) {
          sendBlackboxControl("SPEAKER 1");
        }

        bbGear = bGearStr.empty() ? "3" : bGearStr;
        bbChunks = bChunks;
        bbVerified = (bVer != 0) || (bbState == BbUiState::Verified);
        bbTimedOut = (bTout != 0);
        bbPeerDowngrade = (bDown != 0);

        for (int k = 0; k < 4; ++k) bbWords[k].clear();
        if (!bWordsDash.empty() && bWordsDash != "-") {
          std::istringstream wiss(bWordsDash);
          std::string part;
          int wi = 0;
          while (wi < 4 && std::getline(wiss, part, '-')) {
            bbWords[wi++] = part;
          }
        }
        bbPin = (bPinStr == "-") ? "" : bPinStr;

        if (bbState == BbUiState::Bypass || bbState == BbUiState::Passive) {
          bbModalOpen = false;
        }
        if (bbState == BbUiState::Established && prevState != BbUiState::Established) {
          selectedRow = 0;
          statusNotice = _("Blackbox secured! Verify phrase");
          statusNoticeUntilMs = nowMs() + 3000;
          runAsyncCmd("(sxmo_vibrate 40; sleep 0.08; sxmo_vibrate 40) >/dev/null 2>&1");
        } else if (bbState == BbUiState::LinkLost && prevState != BbUiState::LinkLost) {
          statusNotice = _("Encrypted link lost - Muted");
          statusNoticeUntilMs = nowMs() + 6000;
        } else if (bbTimedOut && !prevTout) {
          statusNotice = _("Peer not Blackbox-capable");
          statusNoticeUntilMs = nowMs() + 4000;
        } else if (bbPeerDowngrade && !prevDown) {
          statusNotice = _("Peer switched to plaintext");
          statusNoticeUntilMs = nowMs() + 4000;
        }

        if (callState == CallState::Active) {
          notifyCoverCall("active", callNumber, contactName, activeSimSlot,
                          currentCoverBbTag());
        }
        if (visible) {
          render();
        }
      }
      return;
    }

    // Parse PROMPT_SIM / PROMPT_SIM_BB / DIAL / DIAL_BB / INCOMING / OUTGOING / OUTGOING_BB / ACTIVE / OPEN
    std::istringstream iss(line);
    std::string verb, arg1, arg2, arg3;
    iss >> verb >> arg1 >> arg2 >> arg3;

    if (verb == "DIAL" || verb == "DIAL_BB" ||
        verb == "PROMPT_SIM" || verb == "PROMPT_SIM_BB") {
      if (callState == CallState::Incoming || callState == CallState::Outgoing ||
          callState == CallState::Active) {
        showWindow();
        return;
      }
      bool forceBb = (verb == "DIAL_BB" || verb == "PROMPT_SIM_BB");
      callIsIncoming = false;
      std::string cleanNum = normalizePhone(arg1);
      bbForceNext = forceBb && !isEmergencyCallNum(cleanNum);
      lastHangupMs = 0;
      ::unlink("/tmp/sxmo_hangup_requested");
      if (!simInfo.slot1Present && !simInfo.slot2Present) {
        simInfo = queryDualSimInfo(false);
      }
      if ((verb == "DIAL" || verb == "DIAL_BB") && !simInfo.dualSimActive) {
        int slot = (simInfo.primaryGwSlot == 2) ? 2 : 1;
        std::string simStr = std::to_string(slot);
        std::string num = cleanNum;
        if (!num.empty()) {
          callId.clear();
          callNumber.clear();
          contactName.clear();
          resetBlackboxUiState();
          updateCallerDetails("-", num);
          activeSimSlot = slot;
          callState = CallState::Outgoing;
          callStartMs = nowMs();
          lastModemPollMs = callStartMs;
          missingModemPolls = 0;
          ringMuted = false;
          speakerOn = false;
          btAudioOn = hasBtAudioCard();
          dtmfMode = false;
          dtmfSent.clear();
          selectedRow = 0;
          setSpeakerRoute(false, btAudioOn);
          statusNotice.clear();
          statusNoticeUntilMs = 0;
          writeActiveStateFiles();
          showWindow();
          if (bbForceNext) {
            runAsyncArgv("sxmo_modemdial.sh", "--sim", simStr.c_str(),
                         "--blackbox", num.c_str());
          } else {
            runAsyncArgv("sxmo_modemdial.sh", "--sim", simStr.c_str(), num.c_str());
          }
        }
        return;
      }
      callId = "-";
      callNumber.clear();
      contactName.clear();
      resetBlackboxUiState();
      updateCallerDetails("-", arg1);
      callState = CallState::SelectSim;
      selectedRow = (simInfo.preferredSlot == 2) ? 1 : 0;
      activeSimSlot = 0;
      writeActiveStateFiles();
      showWindow();
      if (simInfo.slot1Operator.empty() && simInfo.slot2Operator.empty()) {
        simInfo = queryDualSimInfo(true);
        selectedRow = (simInfo.preferredSlot == 2) ? 1 : 0;
        render();
      }
      return;
    }

    if (verb == "OPEN" && !arg1.empty()) {
      std::string low = toLowerStr(arg1);
      if (low == "incoming" || low == "outgoing" || low == "active") {
        verb = (low == "incoming") ? "INCOMING" : ((low == "outgoing") ? "OUTGOING" : "ACTIVE");
        arg1 = arg2.empty() ? "-" : arg2;
        arg2 = arg3;
        arg3.clear();
        iss >> arg3;
      }
    }

    auto parseSimTag = [&](const std::string& cidStr, const std::string& tagStr) {
      imsCallTech.clear();
      if (tagStr == "SIP" || tagStr.rfind("SIP:", 0) == 0 ||
          tagStr.rfind("SIP/", 0) == 0 || cidStr.rfind("sip:", 0) == 0) {
        activeSimSlot = 3;
        size_t colonPos = tagStr.find(':');
        if (colonPos != std::string::npos && colonPos + 1 < tagStr.size()) {
          sipZrtpSas = tagStr.substr(colonPos + 1);
        } else if (tagStr == "SIP" || tagStr.rfind("SIP/", 0) == 0) {
          sipZrtpSas.clear();
        }
        return;
      }
      sipZrtpSas.clear();
      if (tagStr == "TOX" || cidStr.rfind("tox:", 0) == 0) {
        activeSimSlot = 4;
        return;
      }
      if (tagStr.rfind("VOWIFI", 0) == 0) {
        imsCallTech = "VoWiFi";
        activeSimSlot = (tagStr.size() > 6 && tagStr[6] == '2') ? 2 : 1;
        return;
      }
      if (tagStr.rfind("VOLTE", 0) == 0) {
        imsCallTech = "VoLTE";
        activeSimSlot = (tagStr.size() > 5 && tagStr[5] == '2') ? 2 : 1;
        return;
      }
      if (cidStr.rfind("vowifi:", 0) == 0 || cidStr.rfind("vowifi_", 0) == 0) {
        imsCallTech = "VoWiFi";
      } else if (cidStr.rfind("ims:", 0) == 0 || cidStr.rfind("ims_", 0) == 0) {
        imsCallTech = "VoLTE";
      } else if (isImsStateActiveFlag("VOLTE_REGISTERED")) {
        imsCallTech = "VoLTE";
      }
      if (!simInfo.slot1Present && !simInfo.slot2Present) {
        simInfo = queryDualSimInfo();
      }
      if (tagStr == "SIM1") {
        activeSimSlot = 1;
      } else if (tagStr == "SIM2") {
        activeSimSlot = 2;
      } else if (cidStr.rfind("sub1_", 0) == 0) {
        activeSimSlot = (simInfo.secondaryGwSlot > 0) ? simInfo.secondaryGwSlot : 1;
      } else if (simInfo.dualSimActive) {
        activeSimSlot = (simInfo.primaryGwSlot > 0) ? simInfo.primaryGwSlot : simInfo.preferredSlot;
      } else {
        activeSimSlot = 0;
      }
    };

    if (verb == "INCOMING") {
      if (lastHangupMs > 0 && nowMs() - lastHangupMs < 4000 &&
          ::access("/tmp/sxmo_hangup_requested", F_OK) == 0 &&
          !arg1.empty() && arg1 != "-" && arg1 == lastRejectedCallId) {
        return;
      }
      if (callState == CallState::Incoming &&
          !arg1.empty() && arg1 != "-" && callId == arg1) {
        updateCallerDetails(arg1, arg2);
        if (!arg3.empty() || activeSimSlot == 0) {
          parseSimTag(arg1, arg3);
        }
        writeActiveStateFiles();
        notifyCoverCall(ringMuted ? "muted" : "incoming",
                        callNumber, contactName, activeSimSlot);
        showWindow();
        return;
      }
      lastHangupMs = 0;
      lastRejectedCallId.clear();
      ::unlink("/tmp/sxmo_hangup_requested");
      callId.clear();
      callNumber.clear();
      contactName.clear();
      resetBlackboxUiState();
      callIsIncoming = true;
      bbForceNext = false;
      recordFileName.clear();
      recordFilePath.clear();
      lastRecordedSec = 0;
      recordedClipCount = 0;
      updateCallerDetails(arg1, arg2);
      parseSimTag(arg1, arg3);
      callState = CallState::Incoming;
      callStartMs = nowMs();
      lastModemPollMs = callStartMs - 1100;
      missingModemPolls = 0;
      ringMuted = false;
      speakerOn = false;
      dtmfMode = false;
      dtmfSent.clear();
      selectedRow = 0;
      writeActiveStateFiles();
      notifyCoverCall("incoming", callNumber, contactName, activeSimSlot);
      showWindow();
    } else if (verb == "OUTGOING" || verb == "OUTGOING_BB") {
      if (lastHangupMs > 0 && nowMs() - lastHangupMs < 4000 &&
          ::access("/tmp/sxmo_hangup_requested", F_OK) == 0) {
        return;
      }
      lastHangupMs = 0;
      callIsIncoming = false;
      bool alreadyOutgoing = (callState == CallState::Outgoing);
      if (!alreadyOutgoing) {
        callId.clear();
        callNumber.clear();
        contactName.clear();
        resetBlackboxUiState();
        recordFileName.clear();
        recordFilePath.clear();
        lastRecordedSec = 0;
        recordedClipCount = 0;
      }
      updateCallerDetails(arg1, arg2);
      parseSimTag(arg1, arg3);
      if (verb == "OUTGOING_BB" && !isEmergencyCallNum(callNumber)) {
        bbForceNext = true;
      }
      callState = CallState::Outgoing;
      if (!alreadyOutgoing) {
        callStartMs = nowMs();
        ringMuted = false;
        speakerOn = false;
        btAudioOn = hasBtAudioCard();
        dtmfMode = false;
        dtmfSent.clear();
        selectedRow = 0;
        setSpeakerRoute(false, btAudioOn);
        statusNotice.clear();
        statusNoticeUntilMs = 0;
      }
      lastModemPollMs = nowMs();
      missingModemPolls = 0;
      writeActiveStateFiles();
      showWindow();
    } else if (verb == "ACTIVE") {
      if (lastHangupMs > 0 && nowMs() - lastHangupMs < 4000 &&
          ::access("/tmp/sxmo_hangup_requested", F_OK) == 0) {
        return;
      }
      lastHangupMs = 0;
      bool wasActive = (callState == CallState::Active);
      bool wasOutgoing = (callState == CallState::Outgoing);
      updateCallerDetails(arg1, arg2);
      if (!arg3.empty() || activeSimSlot == 0) {
        parseSimTag(arg1, arg3);
      }
      callState = CallState::Active;
      lastModemPollMs = nowMs();
      missingModemPolls = 0;
      if (!wasActive) {
        callStartMs = lastModemPollMs;
        if (!wasOutgoing) {
          speakerOn = false;
          btAudioOn = hasBtAudioCard();
          if (!isVoipCallId(callId)) {
            writeIntFile("/tmp/sxmo_in_call", 1);
            if (!callId.empty() && callId != "-") {
              std::string callsDir = getRuntimeFile("sxmo_calls");
              ::mkdir(callsDir.c_str(), 0755);
              std::string pickPath = callsDir + "/" + callId + ".pickedupcall";
              int pfd = ::open(pickPath.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
              if (pfd >= 0) ::close(pfd);
            }
          }
        } else if (!isVoipCallId(callId) && ::access("/tmp/sxmo_in_call", F_OK) != 0) {
          writeIntFile("/tmp/sxmo_in_call", 1);
        }
      }
      ringMuted = false;
      selectedRow = 0;
      stopComfortRingback();
      setSpeakerRoute(speakerOn, btAudioOn);
      statusNotice.clear();
      statusNoticeUntilMs = 0;
      writeActiveStateFiles();
      notifyCoverCall("active", callNumber, contactName, activeSimSlot,
                      currentCoverBbTag());
      startCellularBlackboxDaemon(callIsIncoming, callNumber, bbForceNext);
      bbForceNext = false;
      showWindow();
    } else if (verb == "OPEN") {
      if (!arg1.empty()) {
        updateCallerDetails("-", arg1);
      }
      if (callState == CallState::Idle || callState == CallState::Ended) {
        syncModemCalls();
      }
      if (callState != CallState::Idle || !arg1.empty()) {
        showWindow();
      }
    } else if (verb == "RAISE") {
      if (!isFlipClosed() &&
          (callState == CallState::Incoming || callState == CallState::Active ||
           callState == CallState::Outgoing)) {
        if (nowMs() - lastModemPollMs >= 250) {
          lastModemPollMs = nowMs();
          syncModemCalls();
          if (callState == CallState::Incoming && missingModemPolls > 0) {
            syncModemCalls();
          }
        }
        if (callState == CallState::Incoming || callState == CallState::Active ||
            callState == CallState::Outgoing) {
          showWindow();
        }
      }
    }
  };

  if (!isPreload) {
    handleFifoCommand(forwardedCmd);
  }

  auto startDialOnSim = [&](int chosenSim) {
    std::string num = normalizePhone(callNumber);
    if (num.empty()) {
      return;
    }
    lastHangupMs = 0;
    callIsIncoming = false;
    bool keepForce = bbForceNext && !isEmergencyCallNum(num);
    ::unlink("/tmp/sxmo_hangup_requested");
    std::string simStr = (chosenSim == 2) ? "2" : "1";
    handleFifoCommand(std::string(keepForce ? "OUTGOING_BB - " : "OUTGOING - ") +
                      num + " SIM" + simStr);
    if (keepForce) {
      runAsyncArgv("sxmo_modemdial.sh", "--sim", simStr.c_str(),
                   "--blackbox", num.c_str());
    } else {
      runAsyncArgv("sxmo_modemdial.sh", "--sim", simStr.c_str(), num.c_str());
    }
  };

  auto triggerBlackboxAction = [&]() {
    if (callId.rfind("tox:", 0) == 0 || activeSimSlot == 4) {
      return;
    }
    if (bbState == BbUiState::Bypass || bbState == BbUiState::Passive) {
      sendBlackboxControl("UPGRADE");
      statusNotice = _("Starting Blackbox handshake...");
      statusNoticeUntilMs = nowMs() + 2500;
    } else if (bbState == BbUiState::Handshake) {
      sendBlackboxControl("CANCEL");
      statusNotice = _("Blackbox handshake cancelled");
      statusNoticeUntilMs = nowMs() + 2500;
    } else {
      bbModalOpen = true;
      bbModalSel = 0;
    }
    render();
  };

  auto executeBbModalAction = [&](int idx) {
    bbModalOpen = false;
    if (idx == 0) {
      sendBlackboxControl("VERIFY");
    } else if (idx == 1) {
      sendBlackboxControl("REKEY");
      statusNotice = _("Rekeying encrypted call...");
      statusNoticeUntilMs = nowMs() + 2500;
    } else if (idx == 2) {
      std::string nxt = (bbGear == "3") ? "2" : ((bbGear == "2") ? "1" : "3");
      sendBlackboxControl("GEAR " + nxt);
      bbGear = nxt;
      statusNotice = std::string(_("Audio Gear")) + ": " + gearUpperLabel(nxt);
      statusNoticeUntilMs = nowMs() + 2000;
    } else if (idx == 3) {
      sendBlackboxControl("DOWNGRADE");
      statusNotice = _("Returning to plaintext...");
      statusNoticeUntilMs = nowMs() + 2500;
    }
    render();
  };

  int xfd = ConnectionNumber(dpy);

  while (gRunning) {
    if (bbDaemonPid > 0 && ::waitpid(bbDaemonPid, nullptr, WNOHANG) != 0) {
      bbDaemonPid = -1;
    }
    for (const std::string& cmd : readFifoLines(fifoFd)) {
      handleFifoCommand(cmd);
    }

    int64_t now = nowMs();

    // Auto-close Ended screen after 1300 ms
    if (callState == CallState::Ended && endedAtMs > 0 && now - endedAtMs >= 1300) {
      callState = CallState::Idle;
      callId.clear();
      callNumber.clear();
      contactName.clear();
      endedAtMs = 0;
      writeActiveStateFiles();
      hideWindow(false);
    }

    // Periodically sync call state with ModemManager when a real call is in progress
    if ((callState == CallState::Incoming || callState == CallState::Outgoing ||
         callState == CallState::Active) &&
        now - lastModemPollMs >= 1500) {
      lastModemPollMs = now;
      syncModemCalls();
    }

    if (visible && !initialSoftkeysReleased && querySoftkeysDown(dpy) == 0) {
      initialSoftkeysReleased = true;
    }

    while (XPending(dpy)) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (!visible) {
        continue;
      }
      if (!initialSoftkeysReleased && querySoftkeysDown(dpy) == 0) {
        initialSoftkeysReleased = true;
      }

      if (ev.type == Expose) {
        if (ev.xexpose.count == 0) {
          render();
        }
      } else if (ev.type == VisibilityNotify &&
                 ev.xvisibility.state != VisibilityUnobscured) {
        if (isFlipClosed()) {
          continue;
        }
        if (callState == CallState::Incoming ||
            callState == CallState::Outgoing ||
            callState == CallState::Active) {
          XMapRaised(dpy, win);
          grabPluginKeyboard(dpy, win);
          render();
          continue;
        }
        if (isAnotherPluginActive("callscreen")) {
          if (callState == CallState::SelectSim || callState == CallState::Ended) {
            callState = CallState::Idle;
            callId.clear();
            callNumber.clear();
            contactName.clear();
            endedAtMs = 0;
            writeActiveStateFiles();
          }
          hideWindow(false);
        }
      } else if (ev.type == KeyRelease) {
        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        if (sym == XK_Menu || sym == XF86XK_KbdLcdMenu1 ||
            sym == XF86XK_Back || sym == XF86XK_KbdLcdMenu2 ||
            ev.xkey.keycode == 135 || ev.xkey.keycode == 166) {
          if (querySoftkeysDown(dpy) == 0) {
            initialSoftkeysReleased = true;
          }
        }
      } else if (ev.type == KeyPress) {
        if (isFlipClosed()) {
          continue;
        }
        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        unsigned int kc = ev.xkey.keycode;
        bool isLeftSoft = (sym == XK_Menu || sym == XF86XK_KbdLcdMenu1 || kc == 135);
        bool isRightSoft = (sym == XF86XK_Back || sym == XF86XK_KbdLcdMenu2 || kc == 166);

        if (isLeftSoft || isRightSoft) {
          if (!initialSoftkeysReleased || nowMs() < startupIgnoreUntilMs) {
            continue;
          }
          int which = (isLeftSoft ? 1 : 0) | (isRightSoft ? 2 : 0);
          softkeyPending |= which | querySoftkeysDown(dpy);
          if (softkeyPending == 3) {
            writeSoftkeySuppress(nowMs() + 500);
            hideWindow(false);
            if (!sendPluginCommand("xdrawer", "TOGGLE")) {
              runAsyncArgv("xdrawer");
            }
            break;
          }
          if (softkeyDeadlineMs == 0) {
            softkeyDeadlineMs = nowMs() + 40;
          }
          continue;
        }

        // Physical Red End / Power button or Escape / BackSpace in SelectSim
        if (sym == XK_F10) { hideWindow(false); continue; }
        if (sym == XK_F11 || sym == XK_F9 || sym == XF86XK_PowerOff || kc == 124) continue; // DWM raw hardware dispatch
        if (sym == XK_Escape ||
            (callState == CallState::SelectSim && sym == XK_BackSpace)) {
          writeSoftkeySuppress(nowMs() + 350);
          if (callState == CallState::Incoming || callState == CallState::Outgoing ||
              callState == CallState::Active) {
            hangupCall();
          } else {
            callState = CallState::Idle;
            writeActiveStateFiles();
            hideWindow(true);
          }
          continue;
        }

        // Physical Green Call button
        if (sym == XF86XK_Phone || sym == XF86XK_PickupPhone || kc == 177) {
          if (nowMs() < startupIgnoreUntilMs) {
            continue;
          }
          if (callState == CallState::SelectSim) {
            int chosenSim = (selectedRow == 1) ? 2 : 1;
            startDialOnSim(chosenSim);
          } else if (callState == CallState::Incoming) {
            acceptIncomingCall();
          } else if (callState == CallState::Ended) {
            callState = CallState::Idle;
            writeActiveStateFiles();
            hideWindow(true);
          } else if (callState == CallState::Idle) {
            writeSoftkeySuppress(nowMs() + 250);
            hideWindow(false);
            if (!sendPluginCommand("dialer", "OPEN")) {
              runAsyncArgv("xdialer");
            }
          }
          continue;
        }

        // Keypad digits 0-9 / * / #
        char dialCh = mapDialKey(sym, kc, ev.xkey.state);
        bool isToxCall = (callId.rfind("tox:", 0) == 0 || activeSimSlot == 4);
        bool bbSasCard = !isToxCall &&
                         (callState == CallState::Active || callState == CallState::Outgoing) &&
                         (bbState == BbUiState::Established ||
                          bbState == BbUiState::Verified ||
                          bbState == BbUiState::LinkLost);

        if (bbModalOpen && (callState == CallState::Active || callState == CallState::Outgoing)) {
          if (sym == XK_Up || sym == XK_KP_Up) {
            bbModalSel = (bbModalSel + 3) % 4;
            render();
          } else if (sym == XK_Down || sym == XK_KP_Down) {
            bbModalSel = (bbModalSel + 1) % 4;
            render();
          } else if (sym == XK_Return || sym == XK_KP_Enter) {
            executeBbModalAction(bbModalSel);
          } else if (dialCh >= '1' && dialCh <= '4') {
            executeBbModalAction(dialCh - '1');
          } else if (sym == XK_BackSpace || sym == XK_Escape) {
            bbModalOpen = false;
            render();
          }
          continue;
        }

        if (dialCh != '\0') {
          if (callState == CallState::SelectSim) {
            if (dialCh == '1') {
              selectedRow = 0;
              startDialOnSim(1);
            } else if (dialCh == '2') {
              selectedRow = 1;
              startDialOnSim(2);
            }
            continue;
          }
          if (callState == CallState::Incoming) {
            if (dialCh == '*' || dialCh == '0') {
              silenceRing();
            } else if (dialCh == '1') {
              acceptIncomingCall();
            } else if (dialCh == '#') {
              hangupCall();
            }
            continue;
          }
          if (callState == CallState::Ended) {
            callState = CallState::Idle;
            writeActiveStateFiles();
            hideWindow(true);
            continue;
          }
          if (dtmfMode) {
            sendDtmfTone(dialCh);
            continue;
          }
          if (dialCh == '1' || dialCh == '*') {
            setMicMuted(!micMuted);
            if (!bbSasCard) selectedRow = 0;
            render();
          } else if (dialCh == '2' || dialCh == '#') {
            toggleRecording();
            if (!bbSasCard) selectedRow = 1;
            render();
          } else if (dialCh == '3') {
            cycleAudioRoute();
            if (!bbSasCard) selectedRow = 2;
            render();
          } else if (dialCh == '4' && !isToxCall) {
            if (!bbSasCard) selectedRow = 3;
            triggerBlackboxAction();
          } else if (dialCh == '0') {
            dtmfMode = !dtmfMode;
            render();
          } else {
            sendDtmfTone(dialCh);
          }
          continue;
        }

        switch (sym) {
          case XK_Up:
          case XK_KP_Up: {
            int maxRows = (callState == CallState::SelectSim)
                              ? 2
                              : ((callState == CallState::Incoming)
                                     ? 3
                                     : (bbSasCard ? 2 : (isToxCall ? 4 : 5)));
            selectedRow = (selectedRow + maxRows - 1) % maxRows;
            render();
            break;
          }
          case XK_Down:
          case XK_KP_Down: {
            int maxRows = (callState == CallState::SelectSim)
                              ? 2
                              : ((callState == CallState::Incoming)
                                     ? 3
                                     : (bbSasCard ? 2 : (isToxCall ? 4 : 5)));
            selectedRow = (selectedRow + 1) % maxRows;
            render();
            break;
          }
          case XK_Left:
          case XK_KP_Left:
          case XF86XK_AudioLowerVolume:
            if (callState != CallState::Incoming && callState != CallState::SelectSim) {
              adjustVolume(-5);
              if (!bbSasCard) selectedRow = isToxCall ? 3 : 4;
              render();
            }
            break;
          case XK_Right:
          case XK_KP_Right:
          case XF86XK_AudioRaiseVolume:
            if (callState != CallState::Incoming && callState != CallState::SelectSim) {
              adjustVolume(+5);
              if (!bbSasCard) selectedRow = isToxCall ? 3 : 4;
              render();
            }
            break;
          case XK_Return:
          case XK_KP_Enter:
            if (nowMs() < startupIgnoreUntilMs) {
              break;
            }
            if (callState == CallState::SelectSim) {
              int chosenSim = (selectedRow == 1) ? 2 : 1;
              startDialOnSim(chosenSim);
            } else if (callState == CallState::Incoming) {
              if (selectedRow == 0) {
                acceptIncomingCall();
              } else if (selectedRow == 1) {
                silenceRing();
              } else {
                hangupCall();
              }
            } else if (callState == CallState::Ended) {
              callState = CallState::Idle;
              writeActiveStateFiles();
              hideWindow(true);
            } else if (bbSasCard) {
              if (selectedRow == 0) {
                if (bbState == BbUiState::Established) {
                  sendBlackboxControl("VERIFY");
                } else if (bbState == BbUiState::LinkLost) {
                  sendBlackboxControl("REKEY");
                } else {
                  bbModalOpen = true;
                  bbModalSel = 0;
                }
              } else {
                cycleAudioRoute();
              }
              render();
            } else {
              if (selectedRow == 0) {
                setMicMuted(!micMuted);
              } else if (selectedRow == 1) {
                toggleRecording();
              } else if (selectedRow == 2) {
                cycleAudioRoute();
              } else if (!isToxCall && selectedRow == 3) {
                triggerBlackboxAction();
              } else {
                adjustVolume(callVolumePct >= 95 ? -50 : +10);
              }
              render();
            }
            break;
          default:
            break;
        }
      }
    }

    if (visible && softkeyPending != 0 && nowMs() >= softkeyDeadlineMs) {
      int comb = softkeyPending | querySoftkeysDown(dpy);
      softkeyPending = 0;
      softkeyDeadlineMs = 0;
      if (comb == 3) {
        writeSoftkeySuppress(nowMs() + 500);
        hideWindow(false);
        if (!sendPluginCommand("xdrawer", "TOGGLE")) {
          runAsyncArgv("xdrawer");
        }
      } else if (comb == 1) {
        if (bbModalOpen && (callState == CallState::Active || callState == CallState::Outgoing)) {
          executeBbModalAction(bbModalSel);
        } else if (callState == CallState::SelectSim) {
          int chosenSim = (selectedRow == 1) ? 2 : 1;
          startDialOnSim(chosenSim);
        } else if (callState == CallState::Incoming) {
          acceptIncomingCall();
        } else if (callState == CallState::Outgoing || callState == CallState::Active) {
          if (!dtmfMode && (bbState == BbUiState::Established || bbState == BbUiState::LinkLost)) {
            bbModalOpen = true;
            bbModalSel = 0;
          } else if (!dtmfMode && bbState == BbUiState::Handshake) {
            sendBlackboxControl("CANCEL");
          } else {
            dtmfMode = !dtmfMode;
          }
          render();
        } else if (callState == CallState::Ended) {
          callState = CallState::Idle;
          writeActiveStateFiles();
          hideWindow(false);
          if (!sendPluginCommand("calllog", "OPEN")) {
            runAsyncArgv("xcalllog");
          }
        } else {
          hideWindow(false);
          if (!sendPluginCommand("dialer", "OPEN")) {
            runAsyncArgv("xdialer");
          }
        }
      } else if (comb == 2) {
        if (bbModalOpen && (callState == CallState::Active || callState == CallState::Outgoing)) {
          bbModalOpen = false;
          render();
        } else if (callState == CallState::Incoming || callState == CallState::Outgoing ||
                   callState == CallState::Active) {
          hangupCall();
        } else {
          callState = CallState::Idle;
          writeActiveStateFiles();
          writeSoftkeySuppress(nowMs() + 350);
          hideWindow(true);
        }
      }
    }

    static int64_t lastTimerRenderMs = 0;
    tickComfortRingback();
    bool hasLiveTimer = (callState == CallState::Outgoing ||
                         callState == CallState::Active ||
                         checkRecordingAlive());
    if (visible && hasLiveTimer && nowMs() - lastTimerRenderMs >= 250) {
      lastTimerRenderMs = nowMs();
      render();
    }

    int timeoutMs = -1;
    if (softkeyDeadlineMs > 0) {
      timeoutMs = static_cast<int>(std::max<int64_t>(5, softkeyDeadlineMs - nowMs()));
    } else if (callState == CallState::Ended && endedAtMs > 0) {
      timeoutMs = static_cast<int>(std::max<int64_t>(10, 1300 - (nowMs() - endedAtMs)));
    } else if (hasLiveTimer || callState == CallState::Incoming) {
      timeoutMs = 250;
    }

    struct pollfd pfds[2] {};
    pfds[0].fd = xfd;
    pfds[0].events = POLLIN;
    pfds[1].fd = fifoFd;
    pfds[1].events = POLLIN;
    ::poll(pfds, (fifoFd >= 0) ? 2 : 1, timeoutMs);
  }

  stopCellularBlackboxDaemon();
  stopRecording();
  if (micMuted) {
    setMicMuted(false);
  }
  ::unlink("/tmp/sxmo_call_ringing");
  ::unlink("/tmp/sxmo_active_call");
  hideWindow(false);
  if (fifoFd >= 0) {
    ::close(fifoFd);
  }
  ::unlink(getPluginFifoPath("callscreen").c_str());
  ::unlink(daemonPidPath.c_str());
  return 0;
}

int callscreen_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("callscreen", "--preload");
  }
  return 0;
}

int callscreen_on_global_key(const DwmHostApi* host, KeySym keysym,
                             unsigned int keycode, unsigned int state,
                             int is_press) {
  (void)host;
  if (!is_press || state != 0) {
    return 0;
  }
  if (!isCallActiveOrRingingFast()) {
    return 0;
  }
  // Green Call button: Accept ringing call or reopen active Call Screen
  if (keysym == XF86XK_Phone || keysym == XF86XK_PickupPhone || keycode == 177) {
    if (isCallRingingFast()) {
      if (!sendPluginCommand("callscreen", "ACCEPT")) {
        runAsyncArgv("xcallscreen", "accept");
      }
    } else {
      if (!sendPluginCommand("callscreen", "OPEN")) {
        runAsyncArgv("xcallscreen");
      }
    }
    return 1;
  }
  // Red End button: Reject ringing call or hang up active call
  if (keysym == XF86XK_PowerOff || keycode == 124) {
    if (!sendPluginCommand("callscreen", "HANGUP")) {
      runAsyncArgv("xcallscreen", "hangup");
    }
    return 1;
  }
  return 0;
}

int callscreen_on_idle_key(const DwmHostApi* host, KeySym keysym,
                           unsigned int keycode, unsigned int state) {
  if (!host || state != 0) {
    return 0;
  }
  if (!isCallActiveOrRingingFast()) {
    return 0;
  }
  if (keysym == XF86XK_Phone || keysym == XF86XK_PickupPhone || keycode == 177) {
    if (isCallRingingFast()) {
      sendPluginCommand("callscreen", "ACCEPT");
    } else {
      sendPluginCommand("callscreen", "OPEN");
    }
    return 1;
  }
  if (keysym == XF86XK_PowerOff || keycode == 124) {
    sendPluginCommand("callscreen", "HANGUP");
    return 1;
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "callscreen",
  "Incoming & active call screen with mic mute, speaker routing, and call recording",
  callscreen_plugin_init,
  nullptr,
  nullptr,
  callscreen_on_idle_key,
  callscreen_on_global_key,
  callscreen_run_main
};
