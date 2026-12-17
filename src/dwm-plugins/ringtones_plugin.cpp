// SPDX-License-Identifier: GPL-2.0-only
// Bananarchy Ringtone & Ringer Manager Plugin (ringtones.so / xringtones)

#include "phone_data.h"
#include "monotone.h"
#include "../sxmo-dwm/dwm_plugin.h"

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xutil.h>
#include <pango/pangoxft.h>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <clocale>

#ifdef None
#undef None
#endif

namespace {

using namespace bananarchy;

constexpr const char* kSparklerSpeakerAf =
    "lavfi=[highpass=f=260:poles=2,highpass=f=260:poles=2,"
    "bandreject=f=157:width_type=h:w=80]";

bool isHapticAudioSpeakerDevice() {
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

std::string normalizeAudioRoute(const std::string& raw) {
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

std::string readActiveAudioRoute(const std::string& cfgDir) {
  std::string outDev;
  {
    std::ifstream ifs("/tmp/sxmo_audio_out_device");
    if (ifs && std::getline(ifs, outDev) && !outDev.empty()) {
      return normalizeAudioRoute(outDev);
    }
  }
  {
    std::ifstream ifs(cfgDir + "/audio_out_device");
    if (ifs && std::getline(ifs, outDev) && !outDev.empty()) {
      return normalizeAudioRoute(outDev);
    }
  }
  return "Speaker";
}

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

enum class TabId {
  Ringtones = 0,
  NotifSound = 1,
  Settings = 2,
};

struct RingtoneEntry {
  std::string path;
  std::string displayName;
  std::string formatTag;
  std::string sourceTag;
  off_t sizeBytes = 0;
  bool isMonotone = false;
  int bpm = 0;
  int noteCount = 0;
  int durationMs = 0;
};

struct RingSettings {
  int ringerMode = 0;  // 0 = Ring + Vibrate, 1 = Ring Only, 2 = Vibrate Only, 3 = Silent
  int ringVol = 100;
  int ringTimeSec = 20;
  int ringLoops = 10;
  int vibrateStrength = 2;
};

constexpr int kRingTimeSteps[] = {10, 15, 20, 25, 30, 45, 60};
constexpr int kNumRingTimeSteps =
    static_cast<int>(sizeof(kRingTimeSteps) / sizeof(kRingTimeSteps[0]));

constexpr int kRingLoopSteps[] = {3, 5, 10, 15, 20, 50};
constexpr int kNumRingLoopSteps =
    static_cast<int>(sizeof(kRingLoopSteps) / sizeof(kRingLoopSteps[0]));

std::string getConfigDir() {
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg) {
    return std::string(xdg) + "/sxmo";
  }
  return getHomeDirPath() + "/.config/sxmo";
}

bool isAudioExtension(const std::string& name, std::string* extUpperOut = nullptr) {
  if (isMonotoneFile(name, extUpperOut)) {
    return true;
  }
  size_t dot = name.rfind('.');
  if (dot == std::string::npos || dot + 1 >= name.size()) return false;
  std::string ext = toLowerStr(name.substr(dot + 1));
  if (ext == "wav" || ext == "ogg" || ext == "mp3" ||
      ext == "flac" || ext == "opus" || ext == "m4a" ||
      ext == "aac" || ext == "wma" || ext == "aiff" || ext == "aif" ||
      ext == "mod" || ext == "xm" || ext == "it" || ext == "s3m" ||
      ext == "mptm" || ext == "stm" || ext == "med" || ext == "okt" ||
      ext == "669" || ext == "ult" || ext == "far" || ext == "mtm" ||
      ext == "ptm" || ext == "amf" || ext == "dsm" || ext == "imf" ||
      ext == "gdm" || ext == "stx" || ext == "umx" || ext == "mo3") {
    if (extUpperOut) {
      *extUpperOut = ext;
      for (char& c : *extUpperOut) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      }
    }
    return true;
  }
  return false;
}

std::string prettifyFilename(const std::string& filename) {
  size_t dot = filename.rfind('.');
  std::string stem = (dot == std::string::npos) ? filename : filename.substr(0, dot);
  for (char& c : stem) {
    if (c == '_' || c == '-') c = ' ';
  }
  return trimStr(stem);
}

RingtoneEntry makeRingtoneEntry(const std::string& fullPath,
                                const std::string& name,
                                const std::string& extTag,
                                const std::string& sourceTag,
                                off_t sizeBytes) {
  RingtoneEntry e;
  e.path = fullPath;
  e.displayName = prettifyFilename(name);
  e.formatTag = extTag;
  e.sourceTag = sourceTag;
  e.sizeBytes = sizeBytes;
  if (isMonotoneFile(name)) {
    e.isMonotone = true;
    MonotoneSong song;
    if (parseMonotoneFile(fullPath, &song)) {
      e.bpm = song.bpm;
      e.noteCount = song.pitchedNoteCount;
      e.durationMs = song.totalDurationMs;
      if (!song.formatTag.empty()) {
        e.formatTag = song.formatTag;
      }
    }
  }
  return e;
}

void scanDirectoryForRingtones(const std::string& dirPath,
                               const std::string& sourceTag,
                               std::vector<RingtoneEntry>& out) {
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
    std::string extTag;
    if (!isAudioExtension(name, &extTag)) continue;
    std::string fullPath = dirPath + "/" + name;
    struct stat st {};
    if (::stat(fullPath.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
    out.push_back(makeRingtoneEntry(fullPath, name, extTag, sourceTag,
                                    st.st_size));
  }
}

std::vector<RingtoneEntry> discoverRingtones() {
  std::vector<RingtoneEntry> list;
  scanDirectoryForRingtones("/usr/share/sxmo/ringtones", "System", list);

  struct stat st {};
  if (::stat("/usr/share/sxmo/ring.ogg", &st) == 0 && S_ISREG(st.st_mode)) {
    RingtoneEntry defEntry;
    defEntry.path = "/usr/share/sxmo/ring.ogg";
    defEntry.displayName = "Sxmo Default Ring";
    defEntry.formatTag = "OGG";
    defEntry.sourceTag = "System";
    defEntry.sizeBytes = st.st_size;
    list.push_back(defEntry);
  }
  if (::stat("/usr/share/sxmo/notify.ogg", &st) == 0 && S_ISREG(st.st_mode)) {
    RingtoneEntry notifEntry;
    notifEntry.path = "/usr/share/sxmo/notify.ogg";
    notifEntry.displayName = "Sxmo Default Notify";
    notifEntry.formatTag = "OGG";
    notifEntry.sourceTag = "System";
    notifEntry.sizeBytes = st.st_size;
    list.push_back(notifEntry);
  }

  std::string home = getHomeDirPath();
  scanDirectoryForRingtones(home + "/Ringtones", "User", list);
  scanDirectoryForRingtones(home + "/Music/Ringtones", "User", list);
  scanDirectoryForRingtones(home + "/Music", "Music", list);
  scanDirectoryForRingtones("/usr/share/sxmo/music", "Tracker", list);
  return list;
}

std::string loadActiveRingtonePath() {
  std::string cfgPath = getConfigDir() + "/ringtone";
  std::ifstream ifs(cfgPath);
  if (ifs) {
    std::string line;
    if (std::getline(ifs, line)) {
      line = trimStr(line);
      struct stat st {};
      if (!line.empty() && ::stat(line.c_str(), &st) == 0) {
        return line;
      }
    }
  }
  const char* envRing = std::getenv("SXMO_RINGTONE");
  if (envRing && *envRing) return envRing;
  struct stat stDef {};
  if (::stat("/usr/share/sxmo/ringtones/Banana_Chime.wav", &stDef) == 0) {
    return "/usr/share/sxmo/ringtones/Banana_Chime.wav";
  }
  return "/usr/share/sxmo/ring.ogg";
}

bool saveActiveRingtonePath(const std::string& path) {
  std::string cfgDir = getConfigDir();
  ::mkdir(cfgDir.c_str(), 0755);
  std::ofstream ofs(cfgDir + "/ringtone", std::ios::trunc);
  if (!ofs) return false;
  ofs << path << "\n";
  return true;
}

std::string loadActiveNotifSoundPath() {
  std::string cfgDir = getConfigDir();
  {
    std::ifstream ifs(cfgDir + "/notif_sound");
    if (ifs) {
      std::string line;
      if (std::getline(ifs, line)) {
        line = trimStr(line);
        if (line == "NONE" || line == "none") {
          return "NONE";
        }
        struct stat st {};
        if (!line.empty() && ::stat(line.c_str(), &st) == 0) {
          return line;
        }
      }
    }
  }
  {
    std::ifstream ifs(cfgDir + "/ringsettings");
    std::string line;
    while (std::getline(ifs, line)) {
      line = trimStr(line);
      if (line.empty() || line[0] == '#') continue;
      auto eq = line.find('=');
      if (eq == std::string::npos) continue;
      std::string k = trimStr(line.substr(0, eq));
      std::string v = trimStr(line.substr(eq + 1));
      if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') ||
                            (v.front() == '\'' && v.back() == '\''))) {
        v = v.substr(1, v.size() - 2);
      }
      if (k == "SXMO_TEXTSOUND") {
        if (v == "NONE" || v == "none") return "NONE";
        struct stat st {};
        if (!v.empty() && ::stat(v.c_str(), &st) == 0) {
          return v;
        }
      }
    }
  }
  struct stat stDef {};
  if (::stat("/usr/share/sxmo/ringtones/Soft_Bell.wav", &stDef) == 0) {
    return "/usr/share/sxmo/ringtones/Soft_Bell.wav";
  }
  const char* envTxt = std::getenv("SXMO_TEXTSOUND");
  if (envTxt && *envTxt && ::stat(envTxt, &stDef) == 0) {
    return envTxt;
  }
  if (::stat("/usr/share/sxmo/notify.ogg", &stDef) == 0) {
    return "/usr/share/sxmo/notify.ogg";
  }
  return "/usr/share/sxmo/ringtones/Banana_Chime.wav";
}

