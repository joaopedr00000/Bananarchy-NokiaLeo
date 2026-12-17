#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <numeric>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace bananarchy {

enum class AngleMode : int {
  DEG = 0,
  RAD = 1,
  GRAD = 2,
};

enum class DisplayMode : int {
  NORM = 0,
  FIX = 1,
  SCI = 2,
  ENG = 3,
};

enum class OpCode : int {
  NOP = 0,
  NUM,
  // Arithmetic
  ADD,
  SUB,
  MUL,
  DIV,
  CHS,
  ABS,
  INT,
  FRAC,
  FLOOR,
  CEIL,
  ROUND,
  MOD,
  // Powers, roots, logs
  SQRT,
  CBRT,
  SQ,
  INV,
  POW,
  XROOT,
  EXP,
  LN,
  EXP10,
  LOG10,
  EXP2,
  LOG2,
  // Trig & hyperbolic
  SIN,
  COS,
  TAN,
  ASIN,
  ACOS,
  ATAN,
  SINH,
  COSH,
  TANH,
  ASINH,
  ACOSH,
  ATANH,
  // Conversions & percentages
  TO_RAD,
  TO_DEG,
  TO_POLAR,
  TO_RECT,
  TO_HMS,
  TO_H,
  PCT,
  DPCT,
  // Combinatorics, constants, RNG
  FACT,
  NCR,
  NPR,
  GCD,
  LCM,
  PI_CONST,
  E_CONST,
  RAND,
  // Stack manipulation
  ENTER,
  SWAP,
  RDN,
  RUP,
  CLX,
  LASTX,
  CLST,
  // Memory registers R00..R19
  STO,
  RCL,
  STO_ADD,
  STO_SUB,
  STO_MUL,
  STO_DIV,
  RCL_ADD,
  RCL_SUB,
  RCL_MUL,
  RCL_DIV,
  CLREG,
  // Statistics
  SIGMA_PLUS,
  SIGMA_MINUS,
  CLSIG,
  STAT_N,
  STAT_MEAN,
  STAT_SDEV,
  STAT_PSDEV,
  STAT_LR,
  STAT_R,
  STAT_YHAT,
  // Modes
  SET_DEG,
  SET_RAD,
  SET_GRAD,
  SET_NORM,
  SET_FIX,
  SET_SCI,
  SET_ENG,
  // Program flow & conditionals
  LBL,
  GTO,
  GSB,
  RTN,
  ISG,
  DSE,
  TEST_X_EQ_0,
  TEST_X_NE_0,
  TEST_X_LT_0,
  TEST_X_GT_0,
  TEST_X_LE_0,
  TEST_X_GE_0,
  TEST_X_EQ_Y,
  TEST_X_NE_Y,
  TEST_X_LT_Y,
  TEST_X_GT_Y,
  TEST_X_LE_Y,
  TEST_X_GE_Y,
  PAUSE,
  STOP,
};

struct ProgramStep {
  OpCode op = OpCode::NOP;
  double numVal = 0.0;
  std::string numText;
  int arg = 0;  // label (0..9), register (0..19), or display digits (0..9)
};

enum class ExecStatus : int {
  OK = 0,
  HALT = 1,
  PAUSE = 2,
  ERR = 3,
};

struct OpMeta {
  OpCode op;
  const char* mnemonic;
  const char* shortLabel;
  bool hasRegArg = false;
  bool hasLblArg = false;
  bool hasDigitArg = false;
};

class XrpnEngine {
 public:
  static constexpr int kNumMem = 20;
  static constexpr int kNumLabels = 10;
  static constexpr int kMaxProgramSteps = 100;
  static constexpr int kMaxCallDepth = 16;
  static constexpr double kPi = 3.14159265358979323846;
  static constexpr double kEuler = 2.71828182845904523536;

  // 4-register RPN stack (T persists across binary stack drops) + LASTx
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double t = 0.0;
  double lastX = 0.0;
  bool stackLiftEnabled = false;

  // Live numeric entry state
  bool entering = false;
  std::string entryStr;

  // Modes
  AngleMode angleMode = AngleMode::DEG;
  DisplayMode displayMode = DisplayMode::NORM;
  int displayDigits = 4;

  // 20 named memory registers R00..R19
  std::array<double, kNumMem> mem{};

  // 6 dedicated 2-variable statistics accumulators (isolated from mem[0..19])
  int statN = 0;
  double sumX = 0.0;
  double sumX2 = 0.0;
  double sumY = 0.0;
  double sumY2 = 0.0;
  double sumXY = 0.0;

  // Up to 100 program steps
  std::vector<ProgramStep> program;
  int pc = 0;
  std::vector<int> callStack;
  bool running = false;
  long totalExecSteps = 0;

  std::string programTitle = "Untitled";
  std::string programDesc;
  std::string programPath;
  std::string lastError;

  // Deterministic PRNG state (xorshift64)
  uint64_t rngState = 0x5852504e42414e41ULL;

  XrpnEngine() {
    clearAll();
  }

  void clearAll() {
    x = y = z = t = lastX = 0.0;
    stackLiftEnabled = false;
    entering = false;
    entryStr.clear();
    angleMode = AngleMode::DEG;
    displayMode = DisplayMode::NORM;
    displayDigits = 4;
    mem.fill(0.0);
    clearStats();
    program.clear();
    pc = 0;
    callStack.clear();
    running = false;
    totalExecSteps = 0;
    programTitle = "Untitled";
    programDesc.clear();
    programPath.clear();
    lastError.clear();
  }

  void clearStats() {
    statN = 0;
    sumX = sumX2 = sumY = sumY2 = sumXY = 0.0;
  }

  static double normalizeZero(double v) {
    if (v == 0.0) return 0.0;
    return v;
  }

  void liftStack() {
    t = z;
    z = y;
    y = x;
  }

  void dropStackWithResult(double res) {
    lastX = x;
    x = normalizeZero(res);
    y = z;
    z = t;
    // T persists its previous value on RPN stack drop.
    stackLiftEnabled = true;
  }

  void pushValue(double v) {
    if (stackLiftEnabled) {
      liftStack();
    }
    x = normalizeZero(v);
    stackLiftEnabled = true;
  }

  bool commitEntry() {
    if (!entering) return true;
    double parsed = 0.0;
    if (!parseNumberString(entryStr, parsed)) {
      lastError = "Error: Syntax";
      return false;
    }
    x = normalizeZero(parsed);
    entering = false;
    entryStr.clear();
    stackLiftEnabled = true;
    return true;
  }

  void cancelEntry() {
    entering = false;
    entryStr.clear();
  }

  static bool parseNumberString(const std::string& raw, double& out) {
    if (raw.empty()) {
      out = 0.0;
      return true;
    }
    std::string s = raw;
    if (s == "-" || s == "+" || s == "." || s == "-." || s == "+.") {
      out = 0.0;
      return true;
    }
    size_t epos = s.find_first_of("eE");
    if (epos != std::string::npos) {
      if (epos == s.size() - 1 ||
          (epos == s.size() - 2 && (s.back() == '-' || s.back() == '+'))) {
        s.resize(epos);
        if (s.empty() || s == "-" || s == "+") s = "1";
      }
    }
    char* end = nullptr;
    double val = std::strtod(s.c_str(), &end);
    if (!end || *end != '\0' || !std::isfinite(val)) {
      return false;
    }
    out = normalizeZero(val);
    return true;
  }

  void updateLiveEntryX() {
    double val = 0.0;
    if (parseNumberString(entryStr, val)) {
      x = val;
    }
  }

  void inputDigit(int d) {
    if (d < 0 || d > 9) return;
    lastError.clear();
    if (!entering) {
      if (stackLiftEnabled) liftStack();
      entering = true;
      entryStr.clear();
    }
    char ch = static_cast<char>('0' + d);
    size_t epos = entryStr.find_first_of("eE");
    if (epos != std::string::npos) {
      size_t expStart = epos + 1;
      if (expStart < entryStr.size() &&
          (entryStr[expStart] == '-' || entryStr[expStart] == '+')) {
        expStart++;
      }
      if (entryStr.size() - expStart >= 3) return;
      if (entryStr.size() - expStart == 1 && entryStr[expStart] == '0') {
        entryStr[expStart] = ch;
      } else {
        entryStr.push_back(ch);
      }
    } else {
      if (entryStr.size() >= 16) return;
      if (entryStr == "0") {
        entryStr = std::string(1, ch);
      } else if (entryStr == "-0") {
        entryStr = std::string("-") + ch;
      } else {
        entryStr.push_back(ch);
      }
    }
    updateLiveEntryX();
  }

