// SPDX-License-Identifier: GPL-2.0-only
// Native 240x320 programmable scientific RPN calculator DWM plugin
// (rpn.so / xrpn / rpn). Features 4-level X-Y-Z-T stack with persistent T,
// 20 memory registers + 2-var statistics, 100-step program editor/VM,
// .rpn program save/load, and 12-key keypad ergonomics over libneoui.

#include "phone_data.h"
#include "xrpn_engine.h"
#include "../neoui/neoui.h"
#include "../sxmo-dwm/dwm_plugin.h"
#include "plugin_i18n.h"

#include <X11/keysym.h>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <clocale>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace bananarchy;

volatile sig_atomic_t gRunning = 1;

void handleSignal(int) { gRunning = 0; }

// Local XRPN icons not already declared in phone_data.h
constexpr const char* kRpnIconSave = "\xef\x83\x87";     // U+F0C7
constexpr const char* kRpnIconReg = "\xef\x8b\x9b";      // U+F2DB

enum class MainTab : int {
  Calc = 0,
  Prgm = 1,
  Mem = 2,
  Files = 3,
};

enum class ShiftMode : int {
  Normal = 0,
  F = 1,
  G = 2,
};

enum class ArgPromptKind : int {
  Idle = 0,
  Reg = 1,     // R00..R19
  Label = 2,   // LBL/GTO/GSB 0..9
  Digits = 3,  // FIX/SCI/ENG 0..9
};

struct RpnFileEntry {
  std::string path;
  std::string filename;
  std::string title;
  std::string desc;
  int stepCount = 0;
  bool isUser = false;
  bool isSaveRow = false;
};

struct PaletteItem {
  OpCode op = OpCode::NOP;
  const char* label = "";
  const char* hint = "";
  bool isAppAction = false;
  int appActionId = 0;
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

std::string getXrpnUserDir() {
  std::string dir = getHomeDir() + "/.local/share/bananarchy/xrpn";
  ensureDirTree(dir, 0700);
  return dir;
}

std::string getXrpnStatePath() {
  return getXrpnUserDir() + "/state.tsv";
}

bool copyTextToClipboardSafe(const std::string& text) {
  if (text.empty()) return false;
  const char* sels[2] = {"clipboard", "primary"};
  bool anyOk = false;
  for (const char* sel : sels) {
    int pfd[2] = {-1, -1};
    if (::pipe2(pfd, O_CLOEXEC) != 0) {
      if (::pipe(pfd) != 0) continue;
    }
    pid_t pid = ::fork();
    if (pid == 0) {
      ::close(pfd[1]);
      ::dup2(pfd[0], STDIN_FILENO);
      ::close(pfd[0]);
      int devNull = ::open("/dev/null", O_RDWR);
      if (devNull >= 0) {
        ::dup2(devNull, STDOUT_FILENO);
        ::dup2(devNull, STDERR_FILENO);
        ::close(devNull);
      }
      ::execlp("xclip", "xclip", "-i", "-selection", sel,
               static_cast<char*>(nullptr));
      ::execl("/usr/bin/xclip", "xclip", "-i", "-selection", sel,
              static_cast<char*>(nullptr));
      ::_exit(127);
    }
    ::close(pfd[0]);
    if (pid > 0) {
      size_t off = 0;
      while (off < text.size()) {
        ssize_t w = ::write(pfd[1], text.data() + off, text.size() - off);
        if (w <= 0) break;
        off += static_cast<size_t>(w);
      }
      ::close(pfd[1]);
      int status = 0;
      ::waitpid(pid, &status, 0);
      if (WIFEXITED(status) && WEXITSTATUS(status) == 0) anyOk = true;
    } else {
      ::close(pfd[1]);
    }
  }
  return anyOk;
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

std::string slugifyFilename(const std::string& raw) {
  std::string out;
  for (unsigned char c : raw) {
    if (std::isalnum(c)) {
      out.push_back(static_cast<char>(std::tolower(c)));
    } else if (c == '-' || c == '_' || c == ' ') {
      if (!out.empty() && out.back() != '-') out.push_back('-');
    }
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  if (out.empty()) out = "program";
  if (out.size() > 40) out.resize(40);
  return out;
}

void peekRpnMetadata(const std::string& path, const std::string& fallbackTitle,
                     std::string& outTitle, std::string& outDesc,
                     int& outSteps) {
  outTitle = fallbackTitle;
  outDesc.clear();
  outSteps = 0;
  std::ifstream f(path);
  if (!f) return;
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::string tr = XrpnEngine::trimStr(line);
    if (tr.empty()) continue;
    if (tr[0] == '#') {
      if (tr.rfind("# Title:", 0) == 0) {
        std::string t = XrpnEngine::trimStr(tr.substr(8));
        if (!t.empty()) outTitle = t;
      } else if (tr.rfind("# Description:", 0) == 0) {
        outDesc = XrpnEngine::trimStr(tr.substr(14));
      }
      continue;
    }
    std::string upper = XrpnEngine::toUpperAscii(tr);
    if (upper.rfind("MODE ", 0) == 0 || upper.rfind("DISP ", 0) == 0) continue;
    ++outSteps;
  }
}

std::vector<RpnFileEntry> scanRpnFiles() {
  std::vector<RpnFileEntry> list;
  RpnFileEntry saveRow;
  saveRow.isSaveRow = true;
  saveRow.title = "Save Current Program...";
  saveRow.desc = "Write .rpn to user library";
  list.push_back(saveRow);

  std::set<std::string> seenNames;
  auto scanDir = [&](const std::string& dirPath, bool isUser) {
    DIR* d = ::opendir(dirPath.c_str());
    if (!d) return;
    std::vector<RpnFileEntry> dirItems;
    while (struct dirent* ent = ::readdir(d)) {
      std::string name(ent->d_name);
      if (name.size() < 5 || name.substr(name.size() - 4) != ".rpn") continue;
      if (seenNames.count(name)) continue;
      seenNames.insert(name);
      RpnFileEntry item;
      item.path = dirPath + "/" + name;
      item.filename = name;
      item.isUser = isUser;
      std::string base = name.substr(0, name.size() - 4);
      peekRpnMetadata(item.path, base, item.title, item.desc, item.stepCount);
      dirItems.push_back(std::move(item));
    }
    ::closedir(d);
    std::sort(dirItems.begin(), dirItems.end(),
              [](const RpnFileEntry& a, const RpnFileEntry& b) {
                return a.filename < b.filename;
              });
    for (auto& it : dirItems) list.push_back(std::move(it));
  };

  scanDir(getXrpnUserDir(), true);
  scanDir("/usr/share/sxmo/xrpn", false);
  return list;
}

const std::vector<PaletteItem>& getPaletteTabItems(int tab, bool prgmMode) {
  static const std::vector<PaletteItem> kTrig = {
      {OpCode::SIN, "SIN", "Sine (DEG/RAD/GRD)"},
      {OpCode::COS, "COS", "Cosine"},
      {OpCode::TAN, "TAN", "Tangent"},
      {OpCode::ASIN, "ASIN", "Arc sine"},
      {OpCode::ACOS, "ACOS", "Arc cosine"},
      {OpCode::ATAN, "ATAN", "Arc tangent"},
      {OpCode::SINH, "SINH", "Hyperbolic sine"},
      {OpCode::COSH, "COSH", "Hyperbolic cosine"},
      {OpCode::TANH, "TANH", "Hyperbolic tangent"},
      {OpCode::ASINH, "ASINH", "Inverse sinh"},
      {OpCode::ACOSH, "ACOSH", "Inverse cosh (x>=1)"},
      {OpCode::ATANH, "ATANH", "Inverse atanh (|x|<1)"},
      {OpCode::TO_POLAR, "R->P", "(x,y) -> (X=r, Y=theta)"},
      {OpCode::TO_RECT, "P->R", "(X=r,Y=theta) -> (x,y)"},
      {OpCode::TO_RAD, "->RAD", "Degrees to radians"},
      {OpCode::TO_DEG, "->DEG", "Radians to degrees"},
      {OpCode::TO_HMS, "->HMS", "Decimal H -> H.MMSS"},
      {OpCode::TO_H, "->H", "H.MMSS -> Decimal H"},
  };
  static const std::vector<PaletteItem> kMath = {
      {OpCode::SQRT, "SQRT (√x)", "Square root"},
      {OpCode::CBRT, "CBRT (∛x)", "Cube root"},
      {OpCode::SQ, "x²", "Square"},
      {OpCode::INV, "1/x", "Reciprocal"},
      {OpCode::POW, "y^x", "Power Y^X"},
      {OpCode::XROOT, "x√y", "X-th root of Y"},
      {OpCode::EXP, "e^x", "Natural exponential"},
      {OpCode::LN, "LN", "Natural logarithm"},
      {OpCode::EXP10, "10^x", "Base-10 exponential"},
      {OpCode::LOG10, "LOG10", "Base-10 logarithm"},
      {OpCode::EXP2, "2^x", "Base-2 exponential"},
      {OpCode::LOG2, "LOG2", "Base-2 logarithm"},
      {OpCode::PCT, "%", "X% of Y (keeps Y)"},
      {OpCode::DPCT, "Δ%", "% change from Y to X"},
      {OpCode::FACT, "x!", "Factorial / Gamma"},
      {OpCode::NCR, "nCr", "Combinations (Y choose X)"},
      {OpCode::NPR, "nPr", "Permutations"},
      {OpCode::GCD, "GCD", "Greatest common divisor"},
      {OpCode::LCM, "LCM", "Least common multiple"},
      {OpCode::ABS, "|x|", "Absolute value"},
      {OpCode::INT, "INT", "Integer part (trunc)"},
      {OpCode::FRAC, "FRAC", "Fractional part"},
      {OpCode::FLOOR, "FLOOR", "Floor <= x"},
      {OpCode::CEIL, "CEIL", "Ceiling >= x"},
      {OpCode::ROUND, "ROUND", "Round to integer / FIX"},
      {OpCode::MOD, "MOD", "Y modulo X"},
      {OpCode::PI_CONST, "π (Pi)", "3.14159265359"},
      {OpCode::E_CONST, "e (Euler)", "2.71828182846"},
      {OpCode::RAND, "RAND", "Random [0, 1)"},
  };
  static const std::vector<PaletteItem> kStat = {
      {OpCode::SIGMA_PLUS, "Σ+", "Accumulate (X, Y)"},
      {OpCode::SIGMA_MINUS, "Σ-", "Remove (X, Y)"},
      {OpCode::STAT_MEAN, "x̄, ȳ", "Sample means -> X, Y"},
      {OpCode::STAT_SDEV, "sx, sy", "Sample std dev (n-1)"},
      {OpCode::STAT_PSDEV, "σx, σy", "Population std dev (n)"},
      {OpCode::STAT_LR, "L.R.", "Linear fit: X=b, Y=m"},
      {OpCode::STAT_R, "r (Corr)", "Correlation coefficient"},
      {OpCode::STAT_YHAT, "ŷ(x)", "Predict y for X"},
      {OpCode::STAT_N, "n", "Push sample count"},
      {OpCode::CLSIG, "CLΣ", "Clear stats registers"},
  };
  static const std::vector<PaletteItem> kStkMem = {
      {OpCode::STO, "STO R..", "Store X into R00-R19"},
      {OpCode::RCL, "RCL R..", "Recall R00-R19 to X"},
      {OpCode::STO_ADD, "STO+ R..", "R[n] += X"},
      {OpCode::STO_SUB, "STO- R..", "R[n] -= X"},
      {OpCode::STO_MUL, "STO* R..", "R[n] *= X"},
      {OpCode::STO_DIV, "STO/ R..", "R[n] /= X"},
      {OpCode::RCL_ADD, "RCL+ R..", "X = X + R[n]"},
      {OpCode::RCL_SUB, "RCL- R..", "X = X - R[n]"},
      {OpCode::RCL_MUL, "RCL* R..", "X = X * R[n]"},
      {OpCode::RCL_DIV, "RCL/ R..", "X = X / R[n]"},
      {OpCode::SWAP, "x<>y", "Swap X and Y"},
      {OpCode::RDN, "R↓", "Roll stack down"},
      {OpCode::RUP, "R↑", "Roll stack up"},
      {OpCode::LASTX, "LASTx", "Push previous X"},
      {OpCode::CLX, "CLx", "Clear X"},
      {OpCode::CLST, "CLST", "Clear entire stack"},
      {OpCode::CLREG, "CLRG", "Zero all R00-R19"},
  };
  static const std::vector<PaletteItem> kFlow = {
      {OpCode::LBL, "LBL 0..9", "Define branch label"},
      {OpCode::GTO, "GTO 0..9", "Jump to label"},
      {OpCode::GSB, "GSB 0..9", "Call subroutine"},
      {OpCode::RTN, "RTN", "Return / end run"},
      {OpCode::ISG, "ISG R..", "Inc ccccc.fffii, skip >fff"},
      {OpCode::DSE, "DSE R..", "Dec ccccc.fffii, skip <=fff"},
      {OpCode::TEST_X_EQ_0, "x=0?", "Do next if X == 0"},
      {OpCode::TEST_X_NE_0, "x!=0?", "Do next if X != 0"},
      {OpCode::TEST_X_LT_0, "x<0?", "Do next if X < 0"},
      {OpCode::TEST_X_GT_0, "x>0?", "Do next if X > 0"},
      {OpCode::TEST_X_LE_0, "x<=0?", "Do next if X <= 0"},
      {OpCode::TEST_X_GE_0, "x>=0?", "Do next if X >= 0"},
      {OpCode::TEST_X_EQ_Y, "x=y?", "Do next if X == Y"},
      {OpCode::TEST_X_NE_Y, "x!=y?", "Do next if X != Y"},
      {OpCode::TEST_X_LT_Y, "x<y?", "Do next if X < Y"},
      {OpCode::TEST_X_GT_Y, "x>y?", "Do next if X > Y"},
      {OpCode::TEST_X_LE_Y, "x<=y?", "Do next if X <= Y"},
      {OpCode::TEST_X_GE_Y, "x>=y?", "Do next if X >= Y"},
      {OpCode::PAUSE, "PAUSE", "Show X for 0.7s"},
      {OpCode::STOP, "STOP", "Halt execution"},
  };
  static const std::vector<PaletteItem> kModeCalc = {
      {OpCode::SET_DEG, "Angle: DEG", "Degrees (360)"},
      {OpCode::SET_RAD, "Angle: RAD", "Radians (2π)"},
      {OpCode::SET_GRAD, "Angle: GRAD", "Gradians (400)"},
      {OpCode::SET_NORM, "Disp: NORM", "Compact display"},
      {OpCode::SET_FIX, "Disp: FIX n", "Fixed decimals 0..9"},
      {OpCode::SET_SCI, "Disp: SCI n", "Scientific notation"},
      {OpCode::SET_ENG, "Disp: ENG n", "Engineering (10^3k)"},
      {OpCode::NOP, "Copy X", "Copy X to clipboard", true, 1},
      {OpCode::NOP, "Go to Prgm", "100-step editor", true, 2},
      {OpCode::NOP, "Go to Mem", "R00-R19 & Stats", true, 3},
      {OpCode::NOP, "Go to Files", "Load/Save .rpn", true, 4},
      {OpCode::NOP, "Reset All", "Clear stack, mem & prgm", true, 5},
  };
  static const std::vector<PaletteItem> kModePrgm = {
      {OpCode::ENTER, "ENTER", "Duplicate X onto stack"},
      {OpCode::ADD, "+", "Add"},
      {OpCode::SUB, "-", "Subtract"},
      {OpCode::MUL, "×", "Multiply"},
      {OpCode::DIV, "÷", "Divide"},
      {OpCode::CHS, "+/-", "Negate X"},
      {OpCode::SET_DEG, "DEG", "Set Degrees"},
      {OpCode::SET_RAD, "RAD", "Set Radians"},
      {OpCode::SET_GRAD, "GRAD", "Set Gradians"},
      {OpCode::SET_NORM, "NORM", "Normal display"},
      {OpCode::SET_FIX, "FIX 0..9", "Fixed precision"},
      {OpCode::SET_SCI, "SCI 0..9", "Scientific display"},
      {OpCode::SET_ENG, "ENG 0..9", "Engineering display"},
  };

  switch (tab) {
    case 0: return kTrig;
    case 1: return kMath;
    case 2: return kStat;
    case 3: return kStkMem;
    case 4: return kFlow;
    default: return prgmMode ? kModePrgm : kModeCalc;
  }
}

std::string fitTextSingleLine(int fontRole, const std::string& txt, int maxW) {
  if (neoui_text_width(fontRole, txt.c_str()) <= maxW) return txt;
  std::string t = txt;
  while (t.size() > 3 &&
         neoui_text_width(fontRole, (t + "..").c_str()) > maxW) {
    t.pop_back();
  }
  return t + "..";
}

int pickValueFontRole(const std::string& s, int maxW) {
  if (neoui_text_width(NEO_FONT_LARGE, s.c_str()) <= maxW) return NEO_FONT_LARGE;
  if (neoui_text_width(NEO_FONT_MAIN, s.c_str()) <= maxW) return NEO_FONT_MAIN;
  return NEO_FONT_SMALL;
}

int xrpn_run_main(int argc, char** argv) {
  bool isPreload = false;
  std::string cliArg;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i] ? argv[i] : "";
    if (a == "--preload") {
      isPreload = true;
    } else if (!a.empty() && cliArg.empty()) {
      cliArg = a;
    }
  }
  // 0.0 MB idle RAM.
  if (isPreload) {
    return 0;
  }

