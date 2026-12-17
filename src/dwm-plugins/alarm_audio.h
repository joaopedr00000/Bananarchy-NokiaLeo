// SPDX-License-Identifier: GPL-2.0-only
// Shared alarm & calendar reminder audio discovery and playback helper.
#pragma once

#include "phone_data.h"
#include "monotone.h"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace bananarchy {
namespace alarm {

constexpr const char* kAlarmSparklerSpeakerAf =
    "lavfi=[highpass=f=260:poles=2,highpass=f=260:poles=2,"
    "bandreject=f=157:width_type=h:w=80]";

struct AlarmToneEntry {
  std::string path;
  std::string name;
  std::string category;
};

inline std::string getAlarmConfigDir() {
  if (isDuressMode()) {
    return getHomeDir() + "/.config/sxmo";
  }
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg) {
    return std::string(xdg) + "/sxmo";
  }
  return getHomeDir() + "/.config/sxmo";
}

inline bool isAlarmHapticSpeakerDevice() {
  const char* env = std::getenv("BANANARCHY_HAPTIC_AUDIO_GUARD");
  if (env && *env == '1') return true;
  if (env && *env == '0') return false;

  static int cached = -1;
  if (cached >= 0) return cached == 1;

  int fd = ::open("/sys/firmware/devicetree/base/compatible",
                  O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    cached = 0;
    return false;
  }
  char buf[256];
  ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
  ::close(fd);
  if (n <= 0) {
    cached = 0;
    return false;
  }
  buf[n] = '\0';
  const char* p = buf;
  const char* end = buf + n;
  while (p < end && *p) {
    if (std::strcmp(p, "nokia,sparkler") == 0 ||
        std::strcmp(p, "nokia,leo") == 0) {
      cached = 1;
      return true;
    }
    p += std::strlen(p) + 1;
  }
  cached = 0;
  return false;
}

inline std::string normalizeAlarmAudioRoute(const std::string& raw) {
  std::string low = toLowerStr(raw);
  if (low.find("bluetooth") != std::string::npos ||
      low.find("bluez") != std::string::npos) {
    return "Bluetooth";
  }
  if (low.find("headphone") != std::string::npos ||
      low.find("headset") != std::string::npos) {
    return "Headphones";
  }
  if (low.find("earpiece") != std::string::npos) {
    return "Earpiece";
  }
  return "Speaker";
}

inline std::string readAlarmAudioRoute(const std::string& cfgDir) {
  std::string outDev;
  {
    std::ifstream ifs("/tmp/sxmo_audio_out_device");
    if (ifs && std::getline(ifs, outDev) && !outDev.empty()) {
      return normalizeAlarmAudioRoute(outDev);
    }
  }
  {
    std::ifstream ifs(cfgDir + "/audio_out_device");
    if (ifs && std::getline(ifs, outDev) && !outDev.empty()) {
      return normalizeAlarmAudioRoute(outDev);
    }
  }
  return "Speaker";
}

inline int loadAlarmRingVolPct(const std::string& cfgDir) {
  int vol = 85;
  std::ifstream ifs(cfgDir + "/ringsettings");
  std::string line;
  while (std::getline(ifs, line)) {
    line = trimStr(line);
    if (line.empty() || line[0] == '#') continue;
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trimStr(line.substr(0, eq));
    if (k == "SXMO_RINGVOL") {
      std::string v = trimStr(line.substr(eq + 1));
      int parsed = std::atoi(v.c_str());
      if (parsed >= 0 && parsed <= 100) {
        vol = parsed;
      }
    }
  }
  return vol;
}

