// SPDX-License-Identifier: GPL-2.0-only
// XDrawer - Lightweight X11 global phone controls drawer for Bananarchy (240x320)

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

#include "../sxmo-dwm/dwm_plugin.h"
#include "../dwm-plugins/plugin_i18n.h"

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
#include <fstream>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr int kScreenWidth = 240;
constexpr int kScreenHeight = 320;
constexpr int kTopBarHeight = 24;
constexpr int kWinX = 0;
constexpr int kWinY = kTopBarHeight;
constexpr int kWinWidth = kScreenWidth;
constexpr int kWinHeight = kScreenHeight - kTopBarHeight; // 296px flush below 24px dwm bar
constexpr int kRowCount = 10;

// Nerd Font PUA icons matching sxmo_hook_icons.sh & dwm ("Fira Code, DejaVuSansM Nerd Font")
constexpr const char* kIconSpeaker = "\xef\x80\xa8";     // U+F028 speaker
constexpr const char* kIconHeadphones = "\xef\x80\xa5";  // U+F025 headphones
constexpr const char* kIconEarpiece = "\xef\x8a\xa0";    // U+F2A0 earpiece
constexpr const char* kIconFlashlight = "\xf3\xb0\x89\x84"; // U+F0244 flashlight
constexpr const char* kIconSoundOn = "\xf3\xb0\x8e\x88"; // U+F0388 music/sound on
constexpr const char* kIconSoundOff = "\xef\x91\xa6";    // U+F466 mute
constexpr const char* kIconMicOn = "\xf3\xb0\x8d\xac";   // U+F036C mic on
constexpr const char* kIconMicOff = "\xf3\xb0\x8d\xad";  // U+F036D mic off
constexpr const char* kIconBrightness = "\xf3\xb0\x83\x9d"; // U+F00DD brightness
constexpr const char* kIconKeyboard = "\xef\x84\x9c";    // U+F11C keyboard
constexpr const char* kIconBell = "\xef\x83\xb3";        // U+F0F3 bell / ringer
constexpr const char* kIconBellSlash = "\xef\x87\xb6";   // U+F1F6 bell-slash
constexpr const char* kIconToggleOn = "\xef\x88\x85";    // U+F205 toggle on
constexpr const char* kIconToggleOff = "\xef\x88\x84";   // U+F204 toggle off

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

int64_t nowMs() {
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

std::string getRuntimeFile(const char* name) {
  const char* rdir = std::getenv("XDG_RUNTIME_DIR");
  std::string base = (rdir && rdir[0]) ? rdir : "/tmp";
  return base + "/" + name;
}

bool isLiveSxmoCallFileXdrawer(const std::string& cdir, const char* name) {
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
      std::string p = cdir + "/" + base + "." + term;
      if (::access(p.c_str(), F_OK) == 0) {
        return false;
      }
    }
    return true;
  }
  return false;
}

int readIntFile(const std::string& path, int fallback = -1) {
  int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return fallback;
  }
  char buf[64];
  ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
  ::close(fd);
  if (n <= 0) {
    return fallback;
  }
  buf[n] = '\0';
  return std::atoi(buf);
}

bool writeIntFile(const std::string& path, int value) {
  int fd = ::open(path.c_str(), O_WRONLY | O_TRUNC | O_CREAT | O_CLOEXEC, 0644);
  if (fd < 0) {
    return false;
  }
  char buf[32];
  int len = std::snprintf(buf, sizeof(buf), "%d\n", value);
  ssize_t w = ::write(fd, buf, len);
  ::close(fd);
  return w == len;
}

void runAsyncCmd(const std::string& cmd) {
  pid_t pid = ::fork();
  if (pid == 0) {
    if (::fork() == 0) {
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
      execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char*>(nullptr));
      _exit(0);
    }
    _exit(0);
  } else if (pid > 0) {
    int st = 0;
    (void)::waitpid(pid, &st, 0);
  }
}

class AlsaControl {
 public:
  AlsaControl() {
    if (snd_ctl_open(&ctl_, "hw:0", 0) < 0) {
      ctl_ = nullptr;
    }
  }