  void inputDecimal() {
    lastError.clear();
    if (!entering) {
      if (stackLiftEnabled) liftStack();
      entering = true;
      entryStr = "0.";
      updateLiveEntryX();
      return;
    }
    if (entryStr.find('.') != std::string::npos) return;
    if (entryStr.find_first_of("eE") != std::string::npos) return;
    if (entryStr.empty() || entryStr == "-") {
      entryStr += "0.";
    } else {
      entryStr.push_back('.');
    }
    updateLiveEntryX();
  }

  void inputEex() {
    lastError.clear();
    if (!entering) {
      if (stackLiftEnabled) liftStack();
      entering = true;
      entryStr = "1e";
      updateLiveEntryX();
      return;
    }
    if (entryStr.find_first_of("eE") != std::string::npos) return;
    if (entryStr.empty() || entryStr == "-") entryStr += "1";
    if (entryStr.back() == '.') entryStr.push_back('0');
    entryStr.push_back('e');
    updateLiveEntryX();
  }

  void inputChs() {
    lastError.clear();
    if (entering) {
      size_t epos = entryStr.find_first_of("eE");
      if (epos != std::string::npos) {
        size_t signIdx = epos + 1;
        if (signIdx < entryStr.size() && entryStr[signIdx] == '-') {
          entryStr.erase(signIdx, 1);
        } else {
          entryStr.insert(signIdx, 1, '-');
        }
      } else {
        if (!entryStr.empty() && entryStr[0] == '-') {
          entryStr.erase(0, 1);
        } else {
          entryStr.insert(0, 1, '-');
        }
      }
      updateLiveEntryX();
    } else {
      x = normalizeZero(-x);
    }
  }

  void backspace() {
    lastError.clear();
    if (entering) {
      if (!entryStr.empty()) {
        entryStr.pop_back();
      }
      if (entryStr.empty() || entryStr == "-") {
        entering = false;
        entryStr.clear();
        x = 0.0;
        stackLiftEnabled = false;
      } else {
        updateLiveEntryX();
      }
    } else {
      x = 0.0;
      stackLiftEnabled = false;
    }
  }

  static std::string stripNegativeZeroText(std::string s) {
    if (s.empty() || s[0] != '-') return s;
    bool nonZeroDigit = false;
    for (size_t i = 1; i < s.size(); ++i) {
      char c = s[i];
      if (c == 'e' || c == 'E') break;
      if (c >= '1' && c <= '9') {
        nonZeroDigit = true;
        break;
      }
    }
    if (!nonZeroDigit) {
      s.erase(0, 1);
    }
    return s;
  }

  static std::string formatValue(double val, DisplayMode mode, int digits) {
    if (!std::isfinite(val)) {
      if (std::isnan(val)) return "NaN";
      return val < 0 ? "-Inf" : "Inf";
    }
    val = normalizeZero(val);
    digits = std::clamp(digits, 0, 9);
    char buf[128];

    if (mode == DisplayMode::FIX) {
      double av = std::fabs(val);
      if (av >= 1e12) {
        mode = DisplayMode::SCI;
      } else {
        std::snprintf(buf, sizeof(buf), "%.*f", digits, val);
        return stripNegativeZeroText(buf);
      }
    }

    if (mode == DisplayMode::SCI) {
      std::snprintf(buf, sizeof(buf), "%.*e", digits, val);
      return stripNegativeZeroText(buf);
    }

    if (mode == DisplayMode::ENG) {
      if (val == 0.0) {
        std::snprintf(buf, sizeof(buf), "%.*fe+00", digits, 0.0);
        return stripNegativeZeroText(buf);
      }
      double av = std::fabs(val);
      int e10 = static_cast<int>(std::floor(std::log10(av)));
      int e3 = e10 >= 0 ? (e10 / 3) * 3 : -(((-e10 + 2) / 3) * 3);
      double scaled = val / std::pow(10.0, e3);
      // Adjust if rounding pushed scaled >= 1000
      double roundThreshold = 1000.0 - 0.5 * std::pow(10.0, -digits);
      if (std::fabs(scaled) >= roundThreshold) {
        scaled /= 1000.0;
        e3 += 3;
      }
      std::snprintf(buf, sizeof(buf), "%.*fe%+03d", digits, scaled, e3);
      return stripNegativeZeroText(buf);
    }

    // NORM mode
    double av = std::fabs(val);
    if (av != 0.0 && (av >= 1e11 || av < 1e-6)) {
      std::snprintf(buf, sizeof(buf), "%.9e", val);
      std::string out(buf);
      size_t epos = out.find('e');
      if (epos != std::string::npos) {
        std::string mant = out.substr(0, epos);
        std::string expPart = out.substr(epos);
        if (mant.find('.') != std::string::npos) {
          while (!mant.empty() && mant.back() == '0') mant.pop_back();
          if (!mant.empty() && mant.back() == '.') mant.pop_back();
        }
        out = mant + expPart;
      }
      return stripNegativeZeroText(out);
    }
    std::snprintf(buf, sizeof(buf), "%.12g", val);
    return stripNegativeZeroText(buf);
  }

  std::string formatDisplayX() const {
    if (entering && !entryStr.empty()) {
      return entryStr + "_";
    }
    return formatValue(x, displayMode, displayDigits);
  }

  std::string formatReg(double v) const {
    return formatValue(v, displayMode, displayDigits);
  }

  double angleToRad(double v) const {
    switch (angleMode) {
      case AngleMode::DEG:
        return v * (kPi / 180.0);
      case AngleMode::GRAD:
        return v * (kPi / 200.0);
      case AngleMode::RAD:
      default:
        return v;
    }
  }

  double radToAngle(double r) const {
    switch (angleMode) {
      case AngleMode::DEG:
        return r * (180.0 / kPi);
      case AngleMode::GRAD:
        return r * (200.0 / kPi);
      case AngleMode::RAD:
      default:
        return r;
    }
  }

  const char* angleLabel() const {
    switch (angleMode) {
      case AngleMode::DEG:
        return "DEG";
      case AngleMode::RAD:
        return "RAD";
      case AngleMode::GRAD:
        return "GRD";
    }
    return "DEG";
  }

  std::string displayLabel() const {
    char buf[16];
    switch (displayMode) {
      case DisplayMode::NORM:
        return "NORM";
      case DisplayMode::FIX:
        std::snprintf(buf, sizeof(buf), "FIX%d", displayDigits);
        return buf;
      case DisplayMode::SCI:
        std::snprintf(buf, sizeof(buf), "SCI%d", displayDigits);
        return buf;
      case DisplayMode::ENG:
        std::snprintf(buf, sizeof(buf), "ENG%d", displayDigits);
        return buf;
    }
    return "NORM";
  }

  static bool checkFinite(double v, std::string& err, const char* msg = "Error: Overflow") {
    if (!std::isfinite(v)) {
      err = msg;
      return false;
    }
    return true;
  }

  static bool computeFactorial(double v, double& out, std::string& err) {
    if (v < 0.0 && std::fabs(v - std::round(v)) < 1e-12) {
      err = "Error: Domain";
      return false;
    }
    if (v > 170.0) {
      err = "Error: Overflow";
      return false;
    }
    if (v >= 0.0 && v <= 20.0 && std::fabs(v - std::round(v)) < 1e-12) {
      int n = static_cast<int>(std::llround(v));
      double acc = 1.0;
      for (int i = 2; i <= n; ++i) acc *= static_cast<double>(i);
      out = acc;
      return true;
    }
    double res = std::tgamma(v + 1.0);
    if (!checkFinite(res, err)) return false;
    out = res;
    return true;
  }

  static bool computeNprNcr(double ny, double rx, bool isComb, double& out, std::string& err) {
    if (ny < -1e-12 || rx < -1e-12 ||
        std::fabs(ny - std::round(ny)) > 1e-9 ||
        std::fabs(rx - std::round(rx)) > 1e-9) {
      err = "Error: Domain";
      return false;
    }
    long long n = std::llround(ny);
    long long r = std::llround(rx);
    if (r > n || n > 1000) {
      err = "Error: Domain";
      return false;
    }
    if (isComb && r > n - r) r = n - r;
    double res = 1.0;
    for (long long i = 1; i <= r; ++i) {
      if (isComb) {
        res = (res * static_cast<double>(n - r + i)) / static_cast<double>(i);
      } else {
        res *= static_cast<double>(n - i + 1);
      }
      if (!std::isfinite(res)) {
        err = "Error: Overflow";
        return false;
      }
    }
    out = std::round(res);
    return true;
  }

