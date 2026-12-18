// SPDX-License-Identifier: GPL-2.0-only
// ReMEdy - Native C++20 J2ME (MIDP 2.0 / CLDC 1.1 / JSR-184 M3G 3D) Emulator
// Built for Bananarchy Linux (240x320 QVGA non-touch display, 12-key T9 keypad)
// Uses libneoui.so for themeable high-level LCDUI widgets & Gambatte-style UI,
// and Adreno 304 (FD304) EGL/GLESv2 hardware acceleration for JSR-184 M3G 3D.

#include "remedy_lcdui_natives.hpp"

#include <X11/XF86keysym.h>
#include <X11/keysym.h>
#include <malloc.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

#ifndef _EVDEVK
#define _EVDEVK(x) (0x10081000 + (x))
#endif

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace remedy {

enum class EmuUiMode {
  BROWSER,
  RUNNING,
  PAUSED,
  CONTROLS,
  WAITING_KEY
};

enum BindAction {
  ACT_UP = 0,
  ACT_DOWN,
  ACT_LEFT,
  ACT_RIGHT,
  ACT_FIRE,
  ACT_SOFT_L,
  ACT_SOFT_R,
  ACT_PAUSE,
  ACT_COUNT
};

static const char* const kActionNames[ACT_COUNT] = {
    "D-Pad Up",
    "D-Pad Down",
    "D-Pad Left",
    "D-Pad Right",
    "Fire / OK (5)",
    "Left Softkey",
    "Right Softkey",
    "Pause Menu"};

struct RemedyConfig {
  bool hwAccel3D = true;
  int scaleMode = 0;    // 0=Auto, 1=Full Stretch, 2=1:1 (240x320)
  int softbarMode = 0;  // 0=Auto (non-fullscreen Canvas), 1=Always Overlay, 2=Hidden
  int fpsLimit = 30;    // 30 or 60 FPS
  bool audioEnabled = true;
  bool showFps = false;
  KeySym binds[ACT_COUNT] = {
      XK_Up,         // ACT_UP
      XK_Down,       // ACT_DOWN
      XK_Left,       // ACT_LEFT
      XK_Right,      // ACT_RIGHT
      XK_Return,     // ACT_FIRE
      XK_F1,         // ACT_SOFT_L (also Super_L)
      XK_F2,         // ACT_SOFT_R (also BackSpace when not mapped elsewhere)
      XK_Escape      // ACT_PAUSE
  };

  std::string configPath() const {
    return bananarchy::getHomeDirPath() + "/.config/sxmo/remedy.conf";
  }

  void load() {
    std::ifstream f(configPath());
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
      auto eq = line.find('=');
      if (eq == std::string::npos) continue;
      std::string k = line.substr(0, eq);
      std::string v = line.substr(eq + 1);
      int iv = std::atoi(v.c_str());
      if (k == "hwAccel3D") hwAccel3D = (iv != 0);
      else if (k == "scaleMode") scaleMode = std::clamp(iv, 0, 2);
      else if (k == "softbarMode") softbarMode = std::clamp(iv, 0, 2);
      else if (k == "fpsLimit") fpsLimit = (iv == 60) ? 60 : 30;
      else if (k == "audioEnabled") audioEnabled = (iv != 0);
      else if (k == "showFps") showFps = (iv != 0);
      else if (k.rfind("bind_", 0) == 0) {
        int idx = std::atoi(k.substr(5).c_str());
        if (idx >= 0 && idx < ACT_COUNT && iv > 0) {
          binds[idx] = static_cast<KeySym>(iv);
        }
      }
    }
  }

  void save() const {
    std::string p = configPath();
    std::error_code ec;
    fs::create_directories(fs::path(p).parent_path(), ec);
    std::ofstream f(p, std::ios::trunc);
    if (!f) return;
    f << "hwAccel3D=" << (hwAccel3D ? 1 : 0) << "\n";
    f << "scaleMode=" << scaleMode << "\n";
    f << "softbarMode=" << softbarMode << "\n";
    f << "fpsLimit=" << fpsLimit << "\n";
    f << "audioEnabled=" << (audioEnabled ? 1 : 0) << "\n";
    f << "showFps=" << (showFps ? 1 : 0) << "\n";
    for (int i = 0; i < ACT_COUNT; ++i) {
      f << "bind_" << i << "=" << static_cast<unsigned long>(binds[i]) << "\n";
    }
  }
};

struct BrowserEntry {
  std::string label;
  std::string fullPath;
  std::string subInfo;
  bool isDir = false;
};

static std::string keysymLabel(KeySym ks) {
  switch (ks) {
    case XK_Up: return "Up";
    case XK_Down: return "Down";
    case XK_Left: return "Left";
    case XK_Right: return "Right";
    case XK_Return:
    case XK_KP_Enter: return "OK/Enter";
    case XK_BackSpace: return "Back/RSoft";
    case XK_Super_L:
    case XK_F1: return "LSoft";
    case XK_F2: return "RSoft";
    case XK_Escape: return "Call/Esc";
    case XK_asterisk: return "* (Star)";
    case XK_numbersign: return "# (Hash)";
    default: {
      if (ks >= XK_0 && ks <= XK_9) {
        return std::string("Key ") + static_cast<char>('0' + (ks - XK_0));
      }
      const char* s = XKeysymToString(ks);
      return s ? std::string(s) : "Key";
    }
  }
}

static bool hasJarOrJadExt(const std::string& name, std::string* extOut = nullptr) {
  auto dot = name.find_last_of('.');
  if (dot == std::string::npos) return false;
  std::string ext = name.substr(dot);
  for (char& c : ext) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (extOut) *extOut = ext;
  return ext == ".jar" || ext == ".jad";
}

class RemedyEmulator {
 public:
  bananarchy::NeoWindow neoWin;
  RemedyConfig cfg;
  CldcNetMediaRuntime cldcRuntime;
  M3gGlEngine m3g;

  ZipArchive jar;
  MidletSuiteInfo suite;
  RmsManager rms;
  std::unique_ptr<Jvm> vm;
  RuntimeAppContext appCtx;

  EmuUiMode mode = EmuUiMode::BROWSER;
  bool hasLoadedMidlet = false;
  std::string currentJarOrJadPath;
  std::string statusBanner;

  // Browser state
  std::string browserDir;
  std::vector<BrowserEntry> browserEntries;
  int browserSel = 0;
  int browserScroll = 0;

  // Pause & Controls state
  int pauseSel = 0;
  int pauseScroll = 0;
  int controlsSel = 0;
  int controlsScroll = 0;

  // Softkey chord & xdrawer handoff
  bool leftSoftDown = false;
  bool rightSoftDown = false;
  bool chordTriggered = false;
  bool rightSoftLongTriggered = false;
  int pendingSoftkey = 0;  // 1=left, 2=right
  int64_t pendingSoftkeyDeadlineMs = 0;
  int64_t rightSoftPressMs = 0;
  bool grabYielded = false;
  int64_t overlayGraceUntilMs = 0;

