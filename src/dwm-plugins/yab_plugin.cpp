// SPDX-License-Identifier: GPL-2.0-only
// Native 240x320 Offline Yabasic IDE DWM plugin (yab.so / xyab / yab).
// Features a #YAB keypad T9 symbol predictor (matching full Yabasic 2.91
// stdlib + NeoUI + NeoNet + user subs via both prefix and segment-initials
// T9), 2-space auto-indent + smart dedent, automatic parentheses after function
// type-in, live theme-respecting keyword highlighting, 6-tab Keyword & SDK
// Catalog, starter templates, offline syntax validator, and temporary terminal
// (st) runner with stderr line-jump integration.

#include "phone_data.h"
#include "yab_ide.h"
#include "../neoui/neoui.h"
#include "../sxmo-dwm/dwm_plugin.h"
#include "plugin_i18n.h"

#include <X11/keysym.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <clocale>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace bananarchy;
using namespace bananarchy::yabide;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) { gRunning = 0; }

enum class IdeInputMode : int {
  Yab = 0,    // #YAB Intelligent Yabasic T9 predictor
  Lower = 1,  // #abc
  Num = 2,    // #123
  Sym = 3,    // #Sym
  Upper = 4,  // #ABC
};

enum class IdeOverlay : int {
  Closed = 0,
  Menu = 1,
  Catalog = 2,
  OpenFile = 3,
  SaveAs = 4,
  Templates = 5,
  GotoLine = 6,
  ConfirmClose = 7,
};

enum class PendingCloseTarget : int {
  ExitIde = 0,
  OpenFile = 1,
  NewTemplate = 2,
};

struct YabFileChoice {
  std::string path;
  std::string name;
  std::string badge;
  std::string desc;
  bool readOnly = false;
};

constexpr const char* kYabTapIdle1 = "=+-*/<>(),.\":;_$#!^@\\1";

constexpr const char* kAlphaTap[11] = {
  " 0",
  ".,!?'-_():;\"1",
  "abc2",
  "def3",
  "ghi4",
  "jkl5",
  "mno6",
  "pqrs7",
  "tuv8",
  "wxyz9",
  "+-*/=<>_$#@"
};

constexpr const char* kSymTap[11] = {
  " _0",
  ".,:;!?-_1",
  "\"'`~@#2",
  "()[]{}<>3",
  "+-*/=%4",
  "|&^#$5",
  "_\\/$@6",
  "=<>!~7",
  "();,\"8",
  "{}[]#9",
  "*+-/=<>_"
};

bool ensureDirTree(const std::string& path, mode_t mode) {
  if (path.empty()) return false;
  std::string cur;
  for (size_t i = 0; i < path.size(); ++i) {
    cur.push_back(path[i]);
    if ((path[i] == '/' || i + 1 == path.size()) && cur.size() > 1) {
      ::mkdir(cur.c_str(), mode);
    }
  }
  struct stat st {};
  return (::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
}

std::string getXyabDataDir() {
  std::string dir = getHomeDir() + "/.local/share/bananarchy/xyab";
  ensureDirTree(dir, 0700);
  return dir;
}

std::string getProjectsDir() {
  std::string dir = getHomeDir() + "/Projects";
  ensureDirTree(dir, 0755);
  return dir;
}

std::string getSessionPath() {
  return getXyabDataDir() + "/session.tsv";
}

std::string getDraftPath() {
  return getXyabDataDir() + "/draft.yab";
}

std::string getScratchRunPath() {
  return getXyabDataDir() + "/scratch.yab";
}

std::string getRunErrPath() {
  return getXyabDataDir() + "/last_run.err";
}

std::string getRunRcPath() {
  return getXyabDataDir() + "/last_run.rc";
}

void readFifoAccumulateLines(int fifoFd, std::string& carry,
                             std::vector<std::string>* outLines) {
  outLines->clear();
  if (fifoFd < 0) return;
  char buf[2048];
  for (;;) {
    ssize_t n = ::read(fifoFd, buf, sizeof(buf));
    if (n <= 0) break;
    carry.append(buf, static_cast<size_t>(n));
    if (carry.size() > 16384) carry.clear();
  }
  size_t pos = 0;
  for (;;) {
    size_t nl = carry.find('\n', pos);
    if (nl == std::string::npos) break;
    std::string line = carry.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty()) outLines->push_back(std::move(line));
    pos = nl + 1;
  }
  if (pos > 0) carry.erase(0, pos);
}

std::string basenameOf(const std::string& p) {
  if (p.empty()) return "";
  size_t sl = p.rfind('/');
  return (sl == std::string::npos) ? p : p.substr(sl + 1);
}

std::string dirnameOf(const std::string& p) {
  if (p.empty()) return "";
  size_t sl = p.rfind('/');
  if (sl == std::string::npos) return "";
  if (sl == 0) return "/";
  return p.substr(0, sl);
}

bool isWritablePath(const std::string& p) {
  if (p.empty()) return false;
  if (::access(p.c_str(), F_OK) == 0) {
    return ::access(p.c_str(), W_OK) == 0;
  }
  std::string dir = dirnameOf(p);
  if (dir.empty()) return false;
  return ::access(dir.c_str(), W_OK) == 0;
}

std::string ensureYabExt(const std::string& raw) {
  std::string clean;
  for (char c : trimAscii(raw)) {
    if (c == '/' || c == '\\') continue;
    clean.push_back(c);
  }
  if (clean.empty()) clean = "program.yab";
  std::string low = toLowerAscii(clean);
  if (low.size() < 4 || low.substr(low.size() - 4) != ".yab") {
    clean += ".yab";
  }
  return clean;
}

std::string fitTextWidth(int fontRole, const std::string& s, int maxW) {
  if (maxW <= 4 || neoui_text_width(fontRole, s.c_str()) <= maxW) return s;
  std::string out = s;
  while (out.size() > 2 &&
         neoui_text_width(fontRole, (out + "..").c_str()) > maxW) {
    size_t prev = prevUtf8(out, out.size());
    out.resize(prev);
  }
  return out + "..";
}