  static double toHms(double h) {
    double sign = (h < 0.0) ? -1.0 : 1.0;
    double ah = std::fabs(h);
    double deg = std::floor(ah + 1e-12);
    double remMin = (ah - deg) * 60.0;
    double mins = std::floor(remMin + 1e-9);
    double secs = (remMin - mins) * 60.0;
    if (secs >= 59.9999995) {
      secs = 0.0;
      mins += 1.0;
    }
    if (mins >= 60.0) {
      mins -= 60.0;
      deg += 1.0;
    }
    return normalizeZero(sign * (deg + mins / 100.0 + secs / 10000.0));
  }

  static double hmsToH(double hms) {
    double sign = (hms < 0.0) ? -1.0 : 1.0;
    double a = std::fabs(hms);
    double deg = std::floor(a + 1e-12);
    double frac = (a - deg) * 100.0;
    double mins = std::floor(frac + 1e-9);
    double secs = (frac - mins) * 100.0;
    return normalizeZero(sign * (deg + mins / 60.0 + secs / 3600.0));
  }

  bool findLabel(int lbl, int& outIdx) const {
    for (int i = 0; i < static_cast<int>(program.size()); ++i) {
      if (program[i].op == OpCode::LBL && program[i].arg == lbl) {
        outIdx = i;
        return true;
      }
    }
    return false;
  }