  ~AlsaControl() {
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

enum class ControlId {
  SpeakerVol = 0,
  EarpieceVol = 1,
  RingVol = 2,
  RingerMode = 3,
  VibrateStrength = 4,
  Flashlight = 5,
  SoundMute = 6,
  MicMute = 7,
  ScreenBright = 8,
  KbdBright = 9,
};

struct ControlItem {
  ControlId id;
  const char* iconOn;
  const char* iconOff;
  std::string label;
  bool isSlider;
  int minVal;
  int maxVal;
  int stepVal;
  int value;
};

class PhoneController {
 public:
  PhoneController() {
    if (::access("/sys/class/leds/white:torch/brightness", F_OK) == 0) {
      torchDir_ = "/sys/class/leds/white:torch";
    } else {
      torchDir_ = "/sys/class/leds/white:flash";
    }
    torchMax_ = std::max(1, readIntFile(torchDir_ + "/max_brightness", 255));

    backlightDir_ = "/sys/class/backlight/backlight";
    screenMax_ = std::max(1, readIntFile(backlightDir_ + "/max_brightness", 14));

    kbdDir_ = "/sys/class/leds/white:kbd_backlight";
    kbdMax_ = std::max(1, readIntFile(kbdDir_ + "/max_brightness", 1));
    kbdSupportsSlider_ = (kbdMax_ > 1);

    refreshAll();
  }

  void refreshAll() {
    items_.clear();

    std::string outDev = readActiveOutputDevice();
    bool outMuted = (readIntFile("/tmp/sxmo_out_muted", 0) == 1);

    // 1. Primary output volume (Speaker, Headphones, or Bluetooth, linear 0..100%)
    if (outDev == "Bluetooth") {
      int btPct = readIntFile(getSxmoCfgDir() + "/bluetooth_vol", 80);
      btPct = std::clamp(((btPct + 2) / 5) * 5, 0, 100);
      items_.push_back({ControlId::SpeakerVol, kIconHeadphones, kIconSoundOff,
                        _("Bluetooth"), true, 0, 100, 5, btPct});
    } else if (outDev == "Headphones") {
      int hpPct = readIntFile(getSxmoCfgDir() + "/headphones_vol", -1);
      if (hpPct < 0 || hpPct > 100) {
        long rx1 = alsa_.getInteger("RX1 Digital Volume", 78);
        if (rx1 <= 0) {
          hpPct = 0;
        } else if (rx1 >= 83) {
          hpPct = 100;
        } else {
          hpPct = std::clamp(static_cast<int>(std::lround(((rx1 - 51) * 100.0) / 32.0)), 5, 100);
        }
      }
      hpPct = ((hpPct + 2) / 5) * 5;
      items_.push_back({ControlId::SpeakerVol, kIconHeadphones, kIconSoundOff,
                        _("Headphones"), true, 0, 100, 5, hpPct});
    } else {
      int spkPct = readIntFile(getSxmoCfgDir() + "/speaker_vol", -1);
      if (spkPct < 0 || spkPct > 100) {
        long rx3 = alsa_.getInteger("RX3 Digital Volume", 79);
        if (rx3 <= 0) {
          spkPct = 0;
        } else if (rx3 >= 84) {
          spkPct = 100;
        } else {
          spkPct = std::clamp(static_cast<int>(std::lround(((rx3 - 52) * 100.0) / 32.0)), 5, 100);
        }
      }
      spkPct = ((spkPct + 2) / 5) * 5;
      items_.push_back({ControlId::SpeakerVol, kIconSpeaker, kIconSoundOff,
                        _("Speaker"), true, 0, 100, 5, spkPct});
    }

    // 2. Earpiece volume (0..100%, linear mapped to ALSA RX1 Digital Volume 52..84)
    int earPct = readIntFile(getSxmoCfgDir() + "/earpiece_vol", -1);
    if (earPct < 0 || earPct > 100) {
      long rx1 = alsa_.getInteger("RX1 Digital Volume", 79);
      if (rx1 <= 0) {
        earPct = 0;
      } else if (rx1 >= 84) {
        earPct = 100;
      } else {
        earPct = std::clamp(static_cast<int>(std::lround(((rx1 - 52) * 100.0) / 32.0)), 5, 100);
      }
    }
    earPct = ((earPct + 2) / 5) * 5;
    items_.push_back({ControlId::EarpieceVol, kIconEarpiece, kIconSoundOff,
                      _("Earpiece"), true, 0, 100, 5, earPct});

    // 3. Ringtone volume (0..100%, stored as SXMO_RINGVOL in ~/.config/sxmo/ringsettings)
    int ringPct = readRingVolume();
    items_.push_back({ControlId::RingVol, kIconBell, kIconBellSlash,
                      _("Ring Vol"), true, 0, 100, 5, ringPct});

    // 4. Ringer Mode (0=Ring+Vib, 1=Vibrate, 2=Silent, 3=DND)
    int ringerVal = readRingerMode();
    items_.push_back({ControlId::RingerMode, kIconBell, kIconBellSlash,
                      _("Ringer"), false, 0, 3, 1, ringerVal});

    // 5. Vibration Strength (1=Light, 2=Medium, 3=Strong)
    int vibVal = readVibrateStrength();
    items_.push_back({ControlId::VibrateStrength, kIconBell, kIconBell,
                      _("Vibration"), false, 1, 3, 1, vibVal});

    // 6. Flashlight on/off (toggle)
    int torchCur = readIntFile(torchDir_ + "/brightness", 0);
    items_.push_back({ControlId::Flashlight, kIconFlashlight, kIconFlashlight,
                      _("Flashlight"), false, 0, 1, 1, (torchCur > 0) ? 1 : 0});

    // 7. Audio Output Route / Mute (0=Muted, 1=Speaker, 2=Earpiece, 3=Headphones, 4=Bluetooth)
    int outMode = 1;
    if (outMuted) {
      outMode = 0;
    } else if (outDev == "Bluetooth") {
      outMode = 4;
    } else if (outDev == "Earpiece") {
      outMode = 2;
    } else if (outDev == "Headphones") {
      outMode = 3;
    } else {
      outMode = 1;
    }
    const char* outIcon = (outMode == 3 || outMode == 4) ? kIconHeadphones
                        : (outMode == 2) ? kIconEarpiece
                        : kIconSoundOn;
    items_.push_back({ControlId::SoundMute, outIcon, kIconSoundOff,
                      _("Output"), false, 0, 4, 1, outMode});

    // 8. Microphone on/off (toggle)
    unsigned int dec1 = alsa_.getEnum("DEC1 MUX", 1);
    if (dec1 > 0) {
      savedMicMux_ = dec1;
      writeIntFile("/tmp/xdrawer_mic_mux", static_cast<int>(savedMicMux_));
    } else {
      savedMicMux_ = static_cast<unsigned int>(std::max(1, readIntFile("/tmp/xdrawer_mic_mux", 1)));
    }
    items_.push_back({ControlId::MicMute, kIconMicOn, kIconMicOff,
                      _("Microphone"), false, 0, 1, 1, (dec1 > 0) ? 1 : 0});

    // 8. Screen brightness (slider 1..screenMax_)
    int rawScr = readIntFile(backlightDir_ + "/brightness", -1);
    if (rawScr < 1) {
      rawScr = readIntFile("/tmp/sxmo_saved_brightness", -1);
    }
    if (rawScr < 1) {
      rawScr = readIntFile(getSxmoCfgDir() + "/brightness", screenMax_);
    }
    int scrCur = std::clamp(rawScr, 1, screenMax_);
    int scrStep = std::max(1, screenMax_ / 14);
    items_.push_back({ControlId::ScreenBright, kIconBrightness, kIconBrightness,
                      _("Screen"), true, 1, screenMax_, scrStep, scrCur});

    // 9. Keyboard brightness (slider if max_brightness > 1, toggle otherwise)
    int rawKbd = readIntFile(kbdDir_ + "/brightness", -1);
    if (rawKbd < 0) {
      rawKbd = readIntFile("/tmp/sxmo_saved_kbd_brightness", -1);
    }
    if (rawKbd < 0) {
      rawKbd = readIntFile(getSxmoCfgDir() + "/kbd_brightness", 0);
    }
    int kbdCur = std::clamp(rawKbd, 0, kbdMax_);
    if (kbdSupportsSlider_) {
      int kbdStep = std::max(1, kbdMax_ / 10);
      items_.push_back({ControlId::KbdBright, kIconKeyboard, kIconKeyboard,
                        _("Keypad"), true, 0, kbdMax_, kbdStep, kbdCur});
    } else {
      items_.push_back({ControlId::KbdBright, kIconKeyboard, kIconKeyboard,
                        _("Keypad"), false, 0, 1, 1, (kbdCur > 0) ? 1 : 0});
    }
  }

  std::vector<ControlItem>& items() { return items_; }
  const std::vector<ControlItem>& items() const { return items_; }

  void adjust(size_t idx, int dir) {
    if (idx >= items_.size()) {
      return;
    }
    ControlItem& it = items_[idx];
    if (it.isSlider) {
      it.value = std::clamp(it.value + dir * it.stepVal, it.minVal, it.maxVal);
    } else if (it.id == ControlId::RingerMode) {
      it.value = (it.value + dir + 4) % 4;
    } else if (it.id == ControlId::SoundMute) {
      it.value = (it.value + dir + 5) % 5;
    } else if (it.id == ControlId::VibrateStrength) {
      it.value = ((it.value - 1 + dir + 3) % 3) + 1;
    } else {
      it.value = it.value ? 0 : 1;
    }
    apply(it);
  }

  void activate(size_t idx) {
    if (idx >= items_.size()) {
      return;
    }
    ControlItem& it = items_[idx];
    if (it.id == ControlId::RingerMode) {
      it.value = (it.value + 1) % 4;
      apply(it);
    } else if (it.id == ControlId::SoundMute) {
      it.value = (it.value + 1) % 5;
      apply(it);
    } else if (it.id == ControlId::VibrateStrength) {
      it.value = (it.value % 3) + 1;
      apply(it);
    } else if (!it.isSlider) {
      it.value = it.value ? 0 : 1;
      apply(it);
    }
  }

 private:
  static std::string readActiveOutputDevice() {
    auto readLine = [](const std::string& path) -> std::string {
      std::ifstream ifs(path);
      std::string s;
      if (ifs && std::getline(ifs, s)) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) {
          s.pop_back();
        }
        return s;
      }
      return {};
    };
    std::string dev = readLine("/tmp/sxmo_audio_out_device");
    if (dev.empty()) {
      dev = readLine(getSxmoCfgDir() + "/audio_out_device");
    }
    if (dev.find("Bluetooth") != std::string::npos || dev.find("bluetooth") != std::string::npos ||
        dev.find("bluez") != std::string::npos) {
      return "Bluetooth";
    }
    if (dev.find("Earpiece") != std::string::npos || dev.find("earpiece") != std::string::npos) {
      return "Earpiece";
    }
    if (dev.find("Headphone") != std::string::npos || dev.find("headphone") != std::string::npos ||
        dev.find("Headset") != std::string::npos || dev.find("headset") != std::string::npos) {
      return "Headphones";
    }
    return "Speaker";
  }