std::vector<YabFileChoice> scanYabFiles(const std::string& extraDir) {
  std::vector<YabFileChoice> out;
  std::vector<std::string> seen;

  auto scanDir = [&](const std::string& dir, const char* badge, bool ro) {
    DIR* d = ::opendir(dir.c_str());
    if (!d) return;
    struct dirent* ent = nullptr;
    std::vector<YabFileChoice> dirList;
    while ((ent = ::readdir(d)) != nullptr) {
      std::string name = ent->d_name;
      if (name.size() <= 4 || name[0] == '.') continue;
      std::string low = toLowerAscii(name);
      if (low.substr(low.size() - 4) != ".yab") continue;
      std::string full = dir + "/" + name;
      struct stat st {};
      if (::stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
      if (std::find(seen.begin(), seen.end(), full) != seen.end()) continue;
      seen.push_back(full);
      std::string desc = std::to_string(st.st_size) + " B";
      if (ro) desc += " (read-only)";
      dirList.push_back({full, name, badge, desc, ro});
    }
    ::closedir(d);
    std::sort(dirList.begin(), dirList.end(),
              [](const YabFileChoice& a, const YabFileChoice& b) {
                return toLowerAscii(a.name) < toLowerAscii(b.name);
              });
    out.insert(out.end(), dirList.begin(), dirList.end());
  };

  if (!extraDir.empty() && extraDir != getProjectsDir() &&
      extraDir != "/usr/lib" && extraDir != "/home/user/Projects") {
    scanDir(extraDir, "DIR", !isWritablePath(extraDir));
  }
  scanDir(getProjectsDir(), "PRJ", false);
  for (const char* sdkName : {"neoui.yab", "neonet.yab"}) {
    std::string p = std::string("/usr/lib/") + sdkName;
    if (::access(p.c_str(), R_OK) == 0 &&
        std::find(seen.begin(), seen.end(), p) == seen.end()) {
      seen.push_back(p);
      out.push_back({p, sdkName, "SDK", "Read-only SDK wrapper", true});
    }
  }
  return out;
}

int xyab_run_main(int argc, char** argv) {
  bool isPreload = false;
  std::string cliArg;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i] ? argv[i] : "";
    if (a == "--preload") isPreload = true;
    else if (!a.empty() && cliArg.empty()) cliArg = a;
  }
  // Never stay resident under --preload (0.0 MB idle RAM) or in Duress Mode
  if (isPreload || isDuressMode()) return 0;

  std::setlocale(LC_ALL, "");
  std::setlocale(LC_NUMERIC, "C");
  std::signal(SIGTERM, handleSignal);
  std::signal(SIGINT, handleSignal);

  int lockFd = acquirePluginDaemonLock("yab");
  if (lockFd < 0) {
    if (cliArg == "close") {
      sendPluginCommand("yab", "CLOSE");
    } else if (!cliArg.empty()) {
      sendPluginCommand("yab", "OPEN " + cliArg);
    } else {
      sendPluginCommand("yab", "OPEN");
    }
    return 0;
  }

  const std::string daemonPidPath = getPluginDaemonPidPath("yab");
  const std::string activePidPath = getRuntimeFile("xyab.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));

  int fifoFd = setupPluginDaemonFifo("yab");
  std::string fifoCarry;

  std::unique_ptr<NeoWindow> neo = std::make_unique<NeoWindow>();
  if (!neo->create("xyab", "XYab", _("Yabasic IDE"))) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(getPluginFifoPath("yab").c_str());
    ::unlink(daemonPidPath.c_str());
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
    return 1;
  }
  neo->bindAsActiveContext();
  initPluginI18n(&neo->theme);
  neoui_set_chord_xdrawer(1);

  YabBuffer buf;
  IdeInputMode ideMode = IdeInputMode::Yab;
  IdeOverlay overlay = IdeOverlay::Closed;
  PendingCloseTarget closeTarget = PendingCloseTarget::ExitIde;
  std::string pendingOpenPath;
  int pendingTemplateIdx = 0;
  bool pendingSaveCloses = false;

  // Layout constants (240x296)
  constexpr int kHdrH = 28;
  constexpr int kGutterW = 26;
  constexpr int kCodeX = 29;
  constexpr int kCodeW = 205;
  constexpr int kRowH = 19;
  constexpr int kVisRows = 10;
  constexpr int kCodeY = kHdrH;
  constexpr int kDeck1Y = kCodeY + kVisRows * kRowH;  // 218
  constexpr int kDeckH = 26;
  constexpr int kDeck2Y = kDeck1Y + kDeckH;           // 244
  int scrollRow = 0;

  // Cache user subs dynamically on buffer change
  std::vector<YabSymbol> userSubs;
  auto refreshUserSubs = [&]() { userSubs = scanUserSubs(buf.lines); };

  // #YAB T9 predictor state
  std::string yabDigits;
  bool yabStringFilter = false;
  std::vector<YabCandidate> yabCands;
  int yabCandSel = 0;
  int yabCandScroll = 0;

  // #YAB idle "Next:" suggestion bar state (* activates/cycles)
  bool nextBarActive = false;
  int nextBarSel = 0;
  int nextBarScroll = 0;
  auto resetNextBar = [&]() {
    nextBarActive = false;
    nextBarSel = 0;
    nextBarScroll = 0;
  };

  // Manual / idle multi-tap state
  int tapDigit = -1;  // -1 none, 0..9 or 10(*)
  int tapCycle = 0;
  int64_t tapMs = 0;
  bool tapIdleYab = false;  // distinguishing #YAB idle punctuation tap vs alpha/sym

  // Modal states
  int menuSel = 0;
  int catTab = 0;
  int catSel = 0;
  int catScroll = 0;
  std::vector<YabFileChoice> fileChoices;
  int openSel = 0;
  int openScroll = 0;
  int tplSel = 0;
  int confirmSel = 0;  // 0=Save, 1=Discard, 2=Cancel
  std::string gotoBuf;
  size_t gotoCursor = 0;

  // Child terminal runner state
  pid_t runPid = -1;
  int runPidFd = -1;
  bool visible = false;

  auto syncScroll = [&]() {
    buf.clampCursor();
    if (buf.cursorRow < scrollRow) scrollRow = buf.cursorRow;
    if (buf.cursorRow >= scrollRow + kVisRows) {
      scrollRow = buf.cursorRow - kVisRows + 1;
    }
    int maxSc = std::max(0, static_cast<int>(buf.lines.size()) - kVisRows);
    scrollRow = std::clamp(scrollRow, 0, maxSc);
  };

  auto refreshT9Candidates = [&]() {
    refreshUserSubs();
    if (yabDigits.empty()) {
      yabCands.clear();
      yabCandSel = 0;
      yabCandScroll = 0;
      return;
    }
    YabEditContext ctx =
        analyzeEditContext(buf.lines, buf.cursorRow, buf.cursorCol);
    yabCands = queryYabT9(yabDigits, yabStringFilter, ctx, userSubs);
    yabCandSel = 0;
    yabCandScroll = 0;
  };

  auto commitPendingTap = [&]() {
    if (tapDigit == -1) return;
    buf.clampCursor();
    std::string& ln = buf.lines[buf.cursorRow];
    char lastCh = (buf.cursorCol > 0 && buf.cursorCol <= ln.size())
                      ? ln[buf.cursorCol - 1]
                      : 0;
    bool inStrOrCom = isCursorInStringOrComment(ln, buf.cursorCol);
    tapDigit = -1;
    tapCycle = 0;
    tapMs = 0;
    tapIdleYab = false;
    if (inStrOrCom || lastCh == 0) return;
    if (lastCh == '(' && (buf.cursorCol >= ln.size() || ln[buf.cursorCol] != ')')) {
      ln.insert(buf.cursorCol, ")");
    } else if (lastCh == '$') {
      (void)buf.tryExpandManualFunction('$', userSubs);
    } else if (lastCh == ')' && buf.cursorCol < ln.size() &&
               ln[buf.cursorCol] == ')') {
      ln.erase(buf.cursorCol, 1);
    }
  };

  auto saveSession = [&]() {
    int fd = ::open(getSessionPath().c_str(),
                     O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
      std::string row = buf.filePath + "\t" + std::to_string(buf.cursorRow) +
                        "\t" + std::to_string(buf.cursorCol) + "\t" +
                        std::to_string(buf.modified ? 1 : 0) + "\t" +
                        std::to_string(static_cast<int>(ideMode)) + "\n";
      (void)::write(fd, row.data(), row.size());
      ::close(fd);
    }
    if (buf.modified || buf.filePath.empty()) {
      int dfd = ::open(getDraftPath().c_str(),
                        O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
      if (dfd >= 0) {
        std::string all;
        for (const auto& ln : buf.lines) {
          all += ln;
          all.push_back('\n');
        }
        (void)::write(dfd, all.data(), all.size());
        ::close(dfd);
      }
    }
  };

  auto loadSession = [&]() {
    std::ifstream ifs(getSessionPath());
    if (!ifs.is_open()) {
      buf.setTextContent(getYabTemplate(0), false);
      refreshUserSubs();
      return;
    }
    std::string line;
    if (!std::getline(ifs, line)) {
      buf.setTextContent(getYabTemplate(0), false);
      refreshUserSubs();
      return;
    }
    std::vector<std::string> parts;
    std::istringstream iss(line);
    std::string part;
    while (std::getline(iss, part, '\t')) parts.push_back(part);

    std::string spath = (parts.size() >= 1) ? parts[0] : "";
    int srow = (parts.size() >= 2) ? std::atoi(parts[1].c_str()) : 0;
    int scol = (parts.size() >= 3) ? std::atoi(parts[2].c_str()) : 0;
    bool sdirty = (parts.size() >= 4) ? (std::atoi(parts[3].c_str()) != 0) : false;
    int smode = (parts.size() >= 5) ? std::atoi(parts[4].c_str()) : 0;
    if (smode >= 0 && smode <= 4) ideMode = static_cast<IdeInputMode>(smode);

    bool loaded = false;
    if (sdirty && ::access(getDraftPath().c_str(), R_OK) == 0) {
      if (buf.loadFromFile(getDraftPath())) {
        buf.filePath = spath;
        buf.modified = true;
        loaded = true;
      }
    } else if (!spath.empty() && ::access(spath.c_str(), R_OK) == 0) {
      loaded = buf.loadFromFile(spath);
    }
    if (!loaded) {
      buf.setTextContent(getYabTemplate(0), false);
    }
    buf.cursorRow = srow;
    buf.cursorCol = static_cast<size_t>(std::max(0, scol));
    syncScroll();
    refreshUserSubs();
  };

  auto openPathInIde = [&](const std::string& p) {
    if (p.empty()) return;
    std::string err;
    if (buf.loadFromFile(p, &err)) {
      yabDigits.clear();
      yabCands.clear();
      tapDigit = -1;
      resetNextBar();
      overlay = IdeOverlay::Closed;
      syncScroll();
      refreshUserSubs();
      neoui_show_toast(trFmt(_("Opened %s"), basenameOf(p).c_str()).c_str(), 1200);
    } else {
      neoui_show_toast(err.c_str(), 1500);
    }
  };

  auto saveCurrentBuffer = [&](bool* needModal = nullptr) -> bool {
    if (needModal) *needModal = false;
    if (buf.filePath.empty() || !isWritablePath(buf.filePath)) {
      if (needModal) *needModal = true;
      return false;
    }
    std::string err;
    if (buf.saveToFile(buf.filePath, &err)) {
      saveSession();
      neoui_show_toast(trFmt(_("Saved %s"), basenameOf(buf.filePath).c_str()).c_str(), 1200);
      return true;
    }
    neoui_show_toast(err.c_str(), 1500);
    return false;
  };

  auto closeAndExit = [&]() {
    commitPendingTap();
    saveSession();
    if (visible) {
      neoui_hide();
      visible = false;
    }
    ::unlink(activePidPath.c_str());
    gRunning = 0;
  };

  auto showWindow = [&](const std::string& openPath) {
    if (!openPath.empty() && openPath != "close") {
      if (buf.modified && buf.filePath != openPath) {
        pendingOpenPath = openPath;
        closeTarget = PendingCloseTarget::OpenFile;
        confirmSel = 0;
        overlay = IdeOverlay::ConfirmClose;
      } else {
        openPathInIde(openPath);
      }
    }
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
    neoui_show();
    neoui_raise_and_grab();
    visible = true;
    refreshUserSubs();
  };

  auto startTerminalRun = [&]() {
    if (runPid > 0) return;
    commitPendingTap();
    yabDigits.clear();
    yabCands.clear();
    resetNextBar();

    // Pre-check static syntax locally only to warn/clear stale markers cleanly
    std::string runPath;
    std::string runDir = getProjectsDir();
    if (!buf.filePath.empty() && isWritablePath(buf.filePath)) {
      std::string err;
      if (buf.saveToFile(buf.filePath, &err)) {
        runPath = buf.filePath;
        std::string d = dirnameOf(runPath);
        if (!d.empty()) runDir = d;
      }
    }
    if (runPath.empty()) {
      runPath = getScratchRunPath();
      int sfd = ::open(runPath.c_str(),
                        O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
      if (sfd >= 0) {
        std::string all;
        for (const auto& ln : buf.lines) {
          all += ln;
          all.push_back('\n');
        }
        (void)::write(sfd, all.data(), all.size());
        ::close(sfd);
      }
      if (!buf.filePath.empty()) {
        std::string d = dirnameOf(buf.filePath);
        if (!d.empty() && ::access(d.c_str(), R_OK | X_OK) == 0) runDir = d;
      }
    }

    const std::string errLog = getRunErrPath();
    const std::string rcLog = getRunRcPath();
    ::unlink(errLog.c_str());
    ::unlink(rcLog.c_str());
    saveSession();

    if (visible) {
      neoui_hide();
      visible = false;
    }
    ::unlink(activePidPath.c_str());

    YabRunMode runMode = classifyYabRunMode(buf.lines);
    pid_t pid = ::fork();
    if (pid == 0) {
      ::setenv("XYAB_RUN_PATH", runPath.c_str(), 1);
      ::setenv("XYAB_RUN_DIR", runDir.c_str(), 1);
      ::setenv("XYAB_ERR_LOG", errLog.c_str(), 1);
      ::setenv("XYAB_RC_LOG", rcLog.c_str(), 1);
      if (::access("/usr/lib/libyab-x11.so", R_OK) == 0) {
        const char* cur = std::getenv("LD_PRELOAD");
        std::string preload = "/usr/lib/libyab-x11.so";
        if (cur && cur[0] &&
            std::string(cur).find("libyab-x11.so") == std::string::npos) {
          preload += " ";
          preload += cur;
        }
        ::setenv("LD_PRELOAD", preload.c_str(), 1);
      }
      if (runMode == YabRunMode::DirectGui) {
        int devNull = ::open("/dev/null", O_RDWR);
        if (devNull >= 0) {
          ::dup2(devNull, STDIN_FILENO);
          ::dup2(devNull, STDOUT_FILENO);
          if (devNull > STDERR_FILENO) ::close(devNull);
        }
        const char* shellCmd =
            "cd \"$XYAB_RUN_DIR\" && "
            "/usr/bin/yabasic \"$XYAB_RUN_PATH\" </dev/null >/dev/null "
            "2>\"$XYAB_ERR_LOG\"; "
            "rc=$?; printf '%d' \"$rc\" >\"$XYAB_RC_LOG\"; exit \"$rc\"";
        const char* args[] = {"/bin/sh", "-c", shellCmd, nullptr};
        ::execv("/bin/sh", const_cast<char* const*>(args));
      } else if (runMode == YabRunMode::WindowPty) {
        const char* shellCmd =
            "cd \"$XYAB_RUN_DIR\" && "
            "/usr/bin/yabasic \"$XYAB_RUN_PATH\" 2>\"$XYAB_ERR_LOG\"; "
            "rc=$?; printf '%d' \"$rc\" >\"$XYAB_RC_LOG\"; "
            "if [ \"$rc\" -ne 0 ] || [ -s \"$XYAB_ERR_LOG\" ]; then "
            "  cat \"$XYAB_ERR_LOG\" >&2; "
            "  printf '\\n[Yabasic exited (%d) - press Enter]' \"$rc\"; "
            "  read -r _ </dev/tty; "
            "fi";
        const char* args[] = {"st", "-t", "Yabasic", "-e", "/bin/sh", "-c",
                              shellCmd, nullptr};
        ::execvp("st", const_cast<char* const*>(args));
      } else {
        const char* shellCmd =
            "cd \"$XYAB_RUN_DIR\" && "
            "/usr/bin/yabasic \"$XYAB_RUN_PATH\" 2>\"$XYAB_ERR_LOG\"; "
            "rc=$?; printf '%d' \"$rc\" >\"$XYAB_RC_LOG\"; "
            "if [ -s \"$XYAB_ERR_LOG\" ]; then cat \"$XYAB_ERR_LOG\" >&2; fi; "
            "printf '\\n[Yabasic exited (%d) - press Enter]' \"$rc\"; "
            "read -r _ </dev/tty";
        const char* args[] = {"st", "-t", "Yabasic", "-e", "/bin/sh", "-c",
                              shellCmd, nullptr};
        ::execvp("st", const_cast<char* const*>(args));
      }
      ::_exit(127);
    }
    if (pid > 0) {
      runPid = pid;
#ifdef SYS_pidfd_open
      runPidFd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
#else
      runPidFd = -1;
#endif
    } else {
      showWindow("");
      neoui_show_toast(_("Failed to launch st"), 1500);
    }
  };

  auto handleRunChildExit = [&]() {
    if (runPid <= 0) return;
    int st = 0;
    pid_t r = ::waitpid(runPid, &st, WNOHANG);
    if (r <= 0) return;
    runPid = -1;
    if (runPidFd >= 0) {
      ::close(runPidFd);
      runPidFd = -1;
    }

    int yabRc = 0;
    {
      std::ifstream rf(getRunRcPath());
      if (rf.is_open()) rf >> yabRc;
    }
    std::string errText;
    {
      std::ifstream ef(getRunErrPath());
      if (ef.is_open()) {
        std::ostringstream ss;
        ss << ef.rdbuf();
        errText = ss.str();
      }
    }

    showWindow("");
    int eln = parseYabErrorLine(errText);
    if (yabRc != 0 || eln > 0) {
      if (eln > 0) {
        buf.errorLine = eln;
        buf.jumpToLine(eln);
        syncScroll();
      }
      std::string msg = firstMeaningfulErrorLine(errText);
      if (msg.empty()) msg = trFmt(_("Exited with code %d"), yabRc);
      neoui_show_toast(msg.c_str(), 2600);
    } else {
      buf.errorLine = 0;
      neoui_show_toast(_("Run finished (OK)"), 1200);
    }
  };

  auto insertSelectedYabCandidate = [&]() {
    if (yabCands.empty()) return;
    const auto& cand = yabCands[std::clamp(
        yabCandSel, 0, static_cast<int>(yabCands.size()) - 1)];
    buf.applyCandidate(cand.sym);
    yabDigits.clear();
    yabStringFilter = false;
    yabCands.clear();
    yabCandSel = 0;
    yabCandScroll = 0;
    syncScroll();
    refreshUserSubs();
  };

  auto commitTapInsert = [&](int keyIdx, const char* const table[11],
                             bool isUpper, bool idleYab) {
    const char* tbl = nullptr;
    if (idleYab) {
      tbl = kYabTapIdle1;
    } else {
      tbl = table[keyIdx];
    }
    size_t tlen = std::strlen(tbl);
    if (tlen == 0) return;
    int64_t now = nowMs();
    bool sameTap =
        (tapDigit == keyIdx && tapIdleYab == idleYab && (now - tapMs) <= 850);
    char ch = 0;
    if (sameTap) {
      tapCycle = (tapCycle + 1) % static_cast<int>(tlen);
      ch = tbl[tapCycle];
      if (isUpper && ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 32);
      buf.replaceTrailingCharForMultiTap(ch);
    } else {
      commitPendingTap();
      tapDigit = keyIdx;
      tapCycle = 0;
      tapIdleYab = idleYab;
      ch = tbl[0];
      if (isUpper && ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 32);
      buf.insertChar(ch, userSubs, true);
    }
    tapMs = now;
    syncScroll();
  };

  auto drawModeBadge = [&](int rightX) {
    const char* lbl = "#YAB";
    int colRole = NEO_TEXT_YELLOW;
    if (isExternalKeyboardActive()) {
      lbl = "KBD";
      colRole = NEO_TEXT_GREEN;
    } else if (ideMode == IdeInputMode::Lower) {
      lbl = "#abc";
      colRole = NEO_TEXT_BLUE;
    } else if (ideMode == IdeInputMode::Num) {
      lbl = "#123";
      colRole = NEO_TEXT_ORANGE;
    } else if (ideMode == IdeInputMode::Sym) {
      lbl = "#Sym";
      colRole = NEO_TEXT_ORANGE;
    } else if (ideMode == IdeInputMode::Upper) {
      lbl = "#ABC";
      colRole = NEO_TEXT_BLUE;
    }
    int bw = neoui_text_width(NEO_FONT_SMALL, lbl) + 8;
    int bx = rightX - bw;
    const auto& sp = neo->theme.spec;
    neoui_fill_rect(bx, 4, bw, 20,
                    (ideMode == IdeInputMode::Yab) ? sp.bgInputFocus : sp.bgButton);
    neoui_draw_rect(bx, 4, bw, 20,
                    (ideMode == IdeInputMode::Yab) ? sp.accent : sp.border);
    neoui_draw_text_centered(NEO_FONT_SMALL, colRole, bx, 4, bw, 20, lbl);
    return bx;
  };

  auto colorRoleForToken = [&](YabColorRole r, bool isCurRow) -> int {
    switch (r) {
      case YabColorRole::Comment: return NEO_TEXT_MUTED;
      case YabColorRole::String: return NEO_TEXT_GREEN;
      case YabColorRole::Number: return NEO_TEXT_ORANGE;
      case YabColorRole::Keyword: return NEO_TEXT_YELLOW;
      case YabColorRole::Builtin: return NEO_TEXT_BLUE;
      case YabColorRole::Sdk: return NEO_TEXT_ORANGE;
      case YabColorRole::Punct:
        return isCurRow ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT;
      case YabColorRole::Default:
      default:
        return isCurRow ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT;
    }
  };

  auto render = [&]() {
    if (!visible) return;
    syncScroll();
    neoui_begin_frame();
    const auto& sp = neo->theme.spec;

    // 1. Header bar (y=0..27)
    neoui_fill_rect(0, 0, NEO_WIN_W, kHdrH, sp.bgHeader);
    neoui_draw_line(0, kHdrH - 1, NEO_WIN_W, kHdrH - 1, sp.border);
    neoui_draw_text(NEO_FONT_ICON,
                    buf.modified ? NEO_TEXT_ORANGE : NEO_TEXT_YELLOW, 5, 0,
                    kHdrH, kIconTerm, -1);

    int badgeLeft = drawModeBadge(NEO_WIN_W - 4);
    std::string posStr = std::to_string(buf.cursorRow + 1) + ":" +
                         std::to_string(buf.cursorCol + 1);
    int posW = neoui_text_width(NEO_FONT_SMALL, posStr.c_str());
    int posX = badgeLeft - posW - 5;
    neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, posX, 0, kHdrH,
                    posStr.c_str(), -1);

    std::string nameStr =
        buf.filePath.empty() ? "untitled.yab" : basenameOf(buf.filePath);
    if (buf.modified) nameStr = "*" + nameStr;
    std::string fitName = fitTextWidth(NEO_FONT_MAIN, nameStr, posX - 28);
    neoui_draw_text(NEO_FONT_MAIN, NEO_TEXT_WHITE, 24, 0, kHdrH,
                    fitName.c_str(), std::max(24, posX - 26));

    // 2. Code viewport (y=28..217)
    neoui_fill_rect(0, kCodeY, kGutterW, kVisRows * kRowH, sp.bgAltOdd);
    neoui_draw_line(kGutterW, kCodeY, kGutterW, kDeck1Y - 1, sp.divider);

    bool anyTapActive = (tapDigit != -1);
    bool showNextHints =
        (ideMode == IdeInputMode::Yab && yabDigits.empty() && !anyTapActive);
    std::vector<const YabSymbol*> idleHints;
    if (showNextHints) {
      YabEditContext idleCtx =
          analyzeEditContext(buf.lines, buf.cursorRow, buf.cursorCol);
      idleHints = getIdleHintSuggestions(idleCtx, userSubs);
      if (idleHints.empty()) {
        resetNextBar();
      } else {
        nextBarSel =
            std::clamp(nextBarSel, 0, static_cast<int>(idleHints.size()) - 1);
      }
    }
    std::vector<YabTokenSpan> spans;

    for (int i = 0; i < kVisRows; ++i) {
      int idx = scrollRow + i;
      if (idx >= static_cast<int>(buf.lines.size())) break;
      int ry = kCodeY + i * kRowH;
      bool isCurRow = (idx == buf.cursorRow);
      bool isErrRow = (buf.errorLine > 0 && idx + 1 == buf.errorLine);

      if (isErrRow) {
        neoui_fill_rect(0, ry, kGutterW, kRowH, sp.dangerBg);
        neoui_fill_rect(kGutterW + 1, ry, NEO_WIN_W - kGutterW - 1, kRowH,
                        adjustRgb(sp.dangerBg, -12));
      } else if (isCurRow) {
        neoui_fill_rect(kGutterW + 1, ry, NEO_WIN_W - kGutterW - 1, kRowH,
                        sp.bgInputFocus);
      }

      std::string lnNum = std::to_string(idx + 1);
      neoui_draw_text(NEO_FONT_SMALL,
                      isErrRow ? NEO_TEXT_WHITE
                               : (isCurRow ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED),
                      2, ry, kRowH, lnNum.c_str(), kGutterW - 3);

      const std::string& rawLine = buf.lines[idx];
      size_t sliceStart = 0;
      int cx = 0;
      if (isCurRow) {
        size_t curByte = clampUtf8(rawLine, buf.cursorCol);
        if (curByte > 24) sliceStart = clampUtf8(rawLine, curByte - 24);
        while (sliceStart < curByte) {
          std::string beforeCur = expandTabs2Spaces(
              rawLine.substr(sliceStart, curByte - sliceStart));
          cx = neo->pangoWidth(neo->layoutSmall, beforeCur);
          if (cx <= kCodeW - 8) break;
          sliceStart = nextUtf8(rawLine, sliceStart);
        }
      }

      tokenizeYabLine(rawLine, &spans);
      neoui_set_clip(kGutterW + 1, ry, kCodeW + 4, kRowH);
      std::string dispPrefixCarry;
      size_t carryEnd = sliceStart;
      for (const auto& spn : spans) {
        size_t spEnd = spn.start + spn.len;
        if (spEnd <= sliceStart) continue;
        size_t clStart = std::max(spn.start, sliceStart);
        if (clStart > carryEnd) {
          dispPrefixCarry +=
              expandTabs2Spaces(rawLine.substr(carryEnd, clStart - carryEnd));
          carryEnd = clStart;
        }
        int sx = kCodeX + neo->pangoWidth(neo->layoutSmall, dispPrefixCarry);
        if (sx >= NEO_WIN_W - 4) break;
        std::string tokDisp =
            expandTabs2Spaces(rawLine.substr(clStart, spEnd - clStart));
        dispPrefixCarry += tokDisp;
        carryEnd = spEnd;
        neoui_draw_text(NEO_FONT_SMALL, colorRoleForToken(spn.role, isCurRow),
                        sx, ry, kRowH, tokDisp.c_str(), -1);
      }
      if (isCurRow && overlay == IdeOverlay::Closed) {
        int curX = std::min(NEO_WIN_W - 6, kCodeX + cx);
        neoui_fill_rect(curX, ry + 2, 2, kRowH - 4,
                        (!yabDigits.empty() || nextBarActive || anyTapActive)
                            ? sp.success
                            : sp.accentAlt);
      }
      neoui_reset_clip();
    }
    neoui_draw_scrollbar(236, kCodeY, kVisRows * kRowH,
                         static_cast<int>(buf.lines.size()), kVisRows,
                         scrollRow);

    // 3. Deck 1 (y=218..243): Live #YAB T9 Predictor / Multi-Tap / Hints
    neoui_fill_rect(0, kDeck1Y, NEO_WIN_W, kDeckH, sp.bgSearch);
    neoui_draw_line(0, kDeck1Y, NEO_WIN_W, kDeck1Y, sp.border);
    neoui_draw_line(0, kDeck2Y - 1, NEO_WIN_W, kDeck2Y - 1, sp.border);

    neoui_set_clip(2, kDeck1Y + 1, NEO_WIN_W - 4, kDeckH - 2);
    if (ideMode == IdeInputMode::Yab && !yabDigits.empty()) {
      std::string qTxt = "[" + yabDigits + (yabStringFilter ? "$" : "") + "]";
      int qw = neoui_text_width(NEO_FONT_SMALL, qTxt.c_str()) + 8;
      neoui_fill_rect(4, kDeck1Y + 3, qw, kDeckH - 6, sp.bgInputFocus);
      neoui_draw_rect(4, kDeck1Y + 3, qw, kDeckH - 6, sp.accent);
      neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_YELLOW, 4, kDeck1Y + 3,
                               qw, kDeckH - 6, qTxt.c_str());

      std::string cntTxt =
          yabCands.empty()
              ? "0/0"
              : (std::to_string(yabCandSel + 1) + "/" +
                 std::to_string(yabCands.size()));
      int cntW = neoui_text_width(NEO_FONT_SMALL, cntTxt.c_str()) + 6;
      neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_MUTED, NEO_WIN_W - 4,
                            kDeck1Y + 2, kDeckH - 4, cntTxt.c_str(), cntW);

      int px = 4 + qw + 4;
      int maxPx = NEO_WIN_W - cntW - 6;
      if (yabCands.empty()) {
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_RED, px, kDeck1Y + 2,
                        kDeckH - 4, _("No keyword match"), maxPx - px);
      } else {
        if (yabCandSel < yabCandScroll) yabCandScroll = yabCandSel;
        for (int idx = yabCandScroll;
             idx < static_cast<int>(yabCands.size()) && px < maxPx; ++idx) {
          const auto& c = yabCands[idx];
          std::string lbl = c.sym.name;
          if (c.sym.kind == YabKind::FuncArgs ||
              c.sym.kind == YabKind::FuncZero ||
              c.sym.kind == YabKind::UserSub) {
            lbl += "()";
          }
          int pw = neoui_text_width(NEO_FONT_SMALL, lbl.c_str()) + 10;
          if (idx > yabCandScroll && px + pw > maxPx) break;
          if (idx == yabCandSel && px + pw > maxPx && idx > yabCandScroll) {
            yabCandScroll = idx;
          }
          bool isSel = (idx == yabCandSel);
          int drawW = std::min(pw, maxPx - px);
          neoui_fill_rect(px, kDeck1Y + 3, drawW, kDeckH - 6,
                          isSel ? sp.selBg : sp.bgButton);
          if (isSel) {
            neoui_draw_rect(px, kDeck1Y + 3, drawW, kDeckH - 6, sp.accent);
          }
          int tc = isSel ? NEO_TEXT_WHITE
                         : (c.sym.cat == YabCat::NeoUi ||
                                    c.sym.cat == YabCat::NeoNet
                                ? NEO_TEXT_ORANGE
                                : NEO_TEXT_LIGHT);
          neoui_draw_text_centered(NEO_FONT_SMALL, tc, px, kDeck1Y + 3, drawW,
                                   kDeckH - 6, lbl.c_str());
          px += pw + 3;
        }
      }
    } else if (anyTapActive && tapDigit >= 0 && tapDigit <= 10) {
      const char* tbl = nullptr;
      std::string pref;
      if (tapIdleYab) {
        tbl = kYabTapIdle1;
        pref = "1:";
      } else {
        tbl = (ideMode == IdeInputMode::Sym) ? kSymTap[tapDigit]
                                             : kAlphaTap[tapDigit];
        pref = (tapDigit == 10) ? "*:" : (std::to_string(tapDigit) + ":");
      }
      std::string bar = formatMultiTapBar(
          pref, tbl, tapCycle, ideMode == IdeInputMode::Upper, 7, 22);
      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_YELLOW, 6, kDeck1Y + 2,
                      kDeckH - 4, bar.c_str(), NEO_WIN_W - 12);
    } else if (showNextHints) {
      int hx = 4;
      const char* nextLbl = _("Next:");
      neoui_draw_text(NEO_FONT_SMALL,
                      nextBarActive ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED, hx,
                      kDeck1Y + 2, kDeckH - 4, nextLbl, -1);
      hx += neoui_text_width(NEO_FONT_SMALL, nextLbl) + 5;
      int maxPx = NEO_WIN_W - 4;
      int startIdx = 0;
      if (nextBarActive && !idleHints.empty()) {
        std::string cntTxt = std::to_string(nextBarSel + 1) + "/" +
                             std::to_string(idleHints.size());
        int cntW = neoui_text_width(NEO_FONT_SMALL, cntTxt.c_str()) + 6;
        neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_MUTED, NEO_WIN_W - 4,
                              kDeck1Y + 2, kDeckH - 4, cntTxt.c_str(), cntW);
        maxPx = NEO_WIN_W - cntW - 6;
        if (nextBarSel < nextBarScroll) nextBarScroll = nextBarSel;
        while (nextBarScroll < nextBarSel) {
          int tx = hx;
          bool fits = true;
          for (int k = nextBarScroll; k <= nextBarSel; ++k) {
            std::string kl = idleHints[k]->name;
            if (idleHints[k]->kind == YabKind::FuncArgs ||
                idleHints[k]->kind == YabKind::FuncZero ||
                idleHints[k]->kind == YabKind::UserSub) {
              kl += "()";
            }
            int kw = neoui_text_width(NEO_FONT_SMALL, kl.c_str()) + 8;
            if (k > nextBarScroll && tx + kw > maxPx) {
              fits = false;
              break;
            }
            tx += kw + 3;
          }
          if (fits) break;
          ++nextBarScroll;
        }
        startIdx = nextBarScroll;
      }
      for (int idx = startIdx;
           idx < static_cast<int>(idleHints.size()) && hx < maxPx; ++idx) {
        const YabSymbol* hs = idleHints[idx];
        std::string lbl = hs->name;
        if (hs->kind == YabKind::FuncArgs || hs->kind == YabKind::FuncZero ||
            hs->kind == YabKind::UserSub) {
          lbl += "()";
        }
        int pw = neoui_text_width(NEO_FONT_SMALL, lbl.c_str()) + 8;
        if (idx > startIdx && hx + pw > maxPx) break;
        bool isSel = (nextBarActive && idx == nextBarSel);
        int drawW = std::min(pw, maxPx - hx);
        neoui_fill_rect(hx, kDeck1Y + 4, drawW, kDeckH - 8,
                        isSel ? sp.selBg : sp.bgButton);
        if (isSel) {
          neoui_draw_rect(hx, kDeck1Y + 4, drawW, kDeckH - 8, sp.accent);
        }
        int tc = isSel
                     ? NEO_TEXT_WHITE
                     : ((hs->cat == YabCat::NeoUi ||
                         hs->cat == YabCat::NeoNet ||
                         hs->kind == YabKind::UserSub)
                            ? NEO_TEXT_ORANGE
                            : NEO_TEXT_LIGHT);
        neoui_draw_text_centered(NEO_FONT_SMALL, tc, hx, kDeck1Y + 4, drawW,
                                 kDeckH - 8, lbl.c_str());
        hx += drawW + 4;
      }
    } else {
      const char* modeHint =
          (ideMode == IdeInputMode::Num)
              ? _("0-9:Digits  *:Dot(.)  0/Spc  #:Mode")
              : ((ideMode == IdeInputMode::Sym)
                     ? _("0-9/*:Symbols  Right:Commit  #:Mode")
                     : _("2-9:Letters  1/*:Punct/Ops  0:Space"));
      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 6, kDeck1Y + 2,
                      kDeckH - 4, modeHint, NEO_WIN_W - 12);
    }
    neoui_reset_clip();

    // 4. Deck 2 (y=244..269): Signature / Enclosing Call-Tip / Legend
    neoui_fill_rect(0, kDeck2Y, NEO_WIN_W, kDeckH, sp.bgAltEven);
    neoui_draw_line(0, NEO_WIN_H - NEO_SOFTBAR_H - 1, NEO_WIN_W,
                    NEO_WIN_H - NEO_SOFTBAR_H - 1, sp.border);
    if (ideMode == IdeInputMode::Yab && !yabDigits.empty() && !yabCands.empty()) {
      const auto& selSym = yabCands[std::clamp(
          yabCandSel, 0, static_cast<int>(yabCands.size()) - 1)].sym;
      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_YELLOW, 6, kDeck2Y + 2,
                      kDeckH - 4, selSym.signature.c_str(), NEO_WIN_W - 12);
    } else if (showNextHints && nextBarActive && !idleHints.empty()) {
      const YabSymbol* selHint = idleHints[std::clamp(
          nextBarSel, 0, static_cast<int>(idleHints.size()) - 1)];
      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_YELLOW, 6, kDeck2Y + 2,
                      kDeckH - 4, selHint->signature.c_str(), NEO_WIN_W - 12);
    } else {
      std::string encSig = findEnclosingCallSignature(
          buf.lines[buf.cursorRow], buf.cursorCol, userSubs);
      if (!encSig.empty()) {
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_BLUE, 6, kDeck2Y + 2,
                        kDeckH - 4, encSig.c_str(), NEO_WIN_W - 12);
      } else if (ideMode == IdeInputMode::Yab) {
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 6, kDeck2Y + 2,
                        kDeckH - 4, _("2-9:T9  *:Next  1:Sym/$  0:Spc  Call:Run"),
                        NEO_WIN_W - 12);
      } else {
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 6, kDeck2Y + 2,
                        kDeckH - 4, _("#:Mode  OK:Newline  *:Sym  Call:Run"),
                        NEO_WIN_W - 12);
      }
    }

    // 5. Softkeys (y=270..295)
    if (ideMode == IdeInputMode::Yab &&
        (!yabDigits.empty() || (nextBarActive && !idleHints.empty()))) {
      neoui_draw_softkeys(_("Catalog"), _("INSERT"), _("Cancel"));
    } else if (anyTapActive) {
      neoui_draw_softkeys(_("Menu"), _("Commit"), _("Del"));
    } else {
      neoui_draw_softkeys(_("Menu"), _("NEWLINE"), _("Back"));
    }

    // 6. Active Overlays / Modals
    if (overlay == IdeOverlay::Menu) {
      const char* mItems =
          "Run in Terminal|Validate Syntax|Keyword Catalog|Save File|"
          "Save As...|Open .yab File|New / Templates|Go to Line|"
          "Undo Edit|Indent (+2)|Dedent (-2)|Duplicate Line|"
          "Delete Line|Exit IDE";
      const char* mIcons =
          "term|check|list|save|edit|folder_open|plus|sort|undo|indent|dedent|"
          "copy|trash|close";
      static const char* const kYabMenuPot[] = {
          N_("Run in Terminal"), N_("Validate Syntax"), N_("Keyword Catalog"),
          N_("Save File"), N_("Save As..."), N_("Open .yab File"),
          N_("New / Templates"), N_("Go to Line"), N_("Undo Edit"),
          N_("Indent (+2)"), N_("Dedent (-2)"), N_("Duplicate Line"),
          N_("Delete Line"), N_("Exit IDE"),
      };
      (void)kYabMenuPot;
      std::string trMenu;
      {
        std::istringstream iss(mItems);
        std::string tok;
        bool first = true;
        while (std::getline(iss, tok, '|')) {
          if (!first) trMenu.push_back('|');
          trMenu += neoui_tr(tok.c_str());
          first = false;
        }
      }
      neoui_draw_menu_popup(trMenu.c_str(), mIcons, menuSel, 7);

    } else if (overlay == IdeOverlay::Catalog) {
      static const char* const kCatLong[6] = {
          N_("Keywords & Flow"), N_("Math & Bitwise"), N_("Strings"),
          N_("Files, Gfx & FFI"), N_("NeoUI SDK"), N_("NeoNet SDK")};
      static const char* const kCatTabs[6] = {
          N_("Flow"), N_("Math"), N_("Str"), N_("I/O"), N_("UI"), N_("Net")};
      static const char* const kCatShort[6] = {
          N_("Flw"), N_("Mth"), N_("Str"), N_("I/O"), N_("UI"), N_("Net")};
      std::string cTitle =
          trFmt(_("Catalog · %s"), _(kCatLong[std::clamp(catTab, 0, 5)]));
      neoui_draw_modal_box(6, 28, 228, 238, kIconList, NEO_TEXT_YELLOW,
                           cTitle.c_str());

      const int barX = 12, barY = 59, barW = 216, barH = 21;
      neoui_set_clip(barX, barY, barW, barH);
      neoui_fill_rect(barX, barY, barW, barH, sp.bgHeader);
      for (int i = 0; i < 6; ++i) {
        int cx = barX + (i * barW) / 6;
        int cw = barX + ((i + 1) * barW) / 6 - cx;
        bool act = (i == catTab);
        if (act) {
          neoui_fill_rect(cx, barY, cw, barH - 1, sp.selBg);
          neoui_fill_rect(cx, barY + barH - 2, cw, 2, sp.accent);
        }
        const char* tabLbl = _(kCatTabs[i]);
        const char* lbl =
            (neoui_text_width(NEO_FONT_SMALL, tabLbl) > cw - 2)
                ? _(kCatShort[i])
                : tabLbl;
        neoui_draw_text_centered(NEO_FONT_SMALL,
                                 act ? NEO_TEXT_WHITE : NEO_TEXT_MUTED,
                                 cx, barY, cw, barH - 2, lbl);
      }
      neoui_draw_line(barX, barY + barH - 1, barX + barW, barY + barH - 1,
                      sp.border);
      neoui_reset_clip();

      auto items = getCatalogSymbolsForCategory(static_cast<YabCat>(catTab));
      const int pY = 83, pRowH = 27, pVis = 6;
      int tot = static_cast<int>(items.size());
      catSel = std::clamp(catSel, 0, std::max(0, tot - 1));
      if (catSel < catScroll) catScroll = catSel;
      if (catSel >= catScroll + pVis) catScroll = catSel - pVis + 1;
      catScroll = std::clamp(catScroll, 0, std::max(0, tot - pVis));

      for (int i = 0; i < pVis; ++i) {
        int idx = catScroll + i;
        if (idx >= tot) break;
        int ry = pY + i * pRowH;
        bool isSel = (idx == catSel);
        const YabSymbol* s = items[idx];
        neoui_fill_rect(12, ry, 208, pRowH - 1,
                        isSel ? sp.selBg
                              : ((i % 2 == 0) ? sp.bgAltEven : sp.bgAltOdd));
        if (isSel) neoui_draw_rect(12, ry, 208, pRowH - 1, sp.accent);
        std::string nm = s->name;
        if (s->kind == YabKind::FuncArgs || s->kind == YabKind::FuncZero) {
          nm += "()";
        }
        neoui_draw_text(NEO_FONT_SMALL,
                        isSel ? NEO_TEXT_WHITE : NEO_TEXT_YELLOW, 15, ry + 1,
                        14, fitTextWidth(NEO_FONT_SMALL, nm, 200).c_str(), -1);
        neoui_draw_text(NEO_FONT_SMALL,
                        isSel ? NEO_TEXT_LIGHT : NEO_TEXT_MUTED, 15, ry + 14,
                        12, fitTextWidth(NEO_FONT_SMALL, s->doc, 200).c_str(),
                        -1);
      }
      neoui_draw_scrollbar(223, pY, pVis * pRowH, tot, pVis, catScroll);
      neoui_draw_softkeys(_("Insert"), _("INSERT"), _("Close"));

    } else if (overlay == IdeOverlay::OpenFile) {
      neoui_draw_modal_box(8, 36, 224, 218, kIconFolderOpen, NEO_TEXT_YELLOW,
                           _("Open .yab File"));
      const int ly = 70, rh = 38, vis = 4;
      int tot = static_cast<int>(fileChoices.size());
      openSel = std::clamp(openSel, 0, std::max(0, tot - 1));
      if (openSel < openScroll) openScroll = openSel;
      if (openSel >= openScroll + vis) openScroll = openSel - vis + 1;
      openScroll = std::clamp(openScroll, 0, std::max(0, tot - vis));
      for (int i = 0; i < vis; ++i) {
        int idx = openScroll + i;
        if (idx >= tot) break;
        const auto& fc = fileChoices[idx];
        neoui_draw_list_row(i, ly + i * rh, rh, (idx == openSel) ? 1 : 0,
                            kIconFile,
                            fc.readOnly ? NEO_TEXT_BLUE : NEO_TEXT_YELLOW,
                            fitTextWidth(NEO_FONT_MAIN, fc.name, 148).c_str(),
                            fc.desc.c_str(), fc.badge.c_str());
      }
      neoui_draw_scrollbar(224, ly, vis * rh, tot, vis, openScroll);
      neoui_draw_softkeys(_("Open"), _("OPEN"), _("Cancel"));

    } else if (overlay == IdeOverlay::Templates) {
      static const char* const kTplTitles[5] = {
          N_("Blank Script"), N_("Console Loop"), N_("NeoUI 240x320 App"),
          N_("NeoNet HTTPS Client"), N_("X11 Graphics Demo")};
      static const char* const kTplSubs[5] = {
          N_("Empty new .yab file"), N_("Print & counted for loop"),
          N_("240x320 native NeoUI starter"), N_("HTTPS GET via neonet"),
          N_("open window + circles")};
      neoui_draw_modal_box(8, 36, 224, 218, kIconPlus, NEO_TEXT_GREEN,
                           _("New From Template"));
      for (int i = 0; i < 5; ++i) {
        neoui_draw_list_row(i, 68 + i * 35, 35, (i == tplSel) ? 1 : 0,
                            kIconFile, NEO_TEXT_YELLOW, _(kTplTitles[i]),
                            _(kTplSubs[i]), "");
      }
      neoui_draw_softkeys(_("Create"), _("NEW"), _("Cancel"));

    } else if (overlay == IdeOverlay::SaveAs) {
      neoui_draw_modal_box(8, 52, 224, 184, kIconEdit, NEO_TEXT_GREEN,
                           _("Save File As"));
      neoui_draw_input_box(16, 90, 208, 42, 1, _("Filename in ~/Projects/"),
                           neoui_input_get_text(), "my_script.yab", 0);
      neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 14, 138, 212,
                               18, _("[#] Mode  [Right] Commit  [OK] Save"));
      neoui_draw_multitap_bar(12, 174, 216, 24, "filename.yab");
      neoui_draw_softkeys(_("Save"), _("SAVE"), _("Cancel"));

    } else if (overlay == IdeOverlay::GotoLine) {
      neoui_draw_modal_box(20, 72, 200, 142, kIconSort, NEO_TEXT_BLUE,
                           _("Go to Line"));
      std::string range = "1 .. " + std::to_string(buf.lines.size());
      neoui_draw_input_box_ex(32, 112, 176, 42, 1, range.c_str(), gotoBuf.c_str(),
                              _("Line #"), 0, static_cast<int>(gotoCursor));
      neoui_draw_softkeys(_("Jump"), _("OK"), _("Cancel"));

    } else if (overlay == IdeOverlay::ConfirmClose) {
      neoui_draw_modal_box(14, 62, 212, 166, kIconInfo, NEO_TEXT_ORANGE,
                           _("Unsaved Changes"));
      std::string fn =
          buf.filePath.empty() ? "untitled.yab" : basenameOf(buf.filePath);
      neoui_draw_text_centered(NEO_FONT_MAIN, NEO_TEXT_WHITE, 20, 98, 200, 22,
                               fn.c_str());
      neoui_draw_button(22, 128, 196, 28, confirmSel == 0, 0, nullptr,
                        _("Save Changes"));
      neoui_draw_button(22, 160, 196, 28, confirmSel == 1, 1, nullptr,
                        _("Discard Changes"));
      neoui_draw_button(22, 192, 196, 28, confirmSel == 2, 0, nullptr,
                        _("Keep Editing"));
      neoui_draw_softkeys(_("Select"), _("OK"), _("Cancel"));
    }

    neoui_end_frame();
  };

  auto openCatalog = [&]() {
    catSel = 0;
    catScroll = 0;
    overlay = IdeOverlay::Catalog;
  };

  auto openSaveAsModal = [&]() {
    std::string defName = buf.filePath.empty()
                              ? "untitled.yab"
                              : basenameOf(buf.filePath);
    neoui_input_reset(defName.c_str());
    neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
    overlay = IdeOverlay::SaveAs;
  };

  auto proceedAfterConfirmSaveOrDiscard = [&](bool savedOrDiscarded) {
    if (!savedOrDiscarded) return;
    if (closeTarget == PendingCloseTarget::ExitIde) {
      closeAndExit();
    } else if (closeTarget == PendingCloseTarget::OpenFile) {
      openPathInIde(pendingOpenPath);
      pendingOpenPath.clear();
    } else if (closeTarget == PendingCloseTarget::NewTemplate) {
      buf.filePath.clear();
      if (pendingTemplateIdx == 0) buf.resetEmpty();
      else buf.setTextContent(getYabTemplate(pendingTemplateIdx - 1), false);
      yabDigits.clear();
      yabCands.clear();
      tapDigit = -1;
      resetNextBar();
      scrollRow = 0;
      refreshUserSubs();
      overlay = IdeOverlay::Closed;
    }
  };

  auto handleEditorKey = [&](int k, KeySym ks, unsigned int evState) {
    bool extKbd = isExternalKeyboardActive();
    refreshUserSubs();

    if (overlay == IdeOverlay::Menu) {
      const int nMenu = 14;
      if (k == NEO_KEY_SOFT_RIGHT || k == NEO_KEY_BACK ||
          k == NEO_KEY_END || ks == XK_Escape) {
        overlay = IdeOverlay::Closed;
      } else if (k == NEO_KEY_UP) {
        menuSel = (menuSel + nMenu - 1) % nMenu;
      } else if (k == NEO_KEY_DOWN) {
        menuSel = (menuSel + 1) % nMenu;
      } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                 ks == XK_Return || ks == XK_KP_Enter) {
        overlay = IdeOverlay::Closed;
        switch (menuSel) {
          case 0:
            startTerminalRun();
            return;
          case 1: {
            auto res = validateYabBuffer(buf.lines);
            if (!res.ok && res.line > 0) {
              buf.errorLine = res.line;
              buf.jumpToLine(res.line);
              syncScroll();
            } else {
              buf.errorLine = 0;
            }
            neoui_show_toast(res.message.c_str(), 2200);
            break;
          }
          case 2:
            openCatalog();
            break;
          case 3: {
            bool needModal = false;
            saveCurrentBuffer(&needModal);
            if (needModal) openSaveAsModal();
            break;
          }
          case 4:
            openSaveAsModal();
            break;
          case 5:
            fileChoices = scanYabFiles(dirnameOf(buf.filePath));
            openSel = 0;
            openScroll = 0;
            overlay = IdeOverlay::OpenFile;
            break;
          case 6:
            tplSel = 0;
            overlay = IdeOverlay::Templates;
            break;
          case 7:
            gotoBuf.clear();
            gotoCursor = 0;
            overlay = IdeOverlay::GotoLine;
            break;
          case 8:
            if (!buf.undo()) neoui_show_toast(_("Nothing to undo"), 1000);
            else syncScroll();
            break;
          case 9:
            buf.indentCurrentLine();
            syncScroll();
            break;
          case 10:
            buf.dedentCurrentLine();
            syncScroll();
            break;
          case 11:
            buf.duplicateCurrentLine();
            syncScroll();
            break;
          case 12:
            buf.deleteCurrentLine();
            syncScroll();
            break;
          case 13:
            if (buf.modified) {
              closeTarget = PendingCloseTarget::ExitIde;
              confirmSel = 0;
              overlay = IdeOverlay::ConfirmClose;
            } else {
              closeAndExit();
              return;
            }
            break;
        }
      }
      return;
    }

    if (overlay == IdeOverlay::Catalog) {
      auto items = getCatalogSymbolsForCategory(static_cast<YabCat>(catTab));
      int tot = static_cast<int>(items.size());
      if (k == NEO_KEY_SOFT_RIGHT || k == NEO_KEY_BACK ||
          k == NEO_KEY_END || ks == XK_Escape) {
        overlay = IdeOverlay::Closed;
      } else if (k == NEO_KEY_LEFT) {
        catTab = (catTab + 5) % 6;
        catSel = 0;
        catScroll = 0;
      } else if (k == NEO_KEY_RIGHT) {
        catTab = (catTab + 1) % 6;
        catSel = 0;
        catScroll = 0;
      } else if (k == NEO_KEY_UP && tot > 0) {
        catSel = (catSel + tot - 1) % tot;
      } else if (k == NEO_KEY_DOWN && tot > 0) {
        catSel = (catSel + 1) % tot;
      } else if (k == NEO_KEY_STAR && tot > 0) {
        catSel = std::max(0, catSel - 6);
      } else if (k == NEO_KEY_HASH && tot > 0) {
        catSel = std::min(tot - 1, catSel + 6);
      } else if ((k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                  ks == XK_Return || ks == XK_KP_Enter) &&
                 tot > 0) {
        overlay = IdeOverlay::Closed;
        buf.applyCandidate(*items[std::clamp(catSel, 0, tot - 1)]);
        yabDigits.clear();
        yabCands.clear();
        syncScroll();
        refreshUserSubs();
      }
      return;
    }

    if (overlay == IdeOverlay::OpenFile) {
      int tot = static_cast<int>(fileChoices.size());
      if (k == NEO_KEY_SOFT_RIGHT || k == NEO_KEY_BACK ||
          k == NEO_KEY_END || ks == XK_Escape) {
        overlay = IdeOverlay::Closed;
      } else if (k == NEO_KEY_UP && tot > 0) {
        openSel = (openSel + tot - 1) % tot;
      } else if (k == NEO_KEY_DOWN && tot > 0) {
        openSel = (openSel + 1) % tot;
      } else if ((k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                  ks == XK_Return || ks == XK_KP_Enter) &&
                 tot > 0) {
        std::string target = fileChoices[openSel].path;
        if (buf.modified) {
          pendingOpenPath = target;
          closeTarget = PendingCloseTarget::OpenFile;
          confirmSel = 0;
          overlay = IdeOverlay::ConfirmClose;
        } else {
          openPathInIde(target);
        }
      }
      return;
    }

    if (overlay == IdeOverlay::Templates) {
      if (k == NEO_KEY_SOFT_RIGHT || k == NEO_KEY_BACK ||
          k == NEO_KEY_END || ks == XK_Escape) {
        overlay = IdeOverlay::Closed;
      } else if (k == NEO_KEY_UP) {
        tplSel = (tplSel + 4) % 5;
      } else if (k == NEO_KEY_DOWN) {
        tplSel = (tplSel + 1) % 5;
      } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                 ks == XK_Return || ks == XK_KP_Enter) {
        if (buf.modified) {
          pendingTemplateIdx = tplSel;
          closeTarget = PendingCloseTarget::NewTemplate;
          confirmSel = 0;
          overlay = IdeOverlay::ConfirmClose;
        } else {
          buf.filePath.clear();
          if (tplSel == 0) buf.resetEmpty();
          else buf.setTextContent(getYabTemplate(tplSel - 1), false);
          scrollRow = 0;
          refreshUserSubs();
          overlay = IdeOverlay::Closed;
        }
      }
      return;
    }

    if (overlay == IdeOverlay::SaveAs) {
      if (k == NEO_KEY_SOFT_RIGHT || ks == XK_Escape ||
          (k == NEO_KEY_END && ks != XK_End && ks != XK_KP_End)) {
        pendingSaveCloses = false;
        overlay = IdeOverlay::Closed;
      } else if (k == NEO_KEY_BACK && ks != XK_Delete && ks != XK_KP_Delete &&
                 neoui_input_get_text()[0] == '\0' &&
                 !neoui_input_pinyin_active()) {
        pendingSaveCloses = false;
        overlay = IdeOverlay::Closed;
      } else if ((k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                  ks == XK_Return || ks == XK_KP_Enter) &&
                 !(k == NEO_KEY_OK && neoui_input_pinyin_active())) {
        neoui_input_commit_tap();
        std::string fname = ensureYabExt(neoui_input_get_text());
        std::string target = getProjectsDir() + "/" + fname;
        std::string err;
        if (buf.saveToFile(target, &err)) {
          overlay = IdeOverlay::Closed;
          saveSession();
          neoui_show_toast(trFmt(_("Saved %s"), fname.c_str()).c_str(), 1200);
          if (pendingSaveCloses) {
            pendingSaveCloses = false;
            proceedAfterConfirmSaveOrDiscard(true);
          }
        } else {
          neoui_show_toast(err.c_str(), 1500);
        }
      } else if (!extKbd && k == NEO_KEY_STAR) {
        neoui_input_cycle_mode();
      } else if (ks != XK_Tab && ks != XK_ISO_Left_Tab) {
        neoui_input_handle_key_event();
      }
      return;
    }

    if (overlay == IdeOverlay::GotoLine) {
      if (k == NEO_KEY_SOFT_RIGHT || ks == XK_Escape ||
          (k == NEO_KEY_END && ks != XK_End && ks != XK_KP_End)) {
        overlay = IdeOverlay::Closed;
      } else if (k == NEO_KEY_LEFT) {
        bananarchy::TextCursor::moveLeft(gotoBuf, gotoCursor);
      } else if (k == NEO_KEY_RIGHT) {
        bananarchy::TextCursor::moveRight(gotoBuf, gotoCursor);
      } else if (ks == XK_Home || ks == XK_KP_Home) {
        bananarchy::TextCursor::moveHome(gotoCursor);
      } else if (ks == XK_End || ks == XK_KP_End) {
        bananarchy::TextCursor::moveEnd(gotoBuf, gotoCursor);
      } else if (ks == XK_Delete || ks == XK_KP_Delete) {
        bananarchy::TextCursor::deleteAt(gotoBuf, gotoCursor);
      } else if (k == NEO_KEY_BACK || ks == XK_BackSpace) {
        if (!gotoBuf.empty()) {
          bananarchy::TextCursor::backspaceAt(gotoBuf, gotoCursor);
        } else {
          overlay = IdeOverlay::Closed;
        }
      } else if (k >= NEO_KEY_0 && k <= NEO_KEY_9) {
        char d = static_cast<char>('0' + (k - NEO_KEY_0));
        bananarchy::TextCursor::insertAt(gotoBuf, gotoCursor,
                                         std::string(1, d), 5);
      } else if (ks >= '0' && ks <= '9') {
        bananarchy::TextCursor::insertAt(gotoBuf, gotoCursor,
                                         std::string(1, static_cast<char>(ks)),
                                         5);
      } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                 ks == XK_Return || ks == XK_KP_Enter) {
        int ln = std::atoi(gotoBuf.c_str());
        overlay = IdeOverlay::Closed;
        if (ln > 0) {
          buf.jumpToLine(ln);
          syncScroll();
        }
      }
      return;
    }

    if (overlay == IdeOverlay::ConfirmClose) {
      if (k == NEO_KEY_SOFT_RIGHT || ks == XK_Escape) {
        pendingSaveCloses = false;
        overlay = IdeOverlay::Closed;
      } else if (k == NEO_KEY_UP || k == NEO_KEY_LEFT) {
        confirmSel = (confirmSel + 2) % 3;
      } else if (k == NEO_KEY_DOWN || k == NEO_KEY_RIGHT) {
        confirmSel = (confirmSel + 1) % 3;
      } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                 ks == XK_Return || ks == XK_KP_Enter) {
        if (confirmSel == 2) {
          pendingSaveCloses = false;
          overlay = IdeOverlay::Closed;
        } else if (confirmSel == 1) {
          pendingSaveCloses = false;
          proceedAfterConfirmSaveOrDiscard(true);
        } else {
          bool needModal = false;
          if (saveCurrentBuffer(&needModal)) {
            pendingSaveCloses = false;
            proceedAfterConfirmSaveOrDiscard(true);
          } else if (needModal) {
            pendingSaveCloses = true;
            openSaveAsModal();
          }
        }
      }
      return;
    }

    // --- Main Code Editor Key Handling ---
    if (k == NEO_KEY_CALL) {
      startTerminalRun();
      return;
    }

    if (extKbd) {
      if ((evState & ControlMask) && (ks == 'r' || ks == 'R')) {
        startTerminalRun();
        return;
      }
      if ((evState & ControlMask) && (ks == 's' || ks == 'S')) {
        bool needModal = false;
        saveCurrentBuffer(&needModal);
        if (needModal) openSaveAsModal();
        return;
      }
      if ((evState & ControlMask) && (ks == 'z' || ks == 'Z')) {
        (void)buf.undo();
        syncScroll();
        return;
      }
      if ((evState & ControlMask) && (ks == 'k' || ks == 'K')) {
        openCatalog();
        return;
      }
    }

    // Escape / Right Softkey / Red End
    if (k == NEO_KEY_SOFT_RIGHT || k == NEO_KEY_END || ks == XK_Escape) {
      if (ideMode == IdeInputMode::Yab && !yabDigits.empty()) {
        yabDigits.clear();
        yabStringFilter = false;
        yabCands.clear();
        return;
      }
      if (ideMode == IdeInputMode::Yab && nextBarActive) {
        resetNextBar();
        return;
      }
      if (tapDigit != -1) {
        commitPendingTap();
        buf.backspace();
        syncScroll();
        return;
      }
      if (buf.modified) {
        closeTarget = PendingCloseTarget::ExitIde;
        confirmSel = 0;
        overlay = IdeOverlay::ConfirmClose;
      } else {
        closeAndExit();
      }
      return;
    }

    // Left Softkey: Catalog when typing T9 or browsing Next bar, else Menu
    if (k == NEO_KEY_SOFT_LEFT) {
      commitPendingTap();
      if (ideMode == IdeInputMode::Yab &&
          (!yabDigits.empty() || nextBarActive)) {
        resetNextBar();
        openCatalog();
      } else {
        resetNextBar();
        menuSel = 0;
        overlay = IdeOverlay::Menu;
      }
      return;
    }

    // #YAB active "Next:" bar navigation
    if (!extKbd && ideMode == IdeInputMode::Yab && yabDigits.empty() &&
        nextBarActive) {
      auto hints = getIdleHintSuggestions(
          analyzeEditContext(buf.lines, buf.cursorRow, buf.cursorCol), userSubs);
      if (hints.empty()) {
        resetNextBar();
      } else {
        if (k == NEO_KEY_STAR || k == NEO_KEY_RIGHT || k == NEO_KEY_DOWN) {
          nextBarSel = (nextBarSel + 1) % static_cast<int>(hints.size());
          return;
        }
        if (k == NEO_KEY_LEFT || k == NEO_KEY_UP) {
          nextBarSel = (nextBarSel + static_cast<int>(hints.size()) - 1) %
                       static_cast<int>(hints.size());
          return;
        }
        if (k == NEO_KEY_OK || k == NEO_KEY_0 || k == NEO_KEY_SPACE ||
            ks == XK_Return || ks == XK_KP_Enter) {
          int sel =
              std::clamp(nextBarSel, 0, static_cast<int>(hints.size()) - 1);
          buf.applyCandidate(*hints[sel]);
          resetNextBar();
          syncScroll();
          refreshUserSubs();
          return;
        }
        if (k == NEO_KEY_BACK || ks == XK_BackSpace) {
          resetNextBar();
          return;
        }
        if (k == NEO_KEY_1) {
          resetNextBar();
          commitTapInsert(1, kAlphaTap, false, true);
          return;
        }
        if (k == NEO_KEY_HASH) {
          resetNextBar();
          ideMode = IdeInputMode::Lower;
          return;
        }
        if (k >= NEO_KEY_2 && k <= NEO_KEY_9) {
          resetNextBar();
        }
      }
    }

    // #YAB active digit mode handling
    if (!extKbd && ideMode == IdeInputMode::Yab && !yabDigits.empty()) {
      if (k >= NEO_KEY_2 && k <= NEO_KEY_9) {
        if (yabDigits.size() < 24) {
          yabDigits.push_back(static_cast<char>('0' + (k - NEO_KEY_0)));
          refreshT9Candidates();
        }
        return;
      }
      if (k == NEO_KEY_STAR || k == NEO_KEY_DOWN || k == NEO_KEY_RIGHT) {
        if (!yabCands.empty()) {
          yabCandSel = (yabCandSel + 1) % static_cast<int>(yabCands.size());
        }
        return;
      }
      if (k == NEO_KEY_UP || k == NEO_KEY_LEFT) {
        if (!yabCands.empty()) {
          yabCandSel = (yabCandSel + static_cast<int>(yabCands.size()) - 1) %
                       static_cast<int>(yabCands.size());
        }
        return;
      }
      if (k == NEO_KEY_1) {
        // Toggle $ string-function filter if any $ match exists; else step +1
        auto filtered = queryYabT9(
            yabDigits, !yabStringFilter,
            analyzeEditContext(buf.lines, buf.cursorRow, buf.cursorCol),
            userSubs);
        if (!filtered.empty()) {
          yabStringFilter = !yabStringFilter;
          refreshT9Candidates();
        } else if (!yabCands.empty()) {
          yabCandSel = (yabCandSel + 1) % static_cast<int>(yabCands.size());
        }
        return;
      }
      if (k == NEO_KEY_OK || k == NEO_KEY_0 || ks == XK_Return ||
          ks == XK_KP_Enter) {
        insertSelectedYabCandidate();
        return;
      }
      if (k == NEO_KEY_BACK || ks == XK_BackSpace) {
        yabDigits.pop_back();
        if (yabDigits.empty()) yabStringFilter = false;
        refreshT9Candidates();
        return;
      }
      if (k == NEO_KEY_HASH) {
        yabDigits.clear();
        yabStringFilter = false;
        yabCands.clear();
        ideMode = IdeInputMode::Lower;
        return;
      }
    }

    // Forward delete
    if (ks == XK_Delete || ks == XK_KP_Delete) {
      if (tapDigit != -1) {
        tapDigit = -1;
        tapCycle = 0;
        tapMs = 0;
        tapIdleYab = false;
      }
      buf.deleteForward();
      syncScroll();
      return;
    }

    // Backspace
    if (k == NEO_KEY_BACK || ks == XK_BackSpace) {
      if (tapDigit != -1) {
        tapDigit = -1;
        tapCycle = 0;
        tapMs = 0;
        tapIdleYab = false;
      }
      buf.backspace();
      syncScroll();
      return;
    }

    if (ks == XK_Home || ks == XK_KP_Home) {
      commitPendingTap();
      buf.moveHome();
      syncScroll();
      return;
    }
    if (ks == XK_End || ks == XK_KP_End) {
      commitPendingTap();
      buf.moveEnd();
      syncScroll();
      return;
    }

    // Navigation & Tap-Commit
    if (k == NEO_KEY_UP) {
      commitPendingTap();
      buf.moveUp();
      syncScroll();
      return;
    }
    if (k == NEO_KEY_DOWN) {
      commitPendingTap();
      buf.moveDown();
      syncScroll();
      return;
    }
    if (k == NEO_KEY_LEFT) {
      commitPendingTap();
      buf.moveLeft();
      syncScroll();
      return;
    }
    if (k == NEO_KEY_RIGHT) {
      if (tapDigit != -1) {
        bool wasAlpha =
            (!tapIdleYab && (ideMode == IdeInputMode::Lower ||
                             ideMode == IdeInputMode::Upper));
        commitPendingTap();
        if (wasAlpha) {
          // Right-commit in alpha mode: expand completed non-$ function if Space-eligible
          if (buf.tryExpandManualFunction(' ', userSubs)) {
            syncScroll();
            return;
          }
        }
        return;
      }
      buf.moveRight();
      syncScroll();
      return;
    }
    if (k == NEO_KEY_OK || ks == XK_Return || ks == XK_KP_Enter) {
      commitPendingTap();
      buf.insertNewline();
      syncScroll();
      refreshUserSubs();
      return;
    }

    // External Keyboard ASCII Input
    if (extKbd) {
      if (ks == XK_Tab) {
        buf.indentCurrentLine();
        syncScroll();
        return;
      }
      if (ks >= 0x20 && ks <= 0x7e && !(evState & (ControlMask | Mod1Mask))) {
        buf.insertChar(static_cast<char>(ks), userSubs, false);
        syncScroll();
        refreshUserSubs();
      }
      return;
    }

    // 12-key Phone Keypad Input Modes (# cycles)
    if (k == NEO_KEY_HASH) {
      commitPendingTap();
      resetNextBar();
      tapIdleYab = false;
      ideMode =
          static_cast<IdeInputMode>((static_cast<int>(ideMode) + 1) % 5);
      return;
    }

    if (ideMode == IdeInputMode::Yab) {
      // Idle in #YAB: 2..9 begin T9; *=activate Next bar; 0=Space; 1=Sym/Ops
      if (k >= NEO_KEY_2 && k <= NEO_KEY_9) {
        commitPendingTap();
        resetNextBar();
        yabDigits = std::string(1, static_cast<char>('0' + (k - NEO_KEY_0)));
        yabStringFilter = false;
        refreshT9Candidates();
      } else if (k == NEO_KEY_0 || k == NEO_KEY_SPACE) {
        commitPendingTap();
        buf.insertChar(' ', userSubs, false);
        syncScroll();
      } else if (k == NEO_KEY_1) {
        commitTapInsert(1, kAlphaTap, false, true);
      } else if (k == NEO_KEY_STAR) {
        commitPendingTap();
        auto hints = getIdleHintSuggestions(
            analyzeEditContext(buf.lines, buf.cursorRow, buf.cursorCol),
            userSubs);
        if (!hints.empty()) {
          nextBarActive = true;
          nextBarSel = 0;
          nextBarScroll = 0;
        }
      }
      return;
    }

    if (ideMode == IdeInputMode::Num) {
      commitPendingTap();
      if (k >= NEO_KEY_0 && k <= NEO_KEY_9) {
        buf.insertChar(static_cast<char>('0' + (k - NEO_KEY_0)), userSubs,
                       false);
      } else if (k == NEO_KEY_STAR) {
        buf.insertChar('.', userSubs, false);
      } else if (k == NEO_KEY_SPACE) {
        buf.insertChar(' ', userSubs, false);
      }
      syncScroll();
      return;
    }

    // #abc, #ABC, or #Sym multi-tap editing with manual-type-in auto-parens
    if (k >= NEO_KEY_0 && k <= NEO_KEY_9) {
      int di = k - NEO_KEY_0;
      if (di == 0 && (ideMode == IdeInputMode::Lower ||
                      ideMode == IdeInputMode::Upper)) {
        // Quick Space commit (hold/second tap '0' can still type '0' via multi-tap)
        bool same0 = (tapDigit == 0 && !tapIdleYab && (nowMs() - tapMs) <= 850);
        if (!same0) {
          commitPendingTap();
          if (buf.tryExpandManualFunction(' ', userSubs)) {
            syncScroll();
            return;
          }
        }
      }
      commitTapInsert(di, (ideMode == IdeInputMode::Sym) ? kSymTap : kAlphaTap,
                      ideMode == IdeInputMode::Upper, false);
    } else if (k == NEO_KEY_STAR) {
      commitTapInsert(10, (ideMode == IdeInputMode::Sym) ? kSymTap : kAlphaTap,
                      false, false);
    } else if (k == NEO_KEY_SPACE) {
      commitPendingTap();
      buf.insertChar(' ', userSubs, false);
      syncScroll();
    }
  };

  loadSession();
  if (cliArg == "close") {
    closeAndExit();
  } else {
    showWindow(cliArg);
  }
  render();

  while (gRunning) {
    // 1. Handle FIFO commands cleanly without dropping partial lines
    if (fifoFd >= 0) {
      std::vector<std::string> cmds;
      readFifoAccumulateLines(fifoFd, fifoCarry, &cmds);
      for (const auto& cmd : cmds) {
        if (cmd == "SHOW" || cmd == "OPEN") {
          showWindow("");
          render();
        } else if (cmd.rfind("OPEN ", 0) == 0) {
          showWindow(cmd.substr(5));
          render();
        } else if (cmd == "CLOSE" || cmd == "HIDE") {
          closeAndExit();
          break;
        } else if (cmd == "RELOAD_THEME") {
          neo->reloadTheme();
          render();
        } else if (cmd == "RELOAD_LOCALE" || cmd == "RELOAD_KBD") {
          neo->bindAsActiveContext();
          handlePluginCommonFifoCmd(cmd, &neo->theme);
          render();
        }
      }
    }
    if (!gRunning) break;

    // 2. Check child terminal exit when running script
    if (runPid > 0) {
      handleRunChildExit();
      if (visible) render();
    }

    // 3. Auto-commit active manual multi-tap on 850ms expiry
    if (tapDigit != -1 && (nowMs() - tapMs) >= 850) {
      commitPendingTap();
      render();
    }

    // 4. Process NeoUI X11 events
    if (visible) {
      int ev = neoui_poll_event(0);
      while (ev != NEO_EV_NONE && gRunning) {
        if (ev == NEO_EV_EXPOSE || ev == NEO_EV_THEME_RELOAD ||
            ev == NEO_EV_LOCALE_RELOAD || ev == NEO_EV_KBD_RELOAD) {
          if (ev == NEO_EV_THEME_RELOAD) neo->reloadTheme();
          render();
        } else if (ev == NEO_EV_CLOSE_REQ) {
          closeAndExit();
          break;
        } else if (ev == NEO_EV_SOFTKEY_CHORD) {
          if (overlay == IdeOverlay::Closed && runPid <= 0) {
            neoui_ungrab();
            sendPluginCommand("xdrawer", "OPEN");
          }
        } else if (ev == NEO_EV_KEY_PRESS || ev == NEO_EV_SOFTKEY_LEFT ||
                   ev == NEO_EV_SOFTKEY_RIGHT) {
          int k = neoui_event_key();
          if (ev == NEO_EV_SOFTKEY_LEFT) k = NEO_KEY_SOFT_LEFT;
          if (ev == NEO_EV_SOFTKEY_RIGHT) k = NEO_KEY_SOFT_RIGHT;
          KeySym ks = static_cast<KeySym>(neoui_event_keysym());
          unsigned int stMask = 0;
          if (neo && neo->dpy && isExternalKeyboardActive()) {
            char km[32] = {};
            XQueryKeymap(neo->dpy, km);
            auto down = [&](KeySym m) {
              KeyCode c = XKeysymToKeycode(neo->dpy, m);
              return c != 0 && ((km[c / 8] & (1 << (c % 8))) != 0);
            };
            if (down(XK_Control_L) || down(XK_Control_R)) stMask |= ControlMask;
          }
          handleEditorKey(k, ks, stMask);
          render();
        }
        ev = neoui_poll_event(0);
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
    if (runPidFd >= 0) pfds.push_back({runPidFd, POLLIN, 0});
    if (pfds.empty()) break;

    int timeoutMs = -1;
    if (runPid > 0 && runPidFd < 0) {
      timeoutMs = 200;
    }
    if (visible && tapDigit != -1) {
      int64_t rem = std::max<int64_t>(10, 860 - (nowMs() - tapMs));
      timeoutMs = (timeoutMs < 0)
                      ? static_cast<int>(rem)
                      : std::min(timeoutMs, static_cast<int>(rem));
    }
    if (visible) {
      int nt = neoui_next_timeout_ms(-1);
      if (nt >= 0 && (timeoutMs < 0 || nt < timeoutMs)) {
        timeoutMs = nt;
      }
    }

    int pr = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeoutMs);
    if (pr == 0 && visible && neoui_next_timeout_ms(-1) >= 0) {
      render();
    }
  }

  commitPendingTap();
  saveSession();
  neo.reset();
  if (runPidFd >= 0) ::close(runPidFd);
  if (fifoFd >= 0) ::close(fifoFd);
  ::unlink(getPluginFifoPath("yab").c_str());
  ::unlink(activePidPath.c_str());
  ::unlink(daemonPidPath.c_str());
  if (lockFd >= 0) {
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
  }
  return 0;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const DwmPlugin
    dwm_plugin_entry = {
        DWM_PLUGIN_API_VERSION,
        "yab",
        "Offline Yabasic IDE with keypad T9 code predictor (XYab)",
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        xyab_run_main,
};
