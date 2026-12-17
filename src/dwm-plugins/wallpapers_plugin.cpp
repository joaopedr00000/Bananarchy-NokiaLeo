// SPDX-License-Identifier: GPL-2.0-only
// Bananarchy Desktop Background / Wallpaper Manager Plugin (wallpapers.so / xwallpapers)

#include "phone_data.h"
#include "media_utils.h"
#include "../sxmo-dwm/dwm_plugin.h"

#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xutil.h>
#include <pango/pangoxft.h>
#include <dirent.h>
#include <poll.h>
#include <sys/stat.h>
#include <clocale>

#ifdef None
#undef None
#endif

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

struct WallpaperEntry {
  std::string path;
  std::string displayName;
  std::string sourceTag;
  off_t sizeBytes = 0;
};

struct ScaleModeSpec {
  const char* id;
  const char* label;
  const char* fehFlag;
};

constexpr ScaleModeSpec kScaleModes[] = {
  {"fill", N_("Fill (Crop)"), "--bg-fill"},
  {"scale", N_("Scale (Stretch)"), "--bg-scale"},
  {"max", N_("Fit (Max)"), "--bg-max"},
  {"center", N_("Center (1:1)"), "--bg-center"},
  {"tile", N_("Tile"), "--bg-tile"},
};
constexpr int kNumScaleModes =
    static_cast<int>(sizeof(kScaleModes) / sizeof(kScaleModes[0]));

std::string getConfigDir() {
  if (isDuressMode()) {
    return getHomeDirPath() + "/.config/sxmo";
  }
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg) {
    return std::string(xdg) + "/sxmo";
  }
  return getHomeDirPath() + "/.config/sxmo";
}

bool isWallpaperExt(const std::string& name) {
  size_t dot = name.rfind('.');
  if (dot == std::string::npos || dot + 1 >= name.size()) return false;
  std::string ext = toLowerStr(name.substr(dot + 1));
  return ext == "png" || ext == "jpg" || ext == "jpeg";
}

std::string prettifyWallpaperName(const std::string& filename) {
  size_t dot = filename.rfind('.');
  std::string stem = (dot == std::string::npos) ? filename : filename.substr(0, dot);
  for (char& c : stem) {
    if (c == '_' || c == '-') c = ' ';
  }
  if (!stem.empty()) {
    stem[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(stem[0])));
  }
  return trimStr(stem);
}