  static std::string getSxmoCfgDir() {
    if (::access("/tmp/bananarchy_duress_mode", F_OK) != 0) {
      const char* xdg = std::getenv("XDG_CONFIG_HOME");
      if (xdg && xdg[0]) {
        return std::string(xdg) + "/sxmo";
      }
    }
    return bananarchy::getHomeDirPath() + "/.config/sxmo";
  }

  static int readRingerMode() {
    std::string busyFile = getRuntimeFile("sxmo.busy");
    if (::access(busyFile.c_str(), F_OK) == 0) {
      return 3; // DND
    }
    std::string cfg = getSxmoCfgDir();
    bool noRing = (::access((cfg + "/.noring").c_str(), F_OK) == 0);
    bool noVib = (::access((cfg + "/.novibrate").c_str(), F_OK) == 0);
    if (noRing && noVib) return 2; // Silent
    if (noRing) return 1;          // Vibrate only
    return 0;                      // Ring + Vibrate
  }

  static int readRingVolume() {
    std::ifstream ifs(getSxmoCfgDir() + "/ringsettings");
    std::string line;
    while (std::getline(ifs, line)) {
      auto eq = line.find('=');
      if (eq == std::string::npos) continue;
      std::string k = line.substr(0, eq);
      std::string v = line.substr(eq + 1);
      if (k == "SXMO_RINGVOL") {
        int val = std::clamp(std::atoi(v.c_str()), 0, 100);
        return (val / 5) * 5;
      }
    }
    return 100;
  }

  static int readVibrateStrength() {
    std::ifstream ifs(getSxmoCfgDir() + "/ringsettings");
    std::string line;
    while (std::getline(ifs, line)) {
      auto eq = line.find('=');
      if (eq == std::string::npos) continue;
      std::string k = line.substr(0, eq);
      std::string v = line.substr(eq + 1);
      if (k == "SXMO_VIBRATE_STRENGTH") {
        int val = std::atoi(v.c_str());
        if (val >= 1 && val <= 3) return val;
      }
    }
    return 2;
  }