void saveRingSettings(const RingSettings& s);

bool saveActiveNotifSoundPath(const std::string& path,
                              const RingSettings& curSettings) {
  std::string cfgDir = getConfigDir();
  ::mkdir(cfgDir.c_str(), 0755);
  std::ofstream ofs(cfgDir + "/notif_sound", std::ios::trunc);
  if (!ofs) return false;
  ofs << path << "\n";
  ofs.close();
  saveRingSettings(curSettings);
  return true;
}

RingSettings loadRingSettings() {
  RingSettings s;
  std::string cfgDir = getConfigDir();
  bool noRing = (::access((cfgDir + "/.noring").c_str(), F_OK) == 0);
  bool noVib = (::access((cfgDir + "/.novibrate").c_str(), F_OK) == 0);
  if (!noRing && !noVib) s.ringerMode = 0;
  else if (!noRing && noVib) s.ringerMode = 1;
  else if (noRing && !noVib) s.ringerMode = 2;
  else s.ringerMode = 3;

  std::ifstream ifs(cfgDir + "/ringsettings");
  std::string line;
  while (std::getline(ifs, line)) {
    line = trimStr(line);
    if (line.empty() || line[0] == '#') continue;
    auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trimStr(line.substr(0, eq));
    std::string v = trimStr(line.substr(eq + 1));
    if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') ||
                          (v.front() == '\'' && v.back() == '\''))) {
      v = v.substr(1, v.size() - 2);
    }
    int val = std::atoi(v.c_str());
    if (k == "SXMO_RINGTIME" && val >= 5 && val <= 120) {
      s.ringTimeSec = val;
    } else if (k == "SXMO_RINGNUMBER" && val >= 1 && val <= 100) {
      s.ringLoops = val;
    } else if (k == "SXMO_VIBRATE_STRENGTH" && val >= 1 && val <= 3) {
      s.vibrateStrength = val;
    } else if (k == "SXMO_RINGVOL" && val >= 0 && val <= 100) {
      s.ringVol = (val / 5) * 5;
    }
  }
  return s;
}

void saveRingSettings(const RingSettings& s) {
  std::string cfgDir = getConfigDir();
  ::mkdir(cfgDir.c_str(), 0755);

  std::string noRingPath = cfgDir + "/.noring";
  std::string noVibPath = cfgDir + "/.novibrate";
  if (s.ringerMode == 0) {
    ::unlink(noRingPath.c_str());
    ::unlink(noVibPath.c_str());
  } else if (s.ringerMode == 1) {
    ::unlink(noRingPath.c_str());
    writeIntFile(noVibPath, 1);
  } else if (s.ringerMode == 2) {
    writeIntFile(noRingPath, 1);
    ::unlink(noVibPath.c_str());
  } else {
    writeIntFile(noRingPath, 1);
    writeIntFile(noVibPath, 1);
  }

  std::string notifPath = loadActiveNotifSoundPath();
  std::ofstream ofs(cfgDir + "/ringsettings", std::ios::trunc);
  if (ofs) {
    ofs << "SXMO_RINGTIME=" << s.ringTimeSec << "\n";
    ofs << "SXMO_RINGNUMBER=" << s.ringLoops << "\n";
    ofs << "SXMO_VIBRATE_STRENGTH=" << s.vibrateStrength << "\n";
    ofs << "SXMO_RINGVOL=" << std::clamp(s.ringVol, 0, 100) << "\n";
    ofs << "SXMO_TEXTSOUND=\"" << notifPath << "\"\n";
  }
  runAsyncCmd("sxmo_hook_statusbar.sh audio >/dev/null 2>&1");
}