  std::setlocale(LC_ALL, "");
  std::setlocale(LC_NUMERIC, "C");
  std::signal(SIGTERM, handleSignal);
  std::signal(SIGINT, handleSignal);

  int lockFd = acquirePluginDaemonLock("rpn");
  if (lockFd < 0) {
    if (cliArg == "close") {
      sendPluginCommand("rpn", "CLOSE");
    } else if (!cliArg.empty()) {
      sendPluginCommand("rpn", "OPEN " + cliArg);
    } else {
      sendPluginCommand("rpn", "OPEN");
    }
    return 0;
  }

  const std::string daemonPidPath = getPluginDaemonPidPath("rpn");
  const std::string activePidPath = getRuntimeFile("xrpn.pid");
  writeIntFile(daemonPidPath, static_cast<int>(::getpid()));

  int fifoFd = setupPluginDaemonFifo("rpn");
  std::string fifoCarry;

  std::unique_ptr<NeoWindow> neo = std::make_unique<NeoWindow>();
  if (!neo->create("xrpn", "XRPN", _("XRPN Calculator"))) {
    if (fifoFd >= 0) ::close(fifoFd);
    ::unlink(getPluginFifoPath("rpn").c_str());
    ::unlink(daemonPidPath.c_str());
    ::flock(lockFd, LOCK_UN);
    ::close(lockFd);
    return 1;
  }
  neo->bindAsActiveContext();
  initPluginI18n(&neo->theme);
  neoui_set_chord_xdrawer(1);

  XrpnEngine engine;
  (void)engine.loadStateFile(getXrpnStatePath());

  bool visible = false;
  MainTab activeTab = MainTab::Calc;
  ShiftMode shift = ShiftMode::Normal;

  // Sub-prompt for register / label / display precision
  ArgPromptKind argPrompt = ArgPromptKind::Idle;
  OpCode pendingOp = OpCode::NOP;
  std::string argBuf;
  int argPickerIdx = 0;
  bool argForPrgmInsert = false;

  // Function palette modal state
  bool paletteOpen = false;
  bool paletteInsertPrgm = false;
  int paletteTab = 0;
  int paletteSel = 0;
  int paletteScroll = 0;

  // Program tab state
  int prgmCursor = std::clamp(engine.pc, 0, static_cast<int>(engine.program.size()));
  int prgmScroll = 0;
  bool prgmNumEntry = false;
  std::string prgmNumBuf;
  size_t prgmNumCursor = 0;
  bool prgmMenuOpen = false;
  int prgmMenuSel = 0;
  bool prgmClearConfirm = false;
  int prgmClearSel = 0;

  // Mem tab state
  // 0 = Stats summary row; 1..20 = R00..R19
  int memSel = 1;
  int memScroll = 0;
  bool memMenuOpen = false;
  int memMenuSel = 0;

  // Files tab state
  std::vector<RpnFileEntry> fileList = scanRpnFiles();
  int fileSel = 0;
  int fileScroll = 0;
  bool fileMenuOpen = false;
  int fileMenuSel = 0;
  bool saveModalOpen = false;
  bool fileDeleteConfirm = false;
  int fileDeleteSel = 0;

  // Pause timer for PAUSE opcode
  int64_t pauseUntilMs = 0;