  static void writeRingAndVibSettings(int newRingVol, int newVibStrength) {
    std::string cfg = getSxmoCfgDir();
    ::mkdir(cfg.c_str(), 0755);
    std::string path = cfg + "/ringsettings";
    int ringTime = 20;
    int ringLoops = 10;
    int vibStrength = 2;
    int ringVol = 100;
    std::string textSound;
    {
      std::ifstream ifs(path);
      std::string line;
      while (std::getline(ifs, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string rawVal = line.substr(eq + 1);
        int val = std::atoi(rawVal.c_str());
        if (k == "SXMO_RINGTIME" && val >= 5 && val <= 120) ringTime = val;
        else if (k == "SXMO_RINGNUMBER" && val >= 1 && val <= 100) ringLoops = val;
        else if (k == "SXMO_VIBRATE_STRENGTH" && val >= 1 && val <= 3) vibStrength = val;
        else if (k == "SXMO_RINGVOL" && val >= 0 && val <= 100) ringVol = val;
        else if (k == "SXMO_TEXTSOUND") textSound = rawVal;
      }
    }
    if (newRingVol >= 0) ringVol = std::clamp(newRingVol, 0, 100);
    if (newVibStrength >= 1 && newVibStrength <= 3) vibStrength = newVibStrength;
    std::ofstream ofs(path, std::ios::trunc);
    if (ofs) {
      ofs << "SXMO_RINGTIME=" << ringTime << "\n";
      ofs << "SXMO_RINGNUMBER=" << ringLoops << "\n";
      ofs << "SXMO_VIBRATE_STRENGTH=" << vibStrength << "\n";
      ofs << "SXMO_RINGVOL=" << ringVol << "\n";
      if (!textSound.empty()) {
        ofs << "SXMO_TEXTSOUND=" << textSound << "\n";
      }
    }
  }

  void apply(ControlItem& it) {
    switch (it.id) {
      case ControlId::SpeakerVol: {
        std::string cfg = getSxmoCfgDir();
        ::mkdir(cfg.c_str(), 0755);
        std::string outDev = readActiveOutputDevice();
        if (outDev == "Bluetooth") {
          writeIntFile(cfg + "/bluetooth_vol", it.value);
          writeIntFile("/tmp/sxmo_out_muted", (it.value <= 0) ? 1 : 0);
          char cmd[160];
          std::snprintf(cmd, sizeof(cmd),
                        "sxmo_audio.sh vol set %d Bluetooth >/dev/null 2>&1",
                        it.value);
          runAsyncCmd(cmd);
        } else if (outDev == "Headphones") {
          writeIntFile(cfg + "/headphones_vol", it.value);
          writeIntFile("/tmp/sxmo_out_muted", (it.value <= 0) ? 1 : 0);
          long hw = (it.value <= 0) ? 0 : (51 + std::lround((it.value * 32.0) / 100.0));
          alsa_.setEnum("HPHL", (it.value > 0) ? 1 : 0);
          alsa_.setEnum("HPHR", (it.value > 0) ? 1 : 0);
          alsa_.setInteger("RX1 Digital Volume", hw);
          alsa_.setInteger("RX2 Digital Volume", hw);
          char cmd[160];
          std::snprintf(cmd, sizeof(cmd),
                        "sxmo_audio.sh vol set %d Headphones >/dev/null 2>&1",
                        it.value);
          runAsyncCmd(cmd);
        } else {
          writeIntFile(cfg + "/speaker_vol", it.value);
          long hw = (it.value <= 0) ? 0 : (52 + std::lround((it.value * 32.0) / 100.0));
          if (outDev == "Speaker") {
            writeIntFile("/tmp/sxmo_out_muted", (it.value <= 0) ? 1 : 0);
            alsa_.setBoolean("SPK DAC Switch", it.value > 0);
            if (it.value > 0) {
              alsa_.setEnum("RX3 MIX1 INP1", 3);
            }
            alsa_.setInteger("RX3 Digital Volume", hw);
          }
          char cmd[160];
          std::snprintf(cmd, sizeof(cmd),
                        "sxmo_audio.sh vol set %d Speaker >/dev/null 2>&1",
                        it.value);
          runAsyncCmd(cmd);
        }
        break;
      }
      case ControlId::EarpieceVol: {
        std::string cfg = getSxmoCfgDir();
        ::mkdir(cfg.c_str(), 0755);
        writeIntFile(cfg + "/earpiece_vol", it.value);
        long hw = (it.value <= 0) ? 0 : (52 + std::lround((it.value * 32.0) / 100.0));
        if (readActiveOutputDevice() == "Earpiece") {
          writeIntFile("/tmp/sxmo_out_muted", (it.value <= 0) ? 1 : 0);
          alsa_.setEnum("EAR_S", (it.value > 0) ? 1 : 0);
          if (it.value > 0) {
            alsa_.setEnum("RX1 MIX1 INP1", 3);
            alsa_.setEnum("RDAC2 MUX", 0);
          }
          alsa_.setInteger("RX1 Digital Volume", hw);
        }
        char cmd[160];
        std::snprintf(cmd, sizeof(cmd),
                      "sxmo_audio.sh vol set %d Earpiece >/dev/null 2>&1",
                      it.value);
        runAsyncCmd(cmd);
        break;
      }
      case ControlId::RingVol: {
        writeRingAndVibSettings(it.value, -1);
        break;
      }
      case ControlId::VibrateStrength: {
        writeRingAndVibSettings(-1, it.value);
        char cmd[96];
        std::snprintf(cmd, sizeof(cmd),
                      "SXMO_VIBRATE_FORCE=1 sxmo_vibrate 400 %d >/dev/null 2>&1",
                      it.value);
        runAsyncCmd(cmd);
        break;
      }
      case ControlId::Flashlight: {
        int v = it.value ? torchMax_ : 0;
        if (!writeIntFile(torchDir_ + "/brightness", v)) {
          runAsyncCmd(it.value ? "brightnessctl -d white:torch set 255"
                               : "brightnessctl -d white:torch set 0");
        }
        break;
      }
      case ControlId::SoundMute: {
        if (it.value == 0) {
          writeIntFile("/tmp/sxmo_out_muted", 1);
          it.iconOn = kIconSoundOff;
          runAsyncCmd("sxmo_audio.sh vol mute >/dev/null 2>&1");
        } else {
          writeIntFile("/tmp/sxmo_out_muted", 0);
          const char* targetDev = (it.value == 4) ? "Bluetooth"
                                : (it.value == 3) ? "Headphones"
                                : (it.value == 2) ? "Earpiece"
                                : "Speaker";
          it.iconOn = (it.value == 3 || it.value == 4) ? kIconHeadphones
                    : (it.value == 2) ? kIconEarpiece
                    : kIconSoundOn;
          {
            std::ofstream ofs("/tmp/sxmo_audio_out_device", std::ios::trunc);
            if (ofs) ofs << targetDev << "\n";
          }
          if (!items_.empty() && items_[0].id == ControlId::SpeakerVol) {
            if (it.value == 4) {
              int btPct = readIntFile(getSxmoCfgDir() + "/bluetooth_vol", 80);
              items_[0].label = "Bluetooth";
              items_[0].iconOn = kIconHeadphones;
              items_[0].value = std::clamp(((btPct + 2) / 5) * 5, 0, 100);
            } else if (it.value == 3) {
              int hpPct = readIntFile(getSxmoCfgDir() + "/headphones_vol", 80);
              items_[0].label = "Headphones";
              items_[0].iconOn = kIconHeadphones;
              items_[0].value = std::clamp(((hpPct + 2) / 5) * 5, 0, 100);
            } else {
              int spkPct = readIntFile(getSxmoCfgDir() + "/speaker_vol", 85);
              items_[0].label = "Speaker";
              items_[0].iconOn = kIconSpeaker;
              items_[0].value = std::clamp(((spkPct + 2) / 5) * 5, 0, 100);
            }
          }
          char cmd[128];
          std::snprintf(cmd, sizeof(cmd),
                        "sxmo_audio.sh vol unmute >/dev/null 2>&1; "
                        "sxmo_audio.sh device set %s >/dev/null 2>&1",
                        targetDev);
          runAsyncCmd(cmd);
        }
        break;
      }
      case ControlId::MicMute: {
        writeIntFile("/tmp/sxmo_mic_muted", it.value ? 0 : 1);
        alsa_.setEnum("DEC1 MUX", it.value ? (savedMicMux_ > 0 ? savedMicMux_ : 1) : 0);
        alsa_.setInteger("ADC1 Volume", it.value ? 7 : 0);
        alsa_.setInteger("ADC2 Volume", it.value ? 7 : 0);
        alsa_.setInteger("TX1 Digital Volume", it.value ? 84 : 0);
        runAsyncCmd(it.value
                        ? "pactl set-source-mute @DEFAULT_SOURCE@ 0 >/dev/null 2>&1; "
                          "sxmo_hook_statusbar.sh volume >/dev/null 2>&1"
                        : "pactl set-source-mute @DEFAULT_SOURCE@ 1 >/dev/null 2>&1; "
                          "sxmo_hook_statusbar.sh volume >/dev/null 2>&1");
        break;
      }
      case ControlId::RingerMode: {
        std::string cfg = getSxmoCfgDir();
        ::mkdir(cfg.c_str(), 0755);
        std::string noRingPath = cfg + "/.noring";
        std::string noVibPath = cfg + "/.novibrate";
        std::string busyPath = getRuntimeFile("sxmo.busy");
        if (it.value == 0) { // Ring + Vibrate
          ::unlink(noRingPath.c_str());
          ::unlink(noVibPath.c_str());
          ::unlink(busyPath.c_str());
        } else if (it.value == 1) { // Vibrate only
          writeIntFile(noRingPath, 1);
          ::unlink(noVibPath.c_str());
          ::unlink(busyPath.c_str());
        } else if (it.value == 2) { // Silent
          writeIntFile(noRingPath, 1);
          writeIntFile(noVibPath, 1);
          ::unlink(busyPath.c_str());
        } else { // DND
          writeIntFile(busyPath, 1);
        }
        runAsyncCmd("sxmo_hook_statusbar.sh audio >/dev/null 2>&1");
        break;
      }
      case ControlId::ScreenBright: {
        std::string cfg = getSxmoCfgDir();
        ::mkdir(cfg.c_str(), 0755);
        writeIntFile(backlightDir_ + "/bl_power", 0);
        writeIntFile(backlightDir_ + "/brightness", it.value);
        writeIntFile("/tmp/sxmo_saved_brightness", it.value);
        writeIntFile(cfg + "/brightness", it.value);
        break;
      }
      case ControlId::KbdBright: {
        int v = kbdSupportsSlider_ ? it.value : (it.value ? kbdMax_ : 0);
        std::string cfg = getSxmoCfgDir();
        ::mkdir(cfg.c_str(), 0755);
        writeIntFile("/tmp/sxmo_saved_kbd_brightness", v);
        writeIntFile(cfg + "/kbd_brightness", v);
        if (!writeIntFile(kbdDir_ + "/brightness", v)) {
          char cmd[128];
          std::snprintf(cmd, sizeof(cmd),
                        "brightnessctl -d white:kbd_backlight set %d >/dev/null 2>&1", v);
          runAsyncCmd(cmd);
        }
        break;
      }
    }
  }

  AlsaControl alsa_;
  std::string torchDir_;
  int torchMax_ = 255;
  std::string backlightDir_;
  int screenMax_ = 14;
  std::string kbdDir_;
  int kbdMax_ = 1;
  bool kbdSupportsSlider_ = false;
  unsigned int savedMicMux_ = 2;
  std::vector<ControlItem> items_;
};

} // namespace