inline std::string loadActiveAlarmDefaultRingtone() {
  std::string cfgPath = getAlarmConfigDir() + "/ringtone";
  std::ifstream ifs(cfgPath);
  if (ifs) {
    std::string line;
    if (std::getline(ifs, line)) {
      line = trimStr(line);
      struct stat st {};
      if (!line.empty() && ::stat(line.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        return line;
      }
    }
  }
  const char* envRing = std::getenv("SXMO_RINGTONE");
  if (envRing && *envRing) {
    struct stat stEnv {};
    if (::stat(envRing, &stEnv) == 0 && S_ISREG(stEnv.st_mode)) {
      return envRing;
    }
  }
  struct stat stDef {};
  if (::stat("/usr/share/sxmo/ringtones/Banana_Chime.wav", &stDef) == 0) {
    return "/usr/share/sxmo/ringtones/Banana_Chime.wav";
  }
  return "/usr/share/sxmo/ring.ogg";
}

inline std::string alarmToneDisplayName(const std::string& path) {
  if (path.empty()) return "Default Ringtone";
  if (path == "NONE" || path == "none") return "Vibrate Only";
  size_t slash = path.rfind('/');
  std::string fname = (slash == std::string::npos) ? path : path.substr(slash + 1);
  size_t dot = fname.rfind('.');
  std::string stem = (dot == std::string::npos) ? fname : fname.substr(0, dot);
  for (char& c : stem) {
    if (c == '_' || c == '-') c = ' ';
  }
  std::string t = trimStr(stem);
  return t.empty() ? fname : t;
}

inline bool isAlarmAudioExtension(const std::string& name) {
  if (isMonotoneFile(name)) {
    return true;
  }
  size_t dot = name.rfind('.');
  if (dot == std::string::npos || dot + 1 >= name.size()) return false;
  std::string ext = toLowerStr(name.substr(dot + 1));
  return ext == "wav" || ext == "ogg" || ext == "mp3" ||
         ext == "flac" || ext == "opus" || ext == "m4a" ||
         ext == "aac" || ext == "wma" || ext == "aiff" || ext == "aif" ||
         ext == "mod" || ext == "xm" || ext == "it" || ext == "s3m" ||
         ext == "mptm";
}

inline void scanAlarmToneDir(const std::string& dirPath,
                             const std::string& category,
                             std::vector<AlarmToneEntry>& out,
                             size_t maxTotal) {
  if (out.size() >= maxTotal) return;
  DIR* d = ::opendir(dirPath.c_str());
  if (!d) return;
  std::vector<std::string> names;
  while (struct dirent* ent = ::readdir(d)) {
    if (ent->d_name[0] == '.') continue;
    names.emplace_back(ent->d_name);
  }
  ::closedir(d);
  std::sort(names.begin(), names.end());

  for (const auto& name : names) {
    if (out.size() >= maxTotal) break;
    if (!isAlarmAudioExtension(name)) continue;
    std::string fullPath = dirPath + "/" + name;
    struct stat st {};
    if (::stat(fullPath.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
    bool dup = false;
    for (const auto& existing : out) {
      if (existing.path == fullPath) {
        dup = true;
        break;
      }
    }
    if (!dup) {
      out.push_back({fullPath, alarmToneDisplayName(fullPath), category});
    }
  }
}

inline std::vector<AlarmToneEntry> discoverAlarmTones(size_t maxTotal = 200) {
  std::vector<AlarmToneEntry> list;
  list.push_back({"", "Default Ringtone", "Default"});
  list.push_back({"NONE", "Vibrate Only", "Silent"});

  scanAlarmToneDir("/usr/share/sxmo/ringtones", "System", list, maxTotal);
  {
    struct stat st {};
    if (::stat("/usr/share/sxmo/ring.ogg", &st) == 0 && S_ISREG(st.st_mode)) {
      list.push_back({"/usr/share/sxmo/ring.ogg", "Sxmo Default Ring", "System"});
    }
  }
  scanAlarmToneDir("/usr/share/sxmo/music", "Tracker", list, maxTotal);

  std::string home = getHomeDir();
  scanAlarmToneDir(home + "/Ringtones", "User", list, maxTotal);
  scanAlarmToneDir(home + "/Music/Ringtones", "User", list, maxTotal);
  scanAlarmToneDir(home + "/Music", "Music", list, maxTotal);

  if (!isDuressMode()) {
    scanAlarmToneDir("/media/sdcard/Ringtones", "SD", list, maxTotal);
    scanAlarmToneDir("/media/sdcard/Music", "SD", list, maxTotal);
    scanAlarmToneDir("/media/sdcard", "SD", list, maxTotal);
  }
  return list;
}

class AlarmAudioPlayer {
 public:
  ~AlarmAudioPlayer() { stop(false); }

  bool isPlaying() {
    if (pid_ > 0) {
      int st = 0;
      pid_t r = ::waitpid(pid_, &st, WNOHANG);
      if (r == pid_ || (r < 0 && errno == ECHILD)) {
        pid_ = -1;
        activePath_.clear();
        cleanupTempWav();
        return false;
      }
      return true;
    }
    return false;
  }

  const std::string& activePath() const { return activePath_; }

  void stop(bool restoreRoute = true) {
    if (pid_ > 0) {
      ::kill(pid_, SIGTERM);
      bool reaped = false;
      for (int i = 0; i < 8; ++i) {
        int st = 0;
        pid_t r = ::waitpid(pid_, &st, WNOHANG);
        if (r == pid_ || (r < 0 && errno == ECHILD)) {
          reaped = true;
          break;
        }
        ::usleep(10000);
      }
      if (!reaped) {
        ::kill(pid_, SIGKILL);
        int st = 0;
        ::waitpid(pid_, &st, WNOHANG);
      }
      pid_ = -1;
      if (restoreRoute) {
        runAsyncCmd("sxmo_audio.sh device apply >/dev/null 2>&1");
      }
    }
    activePath_.clear();
    cleanupTempWav();
  }

  bool start(const std::string& requestedPath, bool loop, int volumeOverride = -1) {
    stop(false);
    if (requestedPath == "NONE" || requestedPath == "none") {
      return false;
    }

    std::string cfgDir = getAlarmConfigDir();
    std::string resolved = requestedPath.empty()
                               ? loadActiveAlarmDefaultRingtone()
                               : requestedPath;
    struct stat st {};
    if (::stat(resolved.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
      resolved = loadActiveAlarmDefaultRingtone();
      if (::stat(resolved.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
      }
    }

    std::string playTarget = resolved;
    if (isMonotoneFile(resolved)) {
      tempWav_ = "/tmp/bananarchy_alarm_tone_" + std::to_string(::getpid()) + ".wav";
      if (!synthesizeMonotoneFileToWav(resolved, tempWav_, 1)) {
        tempWav_.clear();
        std::string fallback = loadActiveAlarmDefaultRingtone();
        if (fallback == resolved || ::stat(fallback.c_str(), &st) != 0) {
          return false;
        }
        playTarget = fallback;
      } else {
        playTarget = tempWav_;
      }
    }

    int rvol = (volumeOverride >= 0) ? std::clamp(volumeOverride, 0, 100)
                                     : loadAlarmRingVolPct(cfgDir);
    if (rvol <= 0) rvol = 85;
    int rx3 = 52 + (rvol * 32 + 50) / 100;
    int hp = 51 + (rvol * 32 + 50) / 100;
    int ear = 52 + (rvol * 32 + 50) / 100;

    std::string route = readAlarmAudioRoute(cfgDir);
    bool useSparklerAf =
        isAlarmHapticSpeakerDevice() && (route == "Speaker");
    std::string afOpt =
        useSparklerAf ? (std::string("--af=") + kAlarmSparklerSpeakerAf) : "";

    runAsyncCmd(
        "outdev=$(cat /tmp/sxmo_audio_out_device 2>/dev/null); "
        "if [ \"$outdev\" = \"Bluetooth\" ]; then "
        "  amixer -c 0 cset \"name='SPK DAC Switch'\" 0 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX3 MIX1 INP1'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX3 Digital Volume'\" 0 >/dev/null 2>&1; "
        "  pactl set-sink-mute @DEFAULT_SINK@ 0 >/dev/null 2>&1; "
        "  pactl set-sink-volume @DEFAULT_SINK@ " + std::to_string(rvol) + "% >/dev/null 2>&1; "
        "elif [ \"$outdev\" = \"Headphones\" ]; then "
        "  amixer -c 0 cset \"name='SPK DAC Switch'\" 0 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX3 MIX1 INP1'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX3 Digital Volume'\" 0 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='EAR_S'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='PRI_MI2S_RX Audio Mixer MultiMedia1'\" 1 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RDAC2 MUX'\" 'RX2' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX1 MIX1 INP1'\" 'RX1' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX2 MIX1 INP1'\" 'RX2' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='HPHL'\" 'Switch' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='HPHR'\" 'Switch' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX1 Digital Volume'\" " + std::to_string(hp) + " >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX2 Digital Volume'\" " + std::to_string(hp) + " >/dev/null 2>&1; "
        "  pactl set-sink-mute @DEFAULT_SINK@ 0 >/dev/null 2>&1; "
        "  pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1; "
        "elif [ \"$outdev\" = \"Earpiece\" ]; then "
        "  amixer -c 0 cset \"name='SPK DAC Switch'\" 0 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX3 MIX1 INP1'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX3 Digital Volume'\" 0 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='HPHL'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='HPHR'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX2 MIX1 INP1'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX2 Digital Volume'\" 0 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='PRI_MI2S_RX Audio Mixer MultiMedia1'\" 1 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RDAC2 MUX'\" 'RX1' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX1 MIX1 INP1'\" 'RX1' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='EAR_S'\" 'Switch' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX1 Digital Volume'\" " + std::to_string(ear) + " >/dev/null 2>&1; "
        "  pactl set-sink-mute @DEFAULT_SINK@ 0 >/dev/null 2>&1; "
        "  pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1; "
        "else "
        "  amixer -c 0 cset \"name='EAR_S'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='HPHL'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='HPHR'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX1 MIX1 INP1'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX2 MIX1 INP1'\" 'ZERO' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX1 Digital Volume'\" 0 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX2 Digital Volume'\" 0 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='PRI_MI2S_RX Audio Mixer MultiMedia1'\" 1 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='SPK DAC Switch'\" 1 >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX3 MIX1 INP1'\" 'RX1' >/dev/null 2>&1; "
        "  amixer -c 0 cset \"name='RX3 Digital Volume'\" " + std::to_string(rx3) + " >/dev/null 2>&1; "
        "  pactl set-sink-mute @DEFAULT_SINK@ 0 >/dev/null 2>&1; "
        "  pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1; "
        "fi");

    pid_t pid = ::fork();
    if (pid == 0) {
      std::string runtimeDir = "/run/user/" + std::to_string(::getuid());
      const char* xdg = std::getenv("XDG_RUNTIME_DIR");
      struct stat stRt {};
      if (!xdg || !*xdg || ::stat(xdg, &stRt) != 0) {
        ::setenv("XDG_RUNTIME_DIR", runtimeDir.c_str(), 1);
      }
      int devNull = ::open("/dev/null", O_RDWR);
      if (devNull >= 0) {
        ::dup2(devNull, STDIN_FILENO);
        ::dup2(devNull, STDOUT_FILENO);
        ::dup2(devNull, STDERR_FILENO);
        if (devNull > 2) ::close(devNull);
      }
      std::vector<const char*> args;
      args.push_back("mpv");
      args.push_back("--no-config");
      args.push_back("--no-terminal");
      args.push_back("--no-resume-playback");
      args.push_back("--quiet");
      args.push_back("--vo=null");
      args.push_back("--no-video");
      args.push_back("--ao=pipewire,pulse,alsa");
      args.push_back("--audio-channels=stereo");
      args.push_back("--audio-samplerate=48000");
      args.push_back("--volume=100");
      if (!afOpt.empty()) args.push_back(afOpt.c_str());
      if (loop) {
        args.push_back("--loop-file=inf");
      } else {
        args.push_back("--end=8");
        args.push_back("--loop=no");
      }
      args.push_back(playTarget.c_str());
      args.push_back(nullptr);
      ::execvp("mpv", const_cast<char* const*>(args.data()));
      ::_exit(127);
    }
    if (pid > 0) {
      pid_ = pid;
      activePath_ = requestedPath;
      return true;
    }
    cleanupTempWav();
    return false;
  }

  static void pulseVibrate(int durationMs = 350) {
    std::string ms = std::to_string(std::clamp(durationMs, 80, 1000));
    runAsyncArgv("sxmo_vibrate", ms.c_str());
  }

 private:
  void cleanupTempWav() {
    if (!tempWav_.empty()) {
      ::unlink(tempWav_.c_str());
      tempWav_.clear();
    }
  }

  pid_t pid_ = -1;
  std::string activePath_;
  std::string tempWav_;
};

}  // namespace alarm
}  // namespace bananarchy