  static bool isPidAliveFile(const std::string& path) {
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

  static bool isExternalOverlayActive() {
    if (::access("/tmp/bananarchy_screen_locked", F_OK) == 0 ||
        (::access("/tmp/dwm_plugin_dmenu.active", F_OK) == 0 &&
         isPidAliveFile("/tmp/dwm_plugin_dmenu.pid")) ||
        ::access("/tmp/sxmo_call_ringing", F_OK) == 0 ||
        ::access("/tmp/sxmo_active_call", F_OK) == 0) {
      return true;
    }
    static const char* kOverlayPids[] = {
      "xlocker.pid",
      "xdrawer.pid",
      "xcallscreen.pid",
      "xdialer.pid",
      "xcalllog.pid",
      "xcontacts.pid",
      "xsms.pid",
      "xfiles.pid",
      "xcamera.pid",
      "xthemes.pid",
      "xmodem.pid",
      "xnetworks.pid",
      "xringtones.pid",
      "xwallpapers.pid",
      "xmusic.pid",
      "xsip.pid",
      "xemail.pid",
      "xirc.pid",
      "xtox.pid",
      "xsmallweb.pid",
      "xwebarchy.pid",
      "xgps.pid",
      "xpasscode.pid",
      "xengmenu.pid",
    };
    char uidDir[64];
    std::snprintf(uidDir, sizeof(uidDir), "/run/user/%u",
                  static_cast<unsigned>(::getuid()));
    const char* envRdir = std::getenv("XDG_RUNTIME_DIR");
    for (const char* pf : kOverlayPids) {
      if (envRdir && envRdir[0] &&
          isPidAliveFile(std::string(envRdir) + "/" + pf)) {
        return true;
      }
      if (isPidAliveFile(std::string(uidDir) + "/" + pf)) {
        return true;
      }
      if (isPidAliveFile(std::string("/tmp/") + pf)) {
        return true;
      }
    }
    return false;
  }

  // Minimum 80ms / 2-tick hold for Canvas key presses so polling game loops
  // (e.g. 58ms sleep in Castlevania / Tomb Raider) never miss brisk key taps
  struct ActiveCanvasKey {
    uint32_t dispRef = 0;
    int mask = 0;
    int64_t pressedAtMs = 0;
    uint64_t pressedAtTick = 0;
    bool releaseQueued = false;
  };
  std::unordered_map<int, ActiveCanvasKey> activeCanvasKeys;
  uint64_t midletTickCount = 0;

  // FPS counter
  int frameCounter = 0;
  int currentFps = 0;
  int64_t lastFpsTickMs = 0;

  // XImage for fast 240x320 Canvas blitting
  XImage* canvasXimg = nullptr;
  std::vector<uint32_t> ximgPixels;

  bool init(const std::string& initialPath) {
    cfg.load();
    cldcRuntime.sound.enabled = cfg.audioEnabled;
    cldcRuntime.sound.init();

    // Create full-screen 240x320 X11 window (X=0, Y=0, W=240, H=320)
    if (!neoWin.create("remedy", "ReMEdy", "ReMEdy J2ME",
                       0, 0, 240, 320, true)) {
      std::fprintf(stderr, "remedy: cannot open X11 display\n");
      return false;
    }

    XMapRaised(neoWin.dpy, neoWin.win);
    XSetInputFocus(neoWin.dpy, neoWin.win, RevertToParent, CurrentTime);
    grabKeyboard();

    // Initialize Adreno 304 (FD304) EGL + GLES2 hardware 3D engine
    m3g.init(neoWin.dpy);
    m3g.useHardwareGl = cfg.hwAccel3D && m3g.hwInitialized;

    ximgPixels.assign(240 * 320, 0xFF000000u);
    canvasXimg = XCreateImage(
        neoWin.dpy, neoWin.visual, DefaultDepth(neoWin.dpy, neoWin.screen),
        ZPixmap, 0, reinterpret_cast<char*>(ximgPixels.data()),
        240, 320, 32, 240 * 4);

    browserDir = bananarchy::getHomeDirPath() + "/Games";
    std::error_code ec;
    if (!fs::is_directory(browserDir, ec)) {
      browserDir = bananarchy::getHomeDirPath();
    }
    scanBrowser();

    if (!initialPath.empty()) {
      if (loadMidletSuite(initialPath)) {
        mode = EmuUiMode::RUNNING;
      }
    }
    return true;
  }

  void shutdown() {
    unloadMidletSuite();
    if (canvasXimg) {
      canvasXimg->data = nullptr;
      XDestroyImage(canvasXimg);
      canvasXimg = nullptr;
    }
    m3g.shutdown();
    cldcRuntime.shutdown();
    ungrabKeyboard();
    neoWin.destroy();
  }

  void unloadMidletSuite() {
    cldcRuntime.sound.stopAll();
    activeCanvasKeys.clear();
    if (vm && hasLoadedMidlet && appCtx.midletRef != 0) {
      JObject* mo = vm->getObj(appCtx.midletRef);
      if (mo) {
        auto [dc, dm] =
            vm->resolveMethod(mo->className, "destroyApp", "(Z)V", false);
        if (dm && !dm->code.empty()) {
          JThread dTh;
          vm->invokeManagedSync(
              dTh, dc, dm,
              {JValue::FromRef(appCtx.midletRef), JValue::FromInt(1)},
              1000000);
        }
      }
    }
    vm.reset();
    appCtx = RuntimeAppContext{};
    jar = ZipArchive{};
    hasLoadedMidlet = false;
  }

  void grabKeyboard() {
    if (!neoWin.dpy || neoWin.win == None) return;
    if (isExternalOverlayActive()) {
      ungrabKeyboard();
      return;
    }
    bool grabbed = false;
    for (int i = 0; i < 15; ++i) {
      if (XGrabKeyboard(neoWin.dpy, neoWin.win, True, GrabModeAsync,
                        GrabModeAsync, CurrentTime) == GrabSuccess) {
        grabbed = true;
        break;
      }
      usleep(10000);
    }
    grabYielded = !grabbed;
    XFlush(neoWin.dpy);
  }

  void ungrabKeyboard() {
    if (neoWin.dpy) {
      XUngrabKeyboard(neoWin.dpy, CurrentTime);
      XFlush(neoWin.dpy);
    }
    grabYielded = true;
  }

  void openXdrawerAndRestoreGrab() {
    cldcRuntime.sound.setPaused(true);
    ungrabKeyboard();
    overlayGraceUntilMs = Jvm::NowMs() + 300;
    int ffd = ::open("/tmp/dwm_plugin_xdrawer.fifo",
                     O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (ffd >= 0) {
      (void)::write(ffd, "TOGGLE\n", 7);
      ::close(ffd);
    } else {
      std::system("dwm-plugin xdrawer >/dev/null 2>&1 &");
    }
  }

  void scanBrowser() {
    browserEntries.clear();
    std::string home = bananarchy::getHomeDirPath();
    std::vector<std::string> quickDirs = {
        home + "/Games",
        home + "/Downloads",
        "/media/sdcard/Games", "/media/sdcard",
        home,
        "/usr/share/games/j2me"};

    std::vector<std::string> seenPaths;
    std::vector<std::string> seenQuickStems;
    auto addQuick = [&](const fs::path& p, bool isQuickScan) {
      std::error_code ec;
      std::string absP = fs::weakly_canonical(p, ec).string();
      if (std::find(seenPaths.begin(), seenPaths.end(), absP) != seenPaths.end()) {
        return;
      }
      std::string ext;
      if (!hasJarOrJadExt(p.filename().string(), &ext)) return;
      // When a sibling .jar exists alongside a .jad in the same directory,
      // prefer showing the .jar entry once (loadSuiteFromJarOrJad automatically
      // merges any sibling .jad properties).
      if (ext == ".jad") {
        fs::path sibJar = p;
        sibJar.replace_extension(".jar");
        if (fs::is_regular_file(sibJar, ec)) return;
      }
      std::string stemKey = toLowerStr(stripExtension(p.filename().string()));
      if (isQuickScan) {
        if (std::find(seenQuickStems.begin(), seenQuickStems.end(), stemKey) !=
            seenQuickStems.end()) {
          return;
        }
        seenQuickStems.push_back(stemKey);
      }
      seenPaths.push_back(absP);
      BrowserEntry be;
      be.fullPath = p.string();
      be.label = p.filename().string();
      be.isDir = false;
      std::string title, sub;
      if (peekJarOrJadSummary(be.fullPath, &title, &sub)) {
        be.subInfo = title;
        if (!sub.empty()) be.subInfo += " (" + sub + ")";
      } else {
        be.subInfo = "J2ME MIDlet";
      }
      browserEntries.push_back(be);
    };

    for (const auto& qd : quickDirs) {
      std::error_code ec;
      if (!fs::is_directory(qd, ec)) continue;
      for (const auto& entry : fs::directory_iterator(qd, ec)) {
        if (entry.is_regular_file(ec)) addQuick(entry.path(), true);
      }
    }

    std::sort(browserEntries.begin(), browserEntries.end(),
              [](const BrowserEntry& a, const BrowserEntry& b) {
                return a.label < b.label;
              });

    std::error_code ec;
    fs::path cur(browserDir);
    if (browserDir != "/media/sdcard" && fs::is_directory("/media/sdcard",ec))
      browserEntries.push_back({"[SD]","/media/sdcard","Cartão SD",true});
    if (cur.has_parent_path() && cur.parent_path() != cur) {
      BrowserEntry up;
      up.label = ".. (Parent Directory)";
      up.fullPath = cur.parent_path().string();
      up.subInfo = "Folder";
      up.isDir = true;
      browserEntries.push_back(up);
    }

    std::vector<BrowserEntry> dirs;
    for (const auto& entry : fs::directory_iterator(cur, ec)) {
      std::string name = entry.path().filename().string();
      if (name.empty() || name[0] == '.') continue;
      if (entry.is_directory(ec)) {
        BrowserEntry d;
        d.label = "[" + name + "]";
        d.fullPath = entry.path().string();
        d.subInfo = "Directory";
        d.isDir = true;
        dirs.push_back(d);
      } else if (entry.is_regular_file(ec)) {
        addQuick(entry.path(), false);
      }
    }
    std::sort(dirs.begin(), dirs.end(),
              [](const BrowserEntry& a, const BrowserEntry& b) {
                return a.label < b.label;
              });
    for (const auto& d : dirs) browserEntries.push_back(d);

    if (browserSel >= static_cast<int>(browserEntries.size())) {
      browserSel = std::max(0, static_cast<int>(browserEntries.size()) - 1);
    }
    browserScroll = 0;
  }

  bool loadMidletSuite(const std::string& path) {
    unloadMidletSuite();
    midletTickCount = 0;
    std::string errMsg;
    if (!loadSuiteFromJarOrJad(path, &jar, &suite, &errMsg)) {
      statusBanner = errMsg.empty() ? "Failed to open JAR/JAD" : errMsg;
      return false;
    }

    rms.setSuiteKey(suite.suiteStorageKey());
    vm = std::make_unique<Jvm>(&jar);
    vm->suiteInfo = &suite;
    vm->rms = &rms;

    std::string mainClass;
    if (!suite.midlets.empty()) {
      mainClass = suite.midlets[0].mainClass;
    }
    if (mainClass.empty()) {
      mainClass = vm->discoverMidletClassFromJar();
    }
    if (mainClass.empty()) {
      statusBanner = "No MIDlet main class in JAR";
      return false;
    }

    appCtx = RuntimeAppContext{};
    appCtx.jar = &jar;
    appCtx.suite = &suite;
    appCtx.rms = &rms;
    appCtx.sound = &cldcRuntime.sound;
    appCtx.m3g = &m3g;
    appCtx.neoWin = &neoWin;
    int width = 240, height = 320;
    for (const char* key : {"Nokia-MIDlet-Original-Display-Size", "MIDlet-Screen-Size"}) {
      int w=0,h=0;
      if (sscanf(suite.getProperty(key).c_str(), "%d%*[,xX ]%d", &w, &h)==2 &&
          w>=64 && h>=64 && w<=1024 && h<=1024) {
        width=w; height=h; break;
      }
    }
    appCtx.canvasFb.resize(width,height);
    appCtx.gameCanvasBuffer.resize(width,height);

    cldcRuntime.init(*vm);
    registerLcduiAndM3gNatives(*vm, &appCtx);
    appCtx.sharedGraphicsRef = createGraphicsForSurface(*vm, &appCtx.canvasFb);

    uint32_t midletRef = vm->allocObject(mainClass);
    appCtx.midletRef = midletRef;

    JThread mainTh;
    auto [initCls, initM] =
        vm->resolveMethod(mainClass, "<init>", "()V", false);
    if (initM && !initM->code.empty()) {
      vm->invokeManagedSync(mainTh, initCls, initM,
                            {JValue::FromRef(midletRef)}, 20000000);
    }
    mainTh.pendingExceptionRef = 0;
    mainTh.frames.clear();
    auto [startCls, startM] =
        vm->resolveMethod(mainClass, "startApp", "()V", false);
    if (startM && !startM->code.empty()) {
      vm->invokeManagedSync(mainTh, startCls, startM,
                            {JValue::FromRef(midletRef)}, 50000000);
    }

    currentJarOrJadPath = path;
    hasLoadedMidlet = true;
    appCtx.repaintPending = true;
    statusBanner = "Loaded " + suite.suiteName;
    return true;
  }

  // -------------------------------------------------------------------------
  // MIDlet Frame Tick & Canvas / NeoUI Rendering
  // -------------------------------------------------------------------------
  void tickRunningMidlet() {
    if (!vm || !hasLoadedMidlet) return;

    // 1. Check Alert timeout auto-advancement
    if (appCtx.currentDisplayableRef != 0) {
      JObject* dispObj = vm->getObj(appCtx.currentDisplayableRef);
      if (dispObj &&
          (dispObj->className == "javax/microedition/lcdui/Alert" ||
           vm->isInstanceOf(appCtx.currentDisplayableRef,
                            "javax/microedition/lcdui/Alert"))) {
        LcduiScreenState* st = ensureScreenState(*vm, appCtx.currentDisplayableRef);
        if (st && st->alertTimeoutMs > 0 && st->alertShownAtMs > 0 &&
            Jvm::NowMs() - st->alertShownAtMs >= st->alertTimeoutMs &&
            st->alertNextDisplayableRef != 0) {
          appCtx.currentDisplayableRef = st->alertNextDisplayableRef;
          appCtx.repaintPending = true;
        }
      }
    }

    // 2. Run Display.callSerially runnables
    if (!appCtx.serialRunnables.empty()) {
      auto runnables = std::move(appCtx.serialRunnables);
      appCtx.serialRunnables.clear();
      JThread serTh;
      for (uint32_t rRef : runnables) {
        JObject* ro = vm->getObj(rRef);
        if (!ro) continue;
        auto [rc, rm] = vm->resolveMethod(ro->className, "run", "()V", false);
        if (rm && !rm->code.empty()) {
          vm->invokeManagedSync(serTh, rc, rm, {JValue::FromRef(rRef)});
        }
      }
    }

    // 3. Step timers and background Java threads (game loops, socket/HTTP threads).
    // Use a wall-clock budget (~60% of the frame interval) instead of a fixed
    // instruction count so CPU-heavy loaders (level/asset unpacking in games
    // like Castlevania) run at full interpreter speed, while idle games that
    // sleep in Thread.sleep() / wait() or finish a serviceRepaints() frame
    // return to poll() immediately.
    cldcRuntime.tickTimersAndSerialCallbacks(*vm);
    {
      int64_t frameMs = 1000 / std::max(1, cfg.fpsLimit);
      int64_t budgetMs = std::max<int64_t>(6, (frameMs * 6) / 10);
      int64_t deadline = Jvm::NowMs() + budgetMs;
      int slices = 0;
      appCtx.paintedInStep = false;
      do {
        vm->stepThreads(20000);
        ++slices;
      } while (slices < 64 && !vm->exitRequested && !appCtx.midletDestroyed &&
               !appCtx.paintedInStep && vm->anyThreadReady() &&
               Jvm::NowMs() < deadline);
    }
    midletTickCount++;
    if (midletTickCount % 120 == 0 ||
        vm->usedHeapBytes() > 24 * 1024 * 1024) {
      vm->collectGarbage();
    }

    if (!activeCanvasKeys.empty()) {
      int64_t nowMs = Jvm::NowMs();
      for (auto it = activeCanvasKeys.begin(); it != activeCanvasKeys.end();) {
        if (it->second.releaseQueued &&
            (nowMs - it->second.pressedAtMs >= 80) &&
            (midletTickCount - it->second.pressedAtTick >= 2)) {
          uint32_t dRef = it->second.dispRef;
          int mask = it->second.mask;
          int kc = it->first;
          it = activeCanvasKeys.erase(it);
          if (mask != 0) appCtx.latchedKeyStates &= ~mask;
          sendCanvasKeyEvent(dRef, "keyReleased", kc);
          appCtx.repaintPending = true;
        } else {
          ++it;
        }
      }
    }

    if (appCtx.midletDestroyed || vm->exitRequested) {
      unloadMidletSuite();
      mode = EmuUiMode::BROWSER;
      renderBrowserMenu();
      return;
    }

    // 4. Render active Displayable
    renderActiveDisplayable();
  }

  void renderActiveDisplayable() {
    if (!vm || appCtx.currentDisplayableRef == 0) {
      neoWin.bindAsActiveContext();
      neoui_clear(neoui_color(NEO_COLOR_BG_MAIN));
      neoui_draw_header(neoui_icon("gamepad"), NEO_TEXT_YELLOW,
                        suite.suiteName.c_str(), "MIDP2");
      neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 0, 140, 240, 24,
                               "Starting MIDlet...");
      neoDrawSoftbar(neoWin.dpy, neoWin.pix, neoWin.gc, neoWin.xftDraw,
                     neoWin.theme, 240, 320, 26, "", "", "Menu");
      neoWin.present();
      return;
    }

    uint32_t dispRef = appCtx.currentDisplayableRef;
    if (!isCanvasDisplayable(*vm, dispRef)) {
      renderHighLevelScreenWithNeoUi(appCtx, *vm, dispRef);
      if (appCtx.commandMenuOpen) {
        drawCommandPopupOverlay(dispRef);
      }
      neoWin.present();
      appCtx.repaintPending = false;
      return;
    }

    // Active Displayable is a full-screen 240x320 Canvas / GameCanvas
    JObject* dispObj = vm->getObj(dispRef);
    if (dispObj && appCtx.repaintPending && !appCtx.inPaint) {
      appCtx.inPaint = true;
      appCtx.repaintPending = false;
      JObject* gObj = vm->getObj(appCtx.sharedGraphicsRef);
      if (gObj && gObj->nativeData) {
        auto* gs = static_cast<NativeGraphicsState*>(gObj->nativeData.get());
        gs->resetTarget(&appCtx.canvasFb);
      }
      auto [rc, rm] = vm->resolveMethod(
          dispObj->className, "paint",
          "(Ljavax/microedition/lcdui/Graphics;)V", false);
      if (rm && !rm->code.empty()) {
        JThread paintTh;
        vm->invokeManagedSync(
            paintTh, rc, rm,
            {JValue::FromRef(dispRef),
             JValue::FromRef(appCtx.sharedGraphicsRef)},
            25000000);
      }
      appCtx.inPaint = false;
    }

    // Blit 240x320 ARGB8888 canvasFb to NeoWindow's offscreen Pixmap,
    // automatically scaling sub-QVGA games (128x128, 128x160, 176x208, 176x220)
    int maxX = appCtx.canvasFb.maxDrawnX;
    int maxY = appCtx.canvasFb.maxDrawnY;
    if (appCtx.canvasFb.width!=240 || appCtx.canvasFb.height!=320 || (cfg.scaleMode != 2 && maxX > 0 && maxX < 192 && maxY > 0 && maxY < 236)) {
      int srcW = 240;
      int srcH = 320;
      if (appCtx.canvasFb.width!=240 || appCtx.canvasFb.height!=320) {
        srcW=appCtx.canvasFb.width; srcH=appCtx.canvasFb.height;
      } else if (maxX < 128 && maxY < 128) {
        srcW = 128;
        srcH = 128;
      } else if (maxX < 128 && maxY < 160) {
        srcW = 128;
        srcH = 160;
      } else if (maxX < 176 && maxY < 208) {
        srcW = 176;
        srcH = 208;
      } else if (maxX < 176 && maxY < 220) {
        srcW = 176;
        srcH = 220;
      } else {
        srcW = maxX + 1;
        srcH = maxY + 1;
      }
      int dstW = 240;
      int dstH = 320;
      int dstY0 = (320 - dstH) / 2;
      std::fill(ximgPixels.begin(), ximgPixels.end(), 0xFF000000u);
      const uint32_t* srcPx = appCtx.canvasFb.pixels.data();
      for (int dy = 0; dy < dstH; ++dy) {
        int sy = (dy * srcH) / dstH;
        const uint32_t* sRow = srcPx + sy * appCtx.canvasFb.width;
        uint32_t* dRow = ximgPixels.data() + (dstY0 + dy) * 240;
        for (int dx = 0; dx < dstW; ++dx) {
          int sx = (dx * srcW) / dstW;
          dRow[dx] = sRow[sx];
        }
      }
    } else {
      std::memcpy(ximgPixels.data(), appCtx.canvasFb.pixels.data(),
                  240 * 320 * sizeof(uint32_t));
    }
    XPutImage(neoWin.dpy, neoWin.pix, neoWin.gc, canvasXimg, 0, 0, 0, 0, 240, 320);

    // Optional softkey bar or command popup overlay via NeoUI
    LcduiScreenState* st = ensureScreenState(*vm, dispRef);
    bool showSoftbar =
        (cfg.softbarMode == 1) ||
        (cfg.softbarMode == 0 && st && !st->fullScreen && !st->commands.empty());
    if (showSoftbar && st) {
      std::string leftLbl, centerLbl, rightLbl;
      uint32_t lCmd = 0, rCmd = 0;
      resolveSoftkeyLabels(st, &leftLbl, &centerLbl, &rightLbl, &lCmd, &rCmd);
      neoDrawSoftbar(neoWin.dpy, neoWin.pix, neoWin.gc, neoWin.xftDraw,
                     neoWin.theme, 240, 320, 22, leftLbl, "", rightLbl);
    }

    if (cfg.showFps) {
      char fpsBuf[32];
      std::snprintf(fpsBuf, sizeof(fpsBuf), "%d FPS %s", currentFps,
                    m3g.useHardwareGl ? "GL" : "SW");
      XSetForeground(neoWin.dpy, neoWin.gc, neoWin.theme.spec.bgHeader);
      XFillRectangle(neoWin.dpy, neoWin.pix, neoWin.gc, 166, 2, 72, 16);
      neoWin.drawPango(neoWin.layoutSmall, &neoWin.theme.colYellow, 168, 2, 16,
                       fpsBuf, 68, 1);
    }

    if (appCtx.commandMenuOpen) {
      drawCommandPopupOverlay(dispRef);
    }

    neoWin.present();
  }

  void drawCommandPopupOverlay(uint32_t dispRef) {
    LcduiScreenState* st = ensureScreenState(*vm, dispRef);
    if (!st) return;
    neoWin.bindAsActiveContext();
    std::string itemsPipe;
    std::string iconsPipe;
    for (const auto& c : st->commands) {
      if (!itemsPipe.empty()) {
        itemsPipe += "|";
        iconsPipe += "|";
      }
      itemsPipe += c.label;
      iconsPipe += "\xef\x81\x94";
    }
    if (!itemsPipe.empty()) {
      itemsPipe += "|";
      iconsPipe += "|";
    }
    itemsPipe += "ReMEdy Pause Menu...";
    iconsPipe += neoui_icon("settings");

    neoui_draw_menu_popup(itemsPipe.c_str(), iconsPipe.c_str(),
                          appCtx.commandMenuSel, 6);
    neoDrawSoftbar(neoWin.dpy, neoWin.pix, neoWin.gc, neoWin.xftDraw,
                   neoWin.theme, 240, 320, 26, "", "Select", "Cancel");
  }

  // -------------------------------------------------------------------------
  // Frontend Browser, Pause Menu & Keypad Controls Rendering (NeoUI)
  // -------------------------------------------------------------------------
  void renderBrowserMenu() {
    neoWin.bindAsActiveContext();
    neoui_clear(neoui_color(NEO_COLOR_BG_MAIN));
    neoui_draw_header(neoui_icon("gamepad"), NEO_TEXT_YELLOW, "ReMEdy J2ME",
                      m3g.useHardwareGl ? "FD304 3D" : "MIDP 2.0");

    // Subtitle bar showing selected MIDlet metadata or current directory
    XSetForeground(neoWin.dpy, neoWin.gc, neoWin.theme.spec.bgHeader);
    XFillRectangle(neoWin.dpy, neoWin.pix, neoWin.gc, 0, NEO_HEADER_H, 240, 22);
    std::string infoLine = browserDir;
    if (!browserEntries.empty() && browserSel >= 0 &&
        browserSel < static_cast<int>(browserEntries.size())) {
      const auto& sel = browserEntries[browserSel];
      if (!sel.subInfo.empty()) infoLine = sel.subInfo;
    }
    std::string fitted =
        bananarchy::tailFitPangoText(neoWin.layoutSmall, infoLine, 224);
    neoWin.drawPango(neoWin.layoutSmall, &neoWin.theme.colBlue, 8,
                     NEO_HEADER_H + 2, 18, fitted, 224, 0);

    int listTop = NEO_HEADER_H + 24;
    int page=browserSel/12*12;
    for (int i=0;i<12 && page+i<(int)browserEntries.size();++i) {
      const auto& entry=browserEntries[page+i];
      int x=i%3*80, y=listTop+i/3*55;
      bool selected=page+i==browserSel;
      if(selected) neoui_fill_rect(x+1,y,78,54,neoui_color(NEO_COLOR_SEL_BG));
      neoui_set_clip(x+2,y,76,54);
      neoui_draw_text_centered(NEO_FONT_ICON,entry.isDir?NEO_TEXT_YELLOW:NEO_TEXT_GREEN,
          x,y,80,30,neoui_icon(entry.isDir?"folder":"gamepad"));
      neoui_draw_text_centered(NEO_FONT_SMALL,NEO_TEXT_WHITE,x+2,y+30,76,22,
          (entry.isDir?entry.label:stripExtension(entry.label)).c_str());
      neoui_reset_clip();
    }
    neoui_draw_text_centered(NEO_FONT_SMALL,NEO_TEXT_YELLOW,0,273,240,20,
        statusBanner.empty()?"1 Importar   3 FreeJ2ME":statusBanner.c_str());
    neoDrawSoftbar(neoWin.dpy,neoWin.pix,neoWin.gc,neoWin.xftDraw,
                   neoWin.theme,240,320,26,"Opções","Abrir",hasLoadedMidlet?"Retomar":"Sair");
    neoWin.present();
  }

  std::vector<std::string> buildPauseMenuItems() const {
    std::vector<std::string> items;
    if (hasLoadedMidlet) {
      items.push_back("Resume MIDlet");
      items.push_back("MIDlet Commands...");
    }
    const char* scModes[] = {"< Auto >", "< Full Stretch >", "< 1:1 (240x320) >"};
    items.push_back(std::string("Canvas Scale: ") + scModes[cfg.scaleMode]);
    items.push_back(std::string("3D Engine: ") +
                    (m3g.useHardwareGl ? "< Adreno FD304 GL >" : "< Software 3D >"));
    const char* sbModes[] = {"< Auto >", "< Overlay >", "< Full 240x320 >"};
    items.push_back(std::string("Softkey Bar: ") + sbModes[cfg.softbarMode]);
    items.push_back(std::string("FPS Cap: < ") + std::to_string(cfg.fpsLimit) +
                    " FPS >");
    items.push_back(std::string("FPS Overlay: ") +
                    (cfg.showFps ? "< Shown >" : "< Hidden >"));
    // "Audio" shows the system speaker volume (shared with xdrawer and every
    // other app); Left/Right change it system-wide, OK toggles ReMEdy sound.
    int sysVol = cldcRuntime.sound.volumePct.load();
    std::string volLabel;
    if (!cfg.audioEnabled) {
      volLabel = "< Off >";
    } else if (cldcRuntime.sound.isSystemMuted()) {
      volLabel = "< Speaker muted >";
    } else {
      volLabel = "< " + std::to_string(sysVol) + "% >";
    }
    items.push_back(std::string("Audio (MMAPI): ") + volLabel);
    items.push_back("Keypad Controls...");
    if (hasLoadedMidlet) {
      items.push_back("Restart MIDlet");
      items.push_back("Clear MIDlet RMS Data");
    }
    items.push_back("Load JAR / JAD...");
    items.push_back("Quit ReMEdy");
    return items;
  }

  void renderPauseMenu() {
    neoWin.bindAsActiveContext();
    neoui_clear(neoui_color(NEO_COLOR_BG_MAIN));
    std::string sub = hasLoadedMidlet ? suite.suiteName : "Settings";
    neoui_draw_header(neoui_icon("settings"), NEO_TEXT_YELLOW,
                      "ReMEdy Menu", "MIDP2");

    XSetForeground(neoWin.dpy, neoWin.gc, neoWin.theme.spec.bgHeader);
    XFillRectangle(neoWin.dpy, neoWin.pix, neoWin.gc, 0, NEO_HEADER_H, 240, 22);
    neoWin.drawPango(neoWin.layoutSmall, &neoWin.theme.colBlue, 8,
                     NEO_HEADER_H + 2, 18, sub, 224, 0);

    auto items = buildPauseMenuItems();
    int total = static_cast<int>(items.size());
    int listTop = NEO_HEADER_H + 24;
    int visibleRows = 7;
    int rowH = 33;
    if (pauseSel < pauseScroll) pauseScroll = pauseSel;
    if (pauseSel >= pauseScroll + visibleRows) {
      pauseScroll = pauseSel - visibleRows + 1;
    }

    for (int i = 0; i < visibleRows; ++i) {
      int idx = pauseScroll + i;
      if (idx >= total) break;
      int ry = listTop + i * rowH;
      bool isSel = (idx == pauseSel);
      neoui_draw_list_row(idx, ry, rowH, isSel ? 1 : 0,
                          "\xef\x81\x94",
                          isSel ? NEO_TEXT_YELLOW : NEO_TEXT_BLUE,
                          items[idx].c_str(), "", "");
    }
    if (total > visibleRows) {
      neoui_draw_scrollbar(235, listTop + 2, visibleRows * rowH - 4, total,
                           visibleRows, pauseScroll);
    }

    neoDrawSoftbar(neoWin.dpy, neoWin.pix, neoWin.gc, neoWin.xftDraw,
                   neoWin.theme, 240, 320, 26, "", "Select", "Back");
    neoWin.present();
  }

  void renderControlsMenu() {
    neoWin.bindAsActiveContext();
    neoui_clear(neoui_color(NEO_COLOR_BG_MAIN));
    neoui_draw_header(neoui_icon("keyboard"), NEO_TEXT_YELLOW,
                      "Keypad Controls", "ReMEdy");

    int total = ACT_COUNT + 1;  // + "Reset Default Keys"
    int listTop = NEO_HEADER_H + 6;
    int visibleRows = 7;
    int rowH = 35;
    if (controlsSel < controlsScroll) controlsScroll = controlsSel;
    if (controlsSel >= controlsScroll + visibleRows) {
      controlsScroll = controlsSel - visibleRows + 1;
    }

    for (int i = 0; i < visibleRows; ++i) {
      int idx = controlsScroll + i;
      if (idx >= total) break;
      int ry = listTop + i * rowH;
      bool isSel = (idx == controlsSel);
      if (idx < ACT_COUNT) {
        std::string rhs = (mode == EmuUiMode::WAITING_KEY && isSel)
                              ? "[Press Key...]"
                              : keysymLabel(cfg.binds[idx]);
        neoui_draw_list_row(idx, ry, rowH, isSel ? 1 : 0,
                            neoui_icon("keyboard"),
                            isSel ? NEO_TEXT_YELLOW : NEO_TEXT_BLUE,
                            kActionNames[idx], "", rhs.c_str());
      } else {
        neoui_draw_list_row(idx, ry, rowH, isSel ? 1 : 0,
                            neoui_icon("refresh"), NEO_TEXT_ORANGE,
                            "Reset Default Keys", "", "");
      }
    }
    if (total > visibleRows) {
      neoui_draw_scrollbar(235, listTop + 2, visibleRows * rowH - 4, total,
                           visibleRows, controlsScroll);
    }

    neoDrawSoftbar(neoWin.dpy, neoWin.pix, neoWin.gc, neoWin.xftDraw,
                   neoWin.theme, 240, 320, 26, "",
                   mode == EmuUiMode::WAITING_KEY ? "Press Key" : "Remap",
                   "Back");
    neoWin.present();
  }

  // -------------------------------------------------------------------------
  // Keypad & Input Handling
  // -------------------------------------------------------------------------
  int mapKeysymToMidpKeyCode(KeySym ks, int* gameMaskOut = nullptr) const {
    if (gameMaskOut) *gameMaskOut = 0;
    if (ks == cfg.binds[ACT_UP] || ks == XK_Up) {
      if (gameMaskOut) *gameMaskOut = (1 << 1);  // UP_PRESSED = 2
      return -1;
    }
    if (ks == cfg.binds[ACT_DOWN] || ks == XK_Down) {
      if (gameMaskOut) *gameMaskOut = (1 << 6);  // DOWN_PRESSED = 64
      return -2;
    }
    if (ks == cfg.binds[ACT_LEFT] || ks == XK_Left) {
      if (gameMaskOut) *gameMaskOut = (1 << 2);  // LEFT_PRESSED = 4
      return -3;
    }
    if (ks == cfg.binds[ACT_RIGHT] || ks == XK_Right) {
      if (gameMaskOut) *gameMaskOut = (1 << 5);  // RIGHT_PRESSED = 32
      return -4;
    }
    if (ks == cfg.binds[ACT_FIRE] || ks == XK_Return || ks == XK_KP_Enter) {
      if (gameMaskOut) *gameMaskOut = (1 << 8);  // FIRE_PRESSED = 256
      return -5;
    }
    if (ks == cfg.binds[ACT_SOFT_L] || ks == XK_F1 || ks == XK_Super_L) {
      return -6;
    }
    if (ks == cfg.binds[ACT_SOFT_R] || ks == XK_F2 || ks == XK_BackSpace) {
      return -7;
    }
    switch (ks) {
      case XK_0: return 48;
      case XK_1:
        if (gameMaskOut) *gameMaskOut = (1 << 9);
        return 49;
      case XK_2:
        if (gameMaskOut) *gameMaskOut = (1 << 1);
        return 50;
      case XK_3:
        if (gameMaskOut) *gameMaskOut = (1 << 10);
        return 51;
      case XK_4:
        if (gameMaskOut) *gameMaskOut = (1 << 2);
        return 52;
      case XK_5:
        if (gameMaskOut) *gameMaskOut = (1 << 8);
        return 53;
      case XK_6:
        if (gameMaskOut) *gameMaskOut = (1 << 5);
        return 54;
      case XK_7:
        if (gameMaskOut) *gameMaskOut = (1 << 11);
        return 55;
      case XK_8:
        if (gameMaskOut) *gameMaskOut = (1 << 6);
        return 56;
      case XK_9:
        if (gameMaskOut) *gameMaskOut = (1 << 12);
        return 57;
      case XK_asterisk: return 42;
      case XK_numbersign: return 35;
      default: return 0;
    }
  }

  void handleMidletSoftkey(int softkeyIdx) {
    // softkeyIdx: 1 = Left Softkey, 2 = Right Softkey
    if (!vm || appCtx.currentDisplayableRef == 0) {
      mode = EmuUiMode::PAUSED;
      renderPauseMenu();
      return;
    }
    uint32_t dispRef = appCtx.currentDisplayableRef;
    LcduiScreenState* st = ensureScreenState(*vm, dispRef);
    if (!st) return;

    if (appCtx.commandMenuOpen) {
      if (softkeyIdx == 2) {
        appCtx.commandMenuOpen = false;
        appCtx.repaintPending = true;
      }
      return;
    }

    std::string leftLbl, centerLbl, rightLbl;
    uint32_t leftCmd = 0, rightCmd = 0;
    resolveSoftkeyLabels(st, &leftLbl, &centerLbl, &rightLbl, &leftCmd, &rightCmd);

    if (softkeyIdx == 1) {
      if (st->commands.size() > 1 && leftLbl == "Options") {
        appCtx.commandMenuOpen = true;
        appCtx.commandMenuSel = 0;
        appCtx.repaintPending = true;
        return;
      }
      if (leftCmd != 0) {
        JThread cmdTh;
        invokeCommandOnDisplayable(*vm, cmdTh, dispRef, leftCmd);
        appCtx.repaintPending = true;
        return;
      }
      // Forward -6 to Canvas.keyPressed(-6) if fullScreen Canvas has no commands
      if (isCanvasDisplayable(*vm, dispRef)) {
        pressCanvasKey(dispRef, -6, 0);
        if (!leftSoftDown) releaseCanvasKey(-6);
      }
    } else if (softkeyIdx == 2) {
      if (rightCmd != 0) {
        JThread cmdTh;
        invokeCommandOnDisplayable(*vm, cmdTh, dispRef, rightCmd);
        appCtx.repaintPending = true;
        return;
      }
      // If active Displayable is a Canvas with no LCDUI commands attached,
      // forward Right Softkey (-7) directly to Canvas.keyPressed(-7) so full-screen
      // games (Castlevania, Tomb Raider, AstroBlaster, etc.) receive Right Softkey.
      // Holding Right Softkey >= 500ms or pressing End/Power (Escape) opens Pause Menu.
      if (isCanvasDisplayable(*vm, dispRef) && st->commands.empty()) {
        pressCanvasKey(dispRef, -7, 0);
        if (!rightSoftDown) releaseCanvasKey(-7);
        return;
      }
      mode = EmuUiMode::PAUSED;
      renderPauseMenu();
    }
  }

  void sendCanvasKeyEvent(uint32_t dispRef, const std::string& method, int midpKeyCode) {
    if (!vm || dispRef == 0 || midpKeyCode == 0) return;
    JObject* dispObj = vm->getObj(dispRef);
    if (!dispObj) return;
    auto [rc, rm] = vm->resolveMethod(dispObj->className, method, "(I)V", false);
    if (rm && !rm->code.empty()) {
      JThread keyTh;
      vm->invokeManagedSync(
          keyTh, rc, rm,
          {JValue::FromRef(dispRef), JValue::FromInt(midpKeyCode)},
          5000000);
    }
  }

  void pressCanvasKey(uint32_t dispRef, int kc, int mask) {
    if (!vm || dispRef == 0 || kc == 0) return;
    auto existing = activeCanvasKeys.find(kc);
    if (existing != activeCanvasKeys.end()) {
      if (existing->second.releaseQueued) {
        if (existing->second.mask != 0) {
          appCtx.latchedKeyStates &= ~existing->second.mask;
        }
        sendCanvasKeyEvent(existing->second.dispRef, "keyReleased", kc);
      }
      activeCanvasKeys.erase(existing);
    }
    ActiveCanvasKey ak;
    ak.dispRef = dispRef;
    ak.mask = mask;
    ak.pressedAtMs = Jvm::NowMs();
    ak.pressedAtTick = midletTickCount;
    ak.releaseQueued = false;
    activeCanvasKeys[kc] = ak;
    if (mask != 0) appCtx.latchedKeyStates |= mask;
    sendCanvasKeyEvent(dispRef, "keyPressed", kc);
    appCtx.repaintPending = true;
  }

  void releaseCanvasKey(int kc) {
    auto it = activeCanvasKeys.find(kc);
    if (it == activeCanvasKeys.end()) return;
    int64_t nowMs = Jvm::NowMs();
    if ((nowMs - it->second.pressedAtMs >= 80) &&
        (midletTickCount - it->second.pressedAtTick >= 2)) {
      uint32_t dRef = it->second.dispRef;
      int mask = it->second.mask;
      activeCanvasKeys.erase(it);
      if (mask != 0) appCtx.latchedKeyStates &= ~mask;
      sendCanvasKeyEvent(dRef, "keyReleased", kc);
      appCtx.repaintPending = true;
    } else {
      it->second.releaseQueued = true;
    }
  }

  void handleHighLevelKeyPress(uint32_t dispRef, KeySym ks) {
    JObject* dispObj = vm->getObj(dispRef);
    LcduiScreenState* st = ensureScreenState(*vm, dispRef);
    if (!dispObj || !st) return;

    const std::string& cn = dispObj->className;
    if (cn == "javax/microedition/lcdui/Alert" ||
        vm->isInstanceOf(dispRef, "javax/microedition/lcdui/Alert")) {
      if (ks == XK_Return || ks == XK_KP_Enter || ks == XK_5 ||
          ks == XK_BackSpace || ks == XK_F2) {
        if (st->alertNextDisplayableRef != 0) {
          appCtx.currentDisplayableRef = st->alertNextDisplayableRef;
          appCtx.repaintPending = true;
        }
      } else if (ks == XK_Up) {
        st->scrollOffset = std::max(0, st->scrollOffset - 1);
        appCtx.repaintPending = true;
      } else if (ks == XK_Down) {
        st->scrollOffset++;
        appCtx.repaintPending = true;
      }
      return;
    }

    if (cn == "javax/microedition/lcdui/List" ||
        vm->isInstanceOf(dispRef, "javax/microedition/lcdui/List")) {
      int n = static_cast<int>(st->listItems.size());
      if (n <= 0) return;
      if (ks == XK_Up || ks == XK_2) {
        st->selectedIdx = (st->selectedIdx + n - 1) % n;
        appCtx.repaintPending = true;
      } else if (ks == XK_Down || ks == XK_8) {
        st->selectedIdx = (st->selectedIdx + 1) % n;
        appCtx.repaintPending = true;
      } else if (ks == XK_Return || ks == XK_KP_Enter || ks == XK_5) {
        if (st->choiceType == 2 &&
            static_cast<size_t>(st->selectedIdx) < st->listSelected.size()) {
          st->listSelected[st->selectedIdx] = !st->listSelected[st->selectedIdx];
        }
        // Trigger IMPLICIT list selectCommand (List.SELECT_COMMAND by default)
        // or first OK/SCREEN/ITEM command
        uint32_t cmdToFire = 0;
        if (st->choiceType == 3) {
          cmdToFire = st->selectCommandRef != 0
                          ? st->selectCommandRef
                          : appCtx.listSelectCommandRef;
        }
        if (cmdToFire == 0) {
          for (const auto& c : st->commands) {
            if (c.type == 1 || c.type == 4 || c.type == 8) {
              cmdToFire = c.cmdRef;
              break;
            }
          }
        }
        if (cmdToFire == 0) {
          cmdToFire = appCtx.listSelectCommandRef;
        }
        JThread cmdTh;
        if (cmdToFire != 0) {
          invokeCommandOnDisplayable(*vm, cmdTh, dispRef, cmdToFire);
        }
        appCtx.repaintPending = true;
      }
      return;
    }

    if (cn == "javax/microedition/lcdui/Form" ||
        vm->isInstanceOf(dispRef, "javax/microedition/lcdui/Form")) {
      int n = static_cast<int>(st->formItemRefs.size());
      if (n <= 0) return;
      auto syncFocusedTextField = [&](int idx) {
        if (idx >= 0 && idx < n) {
          JObject* io = vm->getObj(st->formItemRefs[idx]);
          LcduiItemState* is = ensureItemState(*vm, st->formItemRefs[idx]);
          if (io && is && io->className == "javax/microedition/lcdui/TextField") {
            neoui_input_commit_tap();
            is->text = neoui_input_get_text();
          }
        }
      };
      auto loadFocusedTextField = [&](int idx) {
        if (idx >= 0 && idx < n) {
          JObject* io = vm->getObj(st->formItemRefs[idx]);
          LcduiItemState* is = ensureItemState(*vm, st->formItemRefs[idx]);
          if (io && is && io->className == "javax/microedition/lcdui/TextField") {
            neoui_input_reset(is->text.c_str());
          }
        }
      };

      if (ks == XK_Up) {
        syncFocusedTextField(st->selectedIdx);
        st->selectedIdx = (st->selectedIdx + n - 1) % n;
        loadFocusedTextField(st->selectedIdx);
        appCtx.repaintPending = true;
        return;
      }
      if (ks == XK_Down) {
        syncFocusedTextField(st->selectedIdx);
        st->selectedIdx = (st->selectedIdx + 1) % n;
        loadFocusedTextField(st->selectedIdx);
        appCtx.repaintPending = true;
        return;
      }

      uint32_t itemRef = st->formItemRefs[st->selectedIdx];
      JObject* io = vm->getObj(itemRef);
      LcduiItemState* is = ensureItemState(*vm, itemRef);
      if (!io || !is) return;

      if (io->className == "javax/microedition/lcdui/ChoiceGroup" &&
          !is->choices.empty()) {
        int cnCount = static_cast<int>(is->choices.size());
        if (ks == XK_Left) {
          is->selectedIdx = (is->selectedIdx + cnCount - 1) % cnCount;
          appCtx.repaintPending = true;
        } else if (ks == XK_Right || ks == XK_Return || ks == XK_KP_Enter) {
          is->selectedIdx = (is->selectedIdx + 1) % cnCount;
          appCtx.repaintPending = true;
        }
      } else if (io->className == "javax/microedition/lcdui/Gauge") {
        int step = std::max(1, is->maxValue / 10);
        if (ks == XK_Left) {
          is->value = std::max(0, is->value - step);
          appCtx.repaintPending = true;
        } else if (ks == XK_Right) {
          is->value = std::min(is->maxValue, is->value + step);
          appCtx.repaintPending = true;
        }
      } else if (io->className == "javax/microedition/lcdui/TextField") {
        if (ks == XK_BackSpace) {
          neoui_input_backspace();
          is->text = neoui_input_get_text();
          appCtx.repaintPending = true;
        } else if (ks == XK_asterisk) {
          neoui_input_cycle_mode();
          appCtx.repaintPending = true;
        } else if (ks == XK_numbersign) {
          neoui_input_feed_key(NEO_KEY_HASH);
          is->text = neoui_input_get_text();
          appCtx.repaintPending = true;
        } else if (ks >= XK_0 && ks <= XK_9) {
          neoui_input_feed_key(NEO_KEY_0 + static_cast<int>(ks - XK_0));
          is->text = neoui_input_get_text();
          appCtx.repaintPending = true;
        }
      }
      return;
    }

    if (cn == "javax/microedition/lcdui/TextBox" ||
        vm->isInstanceOf(dispRef, "javax/microedition/lcdui/TextBox")) {
      if (ks == XK_BackSpace) {
        neoui_input_backspace();
        st->textContent = neoui_input_get_text();
        appCtx.repaintPending = true;
      } else if (ks == XK_asterisk) {
        neoui_input_cycle_mode();
        appCtx.repaintPending = true;
      } else if (ks == XK_numbersign) {
        neoui_input_feed_key(NEO_KEY_HASH);
        st->textContent = neoui_input_get_text();
        appCtx.repaintPending = true;
      } else if (ks >= XK_0 && ks <= XK_9) {
        neoui_input_feed_key(NEO_KEY_0 + static_cast<int>(ks - XK_0));
        st->textContent = neoui_input_get_text();
        appCtx.repaintPending = true;
      }
    }
  }

  bool handleKeyPress(KeySym ks, unsigned int keycode = 0) {
    if (ks==XK_F11) return false;
    if (ks==XK_F10) ks=XK_BackSpace;
    // Normalize Nokia 8110 4G hardware softkeys, Call key, & End/Power key
    if (keycode == 135 || ks == XK_Menu || ks == XF86XK_KbdLcdMenu1 ||
        ks == _EVDEVK(0x246)) {
      ks = XK_F1;
    } else if (keycode == 166 || ks == XF86XK_Back || ks == XF86XK_KbdLcdMenu2 ||
               ks == _EVDEVK(0x247)) {
      ks = XK_F2;
    } else if (keycode == 169 || ks == XF86XK_Phone ||
               ks == XF86XK_PickupPhone || ks == _EVDEVK(0x0e7)) {
      ks = XK_Escape;
    } else if (keycode == 124 || ks == XF86XK_PowerOff) {
      cldcRuntime.sound.setPaused(true);
      ungrabKeyboard();
      overlayGraceUntilMs = Jvm::NowMs() + 300;
      int ffd = ::open("/tmp/dwm_plugin_dmenu.fifo",
                       O_WRONLY | O_NONBLOCK | O_CLOEXEC);
      if (ffd >= 0) {
        (void)::write(ffd, "OPEN power\n", 11);
        ::close(ffd);
      } else {
        std::system("dmenu power >/dev/null 2>&1 &");
      }
      return true;
    }

    if (ks == XF86XK_AudioLowerVolume || ks == XF86XK_AudioRaiseVolume) {
      int step = (ks == XF86XK_AudioRaiseVolume) ? 5 : -5;
      int cur = cldcRuntime.sound.volumePct.load();
      int newVol = std::clamp(((cur + step) / 5) * 5, 0, 100);
      cldcRuntime.sound.setSystemVolume(newVol);
      if (mode == EmuUiMode::PAUSED) renderPauseMenu();
      return true;
    }

    // Softkey chord detection (both softkeys pressed within 45 ms -> xdrawer)
    bool isLeftSoft = (ks == XK_F1 || ks == XK_Super_L);
    bool isRightSoft = (ks == XK_F2 || (ks == XK_BackSpace && mode != EmuUiMode::RUNNING));
    if (mode == EmuUiMode::RUNNING && ks == XK_BackSpace) {
      // In RUNNING mode, BackSpace is Right Softkey unless we are typing in TextBox/TextField
      uint32_t dRef = appCtx.currentDisplayableRef;
      bool typing = false;
      if (vm && dRef != 0 && !isCanvasDisplayable(*vm, dRef)) {
        JObject* o = vm->getObj(dRef);
        if (o && o->className == "javax/microedition/lcdui/TextBox") {
          typing = true;
        } else if (o && o->className == "javax/microedition/lcdui/Form") {
          LcduiScreenState* st = ensureScreenState(*vm, dRef);
          if (st && st->selectedIdx >= 0 &&
              static_cast<size_t>(st->selectedIdx) < st->formItemRefs.size()) {
            JObject* io = vm->getObj(st->formItemRefs[st->selectedIdx]);
            if (io && io->className == "javax/microedition/lcdui/TextField") {
              typing = true;
            }
          }
        }
      }
      if (!typing) isRightSoft = true;
    }

    if (isLeftSoft) leftSoftDown = true;
    if (isRightSoft) {
      rightSoftDown = true;
      rightSoftPressMs = Jvm::NowMs();
      rightSoftLongTriggered = false;
    }
    if (leftSoftDown && rightSoftDown) {
      chordTriggered = true;
      pendingSoftkey = 0;
      leftSoftDown = false;
      rightSoftDown = false;
      openXdrawerAndRestoreGrab();
      return true;
    }
    if (isLeftSoft || isRightSoft) {
      pendingSoftkey = isLeftSoft ? 1 : 2;
      pendingSoftkeyDeadlineMs = Jvm::NowMs() + 45;
      return true;
    }

    return dispatchNonChordKey(ks);
  }

  void handleKeyRelease(KeySym ks, unsigned int keycode = 0) {
    if (keycode == 135 || ks == XK_Menu || ks == XF86XK_KbdLcdMenu1 ||
        ks == _EVDEVK(0x246)) {
      ks = XK_F1;
    } else if (keycode == 166 || ks == XF86XK_Back || ks == XF86XK_KbdLcdMenu2 ||
               ks == _EVDEVK(0x247)) {
      ks = XK_F2;
    }
    bool wasLeftSoft = (ks == XK_F1 || ks == XK_Super_L);
    bool wasRightSoft = (ks == XK_F2 || ks == XK_BackSpace);
    if (wasLeftSoft) leftSoftDown = false;
    if (wasRightSoft) rightSoftDown = false;
    if (!leftSoftDown && !rightSoftDown) chordTriggered = false;

    if (mode == EmuUiMode::RUNNING && vm && appCtx.currentDisplayableRef != 0 &&
        isCanvasDisplayable(*vm, appCtx.currentDisplayableRef)) {
      if (wasLeftSoft) {
        releaseCanvasKey(-6);
        return;
      }
      if (wasRightSoft) {
        releaseCanvasKey(-7);
        return;
      }
      int mask = 0;
      int kc = mapKeysymToMidpKeyCode(ks, &mask);
      if (kc != 0 && !appCtx.commandMenuOpen) {
        releaseCanvasKey(kc);
      }
    }
  }

  bool dispatchSoftkeyAction(int softIdx) {
    if (mode == EmuUiMode::BROWSER) {
      if (softIdx == 1) {
        pauseSel = 0;
        pauseScroll = 0;
        mode = EmuUiMode::PAUSED;
        renderPauseMenu();
      } else if (softIdx == 2) {
        if (hasLoadedMidlet) {
          mode = EmuUiMode::RUNNING;
          appCtx.repaintPending = true;
        } else {
          return false;
        }
      }
      return true;
    }
    if (mode == EmuUiMode::PAUSED) {
      if (softIdx == 1 || softIdx == 2) {
        mode = hasLoadedMidlet ? EmuUiMode::RUNNING : EmuUiMode::BROWSER;
        if (mode == EmuUiMode::BROWSER) renderBrowserMenu();
        appCtx.repaintPending = true;
      }
      return true;
    }
    if (mode == EmuUiMode::CONTROLS || mode == EmuUiMode::WAITING_KEY) {
      if (softIdx == 2) {
        mode = EmuUiMode::PAUSED;
        renderPauseMenu();
      }
      return true;
    }
    if (mode == EmuUiMode::RUNNING) {
      handleMidletSoftkey(softIdx);
    }
    return true;
  }

  bool dispatchNonChordKey(KeySym ks) {
    if (mode == EmuUiMode::WAITING_KEY) {
      if (controlsSel >= 0 && controlsSel < ACT_COUNT) {
        cfg.binds[controlsSel] = ks;
        cfg.save();
      }
      mode = EmuUiMode::CONTROLS;
      renderControlsMenu();
      return true;
    }

    if (mode == EmuUiMode::CONTROLS) {
      int total = ACT_COUNT + 1;
      if (ks == XK_Up || ks == XK_2) {
        controlsSel = (controlsSel + total - 1) % total;
      } else if (ks == XK_Down || ks == XK_8) {
        controlsSel = (controlsSel + 1) % total;
      } else if (ks == XK_Return || ks == XK_KP_Enter || ks == XK_5) {
        if (controlsSel < ACT_COUNT) {
          mode = EmuUiMode::WAITING_KEY;
        } else {
          RemedyConfig def;
          std::memcpy(cfg.binds, def.binds, sizeof(cfg.binds));
          cfg.save();
        }
      } else if (ks == XK_Escape) {
        mode = EmuUiMode::PAUSED;
        renderPauseMenu();
        return true;
      }
      renderControlsMenu();
      return true;
    }

    if (mode == EmuUiMode::PAUSED) {
      auto items = buildPauseMenuItems();
      int total = static_cast<int>(items.size());
      if (ks == XK_Up || ks == XK_2) {
        pauseSel = (pauseSel + total - 1) % total;
        renderPauseMenu();
        return true;
      }
      if (ks == XK_Down || ks == XK_8) {
        pauseSel = (pauseSel + 1) % total;
        renderPauseMenu();
        return true;
      }
      if (ks == XK_Escape) {
        mode = hasLoadedMidlet ? EmuUiMode::RUNNING : EmuUiMode::BROWSER;
        if (mode == EmuUiMode::BROWSER) renderBrowserMenu();
        appCtx.repaintPending = true;
        return true;
      }
      if (ks == XK_Left || ks == XK_Right || ks == XK_Return ||
          ks == XK_KP_Enter || ks == XK_5) {
        const std::string& choice = items[pauseSel];
        if (choice == "Resume MIDlet") {
          mode = EmuUiMode::RUNNING;
          appCtx.repaintPending = true;
          return true;
        }
        if (choice == "MIDlet Commands...") {
          mode = EmuUiMode::RUNNING;
          appCtx.commandMenuOpen = true;
          appCtx.commandMenuSel = 0;
          appCtx.repaintPending = true;
          return true;
        }
        if (choice.rfind("Canvas Scale:", 0) == 0) {
          int dir = (ks == XK_Left) ? 2 : 1;
          cfg.scaleMode = (cfg.scaleMode + dir) % 3;
          cfg.save();
        } else if (choice.rfind("3D Engine:", 0) == 0) {
          cfg.hwAccel3D = !cfg.hwAccel3D;
          m3g.useHardwareGl = cfg.hwAccel3D && m3g.hwInitialized;
          cfg.save();
        } else if (choice.rfind("Softkey Bar:", 0) == 0) {
          int dir = (ks == XK_Left) ? 2 : 1;
          cfg.softbarMode = (cfg.softbarMode + dir) % 3;
          cfg.save();
        } else if (choice.rfind("FPS Cap:", 0) == 0) {
          cfg.fpsLimit = (cfg.fpsLimit == 30) ? 60 : 30;
          cfg.save();
        } else if (choice.rfind("FPS Overlay:", 0) == 0) {
          cfg.showFps = !cfg.showFps;
          cfg.save();
        } else if (choice.rfind("Audio (MMAPI):", 0) == 0) {
          if (ks == XK_Left || ks == XK_Right) {
            int cur = cldcRuntime.sound.volumePct.load();
            int step = (ks == XK_Left) ? -5 : 5;
            cldcRuntime.sound.setSystemVolume(
                std::clamp(((cur + step) / 5) * 5, 0, 100));
          } else {
            cfg.audioEnabled = !cfg.audioEnabled;
            cldcRuntime.sound.enabled = cfg.audioEnabled;
            cfg.save();
          }
        } else if (choice == "Keypad Controls...") {
          controlsSel = 0;
          controlsScroll = 0;
          mode = EmuUiMode::CONTROLS;
          renderControlsMenu();
          return true;
        } else if (choice == "Restart MIDlet") {
          if (!currentJarOrJadPath.empty() &&
              loadMidletSuite(currentJarOrJadPath)) {
            mode = EmuUiMode::RUNNING;
            return true;
          }
        } else if (choice == "Clear MIDlet RMS Data") {
          rms.clearAllSuiteStores();
          mode = EmuUiMode::RUNNING;
          appCtx.repaintPending = true;
          return true;
        } else if (choice == "Load JAR / JAD...") {
          scanBrowser();
          mode = EmuUiMode::BROWSER;
          renderBrowserMenu();
          return true;
        } else if (choice == "Quit ReMEdy") {
          return false;
        }
        renderPauseMenu();
      }
      return true;
    }

    if (mode == EmuUiMode::BROWSER) {
      int total = static_cast<int>(browserEntries.size());
      statusBanner.clear();
      if (total && (ks==XK_1 || ks==XK_3) && !browserEntries[browserSel].isDir) {
        ZipArchive archive;
        decltype(suite) info;
        std::string err;
        if (!loadSuiteFromJarOrJad(browserEntries[browserSel].fullPath,&archive,&info,&err)) {
          statusBanner=err;
        } else if (ks==XK_3) {
          std::string path=fs::absolute(info.jarPath).string();
          std::string home=bananarchy::getHomeDirPath();
          if (chdir(home.c_str())==0) {
            execl("/usr/lib/jvm/java-1.8-openjdk/bin/java","java","-Xmx80m","-jar",
                  "/usr/share/freej2me/freej2me.jar",path.c_str(),"240","320",(char*)nullptr);
          }
          statusBanner="FreeJ2ME indisponível";
        } else {
          std::error_code ec;
          fs::path dest=fs::path(bananarchy::getHomeDirPath())/"Games";
          fs::create_directories(dest,ec);
          auto target=dest/fs::path(info.jarPath).filename();
          bool ok=!ec && fs::copy_file(info.jarPath,target,fs::copy_options::none,ec);
          if (ok && !info.jadPath.empty()) {
            target.replace_extension(".jad");
            ok=fs::copy_file(info.jadPath,target,fs::copy_options::none,ec);
          }
          statusBanner=ok?"Importado":"Confira espaço ou duplicata";
          scanBrowser();
        }
        renderBrowserMenu();
      } else if (total && (ks==XK_Up || ks==XK_Down || ks==XK_Right || ks==XK_Left ||
                           ks==XK_2 || ks==XK_8 || ks==XK_4 || ks==XK_6)) {
        int delta=(ks==XK_Up||ks==XK_2)?-3:(ks==XK_Down||ks==XK_8)?3:
                  (ks==XK_Left||ks==XK_4)?-1:1;
        browserSel=(browserSel+delta+3*total)%total;
        renderBrowserMenu();
      } else if (ks == XK_Return || ks == XK_KP_Enter || ks == XK_5) {
        if (total > 0 && browserSel >= 0 && browserSel < total) {
          const auto en = browserEntries[browserSel];
          if (en.isDir) {
            browserDir = en.fullPath;
            browserSel = 0;
            scanBrowser();
            renderBrowserMenu();
          } else if (loadMidletSuite(en.fullPath)) {
            mode = EmuUiMode::RUNNING;
          } else {
            renderBrowserMenu();
          }
        }
      } else if (ks == XK_Escape) {
        pauseSel = 0;
        pauseScroll = 0;
        mode = EmuUiMode::PAUSED;
        renderPauseMenu();
      }
      return true;
    }

    // RUNNING Mode
    if (ks == cfg.binds[ACT_PAUSE] || ks == XK_Escape) {
      mode = EmuUiMode::PAUSED;
      pauseSel = 0;
      pauseScroll = 0;
      renderPauseMenu();
      return true;
    }

    if (!vm || appCtx.currentDisplayableRef == 0) return true;
    uint32_t dispRef = appCtx.currentDisplayableRef;

    if (appCtx.commandMenuOpen) {
      LcduiScreenState* st = ensureScreenState(*vm, dispRef);
      int totalCmds = st ? (static_cast<int>(st->commands.size()) + 1) : 1;
      if (ks == XK_Up || ks == XK_2) {
        appCtx.commandMenuSel = (appCtx.commandMenuSel + totalCmds - 1) % totalCmds;
        appCtx.repaintPending = true;
      } else if (ks == XK_Down || ks == XK_8) {
        appCtx.commandMenuSel = (appCtx.commandMenuSel + 1) % totalCmds;
        appCtx.repaintPending = true;
      } else if (ks == XK_Return || ks == XK_KP_Enter || ks == XK_5) {
        appCtx.commandMenuOpen = false;
        if (st && appCtx.commandMenuSel >= 0 &&
            static_cast<size_t>(appCtx.commandMenuSel) < st->commands.size()) {
          uint32_t cRef = st->commands[appCtx.commandMenuSel].cmdRef;
          JThread cmdTh;
          invokeCommandOnDisplayable(*vm, cmdTh, dispRef, cRef);
        } else {
          mode = EmuUiMode::PAUSED;
          pauseSel = 0;
          pauseScroll = 0;
          renderPauseMenu();
          return true;
        }
        appCtx.repaintPending = true;
      }
      return true;
    }

    if (!isCanvasDisplayable(*vm, dispRef)) {
      handleHighLevelKeyPress(dispRef, ks);
      return true;
    }

    int mask = 0;
    int kc = mapKeysymToMidpKeyCode(ks, &mask);
    if (kc != 0) {
      pressCanvasKey(dispRef, kc, mask);
    }
    return true;
  }

  void runLoop() {
    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    int currentTimerFps = 0;
    auto updateTimer = [&](int fps) {
      if (tfd < 0 || fps == currentTimerFps) return;
      currentTimerFps = fps;
      itimerspec its{};
      long ns = 1000000000L / std::max(1, fps);
      its.it_interval.tv_nsec = ns;
      its.it_value.tv_nsec = ns;
      timerfd_settime(tfd, 0, &its, nullptr);
    };
    updateTimer(cfg.fpsLimit);

    lastFpsTickMs = Jvm::NowMs();
    if (mode == EmuUiMode::BROWSER) renderBrowserMenu();

    bool running = true;
    while (running) {
      updateTimer(cfg.fpsLimit);
      bool overlayNow =
          isExternalOverlayActive() || (Jvm::NowMs() < overlayGraceUntilMs);
      if (overlayNow) {
        if (!grabYielded) {
          ungrabKeyboard();
        }
        leftSoftDown = false;
        rightSoftDown = false;
        pendingSoftkey = 0;
        cldcRuntime.sound.setPaused(true);
      } else if (grabYielded) {
        XRaiseWindow(neoWin.dpy, neoWin.win);
        XSetInputFocus(neoWin.dpy, neoWin.win, RevertToParent, CurrentTime);
        grabKeyboard();
        cldcRuntime.sound.refreshSystemVolume(true);
        cldcRuntime.sound.setPaused(mode != EmuUiMode::RUNNING);
        neoWin.checkReloadTheme();
        appCtx.repaintPending = true;
        if (mode == EmuUiMode::BROWSER) renderBrowserMenu();
        else if (mode == EmuUiMode::PAUSED) renderPauseMenu();
        else if (mode == EmuUiMode::CONTROLS || mode == EmuUiMode::WAITING_KEY) {
          renderControlsMenu();
        }
      } else {
        cldcRuntime.sound.setPaused(mode != EmuUiMode::RUNNING);
      }
      while (XPending(neoWin.dpy) > 0) {
        XEvent ev;
        XNextEvent(neoWin.dpy, &ev);
        if (ev.type == Expose && ev.xexpose.count == 0) {
          appCtx.repaintPending = true;
          if (mode == EmuUiMode::BROWSER) renderBrowserMenu();
          else if (mode == EmuUiMode::PAUSED) renderPauseMenu();
          else if (mode == EmuUiMode::CONTROLS || mode == EmuUiMode::WAITING_KEY) {
            renderControlsMenu();
          }
        } else if (ev.type == VisibilityNotify) {
          if (isExternalOverlayActive() || (Jvm::NowMs() < overlayGraceUntilMs)) {
            ungrabKeyboard();
            cldcRuntime.sound.setPaused(true);
          } else if (ev.xvisibility.state != VisibilityUnobscured) {
            XRaiseWindow(neoWin.dpy, neoWin.win);
            XFlush(neoWin.dpy);
          }
        } else if (ev.type == FocusOut) {
          if (isExternalOverlayActive() || (Jvm::NowMs() < overlayGraceUntilMs)) {
            ungrabKeyboard();
            cldcRuntime.sound.setPaused(true);
          }
        } else if (ev.type == KeyPress) {
          if (isExternalOverlayActive() || (Jvm::NowMs() < overlayGraceUntilMs)) {
            ungrabKeyboard();
            cldcRuntime.sound.setPaused(true);
            continue;
          }
          KeySym ks = XLookupKeysym(&ev.xkey, 0);
          if (!handleKeyPress(ks, ev.xkey.keycode)) {
            running = false;
            break;
          }
        } else if (ev.type == KeyRelease) {
          if (isExternalOverlayActive() || (Jvm::NowMs() < overlayGraceUntilMs)) {
            ungrabKeyboard();
            cldcRuntime.sound.setPaused(true);
            continue;
          }
          if (XEventsQueued(neoWin.dpy, QueuedAfterReading)) {
            XEvent nev;
            XPeekEvent(neoWin.dpy, &nev);
            if (nev.type == KeyPress && nev.xkey.time == ev.xkey.time &&
                nev.xkey.keycode == ev.xkey.keycode) {
              XNextEvent(neoWin.dpy, &nev);
              KeySym rks = XLookupKeysym(&nev.xkey, 0);
              if (mode == EmuUiMode::RUNNING && vm &&
                  appCtx.currentDisplayableRef != 0 &&
                  isCanvasDisplayable(*vm, appCtx.currentDisplayableRef)) {
                int kc = mapKeysymToMidpKeyCode(rks);
                if (kc != 0) {
                  sendCanvasKeyEvent(appCtx.currentDisplayableRef, "keyRepeated", kc);
                }
              } else if (!dispatchNonChordKey(rks)) {
                running = false;
                break;
              }
              continue;
            }
          }
          handleKeyRelease(XLookupKeysym(&ev.xkey, 0), ev.xkey.keycode);
        } else if (ev.type == ClientMessage) {
          running = false;
          break;
        }
      }
      if (!running) break;

      if (!overlayNow && mode == EmuUiMode::RUNNING && rightSoftDown &&
          !leftSoftDown && !chordTriggered && !rightSoftLongTriggered &&
          Jvm::NowMs() - rightSoftPressMs >= 500) {
        rightSoftLongTriggered = true;
        pendingSoftkey = 0;
        releaseCanvasKey(-7);
        pauseSel = 0;
        pauseScroll = 0;
        mode = EmuUiMode::PAUSED;
        renderPauseMenu();
      }

      if (!overlayNow && pendingSoftkey != 0 &&
          Jvm::NowMs() >= pendingSoftkeyDeadlineMs) {
        int s = pendingSoftkey;
        pendingSoftkey = 0;
        if (!chordTriggered && !dispatchSoftkeyAction(s)) {
          break;
        }
      }

      pollfd pfds[2]{};
      pfds[0].fd = ConnectionNumber(neoWin.dpy);
      pfds[0].events = POLLIN;
      pfds[1].fd = tfd;
      pfds[1].events = POLLIN;
      int timeoutMs = (pendingSoftkey != 0 || rightSoftDown) ? 10 : 50;
      int pr = poll(pfds, (tfd >= 0) ? 2 : 1, timeoutMs);
      if (pr > 0 && tfd >= 0 && (pfds[1].revents & POLLIN)) {
        uint64_t exp = 0;
        if (read(tfd, &exp, sizeof(exp)) < 0) {}
        neoWin.checkReloadTheme();
        if (mode == EmuUiMode::RUNNING && !overlayNow) {
          tickRunningMidlet();
          frameCounter++;
          int64_t now = Jvm::NowMs();
          if (now - lastFpsTickMs >= 1000) {
            currentFps = frameCounter;
            frameCounter = 0;
            lastFpsTickMs = now;
          }
        }
      }
    }

    if (tfd >= 0) close(tfd);
  }
};

}  // namespace remedy

int main(int argc, char** argv) {
  std::string initialPath;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--version" || arg == "-v") {
      std::printf("ReMEdy J2ME (MIDP 2.0 / CLDC 1.1 / JSR-184 M3G) Emulator 1.0\n");
      return 0;
    }
    if (arg == "--help" || arg == "-h") {
      std::printf("Usage: remedy [path/to/app.jar | path/to/app.jad]\n");
      return 0;
    }
    if (!arg.empty() && arg[0] != '-') {
      initialPath = arg;
    }
  }

  remedy::RemedyEmulator emu;
  if (!emu.init(initialPath)) {
    return 1;
  }
  emu.runLoop();
  emu.shutdown();
  return 0;
}