static int xdrawer_run_main(int argc, char** argv) {
  gRunning = 1;
  bool isPreload = false;
  for (int i = 1; i < argc; ++i) {
    if (argv[i] && std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    }
  }

  std::string daemonPidPath = "/tmp/dwm_plugin_xdrawer.pid";
  std::string fifoPath = "/tmp/dwm_plugin_xdrawer.fifo";
  std::string pidPath = getRuntimeFile("xdrawer.pid");

  int existingDaemon = readIntFile(daemonPidPath, -1);
  bool daemonAlive = false;
  if (existingDaemon > 0 && existingDaemon != static_cast<int>(::getpid()) &&
      ::kill(existingDaemon, 0) == 0) {
    char cmdPath[64];
    std::snprintf(cmdPath, sizeof(cmdPath), "/proc/%d/cmdline", existingDaemon);
    int cfd = ::open(cmdPath, O_RDONLY | O_CLOEXEC);
    if (cfd >= 0) {
      char cbuf[256];
      ssize_t cn = ::read(cfd, cbuf, sizeof(cbuf) - 1);
      ::close(cfd);
      if (cn > 0) {
        for (ssize_t i = 0; i < cn; ++i) {
          if (cbuf[i] == '\0') cbuf[i] = ' ';
        }
        cbuf[cn] = '\0';
        if (std::strstr(cbuf, "xdrawer") != nullptr) {
          daemonAlive = true;
        }
      }
    }
  }
  if (daemonAlive) {
    if (!isPreload) {
      int ffd = ::open(fifoPath.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
      if (ffd >= 0) {
        (void)::write(ffd, "TOGGLE\n", 7);
        ::close(ffd);
      }
    }
    return 0;
  }

  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  ::mkfifo(fifoPath.c_str(), 0666);
  ::chmod(fifoPath.c_str(), 0666);
  int fifoFd = ::open(fifoPath.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  signal(SIGCHLD, SIG_IGN);
  signal(SIGPIPE, SIG_IGN);

  bananarchy::NeoWindow neo;
  if (!neo.create("xdrawer", "XDrawer", "XDrawer", kWinX, kWinY, kWinWidth,
                  kWinHeight, true)) {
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
  PangoLayout* layoutMain = neo.layoutMain;
  PangoLayout* layoutIcon = neo.layoutIcon;
  PangoLayout* layoutSmall = neo.layoutSmall;
  bananarchy::PluginTheme& theme = neo.theme;
  bananarchy::initPluginI18n(&theme);
  XftColor& colWhite = theme.colWhite;
  XftColor& colLight = theme.colLight;
  XftColor& colMuted = theme.colMuted;
  XftColor& colYellow = theme.colYellow;
  XftColor& colGreen = theme.colGreen;

  PhoneController controller;
  size_t selected = 0;
  bool visible = false;
  int64_t openStartMs = 0;
  int64_t startupIgnoreUntilMs = 0;
  bool initialKeysReleased = true;

  auto drawPango = [&](PangoLayout* layout, XftColor* color, int x, int y, int h,
                       const std::string& text, int maxW = -1) {
    neo.drawPango(layout, color, x, y, h, text, maxW);
  };

  auto pangoWidth = [&](PangoLayout* layout, const std::string& text) -> int {
    return neo.pangoWidth(layout, text);
  };

  auto render = [&]() {
    XSetForeground(dpy, gc, theme.spec.bgMain);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kWinHeight);

    const auto& items = controller.items();
    for (size_t i = 0; i < items.size(); ++i) {
      int ry = static_cast<int>((i * kWinHeight) / kRowCount);
      int nextRy = static_cast<int>(((i + 1) * kWinHeight) / kRowCount);
      int rowH = nextRy - ry;
      bool isSel = (i == selected);

      XSetForeground(dpy, gc, isSel ? theme.spec.selBg : ((i % 2 == 0) ? theme.spec.bgAltEven : theme.spec.bgAltOdd));
      XFillRectangle(dpy, pix, gc, 0, ry, kWinWidth, rowH);

      if (isSel) {
        XSetForeground(dpy, gc, theme.spec.accent);
        XFillRectangle(dpy, pix, gc, 0, ry, 4, rowH);
      }

      const ControlItem& it = items[i];
      bool activeState = (it.id == ControlId::RingerMode) ? (it.value == 0 || it.value == 1)
                                                          : (it.value > 0);
      const char* rowIcon = activeState ? it.iconOn : it.iconOff;

      int labelMaxW = it.isSlider ? 82 : 126;
      drawPango(layoutIcon, isSel ? &colYellow : &colLight, 8, ry, rowH, rowIcon);
      drawPango(layoutMain, isSel ? &colWhite : &colLight, 30, ry, rowH,
                it.label, labelMaxW);

      if (it.isSlider) {
        int pct = 0;
        if (it.maxVal > it.minVal) {
          if (it.minVal == 1) {
            pct = static_cast<int>(std::lround((it.value * 100.0) / it.maxVal));
          } else {
            pct = static_cast<int>(
                std::lround(((it.value - it.minVal) * 100.0) / (it.maxVal - it.minVal)));
          }
        }
        pct = std::clamp(pct, 0, 100);

        int barX = 114;
        int barW = 78;
        int barH = 12;
        int barY = ry + (rowH - barH) / 2;

        XSetForeground(dpy, gc, theme.spec.bgOverlay);
        XFillRectangle(dpy, pix, gc, barX, barY, barW, barH);
        XSetForeground(dpy, gc, isSel ? theme.spec.fgMain : theme.spec.border);
        XDrawRectangle(dpy, pix, gc, barX, barY, barW - 1, barH - 1);

        int fillW = ((barW - 2) * pct) / 100;
        if (fillW > 0) {
          XSetForeground(dpy, gc, isSel ? theme.spec.accent : theme.spec.info);
          XFillRectangle(dpy, pix, gc, barX + 1, barY + 1, fillW, barH - 2);
        }

        int knobX = barX + std::clamp(fillW - 2, 0, barW - 5);
        XSetForeground(dpy, gc, theme.spec.fgBright);
        XFillRectangle(dpy, pix, gc, knobX, barY - 2, 5, barH + 4);

        char pctBuf[16];
        std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", pct);
        std::string pctStr(pctBuf);
        int pw = pangoWidth(layoutSmall, pctStr);
        drawPango(layoutSmall, isSel ? &colWhite : &colLight, kWinWidth - pw - 6,
                  ry, rowH, pctStr);
      } else if (it.id == ControlId::RingerMode) {
        const char* rModes[4] = {_("Ring+Vib"), _("Vibrate"), _("Silent"), _("DND")};
        std::string stStr = std::string("< ") + rModes[std::clamp(it.value, 0, 3)] + " >";
        int stW = pangoWidth(layoutSmall, stStr);
        XftColor* rCol = (it.value == 0) ? (isSel ? &colYellow : &colGreen)
                                         : ((it.value == 1) ? &colYellow : &colMuted);
        drawPango(layoutSmall, rCol, kWinWidth - stW - 6, ry, rowH, stStr);
      } else if (it.id == ControlId::SoundMute) {
        const char* oModes[5] = {_("Muted"), _("Speaker"), _("Earpiece"), _("Headset"), _("Bluetooth")};
        std::string stStr = std::string("< ") + oModes[std::clamp(it.value, 0, 4)] + " >";
        int stW = pangoWidth(layoutSmall, stStr);
        XftColor* oCol = (it.value > 0) ? (isSel ? &colYellow : &colGreen) : &colMuted;
        drawPango(layoutSmall, oCol, kWinWidth - stW - 6, ry, rowH, stStr);
      } else if (it.id == ControlId::VibrateStrength) {
        const char* vModes[3] = {_("Light"), _("Medium"), _("Strong")};
        int vIdx = std::clamp(it.value, 1, 3) - 1;
        std::string stStr = std::string("< ") + vModes[vIdx] + " >";
        int stW = pangoWidth(layoutSmall, stStr);
        XftColor* vCol = isSel ? &colYellow : &colGreen;
        drawPango(layoutSmall, vCol, kWinWidth - stW - 6, ry, rowH, stStr);
      } else {
        bool on = (it.value != 0);
        std::string stStr = on ? _("ON") : _("OFF");
        int stW = pangoWidth(layoutMain, stStr);
        drawPango(layoutMain, on ? (isSel ? &colYellow : &colGreen) : &colMuted,
                  kWinWidth - stW - 8, ry, rowH, stStr);
        drawPango(layoutIcon, on ? (isSel ? &colYellow : &colGreen) : &colMuted,
                  kWinWidth - stW - 30, ry, rowH,
                  on ? kIconToggleOn : kIconToggleOff);
      }
    }

    if (visible) {
      XCopyArea(dpy, pix, win, gc, 0, 0, kWinWidth, kWinHeight, 0, 0);
      XFlush(dpy);
    }
  };

  // Pre-warm Pango/FreeType/Xrender glyph caches into offscreen Pixmap at startup
  render();
  XSync(dpy, False);

  auto writeSoftkeySuppress = [](int64_t untilMs) {
    int fd = ::open("/tmp/sxmo_softkey_suppress",
                    O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
      char buf[32];
      int len = std::snprintf(buf, sizeof(buf), "%lld\n",
                              static_cast<long long>(untilMs));
      (void)::write(fd, buf, len);
      ::close(fd);
    }
  };

  auto querySoftkeysDown = [&](Display* d) -> int {
    char km[32];
    if (!XQueryKeymap(d, km)) {
      return 0;
    }
    int mask = 0;
    if (km[135 / 8] & (1 << (135 % 8))) {
      mask |= 1;
    }
    if (km[166 / 8] & (1 << (166 % 8))) {
      mask |= 2;
    }
    return mask;
  };

  int xfd = ConnectionNumber(dpy);

  auto closeOtherPlugin = [](const char* activePidName, const char* fifoPathStr) {
    if (readIntFile(getRuntimeFile(activePidName), -1) > 0) {
      int ffd = ::open(fifoPathStr, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
      if (ffd >= 0) {
        (void)::write(ffd, "CLOSE\n", 6);
        ::close(ffd);
      }
    }
  };

  auto isOtherPluginActive = [&]() {
    if (::access("/tmp/bananarchy_screen_locked", F_OK) == 0) {
      return true;
    }
    static const char* kPids[] = {
      "xlocker.pid", "xdialer.pid", "xcalllog.pid", "xcallscreen.pid",
      "xcontacts.pid", "xsms.pid", "xfiles.pid", "xcamera.pid",
      "xthemes.pid", "xmodem.pid", "xnetworks.pid", "xringtones.pid",
      "xwallpapers.pid", "xmusic.pid", "xsip.pid", "xemail.pid",
      "xirc.pid", "xtox.pid", "xsmallweb.pid", "xwebarchy.pid", "xgps.pid",
      "xquagr.pid", "xalarm.pid", "xcalendar.pid", "xqr.pid", "xbauth.pid", "xrpn.pid",
    };
    for (const char* pf : kPids) {
      int p = readIntFile(getRuntimeFile(pf), -1);
      if (p > 0 && ::kill(p, 0) == 0) {
        return true;
      }
    }
    if (::access("/tmp/dwm_plugin_dmenu.active", F_OK) == 0) {
      return true;
    }
    return false;
  };

  auto showWindow = [&]() {
    if (visible || ::access("/tmp/bananarchy_screen_locked", F_OK) == 0) {
      return;
    }
    writeIntFile(pidPath, static_cast<int>(::getpid()));
    closeOtherPlugin("xdialer.pid", "/tmp/dwm_plugin_dialer.fifo");
    closeOtherPlugin("xcalllog.pid", "/tmp/dwm_plugin_calllog.fifo");
    closeOtherPlugin("xcallscreen.pid", "/tmp/dwm_plugin_callscreen.fifo");
    closeOtherPlugin("xcontacts.pid", "/tmp/dwm_plugin_contacts.fifo");
    closeOtherPlugin("xsms.pid", "/tmp/dwm_plugin_sms.fifo");
    closeOtherPlugin("xfiles.pid", "/tmp/dwm_plugin_files.fifo");
    closeOtherPlugin("xcamera.pid", "/tmp/dwm_plugin_camera.fifo");
    closeOtherPlugin("xthemes.pid", "/tmp/dwm_plugin_themes.fifo");
    closeOtherPlugin("xmodem.pid", "/tmp/dwm_plugin_modem.fifo");
    closeOtherPlugin("xnetworks.pid", "/tmp/dwm_plugin_networks.fifo");
    closeOtherPlugin("xringtones.pid", "/tmp/dwm_plugin_ringtones.fifo");
    closeOtherPlugin("xwallpapers.pid", "/tmp/dwm_plugin_wallpapers.fifo");
    closeOtherPlugin("xmusic.pid", "/tmp/dwm_plugin_music.fifo");
    closeOtherPlugin("xsip.pid", "/tmp/dwm_plugin_sip.fifo");
    closeOtherPlugin("xemail.pid", "/tmp/dwm_plugin_email.fifo");
    closeOtherPlugin("xirc.pid", "/tmp/dwm_plugin_irc.fifo");
    closeOtherPlugin("xtox.pid", "/tmp/dwm_plugin_tox.fifo");
    closeOtherPlugin("xsmallweb.pid", "/tmp/dwm_plugin_smallweb.fifo");
    closeOtherPlugin("xwebarchy.pid", "/tmp/dwm_plugin_webarchy.fifo");
    closeOtherPlugin("xgps.pid", "/tmp/dwm_plugin_gps.fifo");
    closeOtherPlugin("xquagr.pid", "/tmp/dwm_plugin_quagr.fifo");
    if (readIntFile("/tmp/xalarm_ringing.pid", -1) <= 0) {
      closeOtherPlugin("xalarm.pid", "/tmp/dwm_plugin_alarm.fifo");
    }
    if (readIntFile("/tmp/xcalendar_alarm.pid", -1) <= 0) {
      closeOtherPlugin("xcalendar.pid", "/tmp/dwm_plugin_calendar.fifo");
    }
    closeOtherPlugin("xqr.pid", "/tmp/dwm_plugin_qr.fifo");
    closeOtherPlugin("xbauth.pid", "/tmp/dwm_plugin_bauth.fifo");
    closeOtherPlugin("xrpn.pid", "/tmp/dwm_plugin_rpn.fifo");
    if (::access("/tmp/dwm_plugin_dmenu.active", F_OK) == 0) {
      int dfd = ::open("/tmp/dwm_plugin_dmenu.fifo", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
      if (dfd >= 0) {
        (void)::write(dfd, "CLOSE\n", 6);
        ::close(dfd);
      }
    }
    theme.checkAndReload(dpy, screen, visual, cmap, layoutMain, layoutSmall,
                         layoutIcon, nullptr, win);
    openStartMs = nowMs();
    startupIgnoreUntilMs = openStartMs + 180;
    initialKeysReleased = (querySoftkeysDown(dpy) == 0);
    visible = true;
    XMapRaised(dpy, win);
    XCopyArea(dpy, pix, win, gc, 0, 0, kWinWidth, kWinHeight, 0, 0);
    for (int i = 0; i < 40; ++i) {
      if (XGrabKeyboard(dpy, win, True, GrabModeAsync, GrabModeAsync, CurrentTime) ==
          GrabSuccess) {
        break;
      }
      usleep(3000);
    }
    XSetInputFocus(dpy, win, RevertToPointerRoot, CurrentTime);
    XFlush(dpy);
    controller.refreshAll();
    render();
  };

  auto hideWindow = [&](bool drainSoftkeys) {
    if (!visible) {
      return;
    }
    if (drainSoftkeys) {
      int64_t drainDeadline = nowMs() + 220;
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
      writeSoftkeySuppress(nowMs() + 350);
    }
    XUngrabKeyboard(dpy, CurrentTime);
    XUnmapWindow(dpy, win);
    XFlush(dpy);
    ::unlink(pidPath.c_str());
    visible = false;
  };

  if (!isPreload) {
    showWindow();
  }

  while (gRunning) {
    if (fifoFd >= 0) {
      char fbuf[256];
      ssize_t fn = ::read(fifoFd, fbuf, sizeof(fbuf) - 1);
      if (fn > 0) {
        fbuf[fn] = '\0';
        std::stringstream ss(fbuf);
        std::string cmd;
        while (std::getline(ss, cmd)) {
          if (!cmd.empty() && cmd.back() == '\r') cmd.pop_back();
          if (cmd == "TOGGLE") {
            if (!visible) {
              showWindow();
            } else if (nowMs() - openStartMs >= 350) {
              hideWindow(true);
            }
          } else if (cmd == "OPEN") {
            showWindow();
          } else if (cmd == "CLOSE") {
            hideWindow(false);
          } else if (cmd == "RELOAD_THEME") {
            theme.load(dpy, screen, visual, cmap, layoutMain, layoutSmall,
                       layoutIcon, nullptr, win);
            controller.refreshAll();
            render();
          } else if (bananarchy::handlePluginCommonFifoCmd(cmd, &theme)) {
            controller.refreshAll();
            render();
          }
        }
      }
    }

    if (visible && !initialKeysReleased && querySoftkeysDown(dpy) == 0) {
      initialKeysReleased = true;
    }

    while (XPending(dpy)) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (!visible) {
        continue;
      }
      if (!initialKeysReleased && querySoftkeysDown(dpy) == 0) {
        initialKeysReleased = true;
      }
      if (ev.type == Expose) {
        if (ev.xexpose.count == 0) {
          render();
        }
      } else if (ev.type == VisibilityNotify &&
                 ev.xvisibility.state != VisibilityUnobscured) {
        if (isOtherPluginActive()) {
          hideWindow(false);
        } else {
          XRaiseWindow(dpy, win);
          XGrabKeyboard(dpy, win, True, GrabModeAsync, GrabModeAsync, CurrentTime);
          XSetInputFocus(dpy, win, RevertToPointerRoot, CurrentTime);
          render();
        }
      } else if (ev.type == KeyRelease) {
        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        if (sym == XK_Menu || sym == XF86XK_KbdLcdMenu1 ||
            sym == XF86XK_Back || sym == XF86XK_KbdLcdMenu2 ||
            ev.xkey.keycode == 135 || ev.xkey.keycode == 166) {
          if (querySoftkeysDown(dpy) == 0) {
            initialKeysReleased = true;
          }
        }
      } else if (ev.type == KeyPress) {
        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        size_t count = controller.items().size();

        if (sym == XK_Menu || sym == XF86XK_KbdLcdMenu1 ||
            sym == XF86XK_Back || sym == XF86XK_KbdLcdMenu2 ||
            ev.xkey.keycode == 135 || ev.xkey.keycode == 166) {
          if (initialKeysReleased && nowMs() >= startupIgnoreUntilMs) {
            writeSoftkeySuppress(nowMs() + 450);
            hideWindow(true);
            break;
          }
          continue;
        }

        if (sym == XF86XK_PowerOff || ev.xkey.keycode == 124) {
          hideWindow(false);
          bool callActive = (::access("/tmp/sxmo_call_ringing", F_OK) == 0 ||
                             ::access("/tmp/sxmo_active_call", F_OK) == 0);
          if (!callActive) {
            std::string cdir = getRuntimeFile("sxmo_calls");
            DIR* d = ::opendir(cdir.c_str());
            if (d) {
              struct dirent* ent;
              while ((ent = ::readdir(d)) != nullptr) {
                if (isLiveSxmoCallFileXdrawer(cdir, ent->d_name)) {
                  callActive = true;
                  break;
                }
              }
              ::closedir(d);
            }
          }
          if (callActive) {
            int cfd = ::open("/tmp/dwm_plugin_callscreen.fifo",
                             O_WRONLY | O_NONBLOCK | O_CLOEXEC);
            if (cfd >= 0) {
              (void)::write(cfd, "HANGUP\n", 7);
              ::close(cfd);
            } else {
              runAsyncCmd("xcallscreen hangup >/dev/null 2>&1");
            }
            break;
          }
          int ffd = ::open("/tmp/dwm_plugin_dmenu.fifo",
                           O_WRONLY | O_NONBLOCK | O_CLOEXEC);
          if (ffd >= 0) {
            (void)::write(ffd, "OPEN power\n", 11);
            ::close(ffd);
          } else {
            runAsyncCmd("dmenu power >/dev/null 2>&1");
          }
          break;
        }

        switch (sym) {
          case XK_Escape:
          case XK_BackSpace:
          case XK_q:
            writeSoftkeySuppress(nowMs() + 350);
            hideWindow(true);
            break;
          case XK_Up:
          case XK_KP_Up:
          case XK_k:
            if (count > 0) {
              selected = (selected + count - 1) % count;
              render();
            }
            break;
          case XK_Down:
          case XK_KP_Down:
          case XK_j:
            if (count > 0) {
              selected = (selected + 1) % count;
              render();
            }
            break;
          case XK_Left:
          case XK_KP_Left:
          case XK_h:
          case XF86XK_AudioLowerVolume:
            controller.adjust(selected, -1);
            render();
            break;
          case XK_Right:
          case XK_KP_Right:
          case XK_l:
          case XF86XK_AudioRaiseVolume:
            controller.adjust(selected, +1);
            render();
            break;
          case XK_Return:
          case XK_KP_Enter:
          case XK_space:
          case XF86XK_Phone:
          case XF86XK_PickupPhone:
            controller.activate(selected);
            render();
            break;
          case XK_1:
          case XK_2:
          case XK_3:
          case XK_4:
          case XK_5:
          case XK_6:
          case XK_7:
          case XK_8:
          case XK_9: {
            size_t idx = static_cast<size_t>(sym - XK_1);
            if (idx < count) {
              selected = idx;
              controller.activate(selected);
              render();
            }
            break;
          }
          default:
            break;
        }
      }
    }

    int timeoutMs = visible ? (initialKeysReleased ? -1 : 40) : -1;
    struct pollfd pfds[2] {};
    pfds[0].fd = xfd;
    pfds[0].events = POLLIN;
    pfds[1].fd = fifoFd;
    pfds[1].events = POLLIN;
    ::poll(pfds, (fifoFd >= 0) ? 2 : 1, timeoutMs);
  }

  hideWindow(false);
  if (fifoFd >= 0) ::close(fifoFd);
  ::unlink(fifoPath.c_str());
  ::unlink(daemonPidPath.c_str());
  return 0;
}

static int xdrawer_plugin_init(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("xdrawer", "--preload");
  }
  return 0;
}

static int xdrawer_on_softkey_chord(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("xdrawer", nullptr);
    return 1;
  }
  return 0;
}

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "xdrawer",
  "Global phone hardware controls drawer (softkey chord)",
  xdrawer_plugin_init,
  nullptr,
  xdrawer_on_softkey_chord,
  nullptr,
  nullptr,
  xdrawer_run_main
};

int main(int argc, char** argv) {
  return xdrawer_run_main(argc, argv);
}
