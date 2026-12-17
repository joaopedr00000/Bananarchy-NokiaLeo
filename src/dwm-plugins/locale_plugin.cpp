// SPDX-License-Identifier: GPL-2.0-only
#include "phone_data.h"
#include "../sxmo-dwm/dwm_plugin.h"

#include <algorithm>
#include <clocale>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) {
  gRunning = 0;
}

struct LocaleEntry {
  std::string code;
  std::string nativeName;
  std::string englishName;
};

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

std::string mapLocaleToUtf8Lang(const std::string& code) {
  if (code == "en" || code == "en_US" || code == "C" || code == "POSIX") return "en_US.UTF-8";
  if (code == "es" || code == "es_ES") return "es_ES.UTF-8";
  if (code == "de" || code == "de_DE") return "de_DE.UTF-8";
  if (code == "fr" || code == "fr_FR") return "fr_FR.UTF-8";
  if (code == "nl" || code == "nl_NL") return "nl_NL.UTF-8";
  if (code == "pt" || code == "pt_PT") return "pt_PT.UTF-8";
  if (code == "pt_BR") return "pt_BR.UTF-8";
  if (code == "ru" || code == "ru_RU") return "ru_RU.UTF-8";
  if (code == "uk" || code == "uk_UA") return "uk_UA.UTF-8";
  if (code == "zh" || code == "zh_CN" || code == "zh-CN") return "zh_CN.UTF-8";
  if (code == "ar" || code == "ar_SA") return "ar_SA.UTF-8";
  if (code == "he" || code == "he_IL" || code == "iw") return "he_IL.UTF-8";
  if (code == "fa" || code == "fa_IR") return "fa_IR.UTF-8";
  if (code.find("UTF-8") != std::string::npos ||
      code.find("utf8") != std::string::npos) {
    return code;
  }
  return code + ".UTF-8";
}

bool writeLocaleConfigFiles(const std::string& code) {
  std::string home = effectiveHomeDir();
  std::string confDir = home + "/.config/bananarchy";
  ensureDirRecursive(confDir);

  std::string langVal = mapLocaleToUtf8Lang(code);
  std::string confPath = confDir + "/locale.conf";
  std::string tmpConf = confDir + "/.locale.conf.tmp";
  FILE* fp = std::fopen(tmpConf.c_str(), "w");
  if (!fp) return false;
  std::fprintf(fp, "locale=%s\n", code.c_str());
  std::fclose(fp);
  ::chmod(tmpConf.c_str(), 0644);
  if (::rename(tmpConf.c_str(), confPath.c_str()) != 0) {
    ::unlink(tmpConf.c_str());
    return false;
  }

  std::string envPath = confDir + "/locale.env";
  std::string tmpEnv = confDir + "/.locale.env.tmp";
  FILE* efp = std::fopen(tmpEnv.c_str(), "w");
  if (!efp) return false;
  std::fprintf(efp,
               "LANG=%s\nLC_MESSAGES=%s\nLC_TIME=%s\nLC_NUMERIC=C\n",
               langVal.c_str(), langVal.c_str(), langVal.c_str());
  std::fclose(efp);
  ::chmod(tmpEnv.c_str(), 0644);
  if (::rename(tmpEnv.c_str(), envPath.c_str()) != 0) {
    ::unlink(tmpEnv.c_str());
    return false;
  }
  return true;
}

