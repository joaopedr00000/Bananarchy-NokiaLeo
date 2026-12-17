// SPDX-License-Identifier: GPL-2.0-only
#include "phone_data.h"
#include "../sxmo-dwm/dwm_plugin.h"

#include <algorithm>
#include <clocale>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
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
  if (::access("/tmp/bananarchy_duress_mode", F_OK) == 0) {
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

void ensureDirRecursive(const std::string& path) {
  std::string cur;
  for (size_t i = 0; i < path.size(); ++i) {
    cur.push_back(path[i]);
    if (path[i] == '/' || i + 1 == path.size()) {
      if (cur.size() > 1) ::mkdir(cur.c_str(), 0755);
    }
  }
}

void applyXkbBestEffort(const char* xkbLayout) {
  if (!xkbLayout || !xkbLayout[0]) return;
  const char* disp = std::getenv("DISPLAY");
  if (!disp || !disp[0]) return;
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
      ::execlp("setxkbmap", "setxkbmap", xkbLayout,
               static_cast<char*>(nullptr));
      ::_exit(0);
    }
    ::_exit(0);
  } else if (pid > 0) {
    int st = 0;
    (void)::waitpid(pid, &st, 0);
  }
}

std::string badgeForLayout(const bananarchy::kbd::NeoKbdLayout* lay) {
  if (!lay) return "[abc]";
  if (std::strcmp(lay->id, "us") == 0) return "[abc]";
  if (!lay->isCased || lay->isPinyin) {
    return std::string("[") + lay->shortBadge + "]";
  }
  if (std::strcmp(lay->id, "ru") == 0 || std::strcmp(lay->id, "ua") == 0) {
    return std::string("[") + lay->shortBadge + ":абв]";
  }
  return std::string("[") + lay->shortBadge + ":abc]";
}

void updateStatusBadgeForLayout(const bananarchy::kbd::NeoKbdLayout* lay) {
  const char* rdir = std::getenv("XDG_RUNTIME_DIR");
  std::string base = (rdir && rdir[0]) ? rdir : "/run/user/10000";
  std::string badge = badgeForLayout(lay);
  if (FILE* fp = std::fopen((base + "/sxmo_t9_mode").c_str(), "w")) {
    std::fprintf(fp, "%s\n", badge.c_str());
    std::fclose(fp);
  }
  std::string sdir = base + "/sxmo_status/default";
  ensureDirRecursive(sdir);
  if (FILE* fp = std::fopen((sdir + "/005-input-method").c_str(), "w")) {
    std::fprintf(fp, "%s\n", badge.c_str());
    std::fclose(fp);
  }
  runAsyncCmd("sxmo_hook_statusbar.sh inputmethod >/dev/null 2>&1");
}