  auto saveState = [&]() {
    (void)engine.saveStateFile(getXrpnStatePath());
  };

  auto closeAndExit = [&]() {
    engine.running = false;
    (void)engine.commitEntry();
    saveState();
    if (visible) {
      neoui_hide();
      visible = false;
    }
    ::unlink(activePidPath.c_str());
    gRunning = 0;
  };

  auto syncPrgmScroll = [&]() {
    const int vis = 7;
    int total = static_cast<int>(engine.program.size()) + 1;
    prgmCursor = std::clamp(prgmCursor, 0, std::max(0, total - 1));
    if (prgmCursor < prgmScroll) prgmScroll = prgmCursor;
    if (prgmCursor >= prgmScroll + vis) prgmScroll = prgmCursor - vis + 1;
    prgmScroll = std::clamp(prgmScroll, 0, std::max(0, total - vis));
  };

  auto syncPaletteScroll = [&]() {
    const auto& items = getPaletteTabItems(paletteTab, paletteInsertPrgm);
    int total = static_cast<int>(items.size());
    const int vis = 6;
    paletteSel = std::clamp(paletteSel, 0, std::max(0, total - 1));
    if (paletteSel < paletteScroll) paletteScroll = paletteSel;
    if (paletteSel >= paletteScroll + vis) paletteScroll = paletteSel - vis + 1;
    paletteScroll = std::clamp(paletteScroll, 0, std::max(0, total - vis));
  };

  auto syncMemScroll = [&]() {
    const int total = 1 + XrpnEngine::kNumMem;
    const int vis = 6;
    memSel = std::clamp(memSel, 0, total - 1);
    if (memSel < memScroll) memScroll = memSel;
    if (memSel >= memScroll + vis) memScroll = memSel - vis + 1;
    memScroll = std::clamp(memScroll, 0, std::max(0, total - vis));
  };

  auto syncFileScroll = [&]() {
    const int vis = 4;
    int total = static_cast<int>(fileList.size());
    fileSel = std::clamp(fileSel, 0, std::max(0, total - 1));
    if (fileSel < fileScroll) fileScroll = fileSel;
    if (fileSel >= fileScroll + vis) fileScroll = fileSel - vis + 1;
    fileScroll = std::clamp(fileScroll, 0, std::max(0, total - vis));
  };

  auto switchTab = [&](MainTab next) {
    if (next == MainTab::Calc) {
      prgmNumEntry = false;
      prgmNumBuf.clear();
      prgmNumCursor = 0;
    } else if (next == MainTab::Prgm) {
      (void)engine.commitEntry();
      syncPrgmScroll();
    } else if (next == MainTab::Mem) {
      (void)engine.commitEntry();
      syncMemScroll();
    } else if (next == MainTab::Files) {
      (void)engine.commitEntry();
      fileList = scanRpnFiles();
      syncFileScroll();
    }
    activeTab = next;
    shift = ShiftMode::Normal;
  };

  auto cycleMainTab = [&](int delta) {
    int next = (static_cast<int>(activeTab) + 4 + delta) % 4;
    switchTab(static_cast<MainTab>(next));
  };

  auto dispatchCalcOp = [&](OpCode op, int arg = 0) {
    if (op == OpCode::NOP) return;
    ExecStatus st = engine.executeOp({op, 0.0, "", arg}, false);
    if (st == ExecStatus::ERR && !engine.lastError.empty()) {
      neoui_show_toast(engine.lastError.c_str(), 1500);
    }
    shift = ShiftMode::Normal;
    saveState();
  };

  auto insertPrgmOp = [&](const ProgramStep& step) {
    if (!engine.insertProgramStep(prgmCursor, step)) {
      neoui_show_toast(engine.lastError.c_str(), 1500);
      return;
    }
    prgmCursor += 1;
    syncPrgmScroll();
    shift = ShiftMode::Normal;
    saveState();
  };

  auto beginOpOrPrompt = [&](OpCode op, bool forPrgm) {
    const OpMeta* m = XrpnEngine::findOpMeta(op);
    if (m && (m->hasRegArg || m->hasLblArg || m->hasDigitArg)) {
      pendingOp = op;
      argBuf.clear();
      argForPrgmInsert = forPrgm;
      if (m->hasRegArg) {
        argPrompt = ArgPromptKind::Reg;
        argPickerIdx = 0;
      } else if (m->hasLblArg) {
        argPrompt = ArgPromptKind::Label;
        argPickerIdx = 0;
      } else {
        argPrompt = ArgPromptKind::Digits;
        argPickerIdx = std::clamp(engine.displayDigits, 0, 9);
      }
      shift = ShiftMode::Normal;
      return;
    }
    if (forPrgm) {
      insertPrgmOp({op, 0.0, "", 0});
    } else {
      dispatchCalcOp(op, 0);
    }
  };

  auto completeArgPrompt = [&](int argVal) {
    OpCode op = pendingOp;
    bool forPrgm = argForPrgmInsert;
    argPrompt = ArgPromptKind::Idle;
    argBuf.clear();
    if (forPrgm) {
      insertPrgmOp({op, 0.0, "", argVal});
    } else {
      dispatchCalcOp(op, argVal);
    }
  };

  auto startOrToggleProgram = [&]() {
    if (engine.running) {
      engine.running = false;
      pauseUntilMs = 0;
      neoui_show_toast(_("Program stopped"), 1000);
      saveState();
      return;
    }
    if (engine.program.empty()) {
      neoui_show_toast(_("Program empty"), 1200);
      return;
    }
    int startIdx = (activeTab == MainTab::Prgm &&
                    prgmCursor < static_cast<int>(engine.program.size()))
                       ? prgmCursor
                       : ((engine.pc >= 0 &&
                           engine.pc < static_cast<int>(engine.program.size()))
                              ? engine.pc
                              : 0);
    if (!engine.startProgramAt(startIdx)) {
      neoui_show_toast(engine.lastError.c_str(), 1400);
      return;
    }
    pauseUntilMs = 0;
    if (activeTab == MainTab::Prgm) {
      activeTab = MainTab::Calc;
    }
  };

  auto showWithPath = [&](const std::string& openPath) {
    if (!openPath.empty()) {
      if (engine.loadProgramFile(openPath)) {
        prgmCursor = 0;
        syncPrgmScroll();
        switchTab(MainTab::Calc);
        saveState();
        int nSteps = static_cast<int>(engine.program.size());
        std::string msg = trFmt(
            P_("Loaded %s (%d step)", "Loaded %s (%d steps)", nSteps),
            engine.programTitle.c_str(), nSteps);
        neoui_show_toast(msg.c_str(), 1600);
      } else {
        neoui_show_toast(engine.lastError.empty() ? _("Load failed")
                                                  : engine.lastError.c_str(),
                         1700);
      }
    }
    closeOtherPlugins("rpn");
    visible = true;
    neoui_show();
    neoui_raise_and_grab();
    writeIntFile(activePidPath, static_cast<int>(::getpid()));
  };