std::vector<LocaleEntry> buildLocaleEntries() {
  std::vector<LocaleEntry> entries = {
    {"en",    "English",     N_("English")},
    {"es",    "Español",     N_("Spanish")},
    {"de",    "Deutsch",     N_("German")},
    {"fr",    "Français",    N_("French")},
    {"nl",    "Nederlands",  N_("Dutch")},
    {"pt",    "Português (Portugal)", N_("Portuguese")},
    {"pt_BR", "Português (Brasil)", "Português (Brasil)"},
    {"ru",    "Русский",     N_("Russian")},
    {"uk",    "Українська",  N_("Ukrainian")},
    {"zh_CN", "简体中文",     N_("Chinese (Simplified)")},
  };

  auto hasCode = [&](const std::string& c) {
    for (const auto& e : entries) {
      if (e.code == c) return true;
    }
    return false;
  };

  DIR* dir = ::opendir("/usr/share/locale");
  if (dir) {
    std::vector<std::string> extra;
    while (struct dirent* ent = ::readdir(dir)) {
      if (ent->d_name[0] == '.') continue;
      std::string c = ent->d_name;
      if (hasCode(c)) continue;
      std::string mo = "/usr/share/locale/" + c + "/LC_MESSAGES/bananarchy.mo";
      if (::access(mo.c_str(), R_OK) == 0) {
        extra.push_back(c);
      }
    }
    ::closedir(dir);
    std::sort(extra.begin(), extra.end());
    for (const auto& c : extra) {
      if (c == "ar" || c.rfind("ar_", 0) == 0) {
        entries.push_back({c, "العربية", N_("Arabic")});
      } else if (c == "he" || c == "iw" || c.rfind("he_", 0) == 0) {
        entries.push_back({c, "עברית", N_("Hebrew")});
      } else if (c == "fa" || c.rfind("fa_", 0) == 0) {
        entries.push_back({c, "فارسی", N_("Persian")});
      } else {
        entries.push_back({c, c, c});
      }
    }
  }
  return entries;
}