int runRingtonesApp(int argc, char** argv) {
  gRunning = 1;
  std::setlocale(LC_ALL, "");
  XSetLocaleModifiers("");

  bool isPreload = false;
  bool initNotifTab = false;
  std::string initTarget;
  for (int i = 1; i < argc; ++i) {
    if (!argv[i]) continue;
    if (std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    } else if (std::strcmp(argv[i], "--notif") == 0 ||
               std::strcmp(argv[i], "notif") == 0) {
      initNotifTab = true;
    } else if (argv[i][0] != '-' && initTarget.empty()) {
      initTarget = argv[i];
    }
  }

  std::string daemonPidPath = getPluginDaemonPidPath("ringtones");
  std::string activePidPath = getRuntimeFile("xringtones.pid");

  if (isPluginDaemonAlive("ringtones")) {
    if (!isPreload) {
      if (initNotifTab && !initTarget.empty()) {
        sendPluginCommand("ringtones", "OPEN --notif " + initTarget);
      } else if (initNotifTab) {
        sendPluginCommand("ringtones", "OPEN --notif");
      } else {
        sendPluginCommand(
            "ringtones", initTarget.empty() ? "OPEN" : ("OPEN " + initTarget));
      }
    }
    return 0;
  }

  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("ringtones");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  NeoWindow neo;
  if (!neo.create("xringtones", "XRingtones", "Ringtones",
                  kWinX, kWinY, kWinWidth, kWinHeight)) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(daemonPidPath.c_str());
    return 1;
  }
  Display* dpy = neo.dpy;
  Window win = neo.win;
  Pixmap pix = neo.pix;
  GC gc = neo.gc;
  PluginTheme& pt = neo.theme;
  initPluginI18n(&pt);
  auto& layoutMain = neo.layoutMain;
  auto& layoutSmall = neo.layoutSmall;
  auto& colWhite = pt.colWhite;
  auto& colLight = pt.colLight;
  auto& colMuted = pt.colMuted;
  auto& colYellow = pt.colYellow;
  auto& colGreen = pt.colGreen;
  auto& colBlue = pt.colBlue;

  TabId activeTab = TabId::Ringtones;
  std::vector<RingtoneEntry> tones;
  std::vector<RingtoneEntry> notifTones;
  std::string activePath;
  std::string activeNotifPath;
  RingSettings settings;
  int selIdx = 0;
  int notifSelIdx = 0;
  int settingsRow = 0;
  constexpr int kTotalSettingsRows = 7;
  pid_t previewPid = -1;
  std::string previewPath;

  std::string statusBanner;
  int64_t statusBannerUntilMs = 0;

  bool visible = false;
  int64_t startupIgnoreUntilMs = 0;
  bool initialSoftkeysReleased = true;
  int softkeyPending = 0;
  int64_t softkeyDeadlineMs = 0;

  auto setBanner = [&](const std::string& msg, int durationMs = 2200) {
    statusBanner = msg;
    statusBannerUntilMs = nowMs() + durationMs;
  };

  auto stopPreview = [&]() {
    if (previewPid > 0) {
      ::kill(previewPid, SIGTERM);
      ::waitpid(previewPid, nullptr, WNOHANG);
      previewPid = -1;
      runAsyncCmd("sxmo_audio.sh device apply >/dev/null 2>&1");
    }
    previewPath.clear();
  };

  auto checkPreviewAlive = [&]() {
    if (previewPid > 0) {
      int st = 0;
      pid_t r = ::waitpid(previewPid, &st, WNOHANG);
      if (r == previewPid || (r < 0 && errno == ECHILD)) {
        previewPid = -1;
        previewPath.clear();
        return true;
      }
    }
    return false;
  };

  auto togglePreview = [&](const std::string& path, bool singleShot = false) {
    checkPreviewAlive();
    if (path.empty() || path == "NONE") {
      stopPreview();
      setBanner(_("Notification sound is muted (None)"));
      return;
    }
    if (previewPid > 0 && previewPath == path) {
      stopPreview();
      setBanner(_("Preview stopped"));
      return;
    }
    stopPreview();

    std::string playTarget = path;
    if (isMonotoneFile(path)) {
      playTarget = "/tmp/xringtones_preview.wav";
      if (!synthesizeMonotoneFileToWav(path, playTarget, 1)) {
        setBanner(_("Invalid melody ringtone"));
        return;
      }
    }

    settings = loadRingSettings();
    int rvol = std::clamp(settings.ringVol, 0, 100);
    int rx3 = (rvol <= 0) ? 0 : (52 + (rvol * 32 + 50) / 100);
    int hp = (rvol <= 0) ? 0 : (51 + (rvol * 32 + 50) / 100);
    int ear = (rvol <= 0) ? 0 : (52 + (rvol * 32 + 50) / 100);
    std::string volArg = "--volume=100";
    std::string loopArg = singleShot ? "--loop=no" : "--loop=2";
    bool useSparklerAf = isHapticAudioSpeakerDevice() &&
                         readActiveAudioRoute(getConfigDir()) == "Speaker";
    std::string afOpt =
        useSparklerAf ? (std::string("--af=") + kSparklerSpeakerAf) : "";
    runAsyncCmd("outdev=$(cat /tmp/sxmo_audio_out_device 2>/dev/null); "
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
                "  (sleep 0.25; amixer -c 0 cset \"name='RX3 Digital Volume'\" " +
                std::to_string(rx3) + " >/dev/null 2>&1; "
                "  pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1) & "
                "fi");
    pid_t pid = ::fork();
    if (pid == 0) {
      std::string runtimeDir = "/run/user/" + std::to_string(::getuid());
      const char* xdg = std::getenv("XDG_RUNTIME_DIR");
      struct stat stRuntime {};
      if (!xdg || !*xdg || ::stat(xdg, &stRuntime) != 0) {
        ::setenv("XDG_RUNTIME_DIR", runtimeDir.c_str(), 1);
      }
      int devNull = ::open("/dev/null", O_RDWR);
      if (devNull >= 0) {
        ::dup2(devNull, STDIN_FILENO);
        ::dup2(devNull, STDOUT_FILENO);
        ::dup2(devNull, STDERR_FILENO);
        if (devNull > 2) ::close(devNull);
      }
      if (singleShot) {
        if (!afOpt.empty()) {
          ::execlp("mpv", "mpv", "--no-config", "--no-terminal",
                   "--no-resume-playback", "--quiet", "--vo=null",
                   "--no-video", "--ao=pipewire,pulse,alsa",
                   "--audio-channels=stereo", "--audio-samplerate=48000",
                   "--volume-max=150", volArg.c_str(), afOpt.c_str(),
                   "--end=6", loopArg.c_str(), playTarget.c_str(), nullptr);
        } else {
          ::execlp("mpv", "mpv", "--no-config", "--no-terminal",
                   "--no-resume-playback", "--quiet", "--vo=null",
                   "--no-video", "--ao=pipewire,pulse,alsa",
                   "--audio-channels=stereo", "--audio-samplerate=48000",
                   "--volume-max=150", volArg.c_str(),
                   "--end=6", loopArg.c_str(), playTarget.c_str(), nullptr);
        }
      } else {
        if (!afOpt.empty()) {
          ::execlp("mpv", "mpv", "--no-config", "--no-terminal",
                   "--no-resume-playback", "--quiet", "--vo=null",
                   "--no-video", "--ao=pipewire,pulse,alsa",
                   "--audio-channels=stereo", "--audio-samplerate=48000",
                   "--volume-max=150", volArg.c_str(), afOpt.c_str(),
                   loopArg.c_str(), playTarget.c_str(), nullptr);
        } else {
          ::execlp("mpv", "mpv", "--no-config", "--no-terminal",
                   "--no-resume-playback", "--quiet", "--vo=null",
                   "--no-video", "--ao=pipewire,pulse,alsa",
                   "--audio-channels=stereo", "--audio-samplerate=48000",
                   "--volume-max=150", volArg.c_str(),
                   loopArg.c_str(), playTarget.c_str(), nullptr);
        }
      }
      ::_exit(127);
    } else if (pid > 0) {
      previewPid = pid;
      previewPath = path;
      setBanner(_("Playing preview..."));
    }
  };

  auto rebuildNotifTones = [&]() {
    notifTones.clear();
    RingtoneEntry noneEntry;
    noneEntry.path = "NONE";
    noneEntry.displayName = _("None (Mute Sound)");
    noneEntry.formatTag = "OFF";
    noneEntry.sourceTag = N_("Silent");
    notifTones.push_back(noneEntry);
    for (const auto& t : tones) {
      notifTones.push_back(t);
    }
  };

  auto refreshData = [&]() {
    tones = discoverRingtones();
    rebuildNotifTones();
    activePath = loadActiveRingtonePath();
    activeNotifPath = loadActiveNotifSoundPath();
    settings = loadRingSettings();
    if (selIdx >= static_cast<int>(tones.size())) {
      selIdx = std::max(0, static_cast<int>(tones.size()) - 1);
    }
    if (notifSelIdx >= static_cast<int>(notifTones.size())) {
      notifSelIdx = std::max(0, static_cast<int>(notifTones.size()) - 1);
    }
  };

  auto formatToneShortName = [&](const std::string& path) -> std::string {
    if (path.empty() || path == "NONE") return _("None (Silent)");
    for (const auto& t : tones) {
      if (t.path == path) return t.displayName;
    }
    size_t sl = path.rfind('/');
    return prettifyFilename(sl == std::string::npos ? path : path.substr(sl + 1));
  };

  auto drawPango = [&](PangoLayout* layout, XftColor* color, int x, int y,
                       int h, const std::string& text, int maxW = -1,
                       int align = 0) {
    if (text.empty()) return;
    neo.drawPango(layout, color, x, y, h, text, maxW, align);
  };

  auto drawSoftkeyBar = [&](const std::string& leftLabel,
                            const std::string& midLabel,
                            const std::string& rightLabel) {
    neo.drawSoftbar(leftLabel, midLabel, rightLabel, &colYellow, 24);
  };

  auto render = [&]() {
    if (!visible) return;
    checkPreviewAlive();

    XSetForeground(dpy, gc, pt.spec.bgMain);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kWinHeight);

    // Top 3-tab header (0..26)
    XSetForeground(dpy, gc, pt.spec.bgHeader);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 26);

    const char* tabNames[3] = {_("1:Ringtone"), _("2:Notif/SMS"), _("3:Settings")};
    for (int i = 0; i < 3; ++i) {
      int tx = i * 80;
      bool isAct = (static_cast<int>(activeTab) == i);
      if (isAct) {
        XSetForeground(dpy, gc, pt.spec.selBg);
        XFillRectangle(dpy, pix, gc, tx, 0, 80, 26);
        XSetForeground(dpy, gc, pt.spec.accent);
        XFillRectangle(dpy, pix, gc, tx, 24, 80, 2);
      }
      drawPango(layoutSmall, isAct ? &colWhite : &colMuted, tx + 2, 0, 24,
                tabNames[i], 76, 1);
    }

    if (activeTab == TabId::Ringtones) {
      // Active call ringtone summary banner (y=28..50)
      XSetForeground(dpy, gc, pt.spec.bgAltEven);
      XFillRectangle(dpy, pix, gc, 4, 28, kWinWidth - 8, 22);
      std::string actName = formatToneShortName(activePath);
      char hdrBuf[160];
      std::snprintf(hdrBuf, sizeof(hdrBuf), _("%s Ring: %s"), kIconBell,
                    actName.c_str());
      drawPango(layoutSmall, &colGreen, 8, 28, 22, hdrBuf, kWinWidth - 16);

      // List area (y=52..246, 5 rows of 38px)
      constexpr int kVisibleRows = 5;
      int total = static_cast<int>(tones.size());
      int startIdx = 0;
      if (total > kVisibleRows) {
        startIdx = std::clamp(selIdx - kVisibleRows / 2, 0,
                              total - kVisibleRows);
      }

      for (int i = 0; i < kVisibleRows; ++i) {
        int idx = startIdx + i;
        if (idx >= total) break;
        const auto& e = tones[idx];
        int ry = 54 + i * 38;
        bool isSel = (idx == selIdx);
        bool isActiveRing = (e.path == activePath);
        bool isActiveNotif = (e.path == activeNotifPath);
        bool isPlaying = (previewPid > 0 && previewPath == e.path);

        XSetForeground(dpy, gc, isSel ? pt.spec.selBg
                                      : (i % 2 == 0 ? pt.spec.bgAltEven
                                                    : pt.spec.bgAltOdd));
        XFillRectangle(dpy, pix, gc, 4, ry, kWinWidth - 8, 36);
        if (isActiveRing) {
          XSetForeground(dpy, gc, pt.spec.accent);
          XFillRectangle(dpy, pix, gc, 4, ry, 3, 36);
        } else if (isActiveNotif) {
          XSetForeground(dpy, gc, pt.spec.info);
          XFillRectangle(dpy, pix, gc, 4, ry, 3, 36);
        }

        drawPango(layoutMain, isSel ? &colWhite : &colLight, 10, ry + 1, 19,
                  e.displayName, 148);

        std::string badge;
        XftColor* badgeCol = &colMuted;
        if (isPlaying) {
          badge = _("[PLAYING]");
          badgeCol = &colYellow;
        } else if (isActiveRing && isActiveNotif) {
          badge = _("[RING+SMS]");
          badgeCol = &colGreen;
        } else if (isActiveRing) {
          badge = _("[RING]");
          badgeCol = &colGreen;
        } else if (isActiveNotif) {
          badge = _("[NOTIF]");
          badgeCol = &colBlue;
        }
        if (!badge.empty()) {
          drawPango(layoutSmall, badgeCol, 158, ry + 2, 18, badge, 74, 2);
        }

        char subBuf[160];
        if (e.isMonotone && e.bpm > 0) {
          std::snprintf(subBuf, sizeof(subBuf),
                        _("%s %dbpm | %dn | [*]Play [#]SMS"),
                        e.formatTag.c_str(), e.bpm, e.noteCount);
        } else {
          std::snprintf(subBuf, sizeof(subBuf),
                        _("%s | %s | %s ([*]Play [#]SMS)"),
                        e.formatTag.c_str(),
                        formatFileSize(e.sizeBytes).c_str(),
                        _(e.sourceTag.c_str()));
        }
        drawPango(layoutSmall, isSel ? &colLight : &colMuted, 10, ry + 19, 16,
                  subBuf, kWinWidth - 20);
      }

      bool curPlaying = (!tones.empty() && selIdx >= 0 &&
                         selIdx < static_cast<int>(tones.size()) &&
                         previewPid > 0 &&
                         previewPath == tones[selIdx].path);
      drawSoftkeyBar(curPlaying ? _("Stop") : _("Play [*]"), _("Set Ring"),
                     _("Close"));
    } else if (activeTab == TabId::NotifSound) {
      // Active notification/SMS sound summary banner (y=28..50)
      XSetForeground(dpy, gc, pt.spec.bgAltEven);
      XFillRectangle(dpy, pix, gc, 4, 28, kWinWidth - 8, 22);
      std::string actNotifName = formatToneShortName(activeNotifPath);
      char hdrBuf[160];
      std::snprintf(hdrBuf, sizeof(hdrBuf), _("%s Notif/SMS: %s"), kIconSms,
                    actNotifName.c_str());
      drawPango(layoutSmall, &colBlue, 8, 28, 22, hdrBuf, kWinWidth - 16);

      // List area (y=52..246, 5 rows of 38px)
      constexpr int kVisibleRows = 5;
      int total = static_cast<int>(notifTones.size());
      int startIdx = 0;
      if (total > kVisibleRows) {
        startIdx = std::clamp(notifSelIdx - kVisibleRows / 2, 0,
                              total - kVisibleRows);
      }

      for (int i = 0; i < kVisibleRows; ++i) {
        int idx = startIdx + i;
        if (idx >= total) break;
        const auto& e = notifTones[idx];
        int ry = 54 + i * 38;
        bool isSel = (idx == notifSelIdx);
        bool isActiveNotif = (e.path == activeNotifPath);
        bool isActiveRing = (e.path != "NONE" && e.path == activePath);
        bool isPlaying = (previewPid > 0 && previewPath == e.path);

        XSetForeground(dpy, gc, isSel ? pt.spec.selBg
                                      : (i % 2 == 0 ? pt.spec.bgAltEven
                                                    : pt.spec.bgAltOdd));
        XFillRectangle(dpy, pix, gc, 4, ry, kWinWidth - 8, 36);
        if (isActiveNotif) {
          XSetForeground(dpy, gc, pt.spec.accent);
          XFillRectangle(dpy, pix, gc, 4, ry, 3, 36);
        }

        drawPango(layoutMain, isSel ? &colWhite : &colLight, 10, ry + 1, 19,
                  e.displayName, 148);

        std::string badge;
        XftColor* badgeCol = &colMuted;
        if (isPlaying) {
          badge = _("[PLAYING]");
          badgeCol = &colYellow;
        } else if (isActiveNotif) {
          badge = _("[ACTIVE]");
          badgeCol = &colGreen;
        } else if (isActiveRing) {
          badge = _("[RING]");
          badgeCol = &colBlue;
        }
        if (!badge.empty()) {
          drawPango(layoutSmall, badgeCol, 158, ry + 2, 18, badge, 74, 2);
        }

        std::string sub;
        char subBuf[160];
        if (e.path == "NONE") {
          sub = _("Silent notifications & SMS (vibration only)");
        } else if (e.isMonotone && e.bpm > 0) {
          std::snprintf(subBuf, sizeof(subBuf),
                        _("%s %dbpm | %dn | %s ([*] Play)"),
                        e.formatTag.c_str(), e.bpm, e.noteCount,
                        _(e.sourceTag.c_str()));
          sub = subBuf;
        } else {
          std::snprintf(subBuf, sizeof(subBuf),
                        _("%s | %s | %s  ([*] Preview)"),
                        e.formatTag.c_str(),
                        formatFileSize(e.sizeBytes).c_str(),
                        _(e.sourceTag.c_str()));
          sub = subBuf;
        }
        drawPango(layoutSmall, isSel ? &colLight : &colMuted, 10, ry + 19, 16,
                  sub, kWinWidth - 20);
      }

      bool curPlaying = (!notifTones.empty() && notifSelIdx >= 0 &&
                         notifSelIdx < static_cast<int>(notifTones.size()) &&
                         previewPid > 0 &&
                         previewPath == notifTones[notifSelIdx].path);
      drawSoftkeyBar(curPlaying ? _("Stop") : _("Play [*]"), _("Set Notif"),
                     _("Close"));
    } else {
      // Tab 3: Settings (scrollable 6 visible rows of 35px out of 7)
      const char* modeLabels[4] = {
        _("Ring + Vibrate"),
        _("Ring Only"),
        _("Vibrate Only"),
        _("Silent"),
      };
      const char* vibLabels[3] = {_("1 (Light)"), _("2 (Medium)"), _("3 (Strong)")};
      int vIdx = std::clamp(settings.vibrateStrength, 1, 3) - 1;
      char bVol[32], bDur[32], bLoop[32], bVib[64];
      std::snprintf(bVol, sizeof(bVol), "< %d%% >", settings.ringVol);
      std::snprintf(bDur, sizeof(bDur), _("< %d sec >"), settings.ringTimeSec);
      std::snprintf(bLoop, sizeof(bLoop), _("< %d loops >"), settings.ringLoops);
      std::snprintf(bVib, sizeof(bVib), _("< Level %s >"), vibLabels[vIdx]);
      std::string rows[kTotalSettingsRows][2] = {
        {_("Ringer Mode"),
         "< " + std::string(modeLabels[settings.ringerMode % 4]) + " >"},
        {_("Notif / SMS Sound"),
         "< " + formatToneShortName(activeNotifPath) + " >"},
        {_("Call Ringtone"),
         "< " + formatToneShortName(activePath) + " >"},
        {_("Ring & Alert Volume"), bVol},
        {_("Call Ring Duration"), bDur},
        {_("Call Ring Loop Count"), bLoop},
        {_("Vibrate Strength (OK: Test)"), bVib},
      };

      constexpr int kVisibleSettings = 6;
      int startRow = std::clamp(settingsRow - kVisibleSettings / 2, 0,
                                kTotalSettingsRows - kVisibleSettings);
      for (int i = 0; i < kVisibleSettings; ++i) {
        int rIdx = startRow + i;
        if (rIdx >= kTotalSettingsRows) break;
        int ry = 30 + i * 35;
        bool isSel = (settingsRow == rIdx);
        XSetForeground(dpy, gc, isSel ? pt.spec.selBg : pt.spec.bgAltEven);
        XFillRectangle(dpy, pix, gc, 4, ry, kWinWidth - 8, 33);
        if (isSel) {
          XSetForeground(dpy, gc, pt.spec.accent);
          XDrawRectangle(dpy, pix, gc, 4, ry, kWinWidth - 9, 32);
        }
        drawPango(layoutSmall, isSel ? &colWhite : &colMuted, 10, ry + 1, 15,
                  rows[rIdx][0], kWinWidth - 20);
        drawPango(layoutMain, isSel ? &colYellow : &colBlue, 10, ry + 15, 17,
                  rows[rIdx][1], kWinWidth - 20);
      }
      std::string midLbl = _("Select");
      if (settingsRow == 1 || settingsRow == 2) midLbl = _("Browse");
      else if (settingsRow == 6) midLbl = _("Test Vib");
      drawSoftkeyBar(_("Change"), midLbl, _("Close"));
    }

    if (!statusBanner.empty()) {
      int by = kWinHeight - 46;
      XSetForeground(dpy, gc, pt.spec.bgHeader);
      XFillRectangle(dpy, pix, gc, 6, by, kWinWidth - 12, 20);
      XSetForeground(dpy, gc, pt.spec.accent);
      XDrawRectangle(dpy, pix, gc, 6, by, kWinWidth - 13, 19);
      drawPango(layoutSmall, &colYellow, 10, by, 20, statusBanner,
                kWinWidth - 20, 1);
    }

    XCopyArea(dpy, pix, win, gc, 0, 0, kWinWidth, kWinHeight, 0, 0);
    XFlush(dpy);
  };

  auto showWindow = [&](const std::string& openTarget = "",
                        bool openNotif = false) {
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("ringtones");
    refreshData();
    if (openNotif) {
      activeTab = TabId::NotifSound;
    }
    std::string selectPath = activePath;
    std::string selectNotifPath = activeNotifPath;
    if (!openTarget.empty()) {
      char resolved[4096];
      std::string target = openTarget;
      if (::realpath(openTarget.c_str(), resolved) != nullptr) {
        target = resolved;
      }
      struct stat st {};
      std::string extTag;
      if (::stat(target.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
          isAudioExtension(target, &extTag)) {
        bool found = false;
        for (const auto& t : tones) {
          if (t.path == target) {
            found = true;
            break;
          }
        }
        if (!found) {
          size_t sl = target.rfind('/');
          std::string fname =
              (sl == std::string::npos) ? target : target.substr(sl + 1);
          tones.insert(tones.begin(),
                       makeRingtoneEntry(target, fname, extTag, "File",
                                         st.st_size));
          rebuildNotifTones();
        }
        if (openNotif) {
          selectNotifPath = target;
          activeTab = TabId::NotifSound;
        } else {
          selectPath = target;
          activeTab = TabId::Ringtones;
        }
      }
    }
    for (size_t i = 0; i < tones.size(); ++i) {
      if (tones[i].path == selectPath) {
        selIdx = static_cast<int>(i);
        break;
      }
    }
    for (size_t i = 0; i < notifTones.size(); ++i) {
      if (notifTones[i].path == selectNotifPath) {
        notifSelIdx = static_cast<int>(i);
        break;
      }
    }
    if (!visible) {
      visible = true;
      XMapRaised(dpy, win);
      XSync(dpy, False);
    } else {
      XRaiseWindow(dpy, win);
    }
    grabPluginKeyboard(dpy, win);
    startupIgnoreUntilMs = nowMs() + 180;
    initialSoftkeysReleased = (querySoftkeysDown(dpy) == 0);
    softkeyPending = 0;
    render();
  };

  auto hideWindow = [&]() {
    stopPreview();
    if (!visible) return;
    int xfdLocal = ConnectionNumber(dpy);
    int64_t drainDeadline = nowMs() + 180;
    while (nowMs() < drainDeadline && querySoftkeysDown(dpy) != 0) {
      while (XPending(dpy) > 0) {
        XEvent ev;
        XNextEvent(dpy, &ev);
      }
      struct pollfd pfd {};
      pfd.fd = xfdLocal;
      pfd.events = POLLIN;
      ::poll(&pfd, 1, 10);
    }
    writeSoftkeySuppress(nowMs() + 450);
    XUngrabKeyboard(dpy, CurrentTime);
    visible = false;
    softkeyPending = 0;
    XUnmapWindow(dpy, win);
    ::unlink(activePidPath.c_str());
    XFlush(dpy);
  };

  auto adjustSettingRow = [&](int delta) {
    if (settingsRow == 0) {
      settings.ringerMode = (settings.ringerMode + 4 + delta) % 4;
      saveRingSettings(settings);
      setBanner(_("Ringer mode updated"));
    } else if (settingsRow == 1) {
      if (notifTones.empty()) return;
      int curIdx = 0;
      for (size_t i = 0; i < notifTones.size(); ++i) {
        if (notifTones[i].path == activeNotifPath) {
          curIdx = static_cast<int>(i);
          break;
        }
      }
      curIdx = (curIdx + static_cast<int>(notifTones.size()) + delta) %
               static_cast<int>(notifTones.size());
      notifSelIdx = curIdx;
      activeNotifPath = notifTones[curIdx].path;
      saveActiveNotifSoundPath(activeNotifPath, settings);
      char bBuf[128];
      std::snprintf(bBuf, sizeof(bBuf), _("Notif/SMS: %s"),
                    notifTones[curIdx].displayName.c_str());
      setBanner(bBuf);
    } else if (settingsRow == 2) {
      if (tones.empty()) return;
      int curIdx = 0;
      for (size_t i = 0; i < tones.size(); ++i) {
        if (tones[i].path == activePath) {
          curIdx = static_cast<int>(i);
          break;
        }
      }
      curIdx = (curIdx + static_cast<int>(tones.size()) + delta) %
               static_cast<int>(tones.size());
      selIdx = curIdx;
      activePath = tones[curIdx].path;
      saveActiveRingtonePath(activePath);
      char bBuf[128];
      std::snprintf(bBuf, sizeof(bBuf), _("Ringtone: %s"),
                    tones[curIdx].displayName.c_str());
      setBanner(bBuf);
    } else if (settingsRow == 3) {
      settings.ringVol = std::clamp(settings.ringVol + delta * 5, 0, 100);
      saveRingSettings(settings);
      if (previewPid > 0) {
        int rvol = settings.ringVol;
        int rx3 = (rvol <= 0) ? 0 : (52 + (rvol * 32 + 50) / 100);
        int hp = (rvol <= 0) ? 0 : (51 + (rvol * 32 + 50) / 100);
        runAsyncCmd("outdev=$(cat /tmp/sxmo_audio_out_device 2>/dev/null); "
                    "if [ \"$outdev\" = \"Bluetooth\" ]; then "
                    "  pactl set-sink-volume @DEFAULT_SINK@ " + std::to_string(rvol) + "% >/dev/null 2>&1; "
                    "elif [ \"$outdev\" = \"Headphones\" ]; then "
                    "  amixer -c 0 cset \"name='RX1 Digital Volume'\" " + std::to_string(hp) + " >/dev/null 2>&1; "
                    "  amixer -c 0 cset \"name='RX2 Digital Volume'\" " + std::to_string(hp) + " >/dev/null 2>&1; "
                    "else "
                    "  amixer -c 0 cset \"name='RX3 Digital Volume'\" " + std::to_string(rx3) + " >/dev/null 2>&1; "
                    "  pactl set-sink-volume @DEFAULT_SINK@ 100% >/dev/null 2>&1; "
                    "fi");
      }
      char bBuf[64];
      std::snprintf(bBuf, sizeof(bBuf), _("Ring volume: %d%%"), settings.ringVol);
      setBanner(bBuf);
    } else if (settingsRow == 4) {
      int curIdx = 2;
      for (int i = 0; i < kNumRingTimeSteps; ++i) {
        if (kRingTimeSteps[i] == settings.ringTimeSec) {
          curIdx = i;
          break;
        }
      }
      curIdx = (curIdx + kNumRingTimeSteps + delta) % kNumRingTimeSteps;
      settings.ringTimeSec = kRingTimeSteps[curIdx];
      saveRingSettings(settings);
    } else if (settingsRow == 5) {
      int curIdx = 2;
      for (int i = 0; i < kNumRingLoopSteps; ++i) {
        if (kRingLoopSteps[i] == settings.ringLoops) {
          curIdx = i;
          break;
        }
      }
      curIdx = (curIdx + kNumRingLoopSteps + delta) % kNumRingLoopSteps;
      settings.ringLoops = kRingLoopSteps[curIdx];
      saveRingSettings(settings);
    } else if (settingsRow == 6) {
      settings.vibrateStrength =
          ((settings.vibrateStrength - 1 + 3 + delta) % 3) + 1;
      saveRingSettings(settings);
      runAsyncCmd("SXMO_VIBRATE_FORCE=1 sxmo_vibrate 450 " +
                  std::to_string(settings.vibrateStrength) + " >/dev/null 2>&1");
      char bBuf[64];
      std::snprintf(bBuf, sizeof(bBuf), _("Vibration level: %d"),
                    settings.vibrateStrength);
      setBanner(bBuf);
    }
  };

  if (!isPreload) {
    showWindow(initTarget, initNotifTab);
  }

  int xfd = ConnectionNumber(dpy);
  while (gRunning) {
    while (XPending(dpy) > 0) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (ev.type == Expose && ev.xexpose.count == 0) {
        render();
      } else if (ev.type == VisibilityNotify && visible &&
                 ev.xvisibility.state != VisibilityUnobscured) {
        if (isAnotherPluginActive("ringtones")) {
          hideWindow();
        } else {
          XRaiseWindow(dpy, win);
          grabPluginKeyboard(dpy, win);
          render();
        }
      } else if (ev.type == KeyRelease) {
        if (!initialSoftkeysReleased && querySoftkeysDown(dpy) == 0) {
          initialSoftkeysReleased = true;
        }
      } else if (ev.type == KeyPress && visible) {
        int64_t now = nowMs();
        if (now < startupIgnoreUntilMs) continue;

        KeySym sym = XLookupKeysym(&ev.xkey, 0);
        unsigned int kc = ev.xkey.keycode;

        bool isLSK = (kc == 135 || sym == XK_F1 || sym == XK_Menu ||
                      sym == XF86XK_TaskPane);
        bool isRSK = (kc == 166 || sym == XK_F2 || sym == XF86XK_Back ||
                      sym == XK_Escape ||
                      sym == static_cast<KeySym>(XF86XK_KbdLcdMenu2));

        if (isLSK || isRSK) {
          if (!initialSoftkeysReleased) continue;
          int mask = querySoftkeysDown(dpy);
          if (mask == 3 || (softkeyPending != 0 &&
                            ((isLSK && softkeyPending == 2) ||
                             (isRSK && softkeyPending == 1)))) {
            softkeyPending = 0;
            writeSoftkeySuppress(now + 400);
            hideWindow();
            sendPluginCommand("xdrawer", "TOGGLE");
            continue;
          }
          softkeyPending = isLSK ? 1 : 2;
          softkeyDeadlineMs = now + 90;
          continue;
        }

        if (isPowerKey(sym, kc)) {
          hideWindow();
          openPowerMenuFromPlugin(dpy);
          continue;
        }

        if (sym == XF86XK_HangupPhone || sym == XK_Cancel) {
          hideWindow();
          continue;
        }

        char dch = mapDialKey(sym, kc, ev.xkey.state);
        if (dch == '1') {
          activeTab = TabId::Ringtones;
          render();
          continue;
        } else if (dch == '2') {
          activeTab = TabId::NotifSound;
          render();
          continue;
        } else if (dch == '3') {
          activeTab = TabId::Settings;
          render();
          continue;
        } else if (dch == '*') {
          if (activeTab == TabId::Ringtones && !tones.empty()) {
            togglePreview(tones[selIdx].path, false);
          } else if (activeTab == TabId::NotifSound && !notifTones.empty()) {
            togglePreview(notifTones[notifSelIdx].path, true);
          } else if (activeTab == TabId::Settings && settingsRow == 1) {
            togglePreview(activeNotifPath, true);
          } else if (activeTab == TabId::Settings && settingsRow == 2) {
            togglePreview(activePath, false);
          }
          render();
          continue;
        } else if (dch == '#' && activeTab == TabId::Ringtones &&
                   !tones.empty()) {
          activeNotifPath = tones[selIdx].path;
          saveActiveNotifSoundPath(activeNotifPath, settings);
          for (size_t i = 0; i < notifTones.size(); ++i) {
            if (notifTones[i].path == activeNotifPath) {
              notifSelIdx = static_cast<int>(i);
              break;
            }
          }
          char bBuf[128];
          std::snprintf(bBuf, sizeof(bBuf), _("Notif/SMS set: %s"),
                        tones[selIdx].displayName.c_str());
          setBanner(bBuf);
          render();
          continue;
        }

        if (sym == XK_Left || sym == XK_KP_Left) {
          if (activeTab == TabId::Settings) {
            adjustSettingRow(-1);
          } else {
            int nextTab = (static_cast<int>(activeTab) + 2) % 3;
            activeTab = static_cast<TabId>(nextTab);
          }
          render();
        } else if (sym == XK_Right || sym == XK_KP_Right) {
          if (activeTab == TabId::Settings) {
            adjustSettingRow(1);
          } else {
            int nextTab = (static_cast<int>(activeTab) + 1) % 3;
            activeTab = static_cast<TabId>(nextTab);
          }
          render();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          if (activeTab == TabId::Ringtones && !tones.empty()) {
            selIdx = (selIdx + static_cast<int>(tones.size()) - 1) %
                     static_cast<int>(tones.size());
          } else if (activeTab == TabId::NotifSound && !notifTones.empty()) {
            notifSelIdx =
                (notifSelIdx + static_cast<int>(notifTones.size()) - 1) %
                static_cast<int>(notifTones.size());
          } else if (activeTab == TabId::Settings) {
            settingsRow =
                (settingsRow + kTotalSettingsRows - 1) % kTotalSettingsRows;
          }
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          if (activeTab == TabId::Ringtones && !tones.empty()) {
            selIdx = (selIdx + 1) % static_cast<int>(tones.size());
          } else if (activeTab == TabId::NotifSound && !notifTones.empty()) {
            notifSelIdx =
                (notifSelIdx + 1) % static_cast<int>(notifTones.size());
          } else if (activeTab == TabId::Settings) {
            settingsRow = (settingsRow + 1) % kTotalSettingsRows;
          }
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter) {
          if (activeTab == TabId::Ringtones && !tones.empty()) {
            activePath = tones[selIdx].path;
            saveActiveRingtonePath(activePath);
            char bBuf[128];
            std::snprintf(bBuf, sizeof(bBuf), _("Ringtone set: %s"),
                          tones[selIdx].displayName.c_str());
            setBanner(bBuf);
          } else if (activeTab == TabId::NotifSound && !notifTones.empty()) {
            activeNotifPath = notifTones[notifSelIdx].path;
            saveActiveNotifSoundPath(activeNotifPath, settings);
            char bBuf[128];
            std::snprintf(bBuf, sizeof(bBuf), _("Notif/SMS set: %s"),
                          notifTones[notifSelIdx].displayName.c_str());
            setBanner(bBuf);
          } else if (activeTab == TabId::Settings) {
            if (settingsRow == 1) {
              activeTab = TabId::NotifSound;
            } else if (settingsRow == 2) {
              activeTab = TabId::Ringtones;
            } else if (settingsRow == 6) {
              runAsyncCmd("SXMO_VIBRATE_FORCE=1 sxmo_vibrate 800 " +
                          std::to_string(settings.vibrateStrength) +
                          " >/dev/null 2>&1");
              char bBuf[96];
              std::snprintf(bBuf, sizeof(bBuf),
                            _("Testing vibration (Level %d)..."),
                            settings.vibrateStrength);
              setBanner(bBuf);
            } else {
              adjustSettingRow(1);
            }
          }
          render();
        }
      }
    }

    int timeoutMs = -1;
    int64_t now = nowMs();
    if (visible) {
      if (checkPreviewAlive()) {
        render();
      }
      if (softkeyPending != 0) {
        int64_t rem = softkeyDeadlineMs - now;
        if (rem <= 0) {
          int pend = softkeyPending;
          softkeyPending = 0;
          if (querySoftkeysDown(dpy) == 3) {
            writeSoftkeySuppress(now + 400);
            hideWindow();
            sendPluginCommand("xdrawer", "TOGGLE");
          } else if (pend == 1) {
            if (activeTab == TabId::Ringtones && !tones.empty()) {
              togglePreview(tones[selIdx].path, false);
            } else if (activeTab == TabId::NotifSound && !notifTones.empty()) {
              togglePreview(notifTones[notifSelIdx].path, true);
            } else if (activeTab == TabId::Settings) {
              adjustSettingRow(1);
            }
            render();
          } else if (pend == 2) {
            hideWindow();
          }
        } else {
          timeoutMs = static_cast<int>(rem);
        }
      }
      if (!statusBanner.empty()) {
        int64_t bRem = statusBannerUntilMs - now;
        if (bRem <= 0) {
          statusBanner.clear();
          render();
        } else if (timeoutMs < 0 || bRem < timeoutMs) {
          timeoutMs = static_cast<int>(bRem);
        }
      }
      if (previewPid > 0 && (timeoutMs < 0 || timeoutMs > 400)) {
        timeoutMs = 400;
      }
    }

    struct pollfd pfds[2];
    pfds[0].fd = xfd;
    pfds[0].events = POLLIN;
    pfds[1].fd = fifoFd;
    pfds[1].events = POLLIN;

    int pr = ::poll(pfds, (fifoFd >= 0) ? 2 : 1, timeoutMs);
    if (pr > 0 && fifoFd >= 0 && (pfds[1].revents & POLLIN)) {
      for (const auto& cmd : readFifoLines(fifoFd)) {
        if (cmd == "CLOSE") {
          hideWindow();
        } else if (cmd == "RELOAD_THEME") {
          pt.reload();
          if (visible) render();
        } else if (handlePluginCommonFifoCmd(cmd, &pt)) {
          if (visible) render();
        } else if (cmd == "TOGGLE") {
          if (visible) hideWindow();
          else showWindow();
        } else if (cmd == "OPEN") {
          showWindow();
        } else if (cmd == "OPEN --notif" || cmd == "OPEN notif") {
          showWindow("", true);
        } else if (cmd.rfind("OPEN --notif ", 0) == 0) {
          showWindow(trimStr(cmd.substr(13)), true);
        } else if (cmd.rfind("OPEN notif ", 0) == 0) {
          showWindow(trimStr(cmd.substr(11)), true);
        } else if (cmd.rfind("OPEN ", 0) == 0) {
          showWindow(trimStr(cmd.substr(5)), false);
        }
      }
    }
  }

  hideWindow();
  if (fifoFd >= 0) ::close(fifoFd);
  ::unlink(daemonPidPath.c_str());
  return 0;
}

int pluginInit(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("ringtones", "--preload");
  }
  return 0;
}

void pluginCleanup(void) {}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "ringtones",
  "Bananarchy Ringtones & Ringer Manager (240x320)",
  pluginInit,
  pluginCleanup,
  nullptr,
  nullptr,
  nullptr,
  runRingtonesApp
};