  auto render = [&]() {
    if (!visible) return;
    neo->checkReloadTheme();
    const auto& spec = neo->theme.spec;
    neoui_begin_frame();

    // Header
    std::string hdrTitle = "XRPN";
    int hdrTitleCol = NEO_TEXT_WHITE;
    std::string badge = std::string(engine.angleLabel()) + " · " + engine.displayLabel();
    int badgeCol = NEO_TEXT_LIGHT;

    if (engine.running) {
      hdrTitle = _("XRPN RUN");
      hdrTitleCol = NEO_TEXT_GREEN;
      char pbuf[24];
      std::snprintf(pbuf, sizeof(pbuf), "PC %02d/%zu",
                    std::min(engine.pc + 1, static_cast<int>(engine.program.size())),
                    engine.program.size());
      badge = pbuf;
      badgeCol = NEO_TEXT_GREEN;
    } else if (shift == ShiftMode::F) {
      hdrTitle = "XRPN [f]";
      hdrTitleCol = NEO_TEXT_YELLOW;
    } else if (shift == ShiftMode::G) {
      hdrTitle = "XRPN [g]";
      hdrTitleCol = NEO_TEXT_BLUE;
    } else if (!engine.program.empty()) {
      badge += " · P" + std::to_string(engine.program.size());
    }
    if (!engine.lastError.empty() && !engine.running) {
      badge = engine.lastError;
      badgeCol = NEO_TEXT_RED;
    }
    neoui_draw_header_ex(32, kIconCalc, NEO_TEXT_YELLOW, hdrTitle.c_str(),
                         hdrTitleCol, badge.c_str(), badgeCol);

    // Tab strip (y=32..54)
    neoui_draw_tabs(_("Calc|Prgm|Mem|Files"), static_cast<int>(activeTab), 32, 22);

    if (activeTab == MainTab::Calc) {
      // --- LCD Stack Bezel (y=56..158) ---
      neoui_fill_rect(4, 56, 232, 102, spec.bgInput);
      neoui_draw_rect(4, 56, 231, 101,
                      engine.running ? spec.success
                                     : (shift == ShiftMode::F
                                            ? spec.accent
                                            : (shift == ShiftMode::G ? spec.accentAlt
                                                                     : spec.border)));

      std::string tStr = engine.formatReg(engine.t);
      std::string zStr = engine.formatReg(engine.z);
      std::string yStr = engine.formatReg(engine.y);
      std::string xStr = engine.formatDisplayX();

      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 10, 58, 15, "T:", 22);
      neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_MUTED, 230, 58, 15,
                            tStr.c_str(), 196);

      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 10, 74, 15, "Z:", 22);
      neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_MUTED, 230, 74, 15,
                            zStr.c_str(), 196);

      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_LIGHT, 10, 91, 17, "Y:", 22);
      neoui_draw_text_right(NEO_FONT_MAIN, NEO_TEXT_LIGHT, 230, 90, 18,
                            yStr.c_str(), 196);

      neoui_draw_line(10, 110, 230, 110, spec.divider);

      neoui_draw_text(NEO_FONT_MAIN, NEO_TEXT_YELLOW, 10, 117, 22, "X:", 24);
      int xRole = pickValueFontRole(xStr, 196);
      int xTextY = (xRole == NEO_FONT_LARGE) ? 112 : ((xRole == NEO_FONT_MAIN) ? 117 : 120);
      neoui_draw_text_right(xRole, NEO_TEXT_WHITE, 230, xTextY, 28,
                            xStr.c_str(), 198);

      // Status micro-row at bottom of LCD (y=141..156)
      if (!engine.lastError.empty()) {
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_RED, 10, 141, 15,
                        engine.lastError.c_str(), 150);
      } else {
        std::string lx = "LSTx: " + engine.formatReg(engine.lastX);
        neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 10, 141, 15,
                        fitTextSingleLine(NEO_FONT_SMALL, lx, 150).c_str(), 150);
      }
      std::string rStat;
      if (engine.statN > 0) rStat = "Σn=" + std::to_string(engine.statN);
      else if (!engine.program.empty()) rStat = fitTextSingleLine(NEO_FONT_SMALL, engine.programTitle, 68);
      if (!rStat.empty()) {
        neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_BLUE, 230, 141, 15,
                              rStat.c_str(), 72);
      }

      // --- Adaptive 12-Key + D-Pad Micro-Legend (y=160..268) ---
      neoui_fill_rect(4, 160, 232, 19, spec.bgAltEven);
      const char* dpadHint = _("▲+ ▼- ◀÷ ▶× ●ENT [Call]Tab");
      int dpadCol = NEO_TEXT_LIGHT;
      if (engine.running) {
        dpadHint = _("[Call] Stop   [Back] Halt");
        dpadCol = NEO_TEXT_GREEN;
      } else if (shift == ShiftMode::F) {
        dpadHint = _("▲x<>y ▼R↓ ◀π ▶LST ●DRG");
        dpadCol = NEO_TEXT_YELLOW;
      } else if (shift == ShiftMode::G) {
        dpadHint = _("▲R↑ ▼Σ- ◀Tab ▶Tab [Call]R/S");
        dpadCol = NEO_TEXT_BLUE;
      }
      neoui_draw_text_centered(NEO_FONT_SMALL, dpadCol, 4, 161, 232, 17,
                               dpadHint);

      struct KeyCell {
        const char* k;
        const char* fLbl;
        const char* gLbl;
      };
      static const KeyCell kCells[12] = {
          {"1", "sin", "asin"},  {"2", "cos", "acos"}, {"3", "tan", "atan"},
          {"4", "√x", "STO"},    {"5", "x²", "RCL"},   {"6", "y^x", "x√y"},
          {"7", "ln", "e^x"},    {"8", "log", "10^x"}, {"9", "1/x", "Σ+"},
          {"*", "EEX", "x!"},    {"0", "+/-", "%"},    {"#", "->g", "Off"},
      };

      for (int row = 0; row < 4; ++row) {
        int cy = 181 + row * 22;
        for (int col = 0; col < 3; ++col) {
          int idx = row * 3 + col;
          int cx = 4 + col * 78;
          uint32_t bg = spec.bgAltOdd;
          uint32_t bd = spec.border;
          if (shift == ShiftMode::F) {
            bg = blendRgb(spec.bgAltEven, spec.accent, 14);
            bd = blendRgb(spec.border, spec.accent, 45);
          } else if (shift == ShiftMode::G) {
            bg = blendRgb(spec.bgAltEven, spec.accentAlt, 18);
            bd = blendRgb(spec.border, spec.accentAlt, 50);
          }
          neoui_fill_rect(cx, cy, 76, 20, bg);
          neoui_draw_rect(cx, cy, 75, 19, bd);

          std::string keyTag = (idx == 9 && shift == ShiftMode::Normal)
                                   ? "* ."
                                   : std::string(kCells[idx].k);
          const char* fnLbl = (shift == ShiftMode::G)
                                  ? kCells[idx].gLbl
                                  : ((shift == ShiftMode::F)
                                         ? kCells[idx].fLbl
                                         : (idx == 11 ? "f / g" : kCells[idx].fLbl));
          int lblCol = (shift == ShiftMode::G)
                           ? NEO_TEXT_BLUE
                           : ((shift == ShiftMode::F || idx == 11)
                                  ? NEO_TEXT_YELLOW
                                  : NEO_TEXT_MUTED);
          neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_WHITE, cx + 4, cy + 2, 16,
                          keyTag.c_str(), 22);
          neoui_draw_text_right(NEO_FONT_SMALL, lblCol, cx + 72, cy + 2, 16,
                                fnLbl, 48);
        }
      }

      if (engine.running) {
        neoui_draw_softkeys(_("Stop"), _("PAUSE"), _("Stop"));
      } else if (shift != ShiftMode::Normal) {
        neoui_draw_softkeys(_("Funcs"),
                            shift == ShiftMode::F ? "DEG/RAD" : "R/S",
                            _("Cancel"));
      } else {
        neoui_draw_softkeys(_("Funcs"), _("ENTER"), _("Close"));
      }

    } else if (activeTab == MainTab::Prgm) {
      // --- 100-Step Program Editor (y=56..268) ---
      neoui_fill_rect(4, 56, 232, 22, spec.bgAltEven);
      std::string info = fitTextSingleLine(NEO_FONT_SMALL, engine.programTitle, 136);
      int nSteps = static_cast<int>(engine.program.size());
      std::string cntStr = trFmt(_("%d/%d steps"), nSteps, XrpnEngine::kMaxProgramSteps);
      neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_YELLOW, 8, 59, 16, info.c_str(), 142);
      neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_LIGHT, 230, 59, 16,
                            cntStr.c_str(), 84);

      const int listY = 80;
      const int rowH = 22;
      const int vis = 7;
      int total = static_cast<int>(engine.program.size()) + 1;
      for (int i = 0; i < vis; ++i) {
        int idx = prgmScroll + i;
        if (idx >= total) break;
        int ry = listY + i * rowH;
        bool isSel = (idx == prgmCursor);
        bool isPc = (idx == engine.pc);
        uint32_t rowBg = isSel ? spec.selBg
                               : ((i % 2 == 0) ? spec.bgAltEven : spec.bgAltOdd);
        neoui_fill_rect(4, ry, 228, rowH - 1, rowBg);
        if (isSel) neoui_draw_rect(4, ry, 227, rowH - 2, spec.accent);

        if (idx < static_cast<int>(engine.program.size())) {
          char lnum[16];
          std::snprintf(lnum, sizeof(lnum), "%s%03d", isPc ? "▶" : " ", idx + 1);
          std::string txt = XrpnEngine::stepToText(engine.program[idx]);
          neoui_draw_text(NEO_FONT_SMALL,
                          isPc ? NEO_TEXT_GREEN : (isSel ? NEO_TEXT_YELLOW : NEO_TEXT_MUTED),
                          8, ry + 3, 16, lnum, 40);
          neoui_draw_text(NEO_FONT_MAIN,
                          isSel ? NEO_TEXT_WHITE : NEO_TEXT_LIGHT,
                          50, ry + 2, 18,
                          fitTextSingleLine(NEO_FONT_MAIN, txt, 174).c_str(),
                          176);
        } else {
          neoui_draw_text(NEO_FONT_SMALL, NEO_TEXT_MUTED, 50, ry + 3, 16,
                          _("[END - Insert Here]"), 176);
        }
      }
      neoui_draw_scrollbar(234, listY, vis * rowH, total, vis, prgmScroll);

      if (prgmNumEntry) {
        neoui_fill_rect(4, 236, 232, 30, spec.bgInputFocus);
        neoui_draw_rect(4, 236, 231, 29, spec.accent);
        neoui_draw_text(NEO_FONT_MAIN, NEO_TEXT_YELLOW, 8, 241, 20, "NUM:", 36);
        neoui_draw_input_box_ex(42, 236, 136, 30, 1, "", prgmNumBuf.c_str(),
                                "", 0, static_cast<int>(prgmNumCursor));
        neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_YELLOW, 230, 243, 16,
                              _("[OK] Ins"), 50);
        neoui_draw_softkeys(_("Insert"), _("INSERT"), _("Cancel"));
      } else {
        neoui_draw_text_centered(
            NEO_FONT_SMALL, NEO_TEXT_MUTED, 4, 240, 232, 24,
            _("[0-9]Num [#]Run [Bksp]Del [Call]Tab"));
        neoui_draw_softkeys(_("Op+"), _("Step..."), _("Calc"));
      }

      if (prgmMenuOpen) {
        neoui_draw_menu_popup(
            _("Run Program (R/S)|Insert Operation (Palette)|Insert Literal Number|Single Step (Run 1)|Set PC to Step|Delete Step|Clear All Steps"),
            nullptr, prgmMenuSel, 6);
      } else if (prgmClearConfirm) {
        neoui_draw_confirm_dialog(_("Clear Program?"), _("Remove all program steps?"),
                                  _("Unsaved edits will be lost."), _("Keep"),
                                  _("Clear All"), prgmClearSel);
      }

    } else if (activeTab == MainTab::Mem) {
      // --- 20 Registers R00..R19 + 2-Var Stats View (y=56..268) ---
      const int listY = 56;
      const int rowH = 31;
      const int vis = 6;
      const int total = 1 + XrpnEngine::kNumMem;
      for (int i = 0; i < vis; ++i) {
        int idx = memScroll + i;
        if (idx >= total) break;
        int ry = listY + i * rowH;
        bool isSel = (idx == memSel);
        if (idx == 0) {
          std::string statTitle = trFmt(_("Stats (n=%d)"), engine.statN);
          std::string statSub = _("Empty (use Σ+ to add)");
          if (engine.statN >= 2) {
            double n = static_cast<double>(engine.statN);
            double mx = engine.sumX / n;
            double my = engine.sumY / n;
            double sxx = n * engine.sumX2 - engine.sumX * engine.sumX;
            if (std::fabs(sxx) > 1e-18) {
              double m = (n * engine.sumXY - engine.sumX * engine.sumY) / sxx;
              statSub = "x̄=" + engine.formatReg(mx) + " ȳ=" + engine.formatReg(my) +
                        " m=" + engine.formatReg(m);
            } else {
              statSub = "x̄=" + engine.formatReg(mx) + " ȳ=" + engine.formatReg(my);
            }
          } else if (engine.statN == 1) {
            statSub = "x=" + engine.formatReg(engine.sumX) + " y=" + engine.formatReg(engine.sumY);
          }
          neoui_draw_list_row(i, ry, rowH, isSel ? 1 : 0, kRpnIconReg,
                              NEO_TEXT_BLUE, statTitle.c_str(),
                              fitTextSingleLine(NEO_FONT_SMALL, statSub, 200).c_str(),
                              "");
        } else {
          int r = idx - 1;
          char rname[16];
          std::snprintf(rname, sizeof(rname), "R%02d", r);
          std::string rval = engine.formatReg(engine.mem[r]);
          std::string rightHint = (engine.mem[r] != 0.0) ? "●" : "";
          neoui_draw_list_row(i, ry, rowH, isSel ? 1 : 0, kRpnIconReg,
                              NEO_TEXT_MUTED, rname, rval.c_str(),
                              rightHint.c_str());
        }
      }
      neoui_draw_scrollbar(234, listY, vis * rowH, total, vis, memScroll);
      neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 4, 244, 232, 20,
                               _("[OK] RCL->X  [Bksp] Zero  [Call] Tab"));
      neoui_draw_softkeys(_("Actions"), memSel == 0 ? _("Stat..") : "RCL->X", _("Calc"));

      if (memMenuOpen) {
        const char* mItems =
            (memSel == 0)
                ? _("Push x̄, ȳ to Stack|Push sx, sy to Stack|Push L.R. (b, m) to Stack|Clear Statistics|Zero All R00-R19")
                : _("Recall Register -> X|Store X -> Register|Copy Value to Clipboard|Zero This Register|Zero All R00-R19|Clear Statistics");
        neoui_draw_menu_popup(mItems, nullptr, memMenuSel, 6);
      }

    } else if (activeTab == MainTab::Files) {
      // --- Program Files Save / Load (y=56..268) ---
      const int listY = 58;
      const int rowH = 44;
      const int vis = 4;
      int total = static_cast<int>(fileList.size());
      for (int i = 0; i < vis; ++i) {
        int idx = fileScroll + i;
        if (idx >= total) break;
        int ry = listY + i * rowH;
        const auto& item = fileList[idx];
        bool isSel = (idx == fileSel);
        std::string badgeTxt = item.isSaveRow
                                   ? ""
                                   : ((item.isUser ? "USR " : "SYS ") +
                                      std::to_string(item.stepCount) + "st");
        std::string sub = item.desc.empty() ? item.filename : item.desc;
        neoui_draw_list_row(
            i, ry, rowH, isSel ? 1 : 0,
            item.isSaveRow ? kRpnIconSave : kIconFile,
            item.isSaveRow ? NEO_TEXT_GREEN
                           : (item.isUser ? NEO_TEXT_YELLOW : NEO_TEXT_BLUE),
            fitTextSingleLine(NEO_FONT_MAIN, item.title, 152).c_str(),
            fitTextSingleLine(NEO_FONT_SMALL, sub, 198).c_str(),
            badgeTxt.c_str());
      }
      neoui_draw_scrollbar(234, listY, vis * rowH, total, vis, fileScroll);
      neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 4, 240, 232, 24,
                               _("[OK] Load/Save   [Call/◀▶] Tab"));
      neoui_draw_softkeys(_("Actions"),
                          (!fileList.empty() && fileList[fileSel].isSaveRow)
                              ? _("SAVE")
                              : _("LOAD"),
                          _("Calc"));

      if (fileMenuOpen && !fileList.empty() && !fileList[fileSel].isSaveRow) {
        const char* fItems =
            fileList[fileSel].isUser
                ? _("Load Program|Load & Open Prgm Tab|Save Over File|Delete Program File")
                : _("Load Program|Load & Open Prgm Tab|Save Copy to User Dir");
        neoui_draw_menu_popup(fItems, nullptr, fileMenuSel, 5);
      } else if (saveModalOpen) {
        neoui_draw_modal_box(8, 52, 224, 186, kRpnIconSave, NEO_TEXT_GREEN,
                             _("Save .rpn File"));
        neoui_draw_input_box(16, 92, 208, 42, 1, _("Program Title / Name"),
                             neoui_input_get_text(), "my-program", 0);
        neoui_draw_text_centered(NEO_FONT_SMALL, NEO_TEXT_MUTED, 16, 140, 208,
                                 18, _("[#] Mode  [R] Commit  [OK] Save"));
        neoui_draw_multitap_bar(12, 174, 216, 24, _("[OK] Save .rpn"));
        neoui_draw_softkeys(_("Save"), _("SAVE"), _("Cancel"));
      } else if (fileDeleteConfirm && !fileList.empty()) {
        neoui_draw_confirm_dialog(_("Delete Program?"),
                                  fileList[fileSel].title.c_str(),
                                  _("Delete this .rpn file?"), _("Keep"), _("Delete"),
                                  fileDeleteSel);
      }
    }

    // --- Overlays rendered above tabs ---
    if (paletteOpen) {
      static const char* const kPalCatLong[6] = {
          N_("Trig"), N_("Math"), N_("Stats"), N_("Stack/Mem"), N_("Flow"), N_("Mode")};
      static const char* const kPalTabs[6] = {
          N_("Trig"), N_("Math"), N_("Stat"), N_("Stk"), N_("Flow"), N_("Mode")};
      static const char* const kPalTabsShort[6] = {
          N_("Trg"), N_("Mth"), N_("Sta"), N_("Stk"), N_("Flw"), N_("Mod")};
      std::string palTitle =
          trFmt(paletteInsertPrgm ? _("Insert · %s") : _("Funcs · %s"),
                _(kPalCatLong[paletteTab]));
      neoui_draw_modal_box(6, 36, 228, 228, kIconCalc, NEO_TEXT_YELLOW,
                           palTitle.c_str());

      // Draw category tab bar strictly inside modal inset borders (x=12..227)
      const int barX = 12;
      const int barY = 67;
      const int barW = 216;
      const int barH = 21;
      neoui_set_clip(barX, barY, barW, barH);
      neoui_fill_rect(barX, barY, barW, barH, spec.bgHeader);
      for (int i = 0; i < 6; ++i) {
        int cx = barX + (i * barW) / 6;
        int cw = barX + ((i + 1) * barW) / 6 - cx;
        bool active = (i == paletteTab);
        if (active) {
          neoui_fill_rect(cx, barY, cw, barH - 1, spec.selBg);
          neoui_fill_rect(cx, barY + barH - 2, cw, 2, spec.accent);
        }
        const char* palLbl = _(kPalTabs[i]);
        const char* lbl =
            (neoui_text_width(NEO_FONT_SMALL, palLbl) > cw - 2)
                ? _(kPalTabsShort[i])
                : palLbl;
        neoui_draw_text_centered(NEO_FONT_SMALL,
                                 active ? NEO_TEXT_WHITE : NEO_TEXT_MUTED,
                                 cx, barY, cw, barH - 2, lbl);
      }
      neoui_fill_rect(barX, barY + barH - 1, barW, 1, spec.border);
      neoui_reset_clip();

      const auto& items = getPaletteTabItems(paletteTab, paletteInsertPrgm);
      const int pY = 92;
      const int pRowH = 26;
      const int pVis = 6;
      for (int i = 0; i < pVis; ++i) {
        int idx = paletteScroll + i;
        if (idx >= static_cast<int>(items.size())) break;
        int ry = pY + i * pRowH;
        bool isSel = (idx == paletteSel);
        uint32_t rowBg = isSel ? spec.selBg
                               : ((i % 2 == 0) ? spec.bgAltEven : spec.bgAltOdd);
        neoui_fill_rect(12, ry, 208, pRowH - 1, rowBg);
        if (isSel) neoui_draw_rect(12, ry, 208, pRowH - 1, spec.accent);
        neoui_draw_text(NEO_FONT_MAIN,
                        isSel ? NEO_TEXT_WHITE : NEO_TEXT_YELLOW,
                        16, ry + 2, 22, items[idx].label, 94);
        neoui_draw_text_right(NEO_FONT_SMALL,
                              isSel ? NEO_TEXT_LIGHT : NEO_TEXT_MUTED,
                              216, ry + 4, 18, items[idx].hint, 110);
      }
      neoui_draw_scrollbar(223, pY, pVis * pRowH, static_cast<int>(items.size()),
                           pVis, paletteScroll);
      neoui_draw_softkeys(_("Select"), _("EXEC"), _("Close"));
    } else if (argPrompt != ArgPromptKind::Idle) {
      const OpMeta* m = XrpnEngine::findOpMeta(pendingOp);
      const char* opName = m ? m->mnemonic : "ARG";
      neoui_draw_modal_box(10, 50, 220, 198, kRpnIconReg, NEO_TEXT_YELLOW,
                           opName);
      if (argPrompt == ArgPromptKind::Reg) {
        std::string entryTxt =
            trFmt(_("Reg: %s (00..19)"), argBuf.empty() ? "--" : argBuf.c_str());
        neoui_draw_text_centered(NEO_FONT_MAIN, NEO_TEXT_WHITE, 16, 86, 208, 20,
                                 entryTxt.c_str());
        int startReg = std::clamp(argPickerIdx - 2, 0, XrpnEngine::kNumMem - 5);
        for (int i = 0; i < 5; ++i) {
          int r = startReg + i;
          int ry = 112 + i * 22;
          bool isSel = (r == argPickerIdx);
          neoui_fill_rect(18, ry, 204, 20,
                          isSel ? spec.selBg : spec.bgAltEven);
          char rb[16];
          std::snprintf(rb, sizeof(rb), "R%02d", r);
          neoui_draw_text(NEO_FONT_SMALL,
                          isSel ? NEO_TEXT_WHITE : NEO_TEXT_YELLOW,
                          24, ry + 2, 16, rb, 36);
          neoui_draw_text_right(NEO_FONT_SMALL, NEO_TEXT_LIGHT, 216, ry + 2,
                                16, engine.formatReg(engine.mem[r]).c_str(),
                                150);
        }
        neoui_draw_softkeys(_("Use"), _("OK"), _("Cancel"));
      } else {
        const char* pDesc =
            (argPrompt == ArgPromptKind::Label)
                ? _("Press label digit 0..9")
                : _("Press precision digit 0..9");
        neoui_draw_text_centered(NEO_FONT_MAIN, NEO_TEXT_LIGHT, 16, 108, 208, 22,
                                 pDesc);
        std::string pickDisp =
            trFmt(argPrompt == ArgPromptKind::Label ? _("Label %d") : _("Digits %d"),
                  argPickerIdx);
        neoui_draw_text_centered(NEO_FONT_LARGE, NEO_TEXT_YELLOW, 16, 144, 208,
                                 32, pickDisp.c_str());
        neoui_draw_softkeys(_("Use"), _("OK"), _("Cancel"));
      }
    }

    neoui_draw_toast(nullptr);
    neoui_end_frame();
  };

  if (!cliArg.empty() && cliArg != "close") {
    showWithPath(cliArg);
  } else if (cliArg != "close") {
    showWithPath("");
  }
  render();

  while (gRunning) {
    // 1. Handle FIFO commands cleanly without dropping partial lines.
    if (fifoFd >= 0) {
      std::vector<std::string> cmds;
      readFifoAccumulateLines(fifoFd, fifoCarry, &cmds);
      for (const auto& cmd : cmds) {
        if (cmd == "SHOW" || cmd == "OPEN") {
          showWithPath("");
          render();
        } else if (cmd.rfind("OPEN ", 0) == 0) {
          showWithPath(cmd.substr(5));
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

    // 2. Step running program non-blockingly when active.
    if (engine.running) {
      int64_t tNow = nowMs();
      if (pauseUntilMs == 0 || tNow >= pauseUntilMs) {
        pauseUntilMs = 0;
        ExecStatus st = engine.runSlice(1000, 100000);
        if (st == ExecStatus::PAUSE) {
          pauseUntilMs = nowMs() + 700;
          render();
        } else if (st == ExecStatus::HALT) {
          saveState();
          render();
        } else if (st == ExecStatus::ERR) {
          neoui_show_toast(engine.lastError.c_str(), 1700);
          saveState();
          render();
        }
      }
    }

    // 3. Process NeoUI events.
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
          if (!paletteOpen && argPrompt == ArgPromptKind::Idle && !saveModalOpen) {
            neoui_ungrab();
            sendPluginCommand("xdrawer", "OPEN");
          }
        } else if (ev == NEO_EV_KEY_PRESS || ev == NEO_EV_SOFTKEY_LEFT ||
                   ev == NEO_EV_SOFTKEY_RIGHT) {
          int k = neoui_event_key();
          if (ev == NEO_EV_SOFTKEY_LEFT) k = NEO_KEY_SOFT_LEFT;
          if (ev == NEO_EV_SOFTKEY_RIGHT) k = NEO_KEY_SOFT_RIGHT;
          KeySym ks = static_cast<KeySym>(neoui_event_keysym());

          // Program interruption on any stop key while running
          if (engine.running) {
            if (k == NEO_KEY_CALL || k == NEO_KEY_BACK ||
                k == NEO_KEY_SOFT_LEFT || k == NEO_KEY_SOFT_RIGHT ||
                k == NEO_KEY_OK || k == NEO_KEY_END) {
              engine.running = false;
              pauseUntilMs = 0;
              neoui_show_toast(_("Program stopped"), 1100);
              saveState();
              render();
            }
            ev = neoui_poll_event(0);
            continue;
          }

          // Highest priority: ArgPrompt modal (R00..19 / LBL 0..9 / FIX 0..9)
          if (argPrompt != ArgPromptKind::Idle) {
            if (k == NEO_KEY_SOFT_RIGHT || k == NEO_KEY_BACK ||
                ks == XK_Escape) {
              argPrompt = ArgPromptKind::Idle;
              argBuf.clear();
            } else if (k >= NEO_KEY_0 && k <= NEO_KEY_9) {
              int d = k - NEO_KEY_0;
              if (argPrompt == ArgPromptKind::Reg) {
                argBuf.push_back(static_cast<char>('0' + d));
                if (argBuf.size() == 2) {
                  int r = std::atoi(argBuf.c_str());
                  if (r >= 0 && r < XrpnEngine::kNumMem) {
                    completeArgPrompt(r);
                  } else {
                    neoui_show_toast(_("Reg 00..19 only"), 1200);
                    argBuf.clear();
                  }
                } else {
                  argPickerIdx = d;
                }
              } else {
                completeArgPrompt(d);
              }
            } else if (k == NEO_KEY_UP) {
              int lim = (argPrompt == ArgPromptKind::Reg) ? XrpnEngine::kNumMem : 10;
              argPickerIdx = (argPickerIdx + lim - 1) % lim;
            } else if (k == NEO_KEY_DOWN) {
              int lim = (argPrompt == ArgPromptKind::Reg) ? XrpnEngine::kNumMem : 10;
              argPickerIdx = (argPickerIdx + 1) % lim;
            } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                       ks == XK_Return || ks == XK_KP_Enter) {
              int chosen = argBuf.empty() ? argPickerIdx : std::atoi(argBuf.c_str());
              completeArgPrompt(chosen);
            }
            render();

          } else if (paletteOpen) {
            const auto& items = getPaletteTabItems(paletteTab, paletteInsertPrgm);
            if (k == NEO_KEY_SOFT_RIGHT || k == NEO_KEY_BACK ||
                ks == XK_Escape) {
              paletteOpen = false;
            } else if (k == NEO_KEY_LEFT) {
              paletteTab = (paletteTab + 5) % 6;
              paletteSel = 0;
              paletteScroll = 0;
            } else if (k == NEO_KEY_RIGHT) {
              paletteTab = (paletteTab + 1) % 6;
              paletteSel = 0;
              paletteScroll = 0;
            } else if (k == NEO_KEY_UP) {
              if (!items.empty()) {
                paletteSel = (paletteSel + static_cast<int>(items.size()) - 1) %
                             static_cast<int>(items.size());
                syncPaletteScroll();
              }
            } else if (k == NEO_KEY_DOWN) {
              if (!items.empty()) {
                paletteSel = (paletteSel + 1) % static_cast<int>(items.size());
                syncPaletteScroll();
              }
            } else if (k >= NEO_KEY_1 && k <= NEO_KEY_6 &&
                       static_cast<int>(items.size()) > 0) {
              // Fast jump to visible item if desired, or OK to activate
              int target = paletteScroll + (k - NEO_KEY_1);
              if (target < static_cast<int>(items.size())) {
                paletteSel = target;
              }
            } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                       ks == XK_Return || ks == XK_KP_Enter) {
              if (!items.empty() && paletteSel < static_cast<int>(items.size())) {
                const auto& picked = items[paletteSel];
                paletteOpen = false;
                if (picked.isAppAction) {
                  if (picked.appActionId == 1) {
                    (void)engine.commitEntry();
                    std::string valStr = engine.formatReg(engine.x);
                    neoui_show_toast(copyTextToClipboardSafe(valStr)
                                         ? trFmt(_("Copied %s"), valStr.c_str()).c_str()
                                         : _("Clipboard copy failed"),
                                     1300);
                  } else if (picked.appActionId == 2) {
                    switchTab(MainTab::Prgm);
                  } else if (picked.appActionId == 3) {
                    switchTab(MainTab::Mem);
                  } else if (picked.appActionId == 4) {
                    switchTab(MainTab::Files);
                  } else if (picked.appActionId == 5) {
                    engine.clearAll();
                    prgmCursor = 0;
                    syncPrgmScroll();
                    saveState();
                    neoui_show_toast(_("All cleared"), 1200);
                  }
                } else {
                  beginOpOrPrompt(picked.op, paletteInsertPrgm);
                }
              }
            }
            render();

          } else if (!(prgmClearConfirm || prgmMenuOpen || prgmNumEntry ||
                       memMenuOpen || saveModalOpen || fileDeleteConfirm ||
                       fileMenuOpen) &&
                     (ks == XK_Tab || ks == XK_ISO_Left_Tab)) {
            cycleMainTab(ks == XK_ISO_Left_Tab ? -1 : 1);
            render();

          } else if (activeTab == MainTab::Calc) {
            // Shifted keypad mappings
            auto handleDigitAction = [&](int d) {
              if (shift == ShiftMode::Normal) {
                engine.inputDigit(d);
                return;
              }
              if (shift == ShiftMode::F) {
                static const OpCode kFMap[10] = {
                    OpCode::CHS,   // 0
                    OpCode::SIN,   // 1
                    OpCode::COS,   // 2
                    OpCode::TAN,   // 3
                    OpCode::SQRT,  // 4
                    OpCode::SQ,    // 5
                    OpCode::POW,   // 6
                    OpCode::LN,    // 7
                    OpCode::LOG10, // 8
                    OpCode::INV,   // 9
                };
                beginOpOrPrompt(kFMap[d], false);
              } else {
                static const OpCode kGMap[10] = {
                    OpCode::PCT,        // 0
                    OpCode::ASIN,       // 1
                    OpCode::ACOS,       // 2
                    OpCode::ATAN,       // 3
                    OpCode::STO,        // 4
                    OpCode::RCL,        // 5
                    OpCode::XROOT,      // 6
                    OpCode::EXP,        // 7
                    OpCode::EXP10,      // 8
                    OpCode::SIGMA_PLUS, // 9
                };
                beginOpOrPrompt(kGMap[d], false);
              }
            };

            if (k == NEO_KEY_SOFT_LEFT) {
              paletteInsertPrgm = false;
              paletteOpen = true;
              paletteSel = 0;
              paletteScroll = 0;
              shift = ShiftMode::Normal;
            } else if (k == NEO_KEY_SOFT_RIGHT) {
              if (shift != ShiftMode::Normal) {
                shift = ShiftMode::Normal;
              } else {
                closeAndExit();
                break;
              }
            } else if (k == NEO_KEY_HASH) {
              shift = static_cast<ShiftMode>((static_cast<int>(shift) + 1) % 3);
            } else if (k == NEO_KEY_STAR || ks == XK_period ||
                       ks == XK_KP_Decimal) {
              if (shift == ShiftMode::Normal) {
                engine.inputDecimal();
              } else if (shift == ShiftMode::F) {
                engine.inputEex();
                shift = ShiftMode::Normal;
              } else {
                dispatchCalcOp(OpCode::FACT);
              }
            } else if (k >= NEO_KEY_0 && k <= NEO_KEY_9) {
              handleDigitAction(k - NEO_KEY_0);
            } else if (ks >= XK_KP_0 && ks <= XK_KP_9) {
              handleDigitAction(static_cast<int>(ks - XK_KP_0));
            } else if (k == NEO_KEY_CALL) {
              if (shift == ShiftMode::Normal) {
                cycleMainTab(1);
              } else {
                startOrToggleProgram();
                shift = ShiftMode::Normal;
              }
            } else if (k == NEO_KEY_BACK || ks == XK_BackSpace) {
              if (shift != ShiftMode::Normal) {
                shift = ShiftMode::Normal;
              } else {
                engine.backspace();
                saveState();
              }
            } else if (k == NEO_KEY_OK || ks == XK_Return ||
                       ks == XK_KP_Enter) {
              if (shift == ShiftMode::F) {
                // Cycle angle mode DEG -> RAD -> GRAD
                if (engine.angleMode == AngleMode::DEG) dispatchCalcOp(OpCode::SET_RAD);
                else if (engine.angleMode == AngleMode::RAD) dispatchCalcOp(OpCode::SET_GRAD);
                else dispatchCalcOp(OpCode::SET_DEG);
              } else if (shift == ShiftMode::G) {
                startOrToggleProgram();
                shift = ShiftMode::Normal;
              } else {
                dispatchCalcOp(OpCode::ENTER);
              }
            } else if (k == NEO_KEY_UP) {
              if (shift == ShiftMode::F) dispatchCalcOp(OpCode::SWAP);
              else if (shift == ShiftMode::G) dispatchCalcOp(OpCode::RUP);
              else dispatchCalcOp(OpCode::ADD);
            } else if (k == NEO_KEY_DOWN) {
              if (shift == ShiftMode::F) dispatchCalcOp(OpCode::RDN);
              else if (shift == ShiftMode::G) dispatchCalcOp(OpCode::SIGMA_MINUS);
              else dispatchCalcOp(OpCode::SUB);
            } else if (k == NEO_KEY_LEFT) {
              if (shift == ShiftMode::F) dispatchCalcOp(OpCode::PI_CONST);
              else if (shift == ShiftMode::G) switchTab(MainTab::Files);
              else dispatchCalcOp(OpCode::DIV);
            } else if (k == NEO_KEY_RIGHT) {
              if (shift == ShiftMode::F) dispatchCalcOp(OpCode::LASTX);
              else if (shift == ShiftMode::G) switchTab(MainTab::Prgm);
              else dispatchCalcOp(OpCode::MUL);
            } else if (ks == XK_plus || ks == XK_KP_Add) {
              dispatchCalcOp(OpCode::ADD);
            } else if (ks == XK_minus || ks == XK_KP_Subtract) {
              dispatchCalcOp(OpCode::SUB);
            } else if (ks == XK_asterisk || ks == XK_KP_Multiply) {
              dispatchCalcOp(OpCode::MUL);
            } else if (ks == XK_slash || ks == XK_KP_Divide) {
              dispatchCalcOp(OpCode::DIV);
            } else if (ks == XK_e || ks == XK_E) {
              engine.inputEex();
            }
            render();

          } else if (activeTab == MainTab::Prgm) {
            if (prgmClearConfirm) {
              if (k == NEO_KEY_LEFT || k == NEO_KEY_RIGHT || k == NEO_KEY_UP ||
                  k == NEO_KEY_DOWN) {
                prgmClearSel = 1 - prgmClearSel;
              } else if (k == NEO_KEY_BACK || k == NEO_KEY_SOFT_RIGHT) {
                prgmClearConfirm = false;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT) {
                if (prgmClearSel == 1) {
                  engine.program.clear();
                  engine.pc = 0;
                  engine.callStack.clear();
                  prgmCursor = 0;
                  syncPrgmScroll();
                  saveState();
                  neoui_show_toast(_("Program cleared"), 1200);
                }
                prgmClearConfirm = false;
              }
            } else if (prgmMenuOpen) {
              if (k == NEO_KEY_UP) {
                prgmMenuSel = (prgmMenuSel + 6) % 7;
              } else if (k == NEO_KEY_DOWN) {
                prgmMenuSel = (prgmMenuSel + 1) % 7;
              } else if (k == NEO_KEY_BACK || k == NEO_KEY_SOFT_RIGHT) {
                prgmMenuOpen = false;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT) {
                prgmMenuOpen = false;
                if (prgmMenuSel == 0) {
                  startOrToggleProgram();
                } else if (prgmMenuSel == 1) {
                  paletteInsertPrgm = true;
                  paletteOpen = true;
                  paletteSel = 0;
                  paletteScroll = 0;
                } else if (prgmMenuSel == 2) {
                  prgmNumEntry = true;
                  prgmNumBuf.clear();
                  prgmNumCursor = 0;
                } else if (prgmMenuSel == 3) {
                  if (!engine.program.empty()) {
                    if (prgmCursor < static_cast<int>(engine.program.size())) {
                      engine.pc = prgmCursor;
                    }
                    ExecStatus st = engine.stepProgram();
                    prgmCursor = std::clamp(
                        engine.pc, 0, static_cast<int>(engine.program.size()));
                    syncPrgmScroll();
                    if (st == ExecStatus::ERR) {
                      neoui_show_toast(engine.lastError.c_str(), 1500);
                    } else {
                      neoui_show_toast(
                          ("X=" + engine.formatReg(engine.x)).c_str(), 1200);
                    }
                    saveState();
                  }
                } else if (prgmMenuSel == 4) {
                  engine.pc = std::clamp(
                      prgmCursor, 0,
                      std::max(0, static_cast<int>(engine.program.size()) - 1));
                  saveState();
                } else if (prgmMenuSel == 5) {
                  if (prgmCursor < static_cast<int>(engine.program.size())) {
                    engine.deleteProgramStep(prgmCursor);
                    syncPrgmScroll();
                    saveState();
                  }
                } else if (prgmMenuSel == 6) {
                  prgmClearSel = 0;
                  prgmClearConfirm = true;
                }
              }
            } else if (prgmNumEntry) {
              if (k >= NEO_KEY_0 && k <= NEO_KEY_9) {
                char d = static_cast<char>('0' + (k - NEO_KEY_0));
                bananarchy::TextCursor::insertAt(prgmNumBuf, prgmNumCursor,
                                                 std::string(1, d), 16);
              } else if (k == NEO_KEY_STAR || ks == XK_period) {
                if (prgmNumBuf.find('.') == std::string::npos &&
                    prgmNumBuf.find('e') == std::string::npos) {
                  if (prgmNumBuf.empty()) {
                    prgmNumBuf = "0.";
                    prgmNumCursor = 2;
                  } else {
                    bananarchy::TextCursor::insertAt(prgmNumBuf, prgmNumCursor,
                                                     ".", 16);
                  }
                }
              } else if (k == NEO_KEY_HASH) {
                // Toggle leading sign in program literal entry
                if (!prgmNumBuf.empty() && prgmNumBuf[0] == '-') {
                  prgmNumBuf.erase(0, 1);
                  if (prgmNumCursor > 0) --prgmNumCursor;
                } else {
                  prgmNumBuf.insert(0, 1, '-');
                  ++prgmNumCursor;
                }
              } else if (k == NEO_KEY_LEFT) {
                bananarchy::TextCursor::moveLeft(prgmNumBuf, prgmNumCursor);
              } else if (k == NEO_KEY_RIGHT) {
                bananarchy::TextCursor::moveRight(prgmNumBuf, prgmNumCursor);
              } else if (ks == XK_Home || ks == XK_KP_Home) {
                bananarchy::TextCursor::moveHome(prgmNumCursor);
              } else if (ks == XK_End || ks == XK_KP_End) {
                bananarchy::TextCursor::moveEnd(prgmNumBuf, prgmNumCursor);
              } else if (ks == XK_Delete || ks == XK_KP_Delete) {
                bananarchy::TextCursor::deleteAt(prgmNumBuf, prgmNumCursor);
              } else if (k == NEO_KEY_BACK || ks == XK_BackSpace) {
                if (!prgmNumBuf.empty()) {
                  bananarchy::TextCursor::backspaceAt(prgmNumBuf, prgmNumCursor);
                } else {
                  prgmNumEntry = false;
                  prgmNumCursor = 0;
                }
              } else if (k == NEO_KEY_SOFT_RIGHT || ks == XK_Escape) {
                prgmNumEntry = false;
                prgmNumBuf.clear();
                prgmNumCursor = 0;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                         ks == XK_Return) {
                double val = 0.0;
                if (!prgmNumBuf.empty() &&
                    XrpnEngine::parseNumberString(prgmNumBuf, val)) {
                  insertPrgmOp({OpCode::NUM, val, prgmNumBuf, 0});
                }
                prgmNumEntry = false;
                prgmNumBuf.clear();
                prgmNumCursor = 0;
              }
            } else {
              if (k == NEO_KEY_SOFT_RIGHT) {
                switchTab(MainTab::Calc);
              } else if (k == NEO_KEY_SOFT_LEFT) {
                paletteInsertPrgm = true;
                paletteOpen = true;
                paletteSel = 0;
                paletteScroll = 0;
              } else if (k == NEO_KEY_LEFT) {
                switchTab(MainTab::Calc);
              } else if (k == NEO_KEY_RIGHT) {
                switchTab(MainTab::Mem);
              } else if (k == NEO_KEY_UP) {
                if (prgmCursor > 0) --prgmCursor;
                syncPrgmScroll();
              } else if (k == NEO_KEY_DOWN) {
                int maxIdx = static_cast<int>(engine.program.size());
                if (prgmCursor < maxIdx) ++prgmCursor;
                syncPrgmScroll();
              } else if (k >= NEO_KEY_0 && k <= NEO_KEY_9) {
                prgmNumEntry = true;
                prgmNumBuf.assign(1, static_cast<char>('0' + (k - NEO_KEY_0)));
                prgmNumCursor = prgmNumBuf.size();
              } else if (k == NEO_KEY_STAR) {
                prgmNumEntry = true;
                prgmNumBuf = "0.";
                prgmNumCursor = prgmNumBuf.size();
              } else if (k == NEO_KEY_BACK || ks == XK_BackSpace) {
                if (prgmCursor < static_cast<int>(engine.program.size())) {
                  engine.deleteProgramStep(prgmCursor);
                  syncPrgmScroll();
                  saveState();
                }
              } else if (k == NEO_KEY_HASH) {
                startOrToggleProgram();
              } else if (k == NEO_KEY_CALL) {
                cycleMainTab(1);
              } else if (k == NEO_KEY_OK || ks == XK_Return) {
                prgmMenuSel = 0;
                prgmMenuOpen = true;
              }
            }
            render();

          } else if (activeTab == MainTab::Mem) {
            const int totalMemRows = 1 + XrpnEngine::kNumMem;
            if (memMenuOpen) {
              int nItems = (memSel == 0) ? 5 : 6;
              if (k == NEO_KEY_UP) {
                memMenuSel = (memMenuSel + nItems - 1) % nItems;
              } else if (k == NEO_KEY_DOWN) {
                memMenuSel = (memMenuSel + 1) % nItems;
              } else if (k == NEO_KEY_BACK || k == NEO_KEY_SOFT_RIGHT) {
                memMenuOpen = false;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT) {
                memMenuOpen = false;
                if (memSel == 0) {
                  if (memMenuSel == 0) dispatchCalcOp(OpCode::STAT_MEAN);
                  else if (memMenuSel == 1) dispatchCalcOp(OpCode::STAT_SDEV);
                  else if (memMenuSel == 2) dispatchCalcOp(OpCode::STAT_LR);
                  else if (memMenuSel == 3) dispatchCalcOp(OpCode::CLSIG);
                  else if (memMenuSel == 4) dispatchCalcOp(OpCode::CLREG);
                  if (memMenuSel <= 2 && engine.lastError.empty()) {
                    switchTab(MainTab::Calc);
                  }
                } else {
                  int r = memSel - 1;
                  if (memMenuSel == 0) {
                    dispatchCalcOp(OpCode::RCL, r);
                    switchTab(MainTab::Calc);
                  } else if (memMenuSel == 1) {
                    dispatchCalcOp(OpCode::STO, r);
                    neoui_show_toast(_("Stored X"), 1000);
                  } else if (memMenuSel == 2) {
                    std::string v = engine.formatReg(engine.mem[r]);
                    neoui_show_toast(copyTextToClipboardSafe(v)
                                         ? trFmt(_("Copied %s"), v.c_str()).c_str()
                                         : _("Copy failed"),
                                     1200);
                  } else if (memMenuSel == 3) {
                    engine.mem[r] = 0.0;
                    saveState();
                  } else if (memMenuSel == 4) {
                    dispatchCalcOp(OpCode::CLREG);
                  } else if (memMenuSel == 5) {
                    dispatchCalcOp(OpCode::CLSIG);
                  }
                }
              }
            } else {
              if (k == NEO_KEY_SOFT_RIGHT) {
                switchTab(MainTab::Calc);
              } else if (k == NEO_KEY_SOFT_LEFT) {
                memMenuSel = 0;
                memMenuOpen = true;
              } else if (k == NEO_KEY_LEFT) {
                switchTab(MainTab::Prgm);
              } else if (k == NEO_KEY_RIGHT) {
                switchTab(MainTab::Files);
              } else if (k == NEO_KEY_UP) {
                memSel = (memSel + totalMemRows - 1) % totalMemRows;
                syncMemScroll();
              } else if (k == NEO_KEY_DOWN) {
                memSel = (memSel + 1) % totalMemRows;
                syncMemScroll();
              } else if (k == NEO_KEY_BACK || ks == XK_BackSpace) {
                if (memSel == 0) {
                  engine.clearStats();
                  neoui_show_toast(_("Stats cleared"), 1000);
                } else {
                  engine.mem[memSel - 1] = 0.0;
                }
                saveState();
              } else if (k == NEO_KEY_CALL) {
                cycleMainTab(1);
              } else if (k == NEO_KEY_OK || ks == XK_Return) {
                if (memSel == 0) {
                  memMenuSel = 0;
                  memMenuOpen = true;
                } else {
                  dispatchCalcOp(OpCode::RCL, memSel - 1);
                  switchTab(MainTab::Calc);
                }
              }
            }
            render();

          } else if (activeTab == MainTab::Files) {
            if (saveModalOpen) {
              if (k == NEO_KEY_SOFT_RIGHT || ks == XK_Escape ||
                  (k == NEO_KEY_END && ks != XK_End && ks != XK_KP_End)) {
                saveModalOpen = false;
              } else if (k == NEO_KEY_BACK && ks != XK_Delete && ks != XK_KP_Delete &&
                         neoui_input_get_text()[0] == '\0' &&
                         !neoui_input_pinyin_active()) {
                saveModalOpen = false;
              } else if ((k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT ||
                          ks == XK_Return) &&
                         !(k == NEO_KEY_OK && neoui_input_pinyin_active())) {
                neoui_input_commit_tap();
                std::string title = XrpnEngine::trimStr(neoui_input_get_text());
                if (title.empty()) title = _("Untitled");
                engine.programTitle = title;
                std::string path =
                    getXrpnUserDir() + "/" + slugifyFilename(title) + ".rpn";
                saveModalOpen = false;
                if (engine.saveProgramFile(path)) {
                  fileList = scanRpnFiles();
                  syncFileScroll();
                  saveState();
                  neoui_show_toast(trFmt(_("Saved %s.rpn"), slugifyFilename(title).c_str()).c_str(),
                                   1500);
                } else {
                  neoui_show_toast(engine.lastError.c_str(), 1500);
                }
              } else if (k == NEO_KEY_STAR &&
                         !bananarchy::isExternalKeyboardActive()) {
                neoui_input_cycle_mode();
              } else if (ks != XK_Tab && ks != XK_ISO_Left_Tab) {
                neoui_input_handle_key_event();
              }
            } else if (fileDeleteConfirm && !fileList.empty()) {
              if (k == NEO_KEY_LEFT || k == NEO_KEY_RIGHT || k == NEO_KEY_UP ||
                  k == NEO_KEY_DOWN) {
                fileDeleteSel = 1 - fileDeleteSel;
              } else if (k == NEO_KEY_BACK || k == NEO_KEY_SOFT_RIGHT) {
                fileDeleteConfirm = false;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT) {
                if (fileDeleteSel == 1 && fileList[fileSel].isUser) {
                  ::unlink(fileList[fileSel].path.c_str());
                  fileList = scanRpnFiles();
                  syncFileScroll();
                  neoui_show_toast(_("Program deleted"), 1200);
                }
                fileDeleteConfirm = false;
              }
            } else if (fileMenuOpen && !fileList.empty() &&
                       !fileList[fileSel].isSaveRow) {
              const auto& entry = fileList[fileSel];
              int nItems = entry.isUser ? 4 : 3;
              if (k == NEO_KEY_UP) {
                fileMenuSel = (fileMenuSel + nItems - 1) % nItems;
              } else if (k == NEO_KEY_DOWN) {
                fileMenuSel = (fileMenuSel + 1) % nItems;
              } else if (k == NEO_KEY_BACK || k == NEO_KEY_SOFT_RIGHT) {
                fileMenuOpen = false;
              } else if (k == NEO_KEY_OK || k == NEO_KEY_SOFT_LEFT) {
                fileMenuOpen = false;
                if (fileMenuSel == 0 || fileMenuSel == 1) {
                  if (engine.loadProgramFile(entry.path)) {
                    prgmCursor = 0;
                    syncPrgmScroll();
                    saveState();
                    neoui_show_toast(trFmt(_("Loaded %s"), engine.programTitle.c_str()).c_str(),
                                     1300);
                    switchTab(fileMenuSel == 1 ? MainTab::Prgm : MainTab::Calc);
                  } else {
                    neoui_show_toast(engine.lastError.c_str(), 1500);
                  }
                } else if (fileMenuSel == 2) {
                  std::string target =
                      entry.isUser ? entry.path
                                   : (getXrpnUserDir() + "/" + entry.filename);
                  if (engine.saveProgramFile(target)) {
                    fileList = scanRpnFiles();
                    syncFileScroll();
                    saveState();
                    neoui_show_toast(trFmt(_("Saved %s"), entry.filename.c_str()).c_str(), 1300);
                  } else {
                    neoui_show_toast(engine.lastError.c_str(), 1500);
                  }
                } else if (fileMenuSel == 3 && entry.isUser) {
                  fileDeleteSel = 0;
                  fileDeleteConfirm = true;
                }
              }
            } else {
              if (k == NEO_KEY_SOFT_RIGHT) {
                switchTab(MainTab::Calc);
              } else if (k == NEO_KEY_LEFT) {
                switchTab(MainTab::Mem);
              } else if (k == NEO_KEY_RIGHT) {
                switchTab(MainTab::Calc);
              } else if (k == NEO_KEY_UP && !fileList.empty()) {
                fileSel = (fileSel + static_cast<int>(fileList.size()) - 1) %
                          static_cast<int>(fileList.size());
                syncFileScroll();
              } else if (k == NEO_KEY_DOWN && !fileList.empty()) {
                fileSel = (fileSel + 1) % static_cast<int>(fileList.size());
                syncFileScroll();
              } else if (k == NEO_KEY_SOFT_LEFT && !fileList.empty()) {
                if (fileList[fileSel].isSaveRow) {
                  neoui_input_reset(engine.programTitle.c_str());
                  neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
                  saveModalOpen = true;
                } else {
                  fileMenuSel = 0;
                  fileMenuOpen = true;
                }
              } else if (k == NEO_KEY_CALL) {
                cycleMainTab(1);
              } else if ((k == NEO_KEY_OK || ks == XK_Return) &&
                         !fileList.empty()) {
                const auto& entry = fileList[fileSel];
                if (entry.isSaveRow) {
                  neoui_input_reset(engine.programTitle.c_str());
                  neoui_input_set_mode(NEO_INPUT_ABC_LOWER);
                  saveModalOpen = true;
                } else if (engine.loadProgramFile(entry.path)) {
                  prgmCursor = 0;
                  syncPrgmScroll();
                  saveState();
                  int nSt = static_cast<int>(engine.program.size());
                  std::string msg = trFmt(
                      P_("Loaded %s (%dst)", "Loaded %s (%dst)", nSt),
                      engine.programTitle.c_str(), nSt);
                  neoui_show_toast(msg.c_str(), 1400);
                  switchTab(MainTab::Calc);
                } else {
                  neoui_show_toast(engine.lastError.c_str(), 1500);
                }
              }
            }
            render();
          }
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
    if (pfds.empty()) break;

    int timeoutMs = -1;
    if (engine.running) {
      if (pauseUntilMs > 0) {
        int64_t rem = pauseUntilMs - nowMs();
        timeoutMs = static_cast<int>(std::clamp<int64_t>(rem, 10, 750));
      } else {
        timeoutMs = 1;
      }
    }
    if (visible) {
      int neoTimeout = neoui_next_timeout_ms(-1);
      if (neoTimeout >= 0 && (timeoutMs < 0 || neoTimeout < timeoutMs)) {
        timeoutMs = neoTimeout;
      }
    }

    int pr = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeoutMs);
    if (pr == 0 && visible && (neoui_next_timeout_ms(-1) >= 0 || pauseUntilMs > 0)) {
      render();
    }
  }

  engine.running = false;
  (void)engine.commitEntry();
  saveState();
  neo.reset();
  if (fifoFd >= 0) ::close(fifoFd);
  ::unlink(getPluginFifoPath("rpn").c_str());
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
        "rpn",
        "Programmable 4-level scientific RPN calculator (XRPN)",
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        xrpn_run_main,
};