int localeRunMain(int argc, char* argv[]) {
  bool preloadMode = false;
  bool exitAfterOpen = false;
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

  int lockFd = acquirePluginDaemonLock("locale");
  if (lockFd < 0) {
    sendPluginCommand("locale", cliCmd.empty() ? "OPEN" : cliCmd);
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

  const std::string daemonPidPath = getPluginDaemonPidPath("locale");
  const std::string activePidPath = getRuntimeFile("xlocale.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));
  int fifoFd = setupPluginDaemonFifo("locale");

  std::unique_ptr<NeoWindow> neo = std::make_unique<NeoWindow>();
  if (!neo->create("xlocale", "XLocale", "Language")) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(getPluginFifoPath("locale").c_str());
    ::unlink(daemonPidPath.c_str());
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
    return 1;
  }
  neo->bindAsActiveContext();
  initPluginI18n(&neo->theme);
  neoui_set_chord_xdrawer(1);

  std::vector<LocaleEntry> entries = buildLocaleEntries();
  int selIdx = 0;
  int scrollIdx = 0;
  bool visible = false;

  auto syncSelToCurrent = [&]() {
    std::string cur = neoui_i18n_locale();
    for (size_t i = 0; i < entries.size(); ++i) {
      if (entries[i].code == cur ||
          (cur.rfind(entries[i].code + "_", 0) == 0)) {
        selIdx = static_cast<int>(i);
        break;
      }
    }
  };

  auto showWindow = [&]() {
    neoui_i18n_reload();
    std::setlocale(LC_NUMERIC, "C");
    neo->theme.syncLocale();
    entries = buildLocaleEntries();
    syncSelToCurrent();
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    visible = true;
    neoui_show();
    neoui_raise_and_grab();
  };

  auto closeOrHide = [&]() {
    neoui_clear_toast();
    ::unlink(activePidPath.c_str());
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

    std::string curLoc = neoui_i18n_locale();
    neoui_draw_header(neoui_icon("globe"), NEO_TEXT_BLUE,
                      _("Language"), curLoc.c_str());

    const int bodyY = NEO_HEADER_H + 2;
    const int bodyH = NEO_WIN_H - NEO_HEADER_H - NEO_SOFTBAR_H - 4;
    const int rowH = 42;
    const int maxRows = std::max(1, bodyH / rowH);
    int total = static_cast<int>(entries.size());
    if (total > 0) {
      selIdx = std::clamp(selIdx, 0, total - 1);
      if (selIdx < scrollIdx) scrollIdx = selIdx;
      if (selIdx >= scrollIdx + maxRows) scrollIdx = selIdx - maxRows + 1;
      scrollIdx = std::clamp(scrollIdx, 0, std::max(0, total - maxRows));
    }

    int visCount = std::min(maxRows, total - scrollIdx);
    for (int r = 0; r < visCount; ++r) {
      int idx = scrollIdx + r;
      const auto& e = entries[idx];
      bool isActive = (curLoc == e.code || curLoc.rfind(e.code + "_", 0) == 0);
      bool isRtlEntry = (neoui_locale_is_rtl(e.code.c_str()) != 0);
      std::string title = e.nativeName;
      std::string sub = std::string(_(e.englishName.c_str())) + " (" + e.code + ")";
      if (isRtlEntry) sub += " [RTL]";
      const char* ic = isActive ? neoui_icon("check") : neoui_icon("globe");
      int icCol = isActive ? NEO_TEXT_GREEN : NEO_TEXT_MUTED;
      const char* rightTxt = isActive ? _("ACTIVE") : "";
      neoui_draw_list_row(idx, bodyY + r * rowH, rowH, idx == selIdx ? 1 : 0,
                          ic, icCol, title.c_str(), sub.c_str(), rightTxt);
    }

    neoui_draw_scrollbar(NEO_WIN_W - 6, bodyY, bodyH, total, maxRows, scrollIdx);
    neoui_draw_softkeys(_("Apply"), nullptr, _("Close"));
    neoui_end_frame();
  };

  auto applySelected = [&]() {
    if (entries.empty()) return;
    selIdx = std::clamp(selIdx, 0, static_cast<int>(entries.size()) - 1);
    const auto& chosen = entries[selIdx];
    neoui_vibrate(18);
    if (writeLocaleConfigFiles(chosen.code)) {
      neoui_i18n_reload();
      std::setlocale(LC_NUMERIC, "C");
      neo->theme.syncLocale();
      neoui_broadcast_locale_reload("locale");
      char msg[128];
      std::snprintf(msg, sizeof(msg), _("Language: %s"),
                    chosen.nativeName.c_str());
      neoui_show_toast(msg, 1500);
    } else {
      neoui_show_toast(_("Failed to save language"), 1500);
    }
    render();
  };

  if (!preloadMode && cliCmd != "CLOSE") {
    exitAfterOpen = true;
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
        syncSelToCurrent();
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
            ev == NEO_EV_LOCALE_RELOAD) {
          render();
        } else if (ev == NEO_EV_CLOSE_REQ) {
          closeOrHide();
          break;
        } else if (ev == NEO_EV_SOFTKEY_CHORD) {
          ::unlink(activePidPath.c_str());
          if (preloadMode) {
            visible = false;
            neoui_ungrab();
            neoui_hide();
          }
          runAsyncArgv("xdrawer");
          break;
        } else if (ev == NEO_EV_SOFTKEY_LEFT) {
          applySelected();
        } else if (ev == NEO_EV_SOFTKEY_RIGHT) {
          closeOrHide();
          break;
        } else if (ev == NEO_EV_KEY_PRESS) {
          int k = neoui_event_key();
          int total = static_cast<int>(entries.size());
          if (k == NEO_KEY_BACK || k == NEO_KEY_END) {
            closeOrHide();
            break;
          } else if (k == NEO_KEY_UP && total > 0) {
            selIdx = (selIdx - 1 + total) % total;
            render();
          } else if (k == NEO_KEY_DOWN && total > 0) {
            selIdx = (selIdx + 1) % total;
            render();
          } else if (k == NEO_KEY_OK) {
            applySelected();
          } else if (k >= NEO_KEY_1 && k <= NEO_KEY_9) {
            int j = k - NEO_KEY_1;
            if (j >= 0 && j < total) {
              selIdx = j;
              applySelected();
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
    if (exitAfterOpen && !visible) break;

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
  ::unlink(getPluginFifoPath("locale").c_str());
  ::unlink(daemonPidPath.c_str());
  ::flock(lockFd, LOCK_UN);
  ::close(lockFd);
  return 0;
}

int localePluginInit(const DwmHostApi* host) {
  if (host && host->spawn_plugin) {
    host->spawn_plugin("locale", "--preload");
  }
  return 0;
}

void localePluginCleanup(void) {
  sendPluginCommand("locale", "CLOSE");
  pid_t pid = static_cast<pid_t>(readIntFile(getPluginDaemonPidPath("locale"), -1));
  if (pid > 1) ::kill(pid, SIGTERM);
  ::unlink(getPluginDaemonPidPath("locale").c_str());
  ::unlink(getPluginFifoPath("locale").c_str());
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin
    dwm_plugin_entry = {
  DWM_PLUGIN_API_VERSION,
  "locale",
  "Bananarchy UI language & locale configurator",
  localePluginInit,
  localePluginCleanup,
  nullptr,
  nullptr,
  nullptr,
  localeRunMain,
};

extern "C" int main(int argc, char* argv[]) {
  return localeRunMain(argc, argv);
}