  // Execute a single calculator/VM operation.
  // When inProgram == true, flow instructions update pc/callStack/running directly.
  ExecStatus executeOp(const ProgramStep& step, bool inProgram) {
    lastError.clear();
    if (!inProgram && step.op != OpCode::NUM &&
        step.op != OpCode::CHS && step.op != OpCode::CLX) {
      if (!commitEntry()) return ExecStatus::ERR;
    }

    auto setUnary = [&](double res, const char* errMsg = "Error: Overflow") -> ExecStatus {
      if (!std::isfinite(res)) {
        lastError = errMsg;
        return ExecStatus::ERR;
      }
      lastX = x;
      x = normalizeZero(res);
      stackLiftEnabled = true;
      return ExecStatus::OK;
    };

    auto setBinary = [&](double res, const char* errMsg = "Error: Overflow") -> ExecStatus {
      if (!std::isfinite(res)) {
        lastError = errMsg;
        return ExecStatus::ERR;
      }
      dropStackWithResult(res);
      return ExecStatus::OK;
    };

    switch (step.op) {
      case OpCode::NOP:
      case OpCode::LBL:
        return ExecStatus::OK;

      case OpCode::NUM:
        pushValue(step.numVal);
        return ExecStatus::OK;

      case OpCode::ENTER:
        if (!commitEntry()) return ExecStatus::ERR;
        liftStack();
        stackLiftEnabled = false;
        return ExecStatus::OK;

      case OpCode::SWAP:
        std::swap(x, y);
        stackLiftEnabled = true;
        return ExecStatus::OK;

      case OpCode::RDN: {
        double oldX = x;
        x = y;
        y = z;
        z = t;
        t = oldX;
        stackLiftEnabled = true;
        return ExecStatus::OK;
      }

      case OpCode::RUP: {
        double oldT = t;
        t = z;
        z = y;
        y = x;
        x = oldT;
        stackLiftEnabled = true;
        return ExecStatus::OK;
      }

      case OpCode::CLX:
        cancelEntry();
        x = 0.0;
        stackLiftEnabled = false;
        return ExecStatus::OK;

      case OpCode::LASTX:
        pushValue(lastX);
        return ExecStatus::OK;

      case OpCode::CLST:
        cancelEntry();
        x = y = z = t = lastX = 0.0;
        stackLiftEnabled = false;
        return ExecStatus::OK;

      case OpCode::ADD:
        return setBinary(y + x);
      case OpCode::SUB:
        return setBinary(y - x);
      case OpCode::MUL:
        return setBinary(y * x);
      case OpCode::DIV:
        if (x == 0.0) {
          lastError = "Error: Div by 0";
          return ExecStatus::ERR;
        }
        return setBinary(y / x);

      case OpCode::CHS:
        if (!inProgram && entering) {
          inputChs();
        } else {
          x = normalizeZero(-x);
        }
        return ExecStatus::OK;

      case OpCode::ABS:
        return setUnary(std::fabs(x));
      case OpCode::INT:
        return setUnary(std::trunc(x));
      case OpCode::FRAC:
        return setUnary(x - std::trunc(x));
      case OpCode::FLOOR:
        return setUnary(std::floor(x));
      case OpCode::CEIL:
        return setUnary(std::ceil(x));
      case OpCode::ROUND: {
        int d = (displayMode == DisplayMode::FIX) ? std::clamp(displayDigits, 0, 9) : 0;
        double factor = std::pow(10.0, d);
        double res = std::round(x * factor) / factor;
        return setUnary(res);
      }
      case OpCode::MOD: {
        if (x == 0.0) {
          lastError = "Error: Div by 0";
          return ExecStatus::ERR;
        }
        double res = y - x * std::floor(y / x);
        return setBinary(res);
      }

      case OpCode::SQRT:
        if (x < 0.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setUnary(std::sqrt(x), "Error: Domain");
      case OpCode::CBRT:
        return setUnary(std::cbrt(x));
      case OpCode::SQ:
        return setUnary(x * x);
      case OpCode::INV:
        if (x == 0.0) {
          lastError = "Error: Div by 0";
          return ExecStatus::ERR;
        }
        return setUnary(1.0 / x);
      case OpCode::POW: {
        if (y < 0.0 && std::fabs(x - std::round(x)) > 1e-12) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        if (y == 0.0 && x <= 0.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        double res = std::pow(y, x);
        return setBinary(res, "Error: Domain");
      }
      case OpCode::XROOT: {
        if (x == 0.0) {
          lastError = "Error: Div by 0";
          return ExecStatus::ERR;
        }
        if (y < 0.0) {
          long long ix = std::llround(x);
          if (std::fabs(x - static_cast<double>(ix)) > 1e-9 || (ix % 2 == 0)) {
            lastError = "Error: Domain";
            return ExecStatus::ERR;
          }
          double res = -std::pow(-y, 1.0 / x);
          return setBinary(res);
        }
        if (y == 0.0 && x < 0.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setBinary(std::pow(y, 1.0 / x));
      }
      case OpCode::EXP:
        return setUnary(std::exp(x));
      case OpCode::LN:
        if (x <= 0.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setUnary(std::log(x), "Error: Domain");
      case OpCode::EXP10:
        return setUnary(std::pow(10.0, x));
      case OpCode::LOG10:
        if (x <= 0.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setUnary(std::log10(x), "Error: Domain");
      case OpCode::EXP2:
        return setUnary(std::exp2(x));
      case OpCode::LOG2:
        if (x <= 0.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setUnary(std::log2(x), "Error: Domain");

      case OpCode::SIN: {
        double r = angleToRad(x);
        double res = std::sin(r);
        if (std::fabs(res) < 1e-15 && std::fabs(x) > 0.0) {
          // Exact multiples of 180 deg / 200 grad
          if (angleMode == AngleMode::DEG && std::fabs(std::fmod(x, 180.0)) < 1e-12) res = 0.0;
          if (angleMode == AngleMode::GRAD && std::fabs(std::fmod(x, 200.0)) < 1e-12) res = 0.0;
        }
        return setUnary(res);
      }
      case OpCode::COS: {
        double r = angleToRad(x);
        double res = std::cos(r);
        if (angleMode == AngleMode::DEG && std::fabs(std::fmod(std::fabs(x), 180.0) - 90.0) < 1e-12) res = 0.0;
        if (angleMode == AngleMode::GRAD && std::fabs(std::fmod(std::fabs(x), 200.0) - 100.0) < 1e-12) res = 0.0;
        return setUnary(res);
      }
      case OpCode::TAN: {
        if (angleMode == AngleMode::DEG && std::fabs(std::fmod(std::fabs(x), 180.0) - 90.0) < 1e-12) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        if (angleMode == AngleMode::GRAD && std::fabs(std::fmod(std::fabs(x), 200.0) - 100.0) < 1e-12) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        double res = std::tan(angleToRad(x));
        if (!std::isfinite(res) || std::fabs(res) > 1e15) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setUnary(res);
      }
      case OpCode::ASIN:
        if (x < -1.0 || x > 1.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setUnary(radToAngle(std::asin(x)));
      case OpCode::ACOS:
        if (x < -1.0 || x > 1.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setUnary(radToAngle(std::acos(x)));
      case OpCode::ATAN:
        return setUnary(radToAngle(std::atan(x)));

      case OpCode::SINH:
        return setUnary(std::sinh(x));
      case OpCode::COSH:
        return setUnary(std::cosh(x));
      case OpCode::TANH:
        return setUnary(std::tanh(x));
      case OpCode::ASINH:
        return setUnary(std::asinh(x));
      case OpCode::ACOSH:
        if (x < 1.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setUnary(std::acosh(x));
      case OpCode::ATANH:
        if (x <= -1.0 || x >= 1.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        return setUnary(std::atanh(x));

      case OpCode::TO_RAD:
        return setUnary(x * (kPi / 180.0));
      case OpCode::TO_DEG:
        return setUnary(x * (180.0 / kPi));
      case OpCode::TO_POLAR: {
        double r = std::hypot(x, y);
        double th = radToAngle(std::atan2(y, x));
        if (!std::isfinite(r) || !std::isfinite(th)) {
          lastError = "Error: Overflow";
          return ExecStatus::ERR;
        }
        lastX = x;
        x = normalizeZero(r);
        y = normalizeZero(th);
        stackLiftEnabled = true;
        return ExecStatus::OK;
      }
      case OpCode::TO_RECT: {
        double rad = angleToRad(y);
        double rx = x * std::cos(rad);
        double ry = x * std::sin(rad);
        if (!std::isfinite(rx) || !std::isfinite(ry)) {
          lastError = "Error: Overflow";
          return ExecStatus::ERR;
        }
        lastX = x;
        x = normalizeZero(rx);
        y = normalizeZero(ry);
        stackLiftEnabled = true;
        return ExecStatus::OK;
      }
      case OpCode::TO_HMS:
        return setUnary(toHms(x));
      case OpCode::TO_H:
        return setUnary(hmsToH(x));

      case OpCode::PCT: {
        double res = (y * x) / 100.0;
        if (!std::isfinite(res)) {
          lastError = "Error: Overflow";
          return ExecStatus::ERR;
        }
        lastX = x;
        x = normalizeZero(res);
        // Classic HP % preserves Y so user can follow with + or -
        stackLiftEnabled = true;
        return ExecStatus::OK;
      }
      case OpCode::DPCT: {
        if (y == 0.0) {
          lastError = "Error: Div by 0";
          return ExecStatus::ERR;
        }
        double res = 100.0 * (x - y) / y;
        if (!std::isfinite(res)) {
          lastError = "Error: Overflow";
          return ExecStatus::ERR;
        }
        lastX = x;
        x = normalizeZero(res);
        stackLiftEnabled = true;
        return ExecStatus::OK;
      }

      case OpCode::FACT: {
        double res = 0.0;
        if (!computeFactorial(x, res, lastError)) return ExecStatus::ERR;
        return setUnary(res);
      }
      case OpCode::NCR: {
        double res = 0.0;
        if (!computeNprNcr(y, x, true, res, lastError)) return ExecStatus::ERR;
        return setBinary(res);
      }
      case OpCode::NPR: {
        double res = 0.0;
        if (!computeNprNcr(y, x, false, res, lastError)) return ExecStatus::ERR;
        return setBinary(res);
      }
      case OpCode::GCD:
      case OpCode::LCM: {
        if (std::fabs(x - std::round(x)) > 1e-9 ||
            std::fabs(y - std::round(y)) > 1e-9 ||
            std::fabs(x) > 1e15 || std::fabs(y) > 1e15) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        long long a = std::llabs(std::llround(y));
        long long b = std::llabs(std::llround(x));
        if (step.op == OpCode::GCD) {
          if (a == 0 && b == 0) {
            lastError = "Error: Domain";
            return ExecStatus::ERR;
          }
          return setBinary(static_cast<double>(std::gcd(a, b)));
        } else {
          if (a == 0 || b == 0) return setBinary(0.0);
          long long g = std::gcd(a, b);
          double res = static_cast<double>(a / g) * static_cast<double>(b);
          return setBinary(res);
        }
      }

      case OpCode::PI_CONST:
        pushValue(kPi);
        return ExecStatus::OK;
      case OpCode::E_CONST:
        pushValue(kEuler);
        return ExecStatus::OK;
      case OpCode::RAND: {
        uint64_t s = rngState;
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        rngState = s;
        uint64_t v = s * 0x2545F4914F6CDD1DULL;
        double u = static_cast<double>(v >> 11) * (1.0 / 9007199254740992.0);
        pushValue(u);
        return ExecStatus::OK;
      }

      case OpCode::STO:
      case OpCode::RCL:
      case OpCode::STO_ADD:
      case OpCode::STO_SUB:
      case OpCode::STO_MUL:
      case OpCode::STO_DIV:
      case OpCode::RCL_ADD:
      case OpCode::RCL_SUB:
      case OpCode::RCL_MUL:
      case OpCode::RCL_DIV: {
        int r = step.arg;
        if (r < 0 || r >= kNumMem) {
          lastError = "Error: Reg";
          return ExecStatus::ERR;
        }
        switch (step.op) {
          case OpCode::STO:
            mem[r] = x;
            stackLiftEnabled = true;
            return ExecStatus::OK;
          case OpCode::RCL:
            pushValue(mem[r]);
            return ExecStatus::OK;
          case OpCode::STO_ADD: {
            double res = mem[r] + x;
            if (!checkFinite(res, lastError)) return ExecStatus::ERR;
            mem[r] = normalizeZero(res);
            stackLiftEnabled = true;
            return ExecStatus::OK;
          }
          case OpCode::STO_SUB: {
            double res = mem[r] - x;
            if (!checkFinite(res, lastError)) return ExecStatus::ERR;
            mem[r] = normalizeZero(res);
            stackLiftEnabled = true;
            return ExecStatus::OK;
          }
          case OpCode::STO_MUL: {
            double res = mem[r] * x;
            if (!checkFinite(res, lastError)) return ExecStatus::ERR;
            mem[r] = normalizeZero(res);
            stackLiftEnabled = true;
            return ExecStatus::OK;
          }
          case OpCode::STO_DIV: {
            if (x == 0.0) {
              lastError = "Error: Div by 0";
              return ExecStatus::ERR;
            }
            double res = mem[r] / x;
            if (!checkFinite(res, lastError)) return ExecStatus::ERR;
            mem[r] = normalizeZero(res);
            stackLiftEnabled = true;
            return ExecStatus::OK;
          }
          case OpCode::RCL_ADD:
            return setUnary(x + mem[r]);
          case OpCode::RCL_SUB:
            return setUnary(x - mem[r]);
          case OpCode::RCL_MUL:
            return setUnary(x * mem[r]);
          case OpCode::RCL_DIV:
            if (mem[r] == 0.0) {
              lastError = "Error: Div by 0";
              return ExecStatus::ERR;
            }
            return setUnary(x / mem[r]);
          default:
            return ExecStatus::OK;
        }
      }

      case OpCode::CLREG:
        mem.fill(0.0);
        return ExecStatus::OK;

      case OpCode::SIGMA_PLUS: {
        double nx = sumX + x;
        double nx2 = sumX2 + x * x;
        double ny = sumY + y;
        double ny2 = sumY2 + y * y;
        double nxy = sumXY + x * y;
        if (!std::isfinite(nx) || !std::isfinite(nx2) || !std::isfinite(ny) ||
            !std::isfinite(ny2) || !std::isfinite(nxy)) {
          lastError = "Error: Overflow";
          return ExecStatus::ERR;
        }
        sumX = nx;
        sumX2 = nx2;
        sumY = ny;
        sumY2 = ny2;
        sumXY = nxy;
        statN += 1;
        lastX = x;
        x = static_cast<double>(statN);
        stackLiftEnabled = false;
        return ExecStatus::OK;
      }

      case OpCode::SIGMA_MINUS: {
        if (statN <= 0) {
          lastError = "Error: Stat empty";
          return ExecStatus::ERR;
        }
        statN -= 1;
        lastX = x;
        if (statN == 0) {
          clearStats();
        } else {
          sumX -= x;
          sumX2 -= x * x;
          sumY -= y;
          sumY2 -= y * y;
          sumXY -= x * y;
        }
        x = static_cast<double>(statN);
        stackLiftEnabled = false;
        return ExecStatus::OK;
      }

      case OpCode::CLSIG:
        clearStats();
        return ExecStatus::OK;

      case OpCode::STAT_N:
        pushValue(static_cast<double>(statN));
        return ExecStatus::OK;

      case OpCode::STAT_MEAN: {
        if (statN < 1) {
          lastError = "Error: Stat empty";
          return ExecStatus::ERR;
        }
        double mx = sumX / static_cast<double>(statN);
        double my = sumY / static_cast<double>(statN);
        t = y;
        z = x;
        y = normalizeZero(my);
        x = normalizeZero(mx);
        stackLiftEnabled = true;
        return ExecStatus::OK;
      }

      case OpCode::STAT_SDEV:
      case OpCode::STAT_PSDEV: {
        int denom = (step.op == OpCode::STAT_SDEV) ? (statN - 1) : statN;
        if (denom < 1) {
          lastError = "Error: Stat n";
          return ExecStatus::ERR;
        }
        double n = static_cast<double>(statN);
        double varX = std::max(0.0, (sumX2 - (sumX * sumX) / n) / static_cast<double>(denom));
        double varY = std::max(0.0, (sumY2 - (sumY * sumY) / n) / static_cast<double>(denom));
        t = y;
        z = x;
        y = normalizeZero(std::sqrt(varY));
        x = normalizeZero(std::sqrt(varX));
        stackLiftEnabled = true;
        return ExecStatus::OK;
      }

      case OpCode::STAT_LR: {
        if (statN < 2) {
          lastError = "Error: Stat n<2";
          return ExecStatus::ERR;
        }
        double n = static_cast<double>(statN);
        double sxx = n * sumX2 - sumX * sumX;
        if (std::fabs(sxx) < 1e-18) {
          lastError = "Error: Collinear";
          return ExecStatus::ERR;
        }
        double m = (n * sumXY - sumX * sumY) / sxx;
        double b = (sumY - m * sumX) / n;
        t = y;
        z = x;
        y = normalizeZero(m);
        x = normalizeZero(b);
        stackLiftEnabled = true;
        return ExecStatus::OK;
      }

      case OpCode::STAT_R: {
        if (statN < 2) {
          lastError = "Error: Stat n<2";
          return ExecStatus::ERR;
        }
        double n = static_cast<double>(statN);
        double sxx = n * sumX2 - sumX * sumX;
        double syy = n * sumY2 - sumY * sumY;
        if (sxx <= 0.0 || syy <= 0.0) {
          lastError = "Error: Domain";
          return ExecStatus::ERR;
        }
        double r = (n * sumXY - sumX * sumY) / std::sqrt(sxx * syy);
        r = std::clamp(r, -1.0, 1.0);
        pushValue(r);
        return ExecStatus::OK;
      }

      case OpCode::STAT_YHAT: {
        if (statN < 2) {
          lastError = "Error: Stat n<2";
          return ExecStatus::ERR;
        }
        double n = static_cast<double>(statN);
        double sxx = n * sumX2 - sumX * sumX;
        if (std::fabs(sxx) < 1e-18) {
          lastError = "Error: Collinear";
          return ExecStatus::ERR;
        }
        double m = (n * sumXY - sumX * sumY) / sxx;
        double b = (sumY - m * sumX) / n;
        return setUnary(m * x + b);
      }

      case OpCode::SET_DEG:
        angleMode = AngleMode::DEG;
        return ExecStatus::OK;
      case OpCode::SET_RAD:
        angleMode = AngleMode::RAD;
        return ExecStatus::OK;
      case OpCode::SET_GRAD:
        angleMode = AngleMode::GRAD;
        return ExecStatus::OK;
      case OpCode::SET_NORM:
        displayMode = DisplayMode::NORM;
        return ExecStatus::OK;
      case OpCode::SET_FIX:
        displayMode = DisplayMode::FIX;
        displayDigits = std::clamp(step.arg, 0, 9);
        return ExecStatus::OK;
      case OpCode::SET_SCI:
        displayMode = DisplayMode::SCI;
        displayDigits = std::clamp(step.arg, 0, 9);
        return ExecStatus::OK;
      case OpCode::SET_ENG:
        displayMode = DisplayMode::ENG;
        displayDigits = std::clamp(step.arg, 0, 9);
        return ExecStatus::OK;

      case OpCode::GTO: {
        int target = 0;
        if (!findLabel(step.arg, target)) {
          lastError = "Error: Label";
          return ExecStatus::ERR;
        }
        if (inProgram) {
          pc = target;
        } else {
          pc = target;
        }
        return ExecStatus::OK;
      }

      case OpCode::GSB: {
        int target = 0;
        if (!findLabel(step.arg, target)) {
          lastError = "Error: Label";
          return ExecStatus::ERR;
        }
        if (inProgram) {
          if (static_cast<int>(callStack.size()) >= kMaxCallDepth) {
            lastError = "Error: Sub depth";
            return ExecStatus::ERR;
          }
          callStack.push_back(pc);
          pc = target;
        } else {
          startProgramAt(target);
        }
        return ExecStatus::OK;
      }

      case OpCode::RTN:
        if (inProgram) {
          if (!callStack.empty()) {
            pc = callStack.back();
            callStack.pop_back();
            return ExecStatus::OK;
          } else {
            pc = 0;
            running = false;
            return ExecStatus::HALT;
          }
        } else {
          pc = 0;
          callStack.clear();
          return ExecStatus::OK;
        }

      case OpCode::ISG:
      case OpCode::DSE: {
        int r = step.arg;
        if (r < 0 || r >= kNumMem) {
          lastError = "Error: Reg";
          return ExecStatus::ERR;
        }
        double val = mem[r];
        double sign = (val < 0.0) ? -1.0 : 1.0;
        double av = std::fabs(val);
        long long c = static_cast<long long>(std::floor(av + 1e-9));
        if (sign < 0) c = -c;
        long long fracCode = std::llround((av - std::floor(av + 1e-9)) * 100000.0);
        fracCode = std::clamp(fracCode, 0LL, 99999LL);
        long long limit = fracCode / 100;
        long long inc = fracCode % 100;
        if (inc == 0) inc = 1;
        long long cNew = (step.op == OpCode::ISG) ? (c + inc) : (c - inc);
        double newSign = (cNew < 0) ? -1.0 : 1.0;
        double packed = newSign * static_cast<double>(std::llabs(cNew)) +
                        newSign * (static_cast<double>(fracCode) / 100000.0);
        mem[r] = normalizeZero(packed);
        bool skipNext = (step.op == OpCode::ISG) ? (cNew > limit) : (cNew <= limit);
        if (inProgram && skipNext && pc < static_cast<int>(program.size())) {
          pc += 1;
        }
        return ExecStatus::OK;
      }

      case OpCode::TEST_X_EQ_0:
      case OpCode::TEST_X_NE_0:
      case OpCode::TEST_X_LT_0:
      case OpCode::TEST_X_GT_0:
      case OpCode::TEST_X_LE_0:
      case OpCode::TEST_X_GE_0:
      case OpCode::TEST_X_EQ_Y:
      case OpCode::TEST_X_NE_Y:
      case OpCode::TEST_X_LT_Y:
      case OpCode::TEST_X_GT_Y:
      case OpCode::TEST_X_LE_Y:
      case OpCode::TEST_X_GE_Y: {
        bool cond = false;
        switch (step.op) {
          case OpCode::TEST_X_EQ_0: cond = (x == 0.0); break;
          case OpCode::TEST_X_NE_0: cond = (x != 0.0); break;
          case OpCode::TEST_X_LT_0: cond = (x < 0.0); break;
          case OpCode::TEST_X_GT_0: cond = (x > 0.0); break;
          case OpCode::TEST_X_LE_0: cond = (x <= 0.0); break;
          case OpCode::TEST_X_GE_0: cond = (x >= 0.0); break;
          case OpCode::TEST_X_EQ_Y: cond = (x == y); break;
          case OpCode::TEST_X_NE_Y: cond = (x != y); break;
          case OpCode::TEST_X_LT_Y: cond = (x < y); break;
          case OpCode::TEST_X_GT_Y: cond = (x > y); break;
          case OpCode::TEST_X_LE_Y: cond = (x <= y); break;
          case OpCode::TEST_X_GE_Y: cond = (x >= y); break;
          default: break;
        }
        if (inProgram && !cond && pc < static_cast<int>(program.size())) {
          pc += 1;
        }
        return ExecStatus::OK;
      }

      case OpCode::PAUSE:
        if (inProgram) return ExecStatus::PAUSE;
        return ExecStatus::OK;

      case OpCode::STOP:
        if (inProgram) running = false;
        return ExecStatus::HALT;
    }
    return ExecStatus::OK;
  }

  bool startProgramAt(int startPc) {
    if (!commitEntry()) return false;
    if (program.empty()) {
      lastError = "No program";
      return false;
    }
    if (startPc < 0 || startPc >= static_cast<int>(program.size())) {
      startPc = 0;
    }
    pc = startPc;
    callStack.clear();
    running = true;
    totalExecSteps = 0;
    lastError.clear();
    return true;
  }

  ExecStatus stepProgram() {
    if (program.empty()) {
      running = false;
      return ExecStatus::HALT;
    }
    if (pc < 0 || pc >= static_cast<int>(program.size())) {
      pc = 0;
      callStack.clear();
      running = false;
      return ExecStatus::HALT;
    }
    const ProgramStep s = program[pc];
    pc += 1;
    totalExecSteps += 1;
    ExecStatus st = executeOp(s, true);
    if (st == ExecStatus::ERR) {
      running = false;
      return ExecStatus::ERR;
    }
    if (st == ExecStatus::HALT) {
      running = false;
      return ExecStatus::HALT;
    }
    if (st == ExecStatus::PAUSE) {
      return ExecStatus::PAUSE;
    }
    if (pc >= static_cast<int>(program.size())) {
      if (!callStack.empty()) {
        pc = callStack.back();
        callStack.pop_back();
      } else {
        pc = 0;
        running = false;
        return ExecStatus::HALT;
      }
    }
    return ExecStatus::OK;
  }

  ExecStatus runSlice(int sliceSteps = 2000, long maxTotalSteps = 100000) {
    if (!running) return ExecStatus::HALT;
    for (int i = 0; i < sliceSteps; ++i) {
      if (totalExecSteps >= maxTotalSteps) {
        running = false;
        lastError = "Error: Step limit";
        return ExecStatus::ERR;
      }
      ExecStatus st = stepProgram();
      if (st != ExecStatus::OK) {
        return st;
      }
    }
    return ExecStatus::OK;
  }

  static const std::vector<OpMeta>& opTable() {
    static const std::vector<OpMeta> kTable = {
        {OpCode::ADD, "+", "+", false, false, false},
        {OpCode::SUB, "-", "-", false, false, false},
        {OpCode::MUL, "*", "×", false, false, false},
        {OpCode::DIV, "/", "÷", false, false, false},
        {OpCode::CHS, "CHS", "+/-", false, false, false},
        {OpCode::ABS, "ABS", "|x|", false, false, false},
        {OpCode::INT, "INT", "INT", false, false, false},
        {OpCode::FRAC, "FRAC", "FRAC", false, false, false},
        {OpCode::FLOOR, "FLOOR", "FLR", false, false, false},
        {OpCode::CEIL, "CEIL", "CEIL", false, false, false},
        {OpCode::ROUND, "ROUND", "RND", false, false, false},
        {OpCode::MOD, "MOD", "MOD", false, false, false},
        {OpCode::SQRT, "SQRT", "√x", false, false, false},
        {OpCode::CBRT, "CBRT", "∛x", false, false, false},
        {OpCode::SQ, "SQ", "x²", false, false, false},
        {OpCode::INV, "INV", "1/x", false, false, false},
        {OpCode::POW, "POW", "y^x", false, false, false},
        {OpCode::XROOT, "XROOT", "x√y", false, false, false},
        {OpCode::EXP, "EXP", "e^x", false, false, false},
        {OpCode::LN, "LN", "LN", false, false, false},
        {OpCode::EXP10, "EXP10", "10^x", false, false, false},
        {OpCode::LOG10, "LOG10", "LOG", false, false, false},
        {OpCode::EXP2, "EXP2", "2^x", false, false, false},
        {OpCode::LOG2, "LOG2", "LOG2", false, false, false},
        {OpCode::SIN, "SIN", "SIN", false, false, false},
        {OpCode::COS, "COS", "COS", false, false, false},
        {OpCode::TAN, "TAN", "TAN", false, false, false},
        {OpCode::ASIN, "ASIN", "ASIN", false, false, false},
        {OpCode::ACOS, "ACOS", "ACOS", false, false, false},
        {OpCode::ATAN, "ATAN", "ATAN", false, false, false},
        {OpCode::SINH, "SINH", "SINH", false, false, false},
        {OpCode::COSH, "COSH", "COSH", false, false, false},
        {OpCode::TANH, "TANH", "TANH", false, false, false},
        {OpCode::ASINH, "ASINH", "ASINH", false, false, false},
        {OpCode::ACOSH, "ACOSH", "ACOSH", false, false, false},
        {OpCode::ATANH, "ATANH", "ATANH", false, false, false},
        {OpCode::TO_RAD, "->RAD", "→RAD", false, false, false},
        {OpCode::TO_DEG, "->DEG", "→DEG", false, false, false},
        {OpCode::TO_POLAR, "->P", "→P", false, false, false},
        {OpCode::TO_RECT, "->R", "→R", false, false, false},
        {OpCode::TO_HMS, "->HMS", "→HMS", false, false, false},
        {OpCode::TO_H, "->H", "→H", false, false, false},
        {OpCode::PCT, "%", "%", false, false, false},
        {OpCode::DPCT, "D%", "Δ%", false, false, false},
        {OpCode::FACT, "FACT", "x!", false, false, false},
        {OpCode::NCR, "NCR", "nCr", false, false, false},
        {OpCode::NPR, "NPR", "nPr", false, false, false},
        {OpCode::GCD, "GCD", "GCD", false, false, false},
        {OpCode::LCM, "LCM", "LCM", false, false, false},
        {OpCode::PI_CONST, "PI", "π", false, false, false},
        {OpCode::E_CONST, "E", "e", false, false, false},
        {OpCode::RAND, "RAND", "RAND", false, false, false},
        {OpCode::ENTER, "ENTER", "ENTR", false, false, false},
        {OpCode::SWAP, "SWAP", "x<>y", false, false, false},
        {OpCode::RDN, "RDN", "R↓", false, false, false},
        {OpCode::RUP, "RUP", "R↑", false, false, false},
        {OpCode::CLX, "CLX", "CLx", false, false, false},
        {OpCode::LASTX, "LASTX", "LSTx", false, false, false},
        {OpCode::CLST, "CLST", "CLST", false, false, false},
        {OpCode::STO, "STO", "STO", true, false, false},
        {OpCode::RCL, "RCL", "RCL", true, false, false},
        {OpCode::STO_ADD, "STO+", "STO+", true, false, false},
        {OpCode::STO_SUB, "STO-", "STO-", true, false, false},
        {OpCode::STO_MUL, "STO*", "STO×", true, false, false},
        {OpCode::STO_DIV, "STO/", "STO÷", true, false, false},
        {OpCode::RCL_ADD, "RCL+", "RCL+", true, false, false},
        {OpCode::RCL_SUB, "RCL-", "RCL-", true, false, false},
        {OpCode::RCL_MUL, "RCL*", "RCL×", true, false, false},
        {OpCode::RCL_DIV, "RCL/", "RCL÷", true, false, false},
        {OpCode::CLREG, "CLREG", "CLRG", false, false, false},
        {OpCode::SIGMA_PLUS, "SIG+", "Σ+", false, false, false},
        {OpCode::SIGMA_MINUS, "SIG-", "Σ-", false, false, false},
        {OpCode::CLSIG, "CLSIG", "CLΣ", false, false, false},
        {OpCode::STAT_N, "N", "n", false, false, false},
        {OpCode::STAT_MEAN, "MEAN", "x̄,ȳ", false, false, false},
        {OpCode::STAT_SDEV, "SDEV", "s", false, false, false},
        {OpCode::STAT_PSDEV, "PSDEV", "σ", false, false, false},
        {OpCode::STAT_LR, "LR", "L.R.", false, false, false},
        {OpCode::STAT_R, "CORR", "r", false, false, false},
        {OpCode::STAT_YHAT, "YHAT", "ŷ", false, false, false},
        {OpCode::SET_DEG, "DEG", "DEG", false, false, false},
        {OpCode::SET_RAD, "RAD", "RAD", false, false, false},
        {OpCode::SET_GRAD, "GRAD", "GRD", false, false, false},
        {OpCode::SET_NORM, "NORM", "NORM", false, false, false},
        {OpCode::SET_FIX, "FIX", "FIX", false, false, true},
        {OpCode::SET_SCI, "SCI", "SCI", false, false, true},
        {OpCode::SET_ENG, "ENG", "ENG", false, false, true},
        {OpCode::LBL, "LBL", "LBL", false, true, false},
        {OpCode::GTO, "GTO", "GTO", false, true, false},
        {OpCode::GSB, "GSB", "GSB", false, true, false},
        {OpCode::RTN, "RTN", "RTN", false, false, false},
        {OpCode::ISG, "ISG", "ISG", true, false, false},
        {OpCode::DSE, "DSE", "DSE", true, false, false},
        {OpCode::TEST_X_EQ_0, "X=0?", "x=0?", false, false, false},
        {OpCode::TEST_X_NE_0, "X!=0?", "x≠0?", false, false, false},
        {OpCode::TEST_X_LT_0, "X<0?", "x<0?", false, false, false},
        {OpCode::TEST_X_GT_0, "X>0?", "x>0?", false, false, false},
        {OpCode::TEST_X_LE_0, "X<=0?", "x≤0?", false, false, false},
        {OpCode::TEST_X_GE_0, "X>=0?", "x≥0?", false, false, false},
        {OpCode::TEST_X_EQ_Y, "X=Y?", "x=y?", false, false, false},
        {OpCode::TEST_X_NE_Y, "X!=Y?", "x≠y?", false, false, false},
        {OpCode::TEST_X_LT_Y, "X<Y?", "x<y?", false, false, false},
        {OpCode::TEST_X_GT_Y, "X>Y?", "x>y?", false, false, false},
        {OpCode::TEST_X_LE_Y, "X<=Y?", "x≤y?", false, false, false},
        {OpCode::TEST_X_GE_Y, "X>=Y?", "x≥y?", false, false, false},
        {OpCode::PAUSE, "PAUSE", "PSE", false, false, false},
        {OpCode::STOP, "STOP", "STOP", false, false, false},
    };
    return kTable;
  }

  static const OpMeta* findOpMeta(OpCode op) {
    for (const auto& m : opTable()) {
      if (m.op == op) return &m;
    }
    return nullptr;
  }

  static std::string toUpperAscii(std::string s) {
    for (char& c : s) {
      c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
  }

  static std::string trimStr(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
  }

  static std::string stepToText(const ProgramStep& step) {
    if (step.op == OpCode::NUM) {
      if (!step.numText.empty()) return step.numText;
      return formatValue(step.numVal, DisplayMode::NORM, 9);
    }
    const OpMeta* m = findOpMeta(step.op);
    if (!m) return "NOP";
    char buf[48];
    if (m->hasRegArg) {
      std::snprintf(buf, sizeof(buf), "%s %02d", m->mnemonic, step.arg);
      return buf;
    }
    if (m->hasLblArg || m->hasDigitArg) {
      std::snprintf(buf, sizeof(buf), "%s %d", m->mnemonic, step.arg);
      return buf;
    }
    return m->mnemonic;
  }

  static bool parseStepLine(const std::string& rawLine, ProgramStep& out, std::string& err) {
    std::string line = trimStr(rawLine);
    // Strip trailing inline comments starting with #
    size_t hashPos = line.find('#');
    if (hashPos != std::string::npos) {
      line = trimStr(line.substr(0, hashPos));
    }
    if (line.empty()) return false;

    std::istringstream iss(line);
    std::vector<std::string> toks;
    std::string tok;
    while (iss >> tok) toks.push_back(tok);
    if (toks.empty()) return false;

    // Strip optional leading line number like "001" ONLY when more tokens follow
    if (toks.size() >= 2 && toks[0].size() <= 4 &&
        std::all_of(toks[0].begin(), toks[0].end(),
                    [](unsigned char c) { return std::isdigit(c) != 0; })) {
      toks.erase(toks.begin());
    }

    std::string upper0 = toUpperAscii(toks[0]);

    // Support glued two-token forms if written without space like "STO01" or "LBL0"
    if (toks.size() == 1) {
      auto splitPrefix = [&](const char* pref, OpCode code, int minArg, int maxArg) -> bool {
        size_t plen = std::strlen(pref);
        if (upper0.size() > plen && upper0.compare(0, plen, pref) == 0) {
          std::string rest = upper0.substr(plen);
          if (std::all_of(rest.begin(), rest.end(),
                          [](unsigned char c) { return std::isdigit(c) != 0; })) {
            int val = std::atoi(rest.c_str());
            if (val >= minArg && val <= maxArg) {
              out = {code, 0.0, "", val};
              return true;
            }
          }
        }
        return false;
      };
      if (splitPrefix("STO+", OpCode::STO_ADD, 0, kNumMem - 1) ||
          splitPrefix("STO-", OpCode::STO_SUB, 0, kNumMem - 1) ||
          splitPrefix("STO*", OpCode::STO_MUL, 0, kNumMem - 1) ||
          splitPrefix("STO/", OpCode::STO_DIV, 0, kNumMem - 1) ||
          splitPrefix("RCL+", OpCode::RCL_ADD, 0, kNumMem - 1) ||
          splitPrefix("RCL-", OpCode::RCL_SUB, 0, kNumMem - 1) ||
          splitPrefix("RCL*", OpCode::RCL_MUL, 0, kNumMem - 1) ||
          splitPrefix("RCL/", OpCode::RCL_DIV, 0, kNumMem - 1) ||
          splitPrefix("STO", OpCode::STO, 0, kNumMem - 1) ||
          splitPrefix("RCL", OpCode::RCL, 0, kNumMem - 1) ||
          splitPrefix("ISG", OpCode::ISG, 0, kNumMem - 1) ||
          splitPrefix("DSE", OpCode::DSE, 0, kNumMem - 1) ||
          splitPrefix("LBL", OpCode::LBL, 0, kNumLabels - 1) ||
          splitPrefix("GTO", OpCode::GTO, 0, kNumLabels - 1) ||
          splitPrefix("GSB", OpCode::GSB, 0, kNumLabels - 1) ||
          splitPrefix("FIX", OpCode::SET_FIX, 0, 9) ||
          splitPrefix("SCI", OpCode::SET_SCI, 0, 9) ||
          splitPrefix("ENG", OpCode::SET_ENG, 0, 9)) {
        return true;
      }
    }

    // Aliases for human readability
    if (upper0 == "R/S") upper0 = "STOP";
    if (upper0 == "LOG") upper0 = "LOG10";
    if (upper0 == "X<>Y") upper0 = "SWAP";
    if (upper0 == "R->P") upper0 = "->P";
    if (upper0 == "P->R") upper0 = "->R";
    if (upper0 == "H->HMS") upper0 = "->HMS";
    if (upper0 == "HMS->H") upper0 = "->H";
    if (upper0 == "SIGMA+") upper0 = "SIG+";
    if (upper0 == "SIGMA-") upper0 = "SIG-";

    for (const auto& m : opTable()) {
      if (upper0 == m.mnemonic) {
        int arg = 0;
        if (m.hasRegArg || m.hasLblArg || m.hasDigitArg) {
          if (toks.size() < 2) {
            err = "Missing argument for " + upper0;
            return false;
          }
          const std::string& a = toks[1];
          if (a.empty() || !std::all_of(a.begin(), a.end(),
                                        [](unsigned char c) { return std::isdigit(c) != 0; })) {
            err = "Bad argument for " + upper0;
            return false;
          }
          arg = std::atoi(a.c_str());
          if (m.hasRegArg && (arg < 0 || arg >= kNumMem)) {
            err = "Register out of range";
            return false;
          }
          if ((m.hasLblArg || m.hasDigitArg) && (arg < 0 || arg > 9)) {
            err = "Argument out of range";
            return false;
          }
        }
        out = {m.op, 0.0, "", arg};
        return true;
      }
    }

    // Otherwise try literal number
    char* end = nullptr;
    double val = std::strtod(toks[0].c_str(), &end);
    if (end && *end == '\0' && std::isfinite(val)) {
      out = {OpCode::NUM, normalizeZero(val), toks[0], 0};
      return true;
    }

    err = "Unknown step: " + toks[0];
    return false;
  }

  bool insertProgramStep(int index, const ProgramStep& step) {
    lastError.clear();
    if (static_cast<int>(program.size()) >= kMaxProgramSteps) {
      lastError = "Program full (100)";
      return false;
    }
    index = std::clamp(index, 0, static_cast<int>(program.size()));
    program.insert(program.begin() + index, step);
    return true;
  }

  void deleteProgramStep(int index) {
    if (index < 0 || index >= static_cast<int>(program.size())) return;
    program.erase(program.begin() + index);
    if (pc > static_cast<int>(program.size())) pc = static_cast<int>(program.size());
  }

  bool saveProgramFile(const std::string& path) {
    std::string tmp = path + ".tmp";
    std::ofstream f(tmp);
    if (!f) {
      lastError = "Write failed";
      return false;
    }
    f << "# XRPN Program\n";
    if (!programTitle.empty()) f << "# Title: " << programTitle << "\n";
    if (!programDesc.empty()) f << "# Description: " << programDesc << "\n";
    f << "MODE " << (angleMode == AngleMode::DEG ? "DEG" : (angleMode == AngleMode::RAD ? "RAD" : "GRAD")) << "\n";
    if (displayMode == DisplayMode::NORM) {
      f << "DISP NORM\n";
    } else if (displayMode == DisplayMode::FIX) {
      f << "DISP FIX " << displayDigits << "\n";
    } else if (displayMode == DisplayMode::SCI) {
      f << "DISP SCI " << displayDigits << "\n";
    } else if (displayMode == DisplayMode::ENG) {
      f << "DISP ENG " << displayDigits << "\n";
    }
    for (const auto& step : program) {
      f << stepToText(step) << "\n";
    }
    f.close();
    if (!f || ::rename(tmp.c_str(), path.c_str()) != 0) {
      ::unlink(tmp.c_str());
      lastError = "Save failed";
      return false;
    }
    programPath = path;
    lastError.clear();
    return true;
  }

  bool loadProgramFile(const std::string& path) {
    std::ifstream f(path);
    if (!f) {
      lastError = "Open failed";
      return false;
    }
    std::vector<ProgramStep> loaded;
    std::string newTitle;
    std::string newDesc;
    AngleMode newAngle = angleMode;
    DisplayMode newDisp = displayMode;
    int newDigits = displayDigits;

    std::string line;
    int lineNo = 0;
    while (std::getline(f, line)) {
      ++lineNo;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      std::string tr = trimStr(line);
      if (tr.empty()) continue;
      if (tr[0] == '#') {
        if (tr.rfind("# Title:", 0) == 0) {
          newTitle = trimStr(tr.substr(8));
        } else if (tr.rfind("# Description:", 0) == 0) {
          newDesc = trimStr(tr.substr(14));
        }
        continue;
      }
      std::string upper = toUpperAscii(tr);
      if (upper.rfind("MODE ", 0) == 0) {
        std::string m = trimStr(upper.substr(5));
        if (m == "DEG") newAngle = AngleMode::DEG;
        else if (m == "RAD") newAngle = AngleMode::RAD;
        else if (m == "GRAD" || m == "GRD") newAngle = AngleMode::GRAD;
        continue;
      }
      if (upper.rfind("DISP ", 0) == 0) {
        std::istringstream diss(upper.substr(5));
        std::string dm;
        int d = newDigits;
        diss >> dm;
        if (diss >> d) newDigits = std::clamp(d, 0, 9);
        if (dm == "NORM") newDisp = DisplayMode::NORM;
        else if (dm == "FIX") newDisp = DisplayMode::FIX;
        else if (dm == "SCI") newDisp = DisplayMode::SCI;
        else if (dm == "ENG") newDisp = DisplayMode::ENG;
        continue;
      }
      if (static_cast<int>(loaded.size()) >= kMaxProgramSteps) {
        lastError = "Program > 100 steps";
        return false;
      }
      ProgramStep step;
      std::string parseErr;
      if (!parseStepLine(tr, step, parseErr)) {
        lastError = parseErr.empty() ? ("Line " + std::to_string(lineNo)) : parseErr;
        return false;
      }
      loaded.push_back(step);
    }

    program = std::move(loaded);
    pc = 0;
    callStack.clear();
    running = false;
    angleMode = newAngle;
    displayMode = newDisp;
    displayDigits = newDigits;
    programPath = path;
    if (!newTitle.empty()) {
      programTitle = newTitle;
    } else {
      size_t sl = path.find_last_of('/');
      std::string base = (sl == std::string::npos) ? path : path.substr(sl + 1);
      size_t dot = base.find_last_of('.');
      if (dot != std::string::npos) base.resize(dot);
      programTitle = base.empty() ? "Program" : base;
    }
    programDesc = newDesc;
    lastError.clear();
    return true;
  }

  static std::string sanitizeField(std::string s) {
    for (char& c : s) {
      if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
  }

  bool saveStateFile(const std::string& path) const {
    std::string tmp = path + ".tmp";
    std::ofstream f(tmp);
    if (!f) return false;
    char buf[256];
    std::snprintf(buf, sizeof(buf), "STACK\t%.17g\t%.17g\t%.17g\t%.17g\t%.17g\t%d\n",
                  x, y, z, t, lastX, stackLiftEnabled ? 1 : 0);
    f << buf;
    f << "MODE\t" << static_cast<int>(angleMode) << "\t"
      << static_cast<int>(displayMode) << "\t" << displayDigits << "\t"
      << pc << "\t" << sanitizeField(programTitle) << "\t"
      << sanitizeField(programPath) << "\n";
    for (int i = 0; i < kNumMem; ++i) {
      std::snprintf(buf, sizeof(buf), "MEM\t%d\t%.17g\n", i, mem[i]);
      f << buf;
    }
    std::snprintf(buf, sizeof(buf), "STAT\t%d\t%.17g\t%.17g\t%.17g\t%.17g\t%.17g\n",
                  statN, sumX, sumX2, sumY, sumY2, sumXY);
    f << buf;
    for (size_t i = 0; i < program.size(); ++i) {
      f << "STEP\t" << i << "\t" << stepToText(program[i]) << "\n";
    }
    f.close();
    if (!f) {
      ::unlink(tmp.c_str());
      return false;
    }
    ::chmod(tmp.c_str(), 0600);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
      ::unlink(tmp.c_str());
      return false;
    }
    ::chmod(path.c_str(), 0600);
    return true;
  }

  bool loadStateFile(const std::string& path) {
    std::ifstream f(path);
    if (!f) return false;
    std::vector<ProgramStep> loadedProg;
    std::string line;
    while (std::getline(f, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty()) continue;
      std::vector<std::string> cols;
      size_t start = 0;
      while (start <= line.size()) {
        size_t tab = line.find('\t', start);
        if (tab == std::string::npos) {
          cols.push_back(line.substr(start));
          break;
        }
        cols.push_back(line.substr(start, tab - start));
        start = tab + 1;
      }
      if (cols.empty()) continue;
      if (cols[0] == "STACK" && cols.size() >= 7) {
        x = normalizeZero(std::strtod(cols[1].c_str(), nullptr));
        y = normalizeZero(std::strtod(cols[2].c_str(), nullptr));
        z = normalizeZero(std::strtod(cols[3].c_str(), nullptr));
        t = normalizeZero(std::strtod(cols[4].c_str(), nullptr));
        lastX = normalizeZero(std::strtod(cols[5].c_str(), nullptr));
        stackLiftEnabled = (std::atoi(cols[6].c_str()) != 0);
      } else if (cols[0] == "MODE" && cols.size() >= 6) {
        int am = std::clamp(std::atoi(cols[1].c_str()), 0, 2);
        int dm = std::clamp(std::atoi(cols[2].c_str()), 0, 3);
        angleMode = static_cast<AngleMode>(am);
        displayMode = static_cast<DisplayMode>(dm);
        displayDigits = std::clamp(std::atoi(cols[3].c_str()), 0, 9);
        pc = std::max(0, std::atoi(cols[4].c_str()));
        programTitle = cols[5];
        if (cols.size() >= 7) programPath = cols[6];
      } else if (cols[0] == "MEM" && cols.size() >= 3) {
        int idx = std::atoi(cols[1].c_str());
        if (idx >= 0 && idx < kNumMem) {
          mem[idx] = normalizeZero(std::strtod(cols[2].c_str(), nullptr));
        }
      } else if (cols[0] == "STAT" && cols.size() >= 7) {
        statN = std::max(0, std::atoi(cols[1].c_str()));
        sumX = std::strtod(cols[2].c_str(), nullptr);
        sumX2 = std::strtod(cols[3].c_str(), nullptr);
        sumY = std::strtod(cols[4].c_str(), nullptr);
        sumY2 = std::strtod(cols[5].c_str(), nullptr);
        sumXY = std::strtod(cols[6].c_str(), nullptr);
      } else if (cols[0] == "STEP" && cols.size() >= 3) {
        if (static_cast<int>(loadedProg.size()) < kMaxProgramSteps) {
          ProgramStep step;
          std::string err;
          if (parseStepLine(cols[2], step, err)) {
            loadedProg.push_back(step);
          }
        }
      }
    }
    program = std::move(loadedProg);
    if (pc > static_cast<int>(program.size())) pc = 0;
    return true;
  }
};

}  // namespace bananarchy