bool writeKbdConfigAtomic(const bananarchy::kbd::KbdConfigState& cfg) {
  std::string home = effectiveHomeDir();
  std::string confDir = home + "/.config/bananarchy";
  ensureDirRecursive(confDir);
  std::string path = confDir + "/keyboard.conf";
  std::string tmp = confDir + "/.keyboard.conf.tmp";
  FILE* fp = std::fopen(tmp.c_str(), "w");
  if (!fp) return false;
  std::string joined;
  for (size_t i = 0; i < cfg.layouts.size(); ++i) {
    if (i > 0) joined.push_back(',');
    joined += cfg.layouts[i];
  }
  if (joined.empty()) joined = "us";
  int active = std::clamp(cfg.activeIdx, 0,
                          std::max(0, static_cast<int>(cfg.layouts.size()) - 1));
  std::fprintf(fp, "layouts=%s\nactive=%d\nxkb_options=%s\n",
               joined.c_str(), active, cfg.xkbOptions.c_str());
  std::fclose(fp);
  ::chmod(tmp.c_str(), 0644);
  if (::rename(tmp.c_str(), path.c_str()) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

int kbdRunMain(int argc, char* argv[]) {
  bool preloadMode = false;
  std::string cliCmd;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--preload") == 0) {
      preloadMode = true;
    } else if (std::strcmp(argv[i], "close") == 0) {
      cliCmd = "CLOSE";
    } else if (std::strcmp(argv[i], "open") == 0) {
      cliCmd = "OPEN";
    } else {
      cliCmd = argv[i];
    }
  }

  int lockFd = acquirePluginDaemonLock("kbd");
  if (lockFd < 0) {
    sendPluginCommand("kbd", cliCmd.empty() ? "OPEN" : cliCmd);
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

  const std::string daemonPidPath = getPluginDaemonPidPath("kbd");
  const std::string activePidPath = getRuntimeFile("xkbd.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("kbd");

  std::unique_ptr<NeoWindow> neo = std::make_unique<NeoWindow>();
  if (!neo->create("xkbd", "XKbd", "Keyboard")) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(getPluginFifoPath("kbd").c_str());
    ::unlink(daemonPidPath.c_str());
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
    return 1;
  }
  neo->bindAsActiveContext();
  initPluginI18n(&neo->theme);
  neoui_set_chord_xdrawer(1);

  bananarchy::kbd::KbdConfigState cfg;
  cfg.reload(true);
  const int totalLayouts = static_cast<int>(bananarchy::kbd::kLayoutCount);
  int selIdx = 0;
  int scrollIdx = 0;
  bool menuOpen = false;
  int menuSel = 0;
  bool visible = false;

  auto isLayoutEnabled = [&](const char* id) -> bool {
    return std::find(cfg.layouts.begin(), cfg.layouts.end(), id) != cfg.layouts.end();
  };

  auto syncSelToActive = [&]() {
    const auto* cur = cfg.currentLayout();
    for (int i = 0; i < totalLayouts; ++i) {
      if (std::strcmp(bananarchy::kbd::kLayouts[i].id, cur->id) == 0) {
        selIdx = i;
        break;
      }
    }
  };

  auto commitConfigAndNotify = [&](const char* toastFmt, const char* arg) {
    if (writeKbdConfigAtomic(cfg)) {
      cfg.reload(true);
      const auto* cur = cfg.currentLayout();
      updateStatusBadgeForLayout(cur);
      applyXkbBestEffort(cur->xkbLayout);
      neoui_kbd_reload();
      neoui_broadcast_kbd_reload("kbd");
      char msg[128];
      std::snprintf(msg, sizeof(msg), toastFmt, arg);
      neoui_show_toast(msg, 1400);
    } else {
      neoui_show_toast(_("Failed to save keyboard"), 1400);
    }
  };

  auto activateSelected = [&]() {
    selIdx = std::clamp(selIdx, 0, totalLayouts - 1);
    const auto& lay = bananarchy::kbd::kLayouts[selIdx];
    auto it = std::find(cfg.layouts.begin(), cfg.layouts.end(), lay.id);
    if (it == cfg.layouts.end()) {
      cfg.layouts.push_back(lay.id);
      cfg.activeIdx = static_cast<int>(cfg.layouts.size()) - 1;
    } else {
      cfg.activeIdx = static_cast<int>(std::distance(cfg.layouts.begin(), it));
    }
    neoui_vibrate(18);
    commitConfigAndNotify(_("Keyboard: %s"), lay.nativeName);
  };

  auto toggleSelectedEnabled = [&]() {
    selIdx = std::clamp(selIdx, 0, totalLayouts - 1);
    const auto& lay = bananarchy::kbd::kLayouts[selIdx];
    auto it = std::find(cfg.layouts.begin(), cfg.layouts.end(), lay.id);
    if (it != cfg.layouts.end()) {
      if (cfg.layouts.size() <= 1) {
        neoui_show_toast(_("Keep at least one layout"), 1400);
        return;
      }
      int removedIdx = static_cast<int>(std::distance(cfg.layouts.begin(), it));
      cfg.layouts.erase(it);
      if (cfg.activeIdx == removedIdx) {
        cfg.activeIdx = 0;
      } else if (cfg.activeIdx > removedIdx) {
        cfg.activeIdx--;
      }
      neoui_vibrate(14);
      commitConfigAndNotify(_("Disabled: %s"), lay.nativeName);
    } else {
      cfg.layouts.push_back(lay.id);
      neoui_vibrate(14);
      commitConfigAndNotify(_("Enabled: %s"), lay.nativeName);
    }
  };

  auto cycleActive = [&]() {
    if (cfg.layouts.size() <= 1) {
      neoui_show_toast(_("Only one layout enabled"), 1300);
      return;
    }
    cfg.activeIdx = (cfg.activeIdx + 1) % static_cast<int>(cfg.layouts.size());
    syncSelToActive();
    neoui_vibrate(16);
    commitConfigAndNotify(_("Keyboard: %s"), cfg.currentLayout()->nativeName);
  };

  auto showWindow = [&]() {
    cfg.reload(true);
    menuOpen = false;
    syncSelToActive();
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    visible = true;
    neoui_show();
    neoui_raise_and_grab();
  };

  auto closeOrHide = [&]() {
    neoui_clear_toast();
    ::unlink(activePidPath.c_str());
    menuOpen = false;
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

    const auto* cur = cfg.currentLayout();
    neoui_draw_header(neoui_icon("keyboard"), NEO_TEXT_BLUE,
                      _("Keyboard"), cur->shortBadge);

    const int bodyY = NEO_HEADER_H + 2;
    const int previewH = 26;
    const int bodyH = NEO_WIN_H - NEO_HEADER_H - NEO_SOFTBAR_H - previewH - 4;
    const int rowH = 40;
    const int maxRows = std::max(1, bodyH / rowH);

    selIdx = std::clamp(selIdx, 0, totalLayouts - 1);
    if (selIdx < scrollIdx) scrollIdx = selIdx;
    if (selIdx >= scrollIdx + maxRows) scrollIdx = selIdx - maxRows + 1;
    scrollIdx = std::clamp(scrollIdx, 0, std::max(0, totalLayouts - maxRows));

    int visCount = std::min(maxRows, totalLayouts - scrollIdx);
    for (int r = 0; r < visCount; ++r) {
      int idx = scrollIdx + r;
      const auto& lay = bananarchy::kbd::kLayouts[idx];
      bool isActive = (std::strcmp(cur->id, lay.id) == 0);
      bool isOn = isLayoutEnabled(lay.id);

      std::string sub = std::string(lay.id);
      if (lay.isRtl) sub += " | RTL";
      if (lay.isPinyin) sub += " | Pinyin";
      if (isActive) sub += std::string(" | ") + _("Active");

      const char* ic = isActive ? neoui_icon("check")
                                : (isOn ? neoui_icon("keyboard") : neoui_icon("close"));
      int icCol = isActive ? NEO_TEXT_GREEN : (isOn ? NEO_TEXT_BLUE : NEO_TEXT_MUTED);
      const char* rightTxt = isActive ? _("ACTIVE") : (isOn ? _("ON") : _("OFF"));
      neoui_draw_list_row(idx, bodyY + r * rowH, rowH, idx == selIdx ? 1 : 0,
                          ic, icCol, lay.nativeName, sub.c_str(), rightTxt);
    }

    neoui_draw_scrollbar(NEO_WIN_W - 6, bodyY, bodyH, totalLayouts, maxRows, scrollIdx);

    // Sample multi-tap preview strip for the highlighted layout
    const auto& selLay = bananarchy::kbd::kLayouts[selIdx];
    int prevY = NEO_WIN_H - NEO_SOFTBAR_H - previewH;
    neoui_fill_rect(0, prevY, NEO_WIN_W, previewH, neoui_color(NEO_COLOR_BG_HEADER));
    neoui_draw_line(0, prevY, NEO_WIN_W, prevY, neoui_color(NEO_COLOR_BORDER));
    std::string sample = std::string("[2] ") + selLay.lower[2] + "   [3] " + selLay.lower[3];
    neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 8, prevY, previewH,
                    sample.c_str(), NEO_WIN_W - 16);

    if (menuOpen) {
      std::string items = std::string(_("Set Active")) + "|" +
                          _("Toggle Enabled") + "|" +
                          _("Cycle Active") + "|" +
                          _("Close");
      neoui_draw_menu_popup(items.c_str(), "check|keyboard|refresh|close",
                            menuSel, 4);
      neoui_draw_softkeys(_("Select"), nullptr, _("Cancel"));
    } else {
      neoui_draw_softkeys(_("Activate"), nullptr, _("Options"));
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
        cfg.reload(true);
        syncSelToActive();
        render();
      } else if (cmd == "OPEN" || cmd == "SHOW" ||
                 cmd == "OPEN OPEN" || cmd == "OPEN open") {
        showWindow();
        render();
      }
    }
    if (!gRunning) break;

    if (visible && neo) {
      neo->bindAsActiveContext();
      int ev = neoui_poll_event(0);
      while (ev != NEO_EV_NONE && visible && gRunning) {
        if (ev == NEO_EV_EXPOSE || ev == NEO_EV_THEME_RELOAD ||
            ev == NEO_EV_LOCALE_RELOAD || ev == NEO_EV_KBD_RELOAD) {
          if (ev == NEO_EV_KBD_RELOAD) cfg.reload(true);
          render();
        } else if (ev == NEO_EV_CLOSE_REQ) {
          closeOrHide();
          break;
        } else if (ev == NEO_EV_SOFTKEY_CHORD) {
          menuOpen = false;
          ::unlink(activePidPath.c_str());
          if (preloadMode) {
            visible = false;
            neoui_ungrab();
            neoui_hide();
          }
          runAsyncArgv("xdrawer");
          break;
        } else if (menuOpen) {
          if (ev == NEO_EV_SOFTKEY_RIGHT ||
              (ev == NEO_EV_KEY_PRESS && neoui_event_key() == NEO_KEY_BACK)) {
            menuOpen = false;
            render();
          } else if (ev == NEO_EV_SOFTKEY_LEFT ||
                     (ev == NEO_EV_KEY_PRESS && neoui_event_key() == NEO_KEY_OK)) {
            menuOpen = false;
            if (menuSel == 0) activateSelected();
            else if (menuSel == 1) toggleSelectedEnabled();
            else if (menuSel == 2) cycleActive();
            else {
              closeOrHide();
              break;
            }
            render();
          } else if (ev == NEO_EV_KEY_PRESS) {
            int k = neoui_event_key();
            if (k == NEO_KEY_UP) menuSel = (menuSel - 1 + 4) % 4;
            else if (k == NEO_KEY_DOWN) menuSel = (menuSel + 1) % 4;
            render();
          }
        } else {
          if (ev == NEO_EV_SOFTKEY_LEFT) {
            activateSelected();
            render();
          } else if (ev == NEO_EV_SOFTKEY_RIGHT) {
            menuSel = 0;
            menuOpen = true;
            render();
          } else if (ev == NEO_EV_KEY_PRESS) {
            int k = neoui_event_key();
            if (k == NEO_KEY_BACK || k == NEO_KEY_END) {
              closeOrHide();
              break;
            } else if (k == NEO_KEY_UP) {
              selIdx = (selIdx - 1 + totalLayouts) % totalLayouts;
              render();
            } else if (k == NEO_KEY_DOWN) {
              selIdx = (selIdx + 1) % totalLayouts;
              render();
            } else if (k == NEO_KEY_LEFT || k == NEO_KEY_RIGHT ||
                       k == NEO_KEY_STAR) {
              toggleSelectedEnabled();
              render();
            } else if (k == NEO_KEY_HASH) {
              cycleActive();
              render();
            } else if (k == NEO_KEY_OK) {
              activateSelected();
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
    if (pfds.empty()) break;

    int timeoutMs = visible ? neoui_next_timeout_ms(-1) : -1;
    int pr = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeoutMs);
    if (pr == 0 && visible) {
      render();
    }
  }

  neo.reset();
  if (fifoFd >= 0) ::close(fifoFd);
  ::unlink(activePidPath.c_str());
  ::unlink(getPluginFifoPath("kbd").c_str());
  ::unlink(daemonPidPath.c_str());
  ::flock(lockFd, LOCK_UN);
  ::close(lockFd);
  return 0;
}

int kbdPluginInit(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("kbd", "--preload");
  }
  return 0;
}

void kbdPluginCleanup(void) {
  sendPluginCommand("kbd", "CLOSE");
  pid_t pid = static_cast<pid_t>(readIntFile(getPluginDaemonPidPath("kbd"), -1));
  if (pid > 1) ::kill(pid, SIGTERM);
  ::unlink(getPluginDaemonPidPath("kbd").c_str());
  ::unlink(getPluginFifoPath("kbd").c_str());
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin
    dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "kbd",
  "Multi-layout keypad & external keyboard configurator",
  kbdPluginInit,
  kbdPluginCleanup,
  nullptr,
  nullptr,
  nullptr,
  kbdRunMain,
};

extern "C" int main(int argc, char* argv[]) {
  return kbdRunMain(argc, argv);
}