void scanWallpaperDir(const std::string& dirPath,
                      const std::string& sourceTag,
                      std::vector<WallpaperEntry>& out) {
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
    if (!isWallpaperExt(name)) continue;
    std::string lowerName = toLowerStr(name);
    if (lowerName.rfind("postmarketos", 0) == 0 ||
        lowerName == "bananarchy-240x240.png" ||
        lowerName == "bananarchy-landscape.png") {
      continue;
    }
    std::string fullPath = dirPath + "/" + name;
    struct stat st {};
    if (::stat(fullPath.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
    std::string disp = prettifyWallpaperName(name);
    bool isPng = lowerName.size() >= 4 &&
                 lowerName.substr(lowerName.size() - 4) == ".png";

    bool replacedOrSkipped = false;
    for (auto& existing : out) {
      if (existing.sourceTag == sourceTag &&
          toLowerStr(existing.displayName) == toLowerStr(disp)) {
        if (isPng) {
          existing.path = fullPath;
          existing.displayName = disp;
          existing.sizeBytes = st.st_size;
        }
        replacedOrSkipped = true;
        break;
      }
    }
    if (replacedOrSkipped) continue;

    WallpaperEntry e;
    e.path = fullPath;
    e.displayName = disp;
    e.sourceTag = sourceTag;
    e.sizeBytes = st.st_size;
    out.push_back(e);
  }
}

std::vector<WallpaperEntry> discoverWallpapers() {
  std::vector<WallpaperEntry> list;
  if (isDuressMode()) {
    const std::string nordWall = "/usr/share/wallpapers/nordic-peaks.png";
    struct stat st {};
    if (::stat(nordWall.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
      WallpaperEntry e;
      e.path = nordWall;
      e.displayName = "Nordic peaks";
      e.sourceTag = N_("System");
      e.sizeBytes = st.st_size;
      list.push_back(e);
    }
    return list;
  }
  scanWallpaperDir("/usr/share/wallpapers", N_("System"), list);

  std::string home = getHomeDirPath();
  scanWallpaperDir(home + "/Pictures/Wallpapers", N_("Wallpapers"), list);
  scanWallpaperDir(home + "/Pictures", N_("Pictures"), list);
  return list;
}

std::string loadActiveWallpaperPath() {
  if (isDuressMode()) {
    return "/usr/share/wallpapers/nordic-peaks.png";
  }
  std::ifstream ifs(getConfigDir() + "/wallpaper");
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
  return "/usr/share/wallpapers/bananarchy.png";
}

int loadActiveScaleModeIdx() {
  std::ifstream ifs(getConfigDir() + "/wallpaper_mode");
  if (ifs) {
    std::string line;
    if (std::getline(ifs, line)) {
      line = toLowerStr(trimStr(line));
      for (int i = 0; i < kNumScaleModes; ++i) {
        if (line == kScaleModes[i].id || line == kScaleModes[i].fehFlag) {
          return i;
        }
      }
    }
  }
  return 0;
}

void applyAndSaveWallpaper(const std::string& path, int modeIdx) {
  modeIdx = std::clamp(modeIdx, 0, kNumScaleModes - 1);
  std::string cfgDir = getConfigDir();
  ::mkdir(cfgDir.c_str(), 0755);
  {
    std::ofstream ofs(cfgDir + "/wallpaper", std::ios::trunc);
    if (ofs) ofs << path << "\n";
  }
  {
    std::ofstream ofs(cfgDir + "/wallpaper_mode", std::ios::trunc);
    if (ofs) ofs << kScaleModes[modeIdx].id << "\n";
  }
  runAsyncCmd(std::string("feh --no-fehbg ") + kScaleModes[modeIdx].fehFlag +
              " " + shellQuote(path) +
              " >/dev/null 2>&1; "
              "PATH=\"$HOME/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:$PATH\" "
              "sxmo_hook_statusbar.sh time >/dev/null 2>&1");
}

int runWallpapersApp(int argc, char** argv) {
  gRunning = 1;
  std::setlocale(LC_ALL, "");
  XSetLocaleModifiers("");

  bool isPreload = false;
  for (int i = 1; i < argc; ++i) {
    if (argv[i] && std::strcmp(argv[i], "--preload") == 0) {
      isPreload = true;
    }
  }

  std::string daemonPidPath = getPluginDaemonPidPath("wallpapers");
  std::string activePidPath = getRuntimeFile("xwallpapers.pid");

  if (isPluginDaemonAlive("wallpapers")) {
    if (!isPreload) {
      sendPluginCommand("wallpapers", "OPEN");
    }
    return 0;
  }

  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("wallpapers");

  struct sigaction sa {};
  sa.sa_handler = handleSignal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  NeoWindow neo;
  if (!neo.create("xwallpapers", "XWallpapers", "Wallpapers",
                  kWinX, kWinY, kWinWidth, kWinHeight)) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(daemonPidPath.c_str());
    return 1;
  }
  Display* dpy = neo.dpy;
  int screen = neo.screen;
  Visual* visual = neo.visual;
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

  std::vector<WallpaperEntry> items;
  std::string activePath;
  int scaleModeIdx = 0;
  int selIdx = 0;
  bool fullscreenPreview = false;

  // Cached decoded image for currently selected wallpaper
  std::string cachedImgPath;
  std::vector<uint8_t> cachedRgb;
  int cachedImgW = 0;
  int cachedImgH = 0;
  bool cachedImgValid = false;

  constexpr int kThumbW = 76;
  constexpr int kThumbH = 100;
  std::vector<uint32_t> thumbPixels(kThumbW * kThumbH, 0x111111);
  XImage* thumbXImg = XCreateImage(
      dpy, visual, DefaultDepth(dpy, screen), ZPixmap, 0,
      reinterpret_cast<char*>(thumbPixels.data()), kThumbW, kThumbH, 32, 0);

  constexpr int kFullW = 240;
  constexpr int kFullH = 246;
  std::vector<uint32_t> fullPixels(kFullW * kFullH, 0x111111);
  XImage* fullXImg = XCreateImage(
      dpy, visual, DefaultDepth(dpy, screen), ZPixmap, 0,
      reinterpret_cast<char*>(fullPixels.data()), kFullW, kFullH, 32, 0);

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

  auto updatePreviewCache = [&]() {
    if (items.empty() || selIdx < 0 ||
        selIdx >= static_cast<int>(items.size())) {
      cachedImgPath.clear();
      cachedImgValid = false;
      return;
    }
    const std::string& p = items[selIdx].path;
    if (p == cachedImgPath) return;
    cachedImgPath = p;
    cachedRgb.clear();
    cachedImgW = 0;
    cachedImgH = 0;
    cachedImgValid = loadImageRgb24(p, &cachedRgb, &cachedImgW, &cachedImgH);
    if (cachedImgValid) {
      scaleRgb24ToBgrxCanvas(cachedRgb.data(), cachedImgW, cachedImgH,
                             thumbPixels.data(), kThumbW, kThumbH,
                             pt.spec.bgHeader);
      scaleRgb24ToBgrxCanvas(cachedRgb.data(), cachedImgW, cachedImgH,
                             fullPixels.data(), kFullW, kFullH,
                             pt.spec.bgMain);
    } else {
      std::fill(thumbPixels.begin(), thumbPixels.end(), pt.spec.bgHeader);
      std::fill(fullPixels.begin(), fullPixels.end(), pt.spec.bgMain);
    }
  };

  auto refreshData = [&]() {
    items = discoverWallpapers();
    activePath = loadActiveWallpaperPath();
    scaleModeIdx = loadActiveScaleModeIdx();
    if (selIdx >= static_cast<int>(items.size())) {
      selIdx = std::max(0, static_cast<int>(items.size()) - 1);
    }
    cachedImgPath.clear();
    updatePreviewCache();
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
    updatePreviewCache();

    XSetForeground(dpy, gc, pt.spec.bgMain);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, kWinHeight);

    // Top Header (0..26)
    XSetForeground(dpy, gc, pt.spec.bgHeader);
    XFillRectangle(dpy, pix, gc, 0, 0, kWinWidth, 26);
    XSetForeground(dpy, gc, pt.spec.accent);
    XFillRectangle(dpy, pix, gc, 0, 24, kWinWidth, 2);

    std::string countTag = items.empty()
                               ? "0/0"
                               : (std::to_string(selIdx + 1) + "/" +
                                  std::to_string(items.size()));
    drawPango(layoutMain, &colWhite, 8, 0, 24,
              std::string(kIconImage) + " " + _("Wallpapers"), 170);
    drawPango(layoutSmall, &colYellow, 180, 0, 24, countTag, 52, 2);

    if (fullscreenPreview && cachedImgValid && fullXImg) {
      XPutImage(dpy, pix, gc, fullXImg, 0, 0, 0, 26, kFullW, kFullH);
      drawSoftkeyBar(_("Exit [*]"), _("Apply"), _("Back"));
    } else {
      // Top Preview & Metadata Card (y=28..134)
      XSetForeground(dpy, gc, pt.spec.bgAltEven);
      XFillRectangle(dpy, pix, gc, 4, 28, kWinWidth - 8, 106);
      XSetForeground(dpy, gc, pt.spec.border);
      XDrawRectangle(dpy, pix, gc, 4, 28, kWinWidth - 9, 105);

      // Thumbnail frame at x=8, y=31, 76x100
      if (cachedImgValid && thumbXImg) {
        XPutImage(dpy, pix, gc, thumbXImg, 0, 0, 8, 31, kThumbW, kThumbH);
      } else {
        XSetForeground(dpy, gc, pt.spec.bgHeader);
        XFillRectangle(dpy, pix, gc, 8, 31, kThumbW, kThumbH);
        drawPango(layoutSmall, &colMuted, 8, 70, 20, _("No Image"), kThumbW, 1);
      }
      XSetForeground(dpy, gc, pt.spec.accent);
      XDrawRectangle(dpy, pix, gc, 7, 30, kThumbW + 1, kThumbH + 1);

      if (!items.empty() && selIdx >= 0 &&
          selIdx < static_cast<int>(items.size())) {
        const auto& cur = items[selIdx];
        bool isAct = (cur.path == activePath);

        drawPango(layoutMain, &colWhite, 90, 31, 20, cur.displayName, 142);

        std::string dimStr = cachedImgValid
                                 ? (std::to_string(cachedImgW) + "x" +
                                    std::to_string(cachedImgH))
                                 : _("Unknown");
        drawPango(layoutSmall, &colLight, 90, 51, 18,
                  dimStr + " | " + formatFileSize(cur.sizeBytes), 142);

        char infoBuf[128];
        if (!isAct) {
          std::snprintf(infoBuf, sizeof(infoBuf), _("Source: %s"),
                        _(cur.sourceTag.c_str()));
        }
        drawPango(layoutSmall, isAct ? &colGreen : &colMuted, 90, 69, 18,
                  isAct ? _("Status: [ACTIVE]") : infoBuf,
                  142);

        std::snprintf(infoBuf, sizeof(infoBuf), _("Fit: < %s >"),
                      _(kScaleModes[scaleModeIdx].label));
        drawPango(layoutSmall, &colBlue, 90, 89, 18, infoBuf, 142);
        drawPango(layoutSmall, &colMuted, 90, 109, 18,
                  _("[*] Fullscreen  [< >] Fit"), 142);
      }

      // Scrollable List (y=138..266, 4 rows of 32px)
      constexpr int kVisibleRows = 4;
      int total = static_cast<int>(items.size());
      int startIdx = 0;
      if (total > kVisibleRows) {
        startIdx = std::clamp(selIdx - kVisibleRows / 2, 0,
                              total - kVisibleRows);
      }

      for (int i = 0; i < kVisibleRows; ++i) {
        int idx = startIdx + i;
        if (idx >= total) break;
        const auto& e = items[idx];
        int ry = 138 + i * 32;
        bool isSel = (idx == selIdx);
        bool isAct = (e.path == activePath);

        XSetForeground(dpy, gc, isSel ? pt.spec.selBg
                                      : (i % 2 == 0 ? pt.spec.bgAltEven
                                                    : pt.spec.bgAltOdd));
        XFillRectangle(dpy, pix, gc, 4, ry, kWinWidth - 8, 30);
        if (isAct) {
          XSetForeground(dpy, gc, pt.spec.accent);
          XFillRectangle(dpy, pix, gc, 4, ry, 3, 30);
        }

        drawPango(layoutMain, isSel ? &colWhite : &colLight, 10, ry + 5, 20,
                  e.displayName, 162);
        if (isAct) {
          drawPango(layoutSmall, &colGreen, 174, ry + 6, 18, _("[ACTIVE]"), 58, 2);
        } else {
          drawPango(layoutSmall, &colMuted, 174, ry + 6, 18,
                    _(e.sourceTag.c_str()), 58, 2);
        }
      }

      drawSoftkeyBar(_("View [*]"), _("Apply"), _("Close"));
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

  auto showWindow = [&]() {
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    closeOtherPlugins("wallpapers");
    fullscreenPreview = false;
    refreshData();
    for (size_t i = 0; i < items.size(); ++i) {
      if (items[i].path == activePath) {
        selIdx = static_cast<int>(i);
        break;
      }
    }
    updatePreviewCache();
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
    fullscreenPreview = false;
    softkeyPending = 0;
    XUnmapWindow(dpy, win);
    ::unlink(activePidPath.c_str());
    XFlush(dpy);
  };

  auto applySelectedWallpaper = [&]() {
    if (items.empty() || selIdx < 0 ||
        selIdx >= static_cast<int>(items.size())) {
      return;
    }
    activePath = items[selIdx].path;
    applyAndSaveWallpaper(activePath, scaleModeIdx);
    char msgBuf[128];
    std::snprintf(msgBuf, sizeof(msgBuf), _("Applied: %s"),
                  items[selIdx].displayName.c_str());
    setBanner(msgBuf);
  };

  if (!isPreload) {
    showWindow();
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
        if (isAnotherPluginActive("wallpapers")) {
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
        if (dch == '*') {
          fullscreenPreview = !fullscreenPreview;
          render();
          continue;
        } else if (dch == '#') {
          scaleModeIdx = (scaleModeIdx + 1) % kNumScaleModes;
          if (!activePath.empty()) {
            applyAndSaveWallpaper(activePath, scaleModeIdx);
          }
          render();
          continue;
        }

        if (sym == XK_Left || sym == XK_KP_Left) {
          scaleModeIdx = (scaleModeIdx + kNumScaleModes - 1) % kNumScaleModes;
          render();
        } else if (sym == XK_Right || sym == XK_KP_Right) {
          scaleModeIdx = (scaleModeIdx + 1) % kNumScaleModes;
          render();
        } else if (sym == XK_Up || sym == XK_KP_Up) {
          if (!items.empty()) {
            selIdx = (selIdx + static_cast<int>(items.size()) - 1) %
                     static_cast<int>(items.size());
          }
          render();
        } else if (sym == XK_Down || sym == XK_KP_Down) {
          if (!items.empty()) {
            selIdx = (selIdx + 1) % static_cast<int>(items.size());
          }
          render();
        } else if (sym == XK_Return || sym == XK_KP_Enter) {
          applySelectedWallpaper();
          render();
        }
      }
    }

    int timeoutMs = -1;
    int64_t now = nowMs();
    if (visible) {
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
            fullscreenPreview = !fullscreenPreview;
            render();
          } else if (pend == 2) {
            if (fullscreenPreview) {
              fullscreenPreview = false;
              render();
            } else {
              hideWindow();
            }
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
          refreshData();
          if (visible) render();
        } else if (handlePluginCommonFifoCmd(cmd, &pt)) {
          if (visible) render();
        } else if (cmd == "TOGGLE") {
          if (visible) hideWindow();
          else showWindow();
        } else if (cmd.rfind("OPEN", 0) == 0) {
          showWindow();
        }
      }
    }
  }

  hideWindow();
  if (thumbXImg) {
    thumbXImg->data = nullptr;
    XDestroyImage(thumbXImg);
  }
  if (fullXImg) {
    fullXImg->data = nullptr;
    XDestroyImage(fullXImg);
  }
  if (fifoFd >= 0) ::close(fifoFd);
  ::unlink(daemonPidPath.c_str());
  return 0;
}

int pluginInit(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("wallpapers", "--preload");
  }
  return 0;
}

void pluginCleanup(void) {}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "wallpapers",
  "Bananarchy Desktop Wallpaper Manager (240x320)",
  pluginInit,
  pluginCleanup,
  nullptr,
  nullptr,
  nullptr,
  runWallpapersApp
};
