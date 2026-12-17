// SPDX-License-Identifier: GPL-2.0-only
// Offline Yabasic 2.91 + NeoUI + NeoNet IDE engine (pure C++20, no X11 deps).
// Provides the #YAB keypad T9 symbol predictor, segment-initials lookup,
// context-aware ranking, 2-space auto-indentation & smart dedent, automatic
// function parentheses, theme-mapped syntax tokenizer, and offline validator.

#ifndef BANANARCHY_YAB_IDE_H
#define BANANARCHY_YAB_IDE_H

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace bananarchy::yabide {

enum class YabCat : int {
  Flow = 0,
  Math = 1,
  Str = 2,
  IoSys = 3,
  NeoUi = 4,
  NeoNet = 5,
};

enum class YabKind : int {
  Keyword = 0,
  Command = 1,
  FuncArgs = 2,
  FuncZero = 3,
  Constant = 4,
  UserSub = 5,
  FallbackChar = 6,
};

enum class YabRunMode : int {
  ConsoleSt = 0,
  WindowPty = 1,
  DirectGui = 2,
};

enum class YabInsertMode : int {
  Bare = 0,
  TrailingSpace = 1,
  ParenInside = 2,
  ParenAfter = 3,
};

enum class YabColorRole : int {
  Default = 0,
  Keyword = 1,
  Builtin = 2,
  Sdk = 3,
  String = 4,
  Number = 5,
  Comment = 6,
  Punct = 7,
};

enum class YabBlockKind : int {
  If = 0,
  For = 1,
  While = 2,
  Repeat = 3,
  Do = 4,
  Sub = 5,
  Switch = 6,
  SwitchCase = 7,
};

struct YabSymbol {
  std::string name;
  std::string insertText;
  std::string signature;
  std::string doc;
  YabCat cat = YabCat::Flow;
  YabKind kind = YabKind::Keyword;
  YabInsertMode insMode = YabInsertMode::Bare;
  int basePriority = 50;
  bool manualAutoParen = false;
  std::string lowerName;
  std::string fullT9;
  std::string initialsT9;
  std::string tailInitialsT9;
};

struct YabCandidate {
  YabSymbol sym;
  int score = 0;
  bool isUserSub = false;
  bool isFallback = false;
};

struct YabTokenSpan {
  size_t start = 0;
  size_t len = 0;
  YabColorRole role = YabColorRole::Default;
};

struct YabValidationIssue {
  bool ok = true;
  int line = 0;  // 1-based line number (0 if none)
  std::string message;
};

struct YabEditContext {
  bool afterImport = false;
  bool inIfNoThen = false;
  bool inForNoTo = false;
  bool inForNoStep = false;
  bool inOpen = false;
  bool expectElseEndif = false;
  bool expectNext = false;
  bool expectWend = false;
  bool expectUntil = false;
  bool expectLoop = false;
  bool expectEndSub = false;
  bool expectSwitchPart = false;
  std::string currentWord;
};

inline std::string toLowerAscii(const std::string& s) {
  std::string out = s;
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

inline std::string trimAscii(const std::string& s) {
  size_t a = 0;
  while (a < s.size() &&
         std::isspace(static_cast<unsigned char>(s[a]))) {
    ++a;
  }
  size_t b = s.size();
  while (b > a &&
         std::isspace(static_cast<unsigned char>(s[b - 1]))) {
    --b;
  }
  return s.substr(a, b - a);
}

inline size_t prevUtf8(const std::string& s, size_t pos) {
  if (pos == 0) return 0;
  if (pos > s.size()) pos = s.size();
  --pos;
  while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) {
    --pos;
  }
  return pos;
}

inline size_t nextUtf8(const std::string& s, size_t pos) {
  if (pos >= s.size()) return s.size();
  ++pos;
  while (pos < s.size() &&
         (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) {
    ++pos;
  }
  return pos;
}

inline size_t clampUtf8(const std::string& s, size_t pos) {
  if (pos >= s.size()) return s.size();
  while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) {
    --pos;
  }
  return pos;
}

inline std::string expandTabs2Spaces(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == '\t') {
      out += "  ";
    } else if (static_cast<unsigned char>(c) < 0x20) {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

inline char t9CharDigit(char c) {
  unsigned char uc = static_cast<unsigned char>(c);
  if (uc >= '0' && uc <= '9') return static_cast<char>(uc);
  char lc = static_cast<char>(std::tolower(uc));
  if (lc >= 'a' && lc <= 'c') return '2';
  if (lc >= 'd' && lc <= 'f') return '3';
  if (lc >= 'g' && lc <= 'i') return '4';
  if (lc >= 'j' && lc <= 'l') return '5';
  if (lc >= 'm' && lc <= 'o') return '6';
  if (lc >= 'p' && lc <= 's') return '7';
  if (lc >= 't' && lc <= 'v') return '8';
  if (lc >= 'w' && lc <= 'z') return '9';
  return '\0';
}

inline std::string toT9Digits(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    char d = t9CharDigit(c);
    if (d != '\0') out.push_back(d);
  }
  return out;
}

inline std::string toSegmentInitialsT9(const std::string& s) {
  std::string out;
  bool atStart = true;
  for (char c : s) {
    if (c == '_' || c == ' ' || c == '.') {
      atStart = true;
      continue;
    }
    char d = t9CharDigit(c);
    if (d != '\0') {
      if (atStart) {
        out.push_back(d);
        atStart = false;
      }
    }
  }
  return (out.size() >= 2) ? out : std::string();
}

inline std::string toTailSegmentInitialsT9(const std::string& s) {
  std::string ls = toLowerAscii(s);
  if (ls.rfind("neoui_", 0) == 0 || ls.rfind("neonet_", 0) == 0 ||
      ls.rfind("neoui.", 0) == 0) {
    std::string init = toSegmentInitialsT9(ls.substr(6));
    if (init.size() >= 2) return init;
  } else if (ls.rfind("neonet.", 0) == 0) {
    std::string init = toSegmentInitialsT9(ls.substr(7));
    if (init.size() >= 2) return init;
  }
  return "";
}

inline bool isIdentChar(char c) {
  unsigned char uc = static_cast<unsigned char>(c);
  return std::isalnum(uc) || c == '_' || c == '$';
}

inline bool isIdentOrDotChar(char c) {
  return isIdentChar(c) || c == '.';
}

inline bool isYabDigitsKeyFallbackChar(char digit, int idx, char* outCh) {
  static const char* kDigitChars[8] = {
    "abc2",  // 2
    "def3",  // 3
    "ghi4",  // 4
    "jkl5",  // 5
    "mno6",  // 6
    "pqrs7", // 7
    "tuv8",  // 8
    "wxyz9"  // 9
  };
  if (digit < '2' || digit > '9') return false;
  const char* tbl = kDigitChars[digit - '2'];
  int len = static_cast<int>(std::strlen(tbl));
  if (idx < 0 || idx >= len) return false;
  *outCh = tbl[idx];
  return true;
}

inline YabSymbol makeSym(const std::string& name, const std::string& sig,
                         const std::string& doc, YabCat cat, YabKind kind,
                         YabInsertMode ins, int prio, bool manParen) {
  YabSymbol s;
  s.name = name;
  s.insertText = name;
  s.signature = sig;
  s.doc = doc;
  s.cat = cat;
  s.kind = kind;
  s.insMode = ins;
  s.basePriority = prio;
  s.manualAutoParen = manParen;
  s.lowerName = toLowerAscii(name);
  s.fullT9 = toT9Digits(name);
  s.initialsT9 = toSegmentInitialsT9(name);
  s.tailInitialsT9 = toTailSegmentInitialsT9(name);
  return s;
}

inline const std::vector<YabSymbol>& getBuiltinSymbols() {
  static const std::vector<YabSymbol> kSyms = []() {
    std::vector<YabSymbol> v;
    v.reserve(400);

    auto addKw = [&](const char* n, YabInsertMode ins, int pr, const char* sig,
                     const char* doc, YabCat cat = YabCat::Flow) {
      v.push_back(makeSym(n, sig, doc, cat, YabKind::Keyword, ins, pr, false));
    };
    auto addCmd = [&](const char* n, YabInsertMode ins, int pr, const char* sig,
                      const char* doc, YabCat cat = YabCat::IoSys) {
      v.push_back(makeSym(n, sig, doc, cat, YabKind::Command, ins, pr, false));
    };
    auto addFn = [&](const char* n, int pr, const char* sig, const char* doc,
                     YabCat cat, bool manParen = true) {
      v.push_back(makeSym(n, sig, doc, cat, YabKind::FuncArgs,
                          YabInsertMode::ParenInside, pr, manParen));
    };
    auto addConst = [&](const char* n, int pr, const char* sig, const char* doc,
                        YabCat cat = YabCat::Flow) {
      v.push_back(makeSym(n, sig, doc, cat, YabKind::Constant,
                          YabInsertMode::Bare, pr, false));
    };

    // --- Keywords & Control Flow ---
    addKw("if", YabInsertMode::TrailingSpace, 99, "if <cond> then", "Conditional block");
    addKw("then", YabInsertMode::Bare, 96, "then", "Follows if / elsif condition");
    addKw("else", YabInsertMode::Bare, 94, "else", "Alternate branch in if block");
    addKw("elsif", YabInsertMode::TrailingSpace, 90, "elsif <cond> then", "Else-if branch");
    addKw("elseif", YabInsertMode::TrailingSpace, 72, "elseif <cond> then", "Alias for elsif");
    addKw("endif", YabInsertMode::Bare, 89, "endif", "End if block");
    addKw("end if", YabInsertMode::Bare, 65, "end if", "Alias for endif");
    addKw("fi", YabInsertMode::Bare, 93, "fi", "End if block (short)");
    addKw("for", YabInsertMode::TrailingSpace, 96, "for i = start to limit [step s]", "Counted loop");
    addKw("to", YabInsertMode::TrailingSpace, 92, "to limit", "Loop or drawing range separator");
    addKw("step", YabInsertMode::TrailingSpace, 82, "step delta", "Increment step in for loop");
    addKw("next", YabInsertMode::Bare, 91, "next [var]", "End for loop");
    addKw("while", YabInsertMode::TrailingSpace, 90, "while <cond>", "While loop");
    addKw("wend", YabInsertMode::Bare, 87, "wend", "End while loop");
    addKw("repeat", YabInsertMode::Bare, 82, "repeat", "Repeat..until loop start");
    addKw("until", YabInsertMode::TrailingSpace, 81, "until <cond>", "End repeat loop");
    addKw("do", YabInsertMode::Bare, 76, "do", "Infinite do..loop block");
    addKw("loop", YabInsertMode::Bare, 75, "loop", "End do loop");
    addKw("break", YabInsertMode::Bare, 84, "break [levels]", "Exit loop or switch");
    addKw("continue", YabInsertMode::Bare, 78, "continue", "Next loop iteration");
    addKw("switch", YabInsertMode::TrailingSpace, 80, "switch expr", "Multi-way branch");
    addKw("case", YabInsertMode::TrailingSpace, 79, "case value", "Switch branch value");
    addKw("default", YabInsertMode::Bare, 75, "default", "Fallback switch branch");
    addKw("end switch", YabInsertMode::Bare, 74, "end switch", "End switch statement");
    addKw("sub", YabInsertMode::TrailingSpace, 92, "sub name(params)", "Define subroutine");
    addKw("end sub", YabInsertMode::Bare, 90, "end sub", "End subroutine");
    addKw("return", YabInsertMode::Bare, 88, "return [expr]", "Return from sub or gosub");
    addKw("local", YabInsertMode::TrailingSpace, 86, "local a, b$", "Subroutine-local variables");
    addKw("static", YabInsertMode::TrailingSpace, 74, "static count", "Persistent sub variable");
    addKw("export", YabInsertMode::TrailingSpace, 74, "export sub f()", "Export sub from module");
    addKw("import", YabInsertMode::TrailingSpace, 93, "import neoui", "Import .yab library module");
    addKw("dim", YabInsertMode::TrailingSpace, 88, "dim arr(n)", "Declare / allocate array");
    addKw("redim", YabInsertMode::TrailingSpace, 70, "redim arr(n)", "Resize / declare array");
    addKw("and", YabInsertMode::TrailingSpace, 92, "a and b", "Logical AND operator");
    addKw("or", YabInsertMode::TrailingSpace, 91, "a or b", "Logical OR operator");
    addKw("not", YabInsertMode::TrailingSpace, 86, "not expr", "Logical NOT operator");
    addKw("goto", YabInsertMode::TrailingSpace, 66, "goto lbl", "Jump to label");
    addKw("gosub", YabInsertMode::TrailingSpace, 66, "gosub lbl", "Call label subroutine");
    addKw("on goto", YabInsertMode::TrailingSpace, 55, "on idx goto l1,l2", "Computed goto");
    addKw("on gosub", YabInsertMode::TrailingSpace, 55, "on idx gosub l1,l2", "Computed gosub");
    addKw("on interrupt", YabInsertMode::TrailingSpace, 54, "on interrupt break|continue", "Set Ctrl-C behavior");
    addKw("label", YabInsertMode::TrailingSpace, 66, "label name", "Named target for goto/gosub/restore");
    addKw("data", YabInsertMode::TrailingSpace, 68, "data item1, item2", "Inline static data list");
    addKw("read", YabInsertMode::TrailingSpace, 68, "read var1, var2$", "Read next data items");
    addKw("restore", YabInsertMode::Bare, 62, "restore [label]", "Reset data read pointer");
    addKw("end", YabInsertMode::Bare, 82, "end", "Terminate program");
    addKw("exit", YabInsertMode::Bare, 83, "exit [code]", "Exit with status code");
    addKw("let", YabInsertMode::TrailingSpace, 42, "let x = expr", "Optional assignment keyword");
    addKw("rem", YabInsertMode::TrailingSpace, 70, "rem comment", "Line comment");
    addKw("doc", YabInsertMode::TrailingSpace, 58, "doc comment", "Embedded doc comment", YabCat::IoSys);
    addKw("error", YabInsertMode::TrailingSpace, 64, "error msg$", "Raise fatal error", YabCat::IoSys);
    addKw("as", YabInsertMode::TrailingSpace, 76, "as #stream", "Stream clause in open", YabCat::IoSys);
    addKw("reading", YabInsertMode::Bare, 74, "open f$ for reading as #1", "Open file read-only mode", YabCat::IoSys);
    addKw("writing", YabInsertMode::Bare, 74, "open f$ for writing as #1", "Open file write/truncate mode", YabCat::IoSys);
    addKw("using", YabInsertMode::TrailingSpace, 70, "print x using \"##.##\"", "Numeric print format", YabCat::IoSys);

    // --- Language Constants & Nullary Identifiers ---
    addConst("true", 89, "true (1)", "Boolean true constant", YabCat::Flow);
    addConst("false", 89, "false (0)", "Boolean false constant", YabCat::Flow);
    addConst("numparams", 72, "numparams", "Arguments passed to current sub", YabCat::Flow);
    addConst("pi", 88, "pi (3.14159265)", "Circle ratio pi", YabCat::Math);
    addConst("euler", 74, "euler (2.71828183)", "Euler constant e", YabCat::Math);
    addConst("date$", 78, "date$", "Current date string", YabCat::IoSys);
    addCmd("time$", YabInsertMode::Bare, 80, "time$ [()]", "Current time HH:MM:SS string", YabCat::IoSys);

    // --- Flow/Array Functions ---
    addFn("arraydim", 72, "arraydim(arr())", "Number of dimensions of array", YabCat::Flow);
    addFn("arraysize", 74, "arraysize(arr(), dim)", "Upper bound of array dimension", YabCat::Flow);
    addFn("execute", 66, "execute(sub$, args...)", "Dynamic numeric sub call", YabCat::Flow);
    addFn("execute$", 66, "execute$(sub$, args...)", "Dynamic string sub call", YabCat::Str);

    // --- Math & Bitwise ---
    addFn("abs", 90, "abs(x)", "Absolute value of x", YabCat::Math);
    addFn("int", 91, "int(x)", "Integer truncation toward 0", YabCat::Math);
    addFn("floor", 82, "floor(x)", "Largest integer <= x", YabCat::Math);
    addFn("ceil", 82, "ceil(x)", "Smallest integer >= x", YabCat::Math);
    addFn("round", 84, "round(x)", "Round to nearest integer", YabCat::Math);
    addFn("frac", 76, "frac(x)", "Fractional part of x", YabCat::Math);
    addFn("sig", 72, "sig(x)", "Sign (-1, 0, +1)", YabCat::Math);
    addFn("mod", 88, "mod(a, b)", "Floating/int remainder a mod b", YabCat::Math);
    addFn("min", 88, "min(a, b)", "Minimum of two numbers", YabCat::Math);
    addFn("max", 88, "max(a, b)", "Maximum of two numbers", YabCat::Math);
    addFn("sqr", 78, "sqr(x)", "Square x*x (note: sqrt is root!)", YabCat::Math);
    addFn("sqrt", 89, "sqrt(x)", "Square root of x", YabCat::Math);
    addFn("exp", 80, "exp(x)", "Exponential e^x", YabCat::Math);
    addFn("log", 82, "log(x [, base])", "Natural or base-N logarithm", YabCat::Math);
    addFn("sin", 87, "sin(rad)", "Sine (radians)", YabCat::Math);
    addFn("cos", 87, "cos(rad)", "Cosine (radians)", YabCat::Math);
    addFn("tan", 85, "tan(rad)", "Tangent (radians)", YabCat::Math);
    addFn("asin", 78, "asin(x)", "Inverse sine [-pi/2, pi/2]", YabCat::Math);
    addFn("acos", 78, "acos(x)", "Inverse cosine [0, pi]", YabCat::Math);
    addFn("atan", 80, "atan(y [, x])", "Inverse tangent / 2-arg atan", YabCat::Math);
    addFn("ran", 84, "ran([max])", "Pseudo-random float in [0, max)", YabCat::Math);
    addFn("dec", 76, "dec(num$ [, base])", "Convert hex/bin string to number", YabCat::Math);
    addFn("and", 60, "and(a, b)", "Bitwise AND function", YabCat::Math, false);
    addFn("or", 60, "or(a, b)", "Bitwise OR function", YabCat::Math, false);
    addFn("xor", 72, "xor(a, b)", "Bitwise XOR", YabCat::Math);
    addFn("eor", 68, "eor(a, b)", "Bitwise exclusive OR alias", YabCat::Math);
    addFn("bitnot", 70, "bitnot(a)", "Bitwise NOT", YabCat::Math);
    addFn("shl", 74, "shl(a, bits)", "Bitwise shift left", YabCat::Math);
    addFn("shr", 74, "shr(a, bits)", "Bitwise shift right", YabCat::Math);
    addFn("eval", 68, "eval(expr$)", "Evaluate numeric expression", YabCat::Math);

    // --- String Processing ---
    addFn("len", 93, "len(s$)", "Length of string in bytes", YabCat::Str);
    addFn("mid$", 92, "mid$(s$, pos [, len])", "Substring from 1-based pos", YabCat::Str);
    addFn("left$", 89, "left$(s$, n)", "First n characters", YabCat::Str);
    addFn("right$", 89, "right$(s$, n)", "Last n characters", YabCat::Str);
    addFn("instr", 86, "instr(s$, sub$ [, start])", "First index of sub$ or 0", YabCat::Str);
    addFn("rinstr", 78, "rinstr(s$, sub$ [, start])", "Last index of sub$ or 0", YabCat::Str);
    addFn("replace$", 82, "replace$(s$, from$, to$)", "Replace all occurrences", YabCat::Str);
    addFn("str$", 90, "str$(x [, fmt$])", "Format number as string", YabCat::Str);
    addFn("val", 89, "val(s$)", "Parse numeric string", YabCat::Str);
    addFn("chr$", 86, "chr$(code)", "Character for byte code", YabCat::Str);
    addFn("asc", 85, "asc(s$)", "Byte code of first character", YabCat::Str);
    addFn("hex$", 80, "hex$(n)", "Convert integer to hex string", YabCat::Str);
    addFn("bin$", 76, "bin$(n)", "Convert integer to binary string", YabCat::Str);
    addFn("lower$", 84, "lower$(s$)", "Convert string to lowercase", YabCat::Str);
    addFn("upper$", 84, "upper$(s$)", "Convert string to uppercase", YabCat::Str);
    addFn("trim$", 84, "trim$(s$)", "Strip leading/trailing spaces", YabCat::Str);
    addFn("ltrim$", 76, "ltrim$(s$)", "Strip leading spaces", YabCat::Str);
    addFn("rtrim$", 76, "rtrim$(s$)", "Strip trailing spaces", YabCat::Str);
    addFn("chomp$", 78, "chomp$(s$)", "Remove trailing newline", YabCat::Str);
    addFn("string$", 76, "string$(count, s$)", "Repeat string count times", YabCat::Str);
    addFn("split", 82, "split(s$, arr$() [, delim$])", "Split string (empty tokens kept)", YabCat::Str);
    addFn("token", 82, "token(s$, arr$() [, delim$])", "Split string into non-empty tokens", YabCat::Str);
    addFn("glob", 74, "glob(s$, pat$)", "Simple wildcard * ? match", YabCat::Str);
    addFn("eval$", 66, "eval$(expr$)", "Evaluate string expression", YabCat::Str);

    // --- I/O, Terminal, Graphics, System, FFI ---
    addCmd("print", YabInsertMode::TrailingSpace, 99, "print expr...", "Output to stdout or #stream");
    addCmd("input", YabInsertMode::TrailingSpace, 88, "input [prompt$] var", "Read value from stdin/#stream");
    addCmd("line input", YabInsertMode::TrailingSpace, 80, "line input [#s] line$", "Read full line of text");
    addCmd("open", YabInsertMode::TrailingSpace, 90, "open #1, file$, \"r\"", "Open file / return stream nr");
    addCmd("close", YabInsertMode::TrailingSpace, 86, "close #1", "Close file stream");
    addCmd("seek", YabInsertMode::TrailingSpace, 76, "seek #1, pos [, mode$]", "Reposition open stream");
    addFn("tell", 76, "tell(#1)", "Current offset in open stream", YabCat::IoSys);
    addFn("eof", 84, "eof(#1)", "Check end-of-file on stream", YabCat::IoSys);
    addFn("at", 72, "at(col, row)", "Place print/input in screen", YabCat::IoSys, false);
    addCmd("clear screen", YabInsertMode::Bare, 82, "clear screen", "Initialize/clear curses screen");
    addCmd("screen", YabInsertMode::Bare, 52, "clear screen", "Part of clear screen");
    addCmd("reverse", YabInsertMode::TrailingSpace, 56, "print reverse s$", "Inverted terminal text attribute");
    addCmd("color", YabInsertMode::TrailingSpace, 72, "color r, g, b", "Set graphics or print color");
    addCmd("colour", YabInsertMode::TrailingSpace, 60, "colour r, g, b", "UK spelling of color");
    addCmd("backcolor", YabInsertMode::TrailingSpace, 68, "backcolor r, g, b", "Set graphics background color");
    addCmd("backcolour", YabInsertMode::TrailingSpace, 56, "backcolour r, g, b", "UK spelling of backcolor");
    addCmd("inkey$", YabInsertMode::Bare, 80, "inkey$ [(timeout)]", "Read key/event in curses screen");
    addCmd("wait", YabInsertMode::TrailingSpace, 78, "wait seconds", "Pause for fractional seconds");
    addCmd("sleep", YabInsertMode::TrailingSpace, 80, "sleep seconds", "Pause for fractional seconds");
    addCmd("pause", YabInsertMode::TrailingSpace, 70, "pause seconds", "Alias for wait/sleep");
    addCmd("bell", YabInsertMode::Bare, 62, "bell", "Terminal bell");
    addCmd("beep", YabInsertMode::Bare, 62, "beep", "Alias for bell");
    addFn("system", 82, "system(cmd$)", "Run shell cmd, return exit code", YabCat::IoSys);
    addFn("system$", 82, "system$(cmd$)", "Run shell cmd, capture stdout", YabCat::IoSys);
    addFn("peek", 76, "peek(key$ | #1)", "Query Yabasic internals / bytes", YabCat::IoSys);
    addFn("peek$", 78, "peek$(key$)", "Query internal string info (os, env)", YabCat::IoSys);
    addCmd("poke", YabInsertMode::TrailingSpace, 72, "poke key$, val", "Set internal option");
    addFn("docu$", 58, "docu$(idx)", "Read doc statement string", YabCat::IoSys);
    addFn("compile", 60, "compile(code$)", "Compile Yabasic code at runtime", YabCat::IoSys);
    addFn("bind", 58, "bind(exe$)", "Bind script into standalone binary", YabCat::IoSys);
    addCmd("putscreen", YabInsertMode::TrailingSpace, 54, "putscreen s$, x, y", "Draw text rect from getscreen$");
    addFn("getscreen$", 56, "getscreen$(x1, y1, x2, y2)", "Read curses screen rectangle", YabCat::IoSys);
    addCmd("mousex", YabInsertMode::Bare, 52, "mousex [(s$)]", "Mouse X from inkey$", YabCat::IoSys);
    addCmd("mousey", YabInsertMode::Bare, 52, "mousey [(s$)]", "Mouse Y from inkey$", YabCat::IoSys);
    addCmd("mouseb", YabInsertMode::Bare, 52, "mouseb [(s$)]", "Mouse button from inkey$", YabCat::IoSys);
    addCmd("mousemod", YabInsertMode::Bare, 52, "mousemod [(s$)]", "Mouse modifiers from inkey$", YabCat::IoSys);
    addCmd("open window", YabInsertMode::TrailingSpace, 74, "open window w, h", "Open X11 graphics window");
    addCmd("close window", YabInsertMode::Bare, 70, "close window", "Close graphics window");
    addCmd("clear window", YabInsertMode::Bare, 70, "clear window", "Clear graphics window");
    addCmd("window origin", YabInsertMode::TrailingSpace, 60, "window origin code$", "Move graphics origin");
    addCmd("origin", YabInsertMode::TrailingSpace, 60, "origin \"cc\"", "Short graphics origin cmd");
    addCmd("open printer", YabInsertMode::TrailingSpace, 52, "open printer [file$]", "Open PostScript printer output");
    addCmd("close printer", YabInsertMode::Bare, 50, "close printer", "Close PostScript printer output");
    addCmd("dot", YabInsertMode::TrailingSpace, 64, "dot x, y", "Draw point in graphics window");
    addCmd("line", YabInsertMode::TrailingSpace, 72, "line x1, y1 to x2, y2", "Draw line in graphics window");
    addCmd("new curve", YabInsertMode::Bare, 56, "new curve", "Start poly-line curve");
    addCmd("close curve", YabInsertMode::Bare, 56, "close curve", "Close poly-line curve");
    addCmd("circle", YabInsertMode::TrailingSpace, 68, "circle x, y, r", "Draw circle in graphics window");
    addCmd("rectangle", YabInsertMode::TrailingSpace, 68, "rectangle x1,y1 to x2,y2", "Draw rectangle");
    addCmd("box", YabInsertMode::TrailingSpace, 64, "box x1, y1, x2, y2", "Synonym for rectangle");
    addCmd("triangle", YabInsertMode::TrailingSpace, 64, "triangle x1,y1, x2,y2, x3,y3", "Draw triangle");
    addCmd("text", YabInsertMode::TrailingSpace, 68, "text x, y, s$", "Draw text in graphics window");
    addCmd("clear", YabInsertMode::TrailingSpace, 66, "clear circle|rectangle ...", "Erase graphics shape");
    addCmd("fill", YabInsertMode::TrailingSpace, 66, "fill circle|rectangle ...", "Draw filled shape");
    addCmd("putbit", YabInsertMode::TrailingSpace, 54, "putbit bits$, x, y", "Blit pixel string to window");
    addFn("getbit$", 56, "getbit$(x1, y1, x2, y2)", "Read pixels from graphics window", YabCat::IoSys);

    // --- FFI (frnfn_* / frnbf_* short & long forms) ---
    addFn("frnfn_call", 72, "frnfn_call(lib$, ret$, fn$, ...)", "FFI numeric C call", YabCat::IoSys);
    addFn("frnfn_call$", 72, "frnfn_call$(lib$, ret$, fn$, ...)", "FFI string/ptr C call", YabCat::IoSys);
    addFn("frnfn_size", 66, "frnfn_size(type$)", "Byte size of FFI C type", YabCat::IoSys);
    addFn("frnbf_alloc$", 68, "frnbf_alloc$(bytes)", "Allocate FFI byte buffer", YabCat::IoSys);
    addCmd("frnbf_free", YabInsertMode::TrailingSpace, 66, "frnbf_free buf$", "Free FFI byte buffer");
    addFn("frnbf_size", 62, "frnbf_size(buf$)", "Size of FFI buffer", YabCat::IoSys);
    addFn("frnbf_dump$", 60, "frnbf_dump$(buf$)", "Hex dump FFI buffer", YabCat::IoSys);
    addCmd("frnbf_set", YabInsertMode::TrailingSpace, 64, "frnbf_set buf$, off, type$, val", "Write typed value to buffer");
    addFn("frnbf_get", 64, "frnbf_get(buf$, off, type$)", "Read numeric value from buffer", YabCat::IoSys);
    addFn("frnbf_get$", 64, "frnbf_get$(buf$, off, len)", "Read string slice from buffer", YabCat::IoSys);
    addFn("frnbf_get_buffer$", 58, "frnbf_get_buffer$(buf$, off)", "Read pointer as child buffer", YabCat::IoSys);
    addCmd("frnbf_set_buffer", YabInsertMode::TrailingSpace, 58, "frnbf_set_buffer b1$, off, b2$", "Write buffer pointer");
    addFn("foreign_function_call", 54, "foreign_function_call(...)", "Long name for frnfn_call", YabCat::IoSys);
    addFn("foreign_function_call$", 54, "foreign_function_call$(...)", "Long name for frnfn_call$", YabCat::IoSys);
    addFn("foreign_function_size", 50, "foreign_function_size(t$)", "Long name for frnfn_size", YabCat::IoSys);
    addFn("foreign_buffer_alloc$", 52, "foreign_buffer_alloc$(n)", "Long name for frnbf_alloc$", YabCat::IoSys);
    addCmd("foreign_buffer_free", YabInsertMode::TrailingSpace, 50, "foreign_buffer_free b$", "Long name for frnbf_free");
    addFn("foreign_buffer_size", 48, "foreign_buffer_size(b$)", "Long name for frnbf_size", YabCat::IoSys);
    addFn("foreign_buffer_dump$", 48, "foreign_buffer_dump$(b$)", "Long name for frnbf_dump$", YabCat::IoSys);
    addCmd("foreign_buffer_set", YabInsertMode::TrailingSpace, 50, "foreign_buffer_set b$,...", "Long name for frnbf_set");
    addFn("foreign_buffer_get", 50, "foreign_buffer_get(b$,...)", "Long name for frnbf_get", YabCat::IoSys);
    addFn("foreign_buffer_get$", 50, "foreign_buffer_get$(b$,...)", "Long name for frnbf_get$", YabCat::IoSys);
    addFn("foreign_buffer_get_buffer$", 46, "foreign_buffer_get_buffer$(b$,off)", "Long name for frnbf_get_buffer$", YabCat::IoSys);
    addCmd("foreign_buffer_set_buffer", YabInsertMode::TrailingSpace, 46, "foreign_buffer_set_buffer b1$,off,b2$", "Long name for frnbf_set_buffer");

    // --- NeoUI SDK (import neoui, 81 functions + module/constants) ---
    auto addNui = [&](const char* n, const char* sig, bool zeroArg, int pr = 78,
                      const char* doc = "NeoUI SDK") {
      v.push_back(makeSym(
          n, sig, doc, YabCat::NeoUi,
          zeroArg ? YabKind::FuncZero : YabKind::FuncArgs,
          zeroArg ? YabInsertMode::ParenAfter : YabInsertMode::ParenInside,
          pr, true));
    };
    addConst("neoui", 90, "import neoui", "Bananarchy 240x320 NeoUI library", YabCat::NeoUi);
    addNui("neoui_init", "neoui_init(app_name$, preload_mode)", false, 94, "Initialize NeoUI window");
    addNui("neoui_init_ex", "neoui_init_ex(app$, res$, cls$, title$, x, y, w, h, ovr, pre)", false, 68, "Extended NeoUI window init");
    addNui("neoui_shutdown", "neoui_shutdown()", true, 90, "Destroy NeoUI window and exit");
    addNui("neoui_show", "neoui_show()", true, 76, "Show window & grab keypad");
    addNui("neoui_hide", "neoui_hide()", true, 76, "Hide window & release grab");
    addNui("neoui_is_visible", "neoui_is_visible()", true, 68, "1 if window visible");
    addNui("neoui_raise_and_grab", "neoui_raise_and_grab()", true, 66, "Raise & grab keypad");
    addNui("neoui_ungrab", "neoui_ungrab()", true, 66, "Release keypad grab");
    addNui("neoui_width", "neoui_width()", true, 74, "Current window width (240)");
    addNui("neoui_height", "neoui_height()", true, 74, "Current window height (296)");
    addNui("neoui_begin_frame", "neoui_begin_frame()", true, 93, "Start offscreen frame");
    addNui("neoui_end_frame", "neoui_end_frame()", true, 93, "Present offscreen frame");
    addNui("neoui_flush", "neoui_flush()", true, 70, "Flush X11 display buffer");
    addNui("neoui_reload_theme", "neoui_reload_theme()", true, 74, "Reload active .xth/.Xresources");
    addNui("neoui_check_reload_theme", "neoui_check_reload_theme()", true, 70, "Poll disk theme mtime change");
    addNui("neoui_apply_theme_file", "neoui_apply_theme_file(xth_path$)", false, 64, "Apply .xth theme file");
    addNui("neoui_broadcast_theme_reload", "neoui_broadcast_theme_reload(skip$)", false, 60, "Notify plugins of theme change");
    addNui("neoui_theme_name$", "neoui_theme_name$()", true, 82, "Active theme name");
    addNui("neoui_font_face$", "neoui_font_face$()", true, 66, "Active UI font family");
    addNui("neoui_icon_font_face$", "neoui_icon_font_face$()", true, 64, "Active icon font family");
    addNui("neoui_base_font_size", "neoui_base_font_size()", true, 66, "Theme base font size px");
    addNui("neoui_font_size", "neoui_font_size(font_role)", false, 66, "Pixel size for font role");
    addNui("neoui_color", "neoui_color(color_id)", false, 86, "24-bit RGB color by token ID");
    addNui("neoui_adjust_rgb", "neoui_adjust_rgb(rgb, delta)", false, 66, "Lighten or darken RGB color");
    addNui("neoui_blend_rgb", "neoui_blend_rgb(c1, c2, weight2_pct)", false, 68, "Blend two RGB colors");
    addNui("neoui_parse_hex_rgb", "neoui_parse_hex_rgb(hex$, fallback)", false, 64, "Parse #RRGGBB string");
    addNui("neoui_format_hex_rgb$", "neoui_format_hex_rgb$(rgb)", false, 64, "Format 0xRRGGBB as #rrggbb");
    addNui("neoui_icon$", "neoui_icon$(icon_name$)", false, 85, "Resolve Nerd Font icon glyph");
    addNui("neoui_clear", "neoui_clear(rgb)", false, 78, "Fill frame with solid RGB");
    addNui("neoui_fill_rect", "neoui_fill_rect(x, y, w, h, rgb)", false, 84, "Draw filled rectangle");
    addNui("neoui_draw_rect", "neoui_draw_rect(x, y, w, h, rgb)", false, 82, "Draw 1px rectangle outline");
    addNui("neoui_draw_line", "neoui_draw_line(x1, y1, x2, y2, rgb)", false, 80, "Draw 1px line");
    addNui("neoui_set_clip", "neoui_set_clip(x, y, w, h)", false, 70, "Clip drawing to rectangle");
    addNui("neoui_reset_clip", "neoui_reset_clip()", true, 70, "Clear clipping rectangle");
    addNui("neoui_draw_text", "neoui_draw_text(font, col, x, y, h, txt$, max_w)", false, 88, "Draw left-aligned Pango text");
    addNui("neoui_draw_text_centered", "neoui_draw_text_centered(font, col, x, y, w, h, txt$)", false, 85, "Draw centered Pango text");
    addNui("neoui_draw_text_right", "neoui_draw_text_right(font, col, rx, y, h, txt$, max_w)", false, 82, "Draw right-aligned Pango text");
    addNui("neoui_draw_text_wrapped", "neoui_draw_text_wrapped(font, col, x, y, w, h, txt$, scroll)", false, 78, "Draw wrapped multiline text");
    addNui("neoui_text_width", "neoui_text_width(font, txt$)", false, 74, "Measure pixel width of text");
    addNui("neoui_tail_fit_text$", "neoui_tail_fit_text$(font, txt$, max_w)", false, 68, "Tail-truncate text to fit width");
    addNui("neoui_draw_image_file", "neoui_draw_image_file(path$, x, y, w, h, mode)", false, 74, "Draw JPEG/PNG image file");
    addNui("neoui_draw_header", "neoui_draw_header(icon$, icol, title$, badge$)", false, 92, "Standard 34px app header bar");
    addNui("neoui_draw_header_ex", "neoui_draw_header_ex(h, icon$, icol, title$, tcol, badge$, bcol)", false, 70, "Custom height header bar");
    addNui("neoui_draw_tabs", "neoui_draw_tabs(labels$, active_idx, y, h)", false, 80, "Draw pipe-separated tab strip");
    addNui("neoui_draw_softkeys", "neoui_draw_softkeys(left$, center$, right$)", false, 92, "Standard 26px bottom softbar");
    addNui("neoui_draw_softkeys_ex", "neoui_draw_softkeys_ex(left$, center$, right$, ccol)", false, 72, "Softbar with center color role");
    addNui("neoui_draw_list_row", "neoui_draw_list_row(idx, y, h, sel, icon$, icol, title$, sub$, rtxt$)", false, 88, "Draw selectable list row");
    addNui("neoui_draw_slider_row", "neoui_draw_slider_row(idx, y, h, sel, icon$, icol, lbl$, pct, val$)", false, 76, "Draw progress/slider list row");
    addNui("neoui_draw_toggle_row", "neoui_draw_toggle_row(idx, y, h, sel, icon$, icol, lbl$, on, st$)", false, 76, "Draw boolean switch list row");
    addNui("neoui_draw_button", "neoui_draw_button(x, y, w, h, sel, danger, icon$, lbl$)", false, 78, "Draw pill/action button");
    addNui("neoui_draw_input_box", "neoui_draw_input_box(x, y, w, h, focus, lbl$, val$, ph$, pass)", false, 80, "Draw labeled text input box");
    addNui("neoui_draw_progress_bar", "neoui_draw_progress_bar(x, y, w, h, pct, rgb)", false, 74, "Draw progress bar");
    addNui("neoui_draw_scrollbar", "neoui_draw_scrollbar(x, y, h, total, vis, off)", false, 76, "Draw vertical scrollbar");
    addNui("neoui_draw_modal_box", "neoui_draw_modal_box(x, y, w, h, icon$, icol, title$)", false, 78, "Draw centered modal frame");
    addNui("neoui_draw_confirm_dialog", "neoui_draw_confirm_dialog(title$, l1$, l2$, no$, yes$, sel_yes)", false, 78, "Draw Yes/No confirmation modal");
    addNui("neoui_draw_menu_popup", "neoui_draw_menu_popup(items$, icons$, sel, max_rows)", false, 76, "Draw pipe-separated action popup");
    addNui("neoui_draw_toast", "neoui_draw_toast(message$)", false, 74, "Draw toast overlay");
    addNui("neoui_show_toast", "neoui_show_toast(message$, duration_ms)", false, 86, "Display timed toast banner");
    addNui("neoui_clear_toast", "neoui_clear_toast()", true, 66, "Dismiss active toast");
    addNui("neoui_poll_event", "neoui_poll_event(timeout_ms)", false, 93, "Poll next NeoUI keypad/FIFO event");
    addNui("neoui_event_key", "neoui_event_key()", true, 92, "Logical key of last key event");
    addNui("neoui_event_keycode", "neoui_event_keycode()", true, 66, "Raw X11 keycode");
    addNui("neoui_event_keysym", "neoui_event_keysym()", true, 66, "Raw X11 KeySym");
    addNui("neoui_event_command$", "neoui_event_command$()", true, 70, "Last FIFO command string");
    addNui("neoui_set_chord_xdrawer", "neoui_set_chord_xdrawer(enabled)", false, 64, "Enable Left+Right softkey chord");
    addNui("neoui_input_reset", "neoui_input_reset(initial$)", false, 74, "Reset multi-tap buffer");
    addNui("neoui_input_set_text", "neoui_input_set_text(text$)", false, 70, "Set multi-tap buffer string");
    addNui("neoui_input_get_text$", "neoui_input_get_text$()", true, 78, "Read multi-tap buffer text");
    addNui("neoui_input_set_mode", "neoui_input_set_mode(mode)", false, 70, "Set input mode (abc/Abc/ABC/123/Sym)");
    addNui("neoui_input_get_mode", "neoui_input_get_mode()", true, 68, "Current input mode ID");
    addNui("neoui_input_cycle_mode", "neoui_input_cycle_mode()", true, 74, "Cycle multi-tap input mode");
    addNui("neoui_input_mode_badge$", "neoui_input_mode_badge$()", true, 70, "Badge text for current mode");
    addNui("neoui_input_feed_key", "neoui_input_feed_key(neo_key)", false, 78, "Feed digit/#/* to multi-tap engine");
    addNui("neoui_input_commit_tap", "neoui_input_commit_tap()", true, 70, "Commit pending multi-tap char");
    addNui("neoui_input_backspace", "neoui_input_backspace()", true, 74, "Delete last multi-tap char");
    addNui("neoui_input_is_tap_active", "neoui_input_is_tap_active()", true, 68, "1 while multi-tap window active");
    addNui("neoui_input_candidate_bar$", "neoui_input_candidate_bar$(hint$)", false, 68, "Multi-tap bar preview string");
    addNui("neoui_draw_multitap_bar", "neoui_draw_multitap_bar(x, y, w, h, hint$)", false, 78, "Draw multi-tap candidate bar");
    addNui("neoui_send_plugin_cmd", "neoui_send_plugin_cmd(plugin$, cmd$)", false, 66, "Write command to plugin FIFO");
    addNui("neoui_vibrate", "neoui_vibrate(duration_ms)", false, 80, "Trigger haptic pulse (ms)");
    addNui("neoui_now_ms", "neoui_now_ms()", true, 74, "Monotonic clock milliseconds");
    addNui("neoui_broadcast_locale_reload", "neoui_broadcast_locale_reload(skip_plugin$)", false, 64, "Broadcast locale reload to plugins");
    addNui("neoui_broadcast_kbd_reload", "neoui_broadcast_kbd_reload(skip_plugin$)", false, 64, "Broadcast keyboard layout reload");
    addNui("neoui_i18n_init", "neoui_i18n_init(domain$, locale_dir$)", false, 78, "Initialize NeoUI gettext i18n");
    addNui("neoui_i18n_bind_domain", "neoui_i18n_bind_domain(domain$, locale_dir$)", false, 66, "Bind additional gettext domain");
    addNui("neoui_i18n_set_domain", "neoui_i18n_set_domain(domain$)", false, 66, "Select default gettext domain");
    addNui("neoui_i18n_domain$", "neoui_i18n_domain$()", true, 64, "Current gettext domain");
    addNui("neoui_i18n_add_dir", "neoui_i18n_add_dir(locale_dir$)", false, 60, "Add catalog search directory");
    addNui("neoui_i18n_set_locale", "neoui_i18n_set_locale(locale$)", false, 68, "Set active locale");
    addNui("neoui_i18n_reload", "neoui_i18n_reload()", true, 66, "Reload locale configuration & catalogs");
    addNui("neoui_i18n_locale$", "neoui_i18n_locale$()", true, 72, "Active locale string");
    addNui("neoui_i18n_direction", "neoui_i18n_direction()", true, 68, "Active UI direction (DIR_LTR/DIR_RTL)");
    addNui("neoui_i18n_is_rtl", "neoui_i18n_is_rtl()", true, 72, "1 if active UI locale is RTL");
    addNui("neoui_locale_is_rtl", "neoui_locale_is_rtl(locale$)", false, 64, "1 if specified locale is RTL");
    addNui("neoui_text_is_rtl", "neoui_text_is_rtl(text$)", false, 66, "1 if first strong char in text is RTL");
    addNui("neoui_tr$", "neoui_tr$(msgid$)", false, 84, "Translate UI string");
    addNui("neoui_tr_ctx$", "neoui_tr_ctx$(msgctxt$, msgid$)", false, 70, "Translate UI string with context");
    addNui("neoui_trn$", "neoui_trn$(msgid$, msgid_plural$, n)", false, 72, "Translate plural UI string");
    addNui("neoui_trn_ctx$", "neoui_trn_ctx$(msgctxt$, msgid$, msgid_plural$, n)", false, 64, "Translate plural string with context");
    addNui("neoui_dtr$", "neoui_dtr$(domain$, msgid$)", false, 64, "Translate string in specific domain");
    addNui("neoui_dtrn$", "neoui_dtrn$(domain$, msgid$, msgid_plural$, n)", false, 62, "Translate plural string in domain");
    addNui("neoui_weekday_name$", "neoui_weekday_name$(wday_0_sun, abbr)", false, 66, "Localized weekday name");
    addNui("neoui_month_name$", "neoui_month_name$(mon_0_jan, abbr)", false, 66, "Localized month name");
    addNui("neoui_format_date_short$", "neoui_format_date_short$(wday_0_sun, mday, mon_0_jan, year)", false, 66, "Localized short date string");
    addNui("neoui_kbd_reload", "neoui_kbd_reload()", true, 66, "Reload keyboard layout config");
    addNui("neoui_kbd_layout$", "neoui_kbd_layout$()", true, 70, "Active keyboard layout id");
    addNui("neoui_kbd_layout_label$", "neoui_kbd_layout_label$()", true, 68, "Active keyboard layout badge label");
    addNui("neoui_kbd_layout_is_rtl", "neoui_kbd_layout_is_rtl()", true, 66, "1 if active keyboard layout is RTL");
    addNui("neoui_kbd_layout_count", "neoui_kbd_layout_count()", true, 62, "Number of enabled layouts");
    addNui("neoui_kbd_cycle_layout", "neoui_kbd_cycle_layout()", true, 68, "Cycle enabled keyboard layouts");
    addNui("neoui_kbd_set_layout", "neoui_kbd_set_layout(layout_id$)", false, 66, "Select active keyboard layout");
    addNui("neoui_kbd_tap_chars$", "neoui_kbd_tap_chars$(key_digit_0_to_10, upper)", false, 62, "Multi-tap UTF-8 table for keypad key");
    addNui("neoui_kbd_is_cased", "neoui_kbd_is_cased()", true, 62, "1 if active layout has letter case");
    addNui("neoui_kbd_is_pinyin", "neoui_kbd_is_pinyin()", true, 62, "1 if active layout uses Pinyin IME");
    addNui("neoui_event_text$", "neoui_event_text$()", true, 72, "Decoded UTF-8 text from last XIM key event");
    addNui("neoui_input_feed_utf8", "neoui_input_feed_utf8(utf8$)", false, 70, "Append external UTF-8 text into active input");
    addNui("neoui_input_pinyin_active", "neoui_input_pinyin_active()", true, 66, "1 when Pinyin candidate selection is active");
    addNui("neoui_input_pinyin_buffer$", "neoui_input_pinyin_buffer$()", true, 64, "Current Pinyin syllable buffer");
    addNui("neoui_input_pinyin_candidates$", "neoui_input_pinyin_candidates$()", true, 64, "Current Pinyin candidate list");

    // Public neoui.* constants (all 98)
    static const char* const kNeouiConsts[] = {
      "neoui.SCREEN_W", "neoui.SCREEN_H", "neoui.TOPBAR_H", "neoui.WIN_X",
      "neoui.WIN_Y", "neoui.WIN_W", "neoui.WIN_H", "neoui.HEADER_H",
      "neoui.SOFTBAR_H", "neoui.COLOR_BG_MAIN", "neoui.COLOR_BG_BAR",
      "neoui.COLOR_BG_HEADER", "neoui.COLOR_BG_FOOTER", "neoui.COLOR_BG_OVERLAY",
      "neoui.COLOR_BG_ALT_EVEN", "neoui.COLOR_BG_ALT_ODD", "neoui.COLOR_BG_INPUT",
      "neoui.COLOR_BG_INPUT_FOCUS", "neoui.COLOR_BG_BUTTON", "neoui.COLOR_BG_SEARCH",
      "neoui.COLOR_BG_BUBBLE_IN", "neoui.COLOR_BG_BUBBLE_OUT", "neoui.COLOR_BG_TOAST",
      "neoui.COLOR_FG_MAIN", "neoui.COLOR_FG_BRIGHT", "neoui.COLOR_FG_MUTED",
      "neoui.COLOR_SEL_BG", "neoui.COLOR_SEL_FG", "neoui.COLOR_ACCENT",
      "neoui.COLOR_ACCENT_ALT", "neoui.COLOR_HIGHLIGHT", "neoui.COLOR_BORDER",
      "neoui.COLOR_DIVIDER", "neoui.COLOR_SUCCESS", "neoui.COLOR_INFO",
      "neoui.COLOR_WARNING", "neoui.COLOR_DANGER", "neoui.COLOR_DANGER_BG",
      "neoui.FONT_SMALL", "neoui.FONT_MAIN", "neoui.FONT_ICON", "neoui.FONT_LARGE",
      "neoui.TEXT_WHITE", "neoui.TEXT_LIGHT", "neoui.TEXT_MUTED", "neoui.TEXT_YELLOW",
      "neoui.TEXT_GREEN", "neoui.TEXT_BLUE", "neoui.TEXT_ORANGE", "neoui.TEXT_RED",
      "neoui.EV_NONE", "neoui.EV_EXPOSE", "neoui.EV_KEY_PRESS", "neoui.EV_KEY_RELEASE",
      "neoui.EV_SOFTKEY_LEFT", "neoui.EV_SOFTKEY_RIGHT", "neoui.EV_SOFTKEY_CHORD",
      "neoui.EV_FIFO_CMD", "neoui.EV_THEME_RELOAD", "neoui.EV_CLOSE_REQ",
      "neoui.EV_LOCALE_RELOAD", "neoui.EV_KBD_RELOAD",
      "neoui.KEY_NONE", "neoui.KEY_UP", "neoui.KEY_DOWN", "neoui.KEY_LEFT",
      "neoui.KEY_RIGHT", "neoui.KEY_OK", "neoui.KEY_BACK", "neoui.KEY_CALL",
      "neoui.KEY_END", "neoui.KEY_SOFT_LEFT", "neoui.KEY_SOFT_RIGHT",
      "neoui.KEY_SPACE", "neoui.KEY_HASH", "neoui.KEY_STAR", "neoui.KEY_PLUS",
      "neoui.KEY_0", "neoui.KEY_1", "neoui.KEY_2", "neoui.KEY_3", "neoui.KEY_4",
      "neoui.KEY_5", "neoui.KEY_6", "neoui.KEY_7", "neoui.KEY_8", "neoui.KEY_9",
      "neoui.INPUT_ABC_TITLE", "neoui.INPUT_ABC_LOWER", "neoui.INPUT_ABC_UPPER",
      "neoui.INPUT_123", "neoui.INPUT_SYM", "neoui.INPUT_PINYIN",
      "neoui.DIR_LTR", "neoui.DIR_RTL",
      "neoui.SCALE_FIT", "neoui.SCALE_FILL",
      "neoui.SCALE_STRETCH"
    };
    for (const char* cn : kNeouiConsts) {
      addConst(cn, 58, cn, "NeoUI constant", YabCat::NeoUi);
    }

    // --- NeoNet SDK (import neonet, 51 functions + module/constants) ---
    auto addNet = [&](const char* n, const char* sig, bool zeroArg, int pr = 74,
                      const char* doc = "NeoNet SDK") {
      v.push_back(makeSym(
          n, sig, doc, YabCat::NeoNet,
          zeroArg ? YabKind::FuncZero : YabKind::FuncArgs,
          zeroArg ? YabInsertMode::ParenAfter : YabInsertMode::ParenInside,
          pr, true));
    };
    addConst("neonet", 88, "import neonet", "libcurl HTTPS & TCP/TLS/UDP socket library", YabCat::NeoNet);
    addNet("neonet_init", "neonet_init()", true, 88, "Initialize libcurl networking");
    addNet("neonet_cleanup", "neonet_cleanup()", true, 86, "Close sockets & cleanup libcurl");
    addNet("neonet_version$", "neonet_version$()", true, 70, "libcurl & TLS version string");
    addNet("neonet_strerror$", "neonet_strerror$(curl_code)", false, 68, "Describe CURLcode integer");
    addNet("neonet_set_timeout", "neonet_set_timeout(timeout_ms)", false, 72, "Overall transfer timeout (ms)");
    addNet("neonet_set_connect_timeout", "neonet_set_connect_timeout(ms)", false, 68, "Connect timeout (ms)");
    addNet("neonet_set_user_agent", "neonet_set_user_agent(ua$)", false, 68, "Override User-Agent header");
    addNet("neonet_set_follow_redirects", "neonet_set_follow_redirects(on)", false, 66, "Follow HTTP 3xx redirects");
    addNet("neonet_set_max_redirects", "neonet_set_max_redirects(n)", false, 62, "Max redirect hops");
    addNet("neonet_set_insecure", "neonet_set_insecure(insecure)", false, 62, "Skip TLS cert verification");
    addNet("neonet_set_proxy", "neonet_set_proxy(proxy_url$)", false, 62, "Set HTTP/SOCKS5 proxy URL");
    addNet("neonet_set_basic_auth", "neonet_set_basic_auth(user_pwd$)", false, 62, "HTTP Basic credentials");
    addNet("neonet_clear_headers", "neonet_clear_headers()", true, 68, "Clear persistent request headers");
    addNet("neonet_add_header", "neonet_add_header(header_line$)", false, 70, "Add persistent HTTP header");
    addNet("neonet_url_encode$", "neonet_url_encode$(text$)", false, 72, "Percent-encode string");
    addNet("neonet_url_decode$", "neonet_url_decode$(text$)", false, 72, "Percent-decode string");
    addNet("neonet_request$", "neonet_request$(method$, url$, body$, hdrs$)", false, 76, "Generic HTTP/HTTPS request");
    addNet("neonet_get$", "neonet_get$(url$)", false, 90, "HTTP/HTTPS GET request");
    addNet("neonet_get_ex$", "neonet_get_ex$(url$, headers$)", false, 78, "HTTP GET with inline headers");
    addNet("neonet_post$", "neonet_post$(url$, body$, ctype$, hdrs$)", false, 84, "HTTP/HTTPS POST request");
    addNet("neonet_put$", "neonet_put$(url$, body$, ctype$, hdrs$)", false, 70, "HTTP/HTTPS PUT request");
    addNet("neonet_patch$", "neonet_patch$(url$, body$, ctype$, hdrs$)", false, 68, "HTTP/HTTPS PATCH request");
    addNet("neonet_delete$", "neonet_delete$(url$, headers$)", false, 68, "HTTP/HTTPS DELETE request");
    addNet("neonet_head", "neonet_head(url$, headers$)", false, 72, "HTTP HEAD -> status code");
    addNet("neonet_download", "neonet_download(url$, dest$, headers$)", false, 78, "Download URL to file path");
    addNet("neonet_status", "neonet_status()", true, 86, "Last HTTP status code");
    addNet("neonet_last_code", "neonet_last_code()", true, 76, "Last CURLcode (0 = OK)");
    addNet("neonet_error$", "neonet_error$()", true, 80, "Last error string or empty");
    addNet("neonet_body$", "neonet_body$()", true, 74, "Last HTTP response body");
    addNet("neonet_body_len", "neonet_body_len()", true, 74, "Byte length of last response");
    addNet("neonet_last_len", "neonet_last_len()", true, 72, "Byte length of last socket I/O");
    addNet("neonet_response_headers$", "neonet_response_headers$()", true, 70, "Raw HTTP response headers");
    addNet("neonet_content_type$", "neonet_content_type$()", true, 68, "Last Content-Type header");
    addNet("neonet_effective_url$", "neonet_effective_url$()", true, 68, "Final URL after redirects");
    addNet("neonet_primary_ip$", "neonet_primary_ip$()", true, 68, "Connected peer IP address");
    addNet("neonet_header$", "neonet_header$(name$)", false, 72, "Lookup response header");
    addNet("neonet_connect", "neonet_connect(proto, host$, port)", false, 74, "Open TCP/TLS/UDP socket");
    addNet("neonet_tcp_connect", "neonet_tcp_connect(host$, port)", false, 78, "Connect raw TCP socket");
    addNet("neonet_tls_connect", "neonet_tls_connect(host$, port)", false, 78, "Connect raw TLS socket");
    addNet("neonet_udp_open", "neonet_udp_open(host$, port)", false, 74, "Open UDP datagram socket");
    addNet("neonet_send", "neonet_send(sock_id, data$)", false, 76, "Send string over socket");
    addNet("neonet_send_bytes", "neonet_send_bytes(sock_id, buf$, len)", false, 64, "Send foreign buffer bytes");
    addNet("neonet_recv_bytes", "neonet_recv_bytes(sock_id, buf$, max, ms)", false, 64, "Read bytes into foreign buffer");
    addNet("neonet_recv$", "neonet_recv$(sock_id, max_bytes, timeout_ms)", false, 76, "Read chunk from socket");
    addNet("neonet_recv_all$", "neonet_recv_all$(sock_id, max_b, ms)", false, 74, "Read stream until EOF/timeout");
    addNet("neonet_close", "neonet_close(sock_id)", false, 76, "Close socket handle");
    addNet("neonet_tcp_exchange$", "neonet_tcp_exchange$(host$, port, data$, ms)", false, 72, "One-shot TCP send/recv");
    addNet("neonet_tls_exchange$", "neonet_tls_exchange$(host$, port, data$, ms)", false, 72, "One-shot TLS send/recv");
    addNet("neonet_udp_exchange$", "neonet_udp_exchange$(host$, port, data$, ms)", false, 72, "One-shot UDP send/recv");
    addNet("neonet_system_dns$", "neonet_system_dns$()", true, 68, "Primary resolver from /etc/resolv.conf");
    addNet("neonet_udp_dns_a$", "neonet_udp_dns_a$(dns$, domain$, ms)", false, 70, "UDP DNS A-record query");

    static const char* const kNeonetConsts[] = {
      "neonet.PROTO_TCP", "neonet.PROTO_TLS", "neonet.PROTO_UDP",
      "neonet.CURLE_OK", "neonet.CURLE_UNSUPPORTED_PROTOCOL",
      "neonet.CURLE_FAILED_INIT", "neonet.CURLE_URL_MALFORMAT",
      "neonet.CURLE_COULDNT_RESOLVE_PROXY", "neonet.CURLE_COULDNT_RESOLVE_HOST",
      "neonet.CURLE_COULDNT_CONNECT", "neonet.CURLE_HTTP_RETURNED_ERROR",
      "neonet.CURLE_WRITE_ERROR", "neonet.CURLE_OPERATION_TIMEDOUT",
      "neonet.CURLE_SSL_CONNECT_ERROR", "neonet.CURLE_TOO_MANY_REDIRECTS",
      "neonet.CURLE_GOT_NOTHING", "neonet.CURLE_SEND_ERROR",
      "neonet.CURLE_RECV_ERROR", "neonet.CURLE_PEER_FAILED_VERIFICATION",
      "neonet.CURLE_AGAIN"
    };
    for (const char* cn : kNeonetConsts) {
      addConst(cn, 54, cn, "NeoNet constant", YabCat::NeoNet);
    }

    return v;
  }();
  return kSyms;
}

inline std::vector<const YabSymbol*> getCatalogSymbolsForCategory(YabCat cat) {
  std::vector<const YabSymbol*> out;
  for (const auto& s : getBuiltinSymbols()) {
    if (s.cat == cat) out.push_back(&s);
  }
  std::sort(out.begin(), out.end(), [](const YabSymbol* a, const YabSymbol* b) {
    if (a->basePriority != b->basePriority) {
      return a->basePriority > b->basePriority;
    }
    return a->lowerName < b->lowerName;
  });
  return out;
}

// Mask comments and strings cleanly while splitting statements on ':'.
// Preserves exact character length for token positions if needed, or extracts words.
inline void extractStatementsOnLine(
    const std::string& line,
    std::vector<std::vector<std::string>>* outStmts) {
  outStmts->clear();
  bool leading = true;
  bool inStr = false;
  std::vector<std::string> curStmt;
  std::string curWord;

  auto flushWord = [&]() {
    if (!curWord.empty()) {
      curStmt.push_back(toLowerAscii(curWord));
      curWord.clear();
    }
  };
  auto flushStmt = [&]() {
    flushWord();
    if (!curStmt.empty()) {
      outStmts->push_back(std::move(curStmt));
      curStmt.clear();
    }
  };

  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (inStr) {
      if (c == '\\' && i + 1 < line.size()) {
        ++i;
      } else if (c == '"') {
        inStr = false;
      }
      continue;
    }

    if (leading) {
      if (std::isspace(static_cast<unsigned char>(c))) continue;
      leading = false;
      if (c == '#' || c == '\'') break;  // line-start comment
    }

    if (c == '/' && i + 1 < line.size() && line[i + 1] == '/') {
      break;
    }
    if (c == '"') {
      flushWord();
      inStr = true;
      continue;
    }
    if (c == ':') {
      flushStmt();
      continue;
    }
    if (isIdentChar(c)) {
      curWord.push_back(c);
      std::string lw = toLowerAscii(curWord);
      bool nextIsIdent =
          (i + 1 < line.size() && isIdentChar(line[i + 1]));
      if (!nextIsIdent && (lw == "rem" || lw == "doc" || lw == "docu")) {
        curWord.clear();
        break;
      }
    } else {
      flushWord();
    }
  }
  flushStmt();
}

inline void advanceBlockStackForLine(const std::string& line,
                                     std::vector<YabBlockKind>* stack,
                                     bool* startsWithDedent = nullptr,
                                     int* midDedentSteps = nullptr) {
  if (startsWithDedent) *startsWithDedent = false;
  if (midDedentSteps) *midDedentSteps = 0;

  std::vector<std::vector<std::string>> stmts;
  extractStatementsOnLine(line, &stmts);
  if (stmts.empty()) return;

  for (size_t si = 0; si < stmts.size(); ++si) {
    const auto& w = stmts[si];
    if (w.empty()) continue;
    const std::string& w0 = w[0];
    bool isFirst = (si == 0);

    if (w0 == "sub" || (w0 == "export" && w.size() >= 2 && w[1] == "sub")) {
      stack->push_back(YabBlockKind::Sub);
    } else if (w0 == "for") {
      stack->push_back(YabBlockKind::For);
    } else if (w0 == "while") {
      stack->push_back(YabBlockKind::While);
    } else if (w0 == "repeat") {
      stack->push_back(YabBlockKind::Repeat);
    } else if (w0 == "do") {
      stack->push_back(YabBlockKind::Do);
    } else if (w0 == "switch") {
      stack->push_back(YabBlockKind::Switch);
    } else if (w0 == "case" || w0 == "default") {
      if (!stack->empty() && stack->back() == YabBlockKind::SwitchCase) {
        if (isFirst) {
          if (startsWithDedent) *startsWithDedent = true;
          if (midDedentSteps) *midDedentSteps += 1;
        }
        stack->pop_back();
      }
      if (!stack->empty() && stack->back() == YabBlockKind::Switch) {
        stack->push_back(YabBlockKind::SwitchCase);
      }
    } else if (w0 == "if") {
      bool hasThen = false;
      for (size_t k = 1; k < w.size(); ++k) {
        if (w[k] == "then") hasThen = true;
      }
      if (hasThen) {
        stack->push_back(YabBlockKind::If);
        for (size_t k = 1; k < w.size(); ++k) {
          if (w[k] == "fi" || w[k] == "endif" ||
              (w[k] == "end" && k + 1 < w.size() && w[k + 1] == "if")) {
            for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
              if ((*stack)[r] == YabBlockKind::If) {
                stack->erase(stack->begin() + r);
                break;
              }
            }
          }
        }
      }
    } else if (w0 == "else" || w0 == "elsif" || w0 == "elseif") {
      if (isFirst && startsWithDedent) {
        for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
          if ((*stack)[r] == YabBlockKind::If) {
            *startsWithDedent = true;
            if (midDedentSteps) *midDedentSteps += 1;
            break;
          }
        }
      }
      // Also honor single-line else/fi if terminated inline
      for (size_t k = 1; k < w.size(); ++k) {
        if (w[k] == "fi" || w[k] == "endif" ||
            (w[k] == "end" && k + 1 < w.size() && w[k + 1] == "if")) {
          for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
            if ((*stack)[r] == YabBlockKind::If) {
              stack->erase(stack->begin() + r);
              break;
            }
          }
        }
      }
    } else if (w0 == "endif" || w0 == "fi" ||
               (w0 == "end" && w.size() >= 2 && w[1] == "if")) {
      if (isFirst && startsWithDedent) *startsWithDedent = true;
      for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
        if ((*stack)[r] == YabBlockKind::If) {
          stack->erase(stack->begin() + r);
          if (isFirst && midDedentSteps) *midDedentSteps += 1;
          break;
        }
      }
    } else if (w0 == "next") {
      if (isFirst && startsWithDedent) *startsWithDedent = true;
      for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
        if ((*stack)[r] == YabBlockKind::For) {
          stack->erase(stack->begin() + r);
          if (isFirst && midDedentSteps) *midDedentSteps += 1;
          break;
        }
      }
    } else if (w0 == "wend") {
      if (isFirst && startsWithDedent) *startsWithDedent = true;
      for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
        if ((*stack)[r] == YabBlockKind::While) {
          stack->erase(stack->begin() + r);
          if (isFirst && midDedentSteps) *midDedentSteps += 1;
          break;
        }
      }
    } else if (w0 == "until") {
      if (isFirst && startsWithDedent) *startsWithDedent = true;
      for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
        if ((*stack)[r] == YabBlockKind::Repeat) {
          stack->erase(stack->begin() + r);
          if (isFirst && midDedentSteps) *midDedentSteps += 1;
          break;
        }
      }
    } else if (w0 == "loop") {
      if (isFirst && startsWithDedent) *startsWithDedent = true;
      for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
        if ((*stack)[r] == YabBlockKind::Do) {
          stack->erase(stack->begin() + r);
          if (isFirst && midDedentSteps) *midDedentSteps += 1;
          break;
        }
      }
    } else if (w0 == "end" && w.size() >= 2 && w[1] == "sub") {
      if (isFirst && startsWithDedent) *startsWithDedent = true;
      for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
        if ((*stack)[r] == YabBlockKind::Sub) {
          if (isFirst && midDedentSteps) *midDedentSteps += 1;
          stack->erase(stack->begin() + r);
          break;
        }
      }
    } else if (w0 == "end" && w.size() >= 2 && w[1] == "switch") {
      if (isFirst && startsWithDedent) *startsWithDedent = true;
      if (!stack->empty() && stack->back() == YabBlockKind::SwitchCase) {
        stack->pop_back();
        if (isFirst && midDedentSteps) *midDedentSteps += 1;
      }
      for (int r = static_cast<int>(stack->size()) - 1; r >= 0; --r) {
        if ((*stack)[r] == YabBlockKind::Switch) {
          stack->erase(stack->begin() + r);
          if (isFirst && midDedentSteps) *midDedentSteps += 1;
          break;
        }
      }
    }
  }
}

inline int computeIndentSpacesBeforeLine(const std::vector<std::string>& lines,
                                         int targetRow) {
  std::vector<YabBlockKind> stack;
  int limit = std::min(targetRow, static_cast<int>(lines.size()));
  for (int i = 0; i < limit; ++i) {
    advanceBlockStackForLine(lines[i], &stack);
  }
  return static_cast<int>(stack.size()) * 2;
}

inline int computeDedentStepsOnLine(const std::vector<std::string>& lines,
                                    int row) {
  if (row < 0 || row >= static_cast<int>(lines.size())) return 0;
  std::vector<YabBlockKind> stack;
  for (int i = 0; i < row; ++i) {
    advanceBlockStackForLine(lines[i], &stack);
  }
  bool startsDedent = false;
  int steps = 0;
  advanceBlockStackForLine(lines[row], &stack, &startsDedent, &steps);
  return startsDedent ? steps : 0;
}

inline std::vector<YabSymbol> scanUserSubs(
    const std::vector<std::string>& lines) {
  std::vector<YabSymbol> out;
  std::set<std::string> seen;
  for (const auto& ln : lines) {
    std::string tr = trimAscii(ln);
    std::string low = toLowerAscii(tr);
    size_t pos = 0;
    if (low.rfind("export ", 0) == 0) {
      pos = 7;
      while (pos < tr.size() &&
             std::isspace(static_cast<unsigned char>(tr[pos]))) {
        ++pos;
      }
    }
    if (low.compare(pos, 3, "sub") != 0) continue;
    pos += 3;
    if (pos >= tr.size() ||
        !std::isspace(static_cast<unsigned char>(tr[pos]))) {
      continue;
    }
    while (pos < tr.size() &&
           std::isspace(static_cast<unsigned char>(tr[pos]))) {
      ++pos;
    }
    size_t nameStart = pos;
    while (pos < tr.size() && isIdentChar(tr[pos])) ++pos;
    if (pos == nameStart) continue;
    std::string subName = tr.substr(nameStart, pos - nameStart);
    std::string subLow = toLowerAscii(subName);
    if (!seen.insert(subLow).second) continue;

    std::string args;
    size_t lp = tr.find('(', pos);
    size_t rp = (lp != std::string::npos) ? tr.find(')', lp + 1) : std::string::npos;
    if (lp != std::string::npos && rp != std::string::npos && rp > lp + 1) {
      args = trimAscii(tr.substr(lp + 1, rp - lp - 1));
    }
    bool zeroArgs = args.empty();
    std::string sig = subName + "(" + args + ")";
    out.push_back(makeSym(
        subName, sig, "User subroutine", YabCat::Flow, YabKind::UserSub,
        zeroArgs ? YabInsertMode::ParenAfter : YabInsertMode::ParenInside,
        84, true));
  }
  return out;
}

inline bool isCursorInStringOrComment(const std::string& line,
                                      size_t cursorCol) {
  size_t lim = std::min(cursorCol, line.size());
  bool leading = true;
  bool inStr = false;
  std::string curWord;
  for (size_t i = 0; i < lim; ++i) {
    char c = line[i];
    if (inStr) {
      if (c == '\\' && i + 1 < lim) {
        ++i;
      } else if (c == '"') {
        inStr = false;
      }
      continue;
    }
    if (leading) {
      if (std::isspace(static_cast<unsigned char>(c))) continue;
      leading = false;
      if (c == '#' || c == '\'') return true;
    }
    if (c == '/' && i + 1 < line.size() && line[i + 1] == '/') {
      return true;
    }
    if (c == '"') {
      curWord.clear();
      inStr = true;
      continue;
    }
    if (isIdentChar(c)) {
      curWord.push_back(c);
      std::string lw = toLowerAscii(curWord);
      bool nextIsIdent =
          (i + 1 < line.size() && isIdentChar(line[i + 1]));
      if (!nextIsIdent && (lw == "rem" || lw == "doc" || lw == "docu")) {
        return true;
      }
    } else {
      curWord.clear();
    }
  }
  return inStr;
}

inline YabEditContext analyzeEditContext(
    const std::vector<std::string>& lines, int cursorRow, size_t cursorCol) {
  YabEditContext ctx;
  std::vector<YabBlockKind> stack;
  int limit = std::min(cursorRow, static_cast<int>(lines.size()));
  for (int i = 0; i < limit; ++i) {
    advanceBlockStackForLine(lines[i], &stack);
  }
  if (!stack.empty()) {
    YabBlockKind top = stack.back();
    if (top == YabBlockKind::SwitchCase) {
      ctx.expectSwitchPart = true;
    }
    for (int r = static_cast<int>(stack.size()) - 1; r >= 0; --r) {
      YabBlockKind bk = stack[r];
      if (bk == YabBlockKind::If) ctx.expectElseEndif = true;
      else if (bk == YabBlockKind::For) ctx.expectNext = true;
      else if (bk == YabBlockKind::While) ctx.expectWend = true;
      else if (bk == YabBlockKind::Repeat) ctx.expectUntil = true;
      else if (bk == YabBlockKind::Do) ctx.expectLoop = true;
      else if (bk == YabBlockKind::Sub) ctx.expectEndSub = true;
      else if (bk == YabBlockKind::Switch) ctx.expectSwitchPart = true;
    }
  }

  if (cursorRow >= 0 && cursorRow < static_cast<int>(lines.size())) {
    std::string prefix = lines[cursorRow].substr(
        0, std::min(cursorCol, lines[cursorRow].size()));
    std::vector<std::vector<std::string>> stmts;
    extractStatementsOnLine(prefix, &stmts);
    if (!stmts.empty()) {
      const auto& w = stmts.back();
      if (!w.empty()) {
        if (w[0] == "import") ctx.afterImport = true;
        if (w[0] == "if") {
          bool hasThen = false;
          for (const auto& tok : w) {
            if (tok == "then") hasThen = true;
          }
          if (!hasThen) ctx.inIfNoThen = true;
        }
        if (w[0] == "for") {
          bool hasTo = false;
          bool hasStep = false;
          for (const auto& tok : w) {
            if (tok == "to") hasTo = true;
            if (tok == "step") hasStep = true;
          }
          if (!hasTo) ctx.inForNoTo = true;
          else if (!hasStep) ctx.inForNoStep = true;
        }
        if (w[0] == "open") ctx.inOpen = true;
      }
    }
    size_t ws = prefix.size();
    while (ws > 0 && isIdentOrDotChar(prefix[ws - 1])) --ws;
    if (ws < prefix.size()) ctx.currentWord = prefix.substr(ws);
  }
  return ctx;
}

inline bool isBlockCloserOrMid(const std::string& lowerName) {
  return lowerName == "else" || lowerName == "elsif" ||
         lowerName == "elseif" || lowerName == "endif" ||
         lowerName == "end if" || lowerName == "fi" ||
         lowerName == "next" || lowerName == "wend" ||
         lowerName == "until" || lowerName == "loop" ||
         lowerName == "end sub" || lowerName == "end switch" ||
         lowerName == "case" || lowerName == "default";
}

inline int scoreContextBoost(const YabSymbol& sym, const YabEditContext& ctx) {
  const std::string& l = sym.lowerName;
  int boost = 0;
  if (ctx.afterImport && (l == "neoui" || l == "neonet")) boost += 6000;
  if (ctx.inIfNoThen) {
    if (l == "then") boost += 6000;
    else if (l == "and" || l == "or" || l == "not") boost += 1800;
  }
  if (ctx.inForNoTo && l == "to") boost += 6000;
  if (ctx.inForNoStep && l == "step") boost += 3600;
  if (ctx.inOpen && (l == "reading" || l == "writing" || l == "as")) {
    boost += 4200;
  }
  if (ctx.expectElseEndif &&
      (l == "endif" || l == "fi" || l == "else" || l == "elsif")) {
    boost += 4600;
  }
  if (ctx.expectNext && l == "next") boost += 4800;
  if (ctx.expectWend && l == "wend") boost += 4800;
  if (ctx.expectUntil && l == "until") boost += 4800;
  if (ctx.expectLoop && l == "loop") boost += 4800;
  if (ctx.expectEndSub &&
      (l == "end sub" || l == "return" || l == "local")) {
    boost += 4000;
  }
  if (ctx.expectSwitchPart &&
      (l == "case" || l == "default" || l == "end switch" || l == "break")) {
    boost += 4500;
  }
  return boost;
}

inline std::vector<YabCandidate> queryYabT9(
    const std::string& digits, bool stringOnly, const YabEditContext& ctx,
    const std::vector<YabSymbol>& userSubs) {
  std::vector<YabCandidate> out;
  if (digits.empty()) return out;

  auto consider = [&](const YabSymbol& s, bool isUser) {
    if (stringOnly && s.name.find('$') == std::string::npos) return;
    int matchScore = 0;
    if (s.fullT9 == digits) {
      matchScore = 10000;
    } else if (!s.initialsT9.empty() && s.initialsT9 == digits) {
      matchScore = 8800;
    } else if (s.fullT9.rfind(digits, 0) == 0) {
      int extra = static_cast<int>(s.fullT9.size() - digits.size());
      matchScore = 7600 - std::min(extra, 16) * 18;
    } else if (digits.size() >= 2 && !s.initialsT9.empty() &&
               s.initialsT9.rfind(digits, 0) == 0) {
      int extra = static_cast<int>(s.initialsT9.size() - digits.size());
      matchScore = 5800 - std::min(extra, 10) * 20;
    } else if (digits.size() >= 2 && !s.tailInitialsT9.empty() &&
               s.tailInitialsT9 == digits) {
      matchScore = 4800;
    } else if (digits.size() >= 2 && !s.tailInitialsT9.empty() &&
               s.tailInitialsT9.rfind(digits, 0) == 0) {
      matchScore = 3600;
    } else if (digits.size() >= 3 && s.fullT9.find(digits) != std::string::npos) {
      matchScore = 1800;
    } else {
      return;
    }

    int score = matchScore + (isUser ? 850 : 0) + s.basePriority * 8 +
                scoreContextBoost(s, ctx);
    out.push_back({s, score, isUser, false});
  };

  for (const auto& s : getBuiltinSymbols()) consider(s, false);
  for (const auto& u : userSubs) consider(u, true);

  std::sort(out.begin(), out.end(),
            [](const YabCandidate& a, const YabCandidate& b) {
              if (a.score != b.score) return a.score > b.score;
              if (a.sym.name.size() != b.sym.name.size()) {
                return a.sym.name.size() < b.sym.name.size();
              }
              return a.sym.lowerName < b.sym.lowerName;
            });

  // For single-digit queries 2..9, append single-char/digit fallback entries at
  // the end so pressing Up wraps cleanly to 'i', 'x', 'a', '1'..'9', etc.
  if (digits.size() == 1 && !stringOnly &&
      digits[0] >= '2' && digits[0] <= '9') {
    char ch = 0;
    for (int idx = 0; isYabDigitsKeyFallbackChar(digits[0], idx, &ch); ++idx) {
      std::string cs(1, ch);
      YabSymbol fs = makeSym(cs, cs, "Insert single character", YabCat::Flow,
                             YabKind::FallbackChar, YabInsertMode::Bare, 1,
                             false);
      out.push_back({fs, 10 - idx, false, true});
    }
  }
  return out;
}

inline std::vector<const YabSymbol*> getIdleHintSuggestions(
    const YabEditContext& ctx, const std::vector<YabSymbol>& userSubs) {
  std::vector<std::string> wanted;
  bool allowUserSubs = false;
  if (ctx.afterImport) {
    wanted = {"neoui", "neonet"};
  } else if (ctx.inIfNoThen) {
    wanted = {"then", "and", "or", "not"};
  } else if (ctx.inForNoTo) {
    wanted = {"to", "step"};
  } else if (ctx.inForNoStep) {
    wanted = {"step"};
  } else if (ctx.inOpen) {
    wanted = {"window", "reading", "writing", "as"};
  } else if (ctx.expectSwitchPart) {
    wanted = {"case", "default", "end switch", "break"};
    allowUserSubs = true;
  } else if (ctx.expectElseEndif) {
    wanted = {"endif", "else", "elsif", "fi", "print"};
    allowUserSubs = true;
  } else if (ctx.expectNext) {
    wanted = {"next", "if", "print", "break"};
    allowUserSubs = true;
  } else if (ctx.expectWend) {
    wanted = {"wend", "if", "print", "break"};
    allowUserSubs = true;
  } else if (ctx.expectUntil) {
    wanted = {"until", "if", "print", "break"};
    allowUserSubs = true;
  } else if (ctx.expectLoop) {
    wanted = {"loop", "if", "print", "break"};
    allowUserSubs = true;
  } else if (ctx.expectEndSub) {
    wanted = {"local", "return", "end sub", "if", "print"};
    allowUserSubs = true;
  } else {
    wanted = {"print", "if", "for", "while", "sub", "import"};
    allowUserSubs = true;
  }

  std::vector<const YabSymbol*> res;
  const auto& all = getBuiltinSymbols();
  for (const auto& w : wanted) {
    for (const auto& s : all) {
      if (s.lowerName == w) {
        res.push_back(&s);
        break;
      }
    }
  }
  if (allowUserSubs) {
    for (const auto& u : userSubs) {
      res.push_back(&u);
    }
  }
  return res;
}

inline const YabSymbol* findSymbolByName(
    const std::string& name, const std::vector<YabSymbol>& userSubs) {
  std::string low = toLowerAscii(name);
  for (const auto& u : userSubs) {
    if (u.lowerName == low) return &u;
  }
  for (const auto& s : getBuiltinSymbols()) {
    if (s.lowerName == low) return &s;
  }
  return nullptr;
}

inline std::string findEnclosingCallSignature(
    const std::string& line, size_t cursorCol,
    const std::vector<YabSymbol>& userSubs) {
  if (isCursorInStringOrComment(line, cursorCol)) return "";
  size_t lim = std::min(cursorCol, line.size());
  bool inStr = false;
  std::vector<size_t> openParens;
  for (size_t i = 0; i < lim; ++i) {
    char c = line[i];
    if (inStr) {
      if (c == '\\' && i + 1 < lim) ++i;
      else if (c == '"') inStr = false;
      continue;
    }
    if (c == '"') {
      inStr = true;
    } else if (c == '(') {
      openParens.push_back(i);
    } else if (c == ')' && !openParens.empty()) {
      openParens.pop_back();
    }
  }
  for (int k = static_cast<int>(openParens.size()) - 1; k >= 0; --k) {
    size_t lp = openParens[k];
    size_t endId = lp;
    while (endId > 0 &&
           std::isspace(static_cast<unsigned char>(line[endId - 1]))) {
      --endId;
    }
    size_t startId = endId;
    while (startId > 0 && isIdentChar(line[startId - 1])) --startId;
    if (startId < endId) {
      std::string fname = line.substr(startId, endId - startId);
      const YabSymbol* sym = findSymbolByName(fname, userSubs);
      if (sym && (sym->kind == YabKind::FuncArgs ||
                  sym->kind == YabKind::FuncZero ||
                  sym->kind == YabKind::UserSub)) {
        return sym->signature;
      }
    }
  }
  return "";
}

inline YabColorRole roleForWordToken(const std::string& word,
                                     const std::string& fullUpperPrefix,
                                     bool dotQualified) {
  (void)fullUpperPrefix;
  std::string lw = toLowerAscii(word);
  if (dotQualified) {
    for (const auto& s : getBuiltinSymbols()) {
      if (s.lowerName == lw &&
          (s.cat == YabCat::NeoUi || s.cat == YabCat::NeoNet)) {
        return YabColorRole::Sdk;
      }
    }
    return YabColorRole::Default;
  }
  if (lw == "neoui" || lw == "neonet" ||
      lw.rfind("neoui_", 0) == 0 || lw.rfind("neonet_", 0) == 0) {
    for (const auto& s : getBuiltinSymbols()) {
      if (s.lowerName == lw) return YabColorRole::Sdk;
    }
  }
  for (const auto& s : getBuiltinSymbols()) {
    if (s.lowerName == lw) {
      if (s.kind == YabKind::Keyword) return YabColorRole::Keyword;
      if (s.kind == YabKind::Constant) return YabColorRole::Number;
      if (s.cat == YabCat::NeoUi || s.cat == YabCat::NeoNet) {
        return YabColorRole::Sdk;
      }
      return YabColorRole::Builtin;
    }
  }
  return YabColorRole::Default;
}

inline void tokenizeYabLine(const std::string& line,
                            std::vector<YabTokenSpan>* outSpans) {
  outSpans->clear();
  if (line.empty()) return;

  bool leading = true;
  size_t i = 0;
  size_t n = line.size();

  auto pushSpan = [&](size_t s, size_t len, YabColorRole r) {
    if (len == 0) return;
    if (!outSpans->empty() && outSpans->back().role == r &&
        outSpans->back().start + outSpans->back().len == s) {
      outSpans->back().len += len;
    } else {
      outSpans->push_back({s, len, r});
    }
  };

  while (i < n) {
    char c = line[i];
    if (std::isspace(static_cast<unsigned char>(c))) {
      size_t j = i + 1;
      while (j < n && std::isspace(static_cast<unsigned char>(line[j]))) ++j;
      pushSpan(i, j - i, YabColorRole::Default);
      i = j;
      continue;
    }

    if (leading) {
      leading = false;
      if (c == '#' || c == '\'') {
        pushSpan(i, n - i, YabColorRole::Comment);
        break;
      }
    }

    if (c == '/' && i + 1 < n && line[i + 1] == '/') {
      pushSpan(i, n - i, YabColorRole::Comment);
      break;
    }

    if (c == '"') {
      size_t j = i + 1;
      while (j < n) {
        if (line[j] == '\\' && j + 1 < n) {
          j += 2;
        } else if (line[j] == '"') {
          ++j;
          break;
        } else {
          ++j;
        }
      }
      pushSpan(i, j - i, YabColorRole::String);
      i = j;
      continue;
    }

    if (std::isdigit(static_cast<unsigned char>(c))) {
      size_t j = i;
      if (c == '0' && i + 1 < n &&
          (line[i + 1] == 'x' || line[i + 1] == 'X')) {
        j += 2;
        while (j < n && std::isxdigit(static_cast<unsigned char>(line[j]))) ++j;
      } else if (c == '0' && i + 1 < n &&
                 (line[i + 1] == 'b' || line[i + 1] == 'B')) {
        j += 2;
        while (j < n && (line[j] == '0' || line[j] == '1')) ++j;
      } else {
        while (j < n && std::isdigit(static_cast<unsigned char>(line[j]))) ++j;
        if (j < n && line[j] == '.' && j + 1 < n &&
            std::isdigit(static_cast<unsigned char>(line[j + 1]))) {
          ++j;
          while (j < n && std::isdigit(static_cast<unsigned char>(line[j]))) ++j;
        }
        if (j < n && (line[j] == 'e' || line[j] == 'E')) {
          size_t k = j + 1;
          if (k < n && (line[k] == '+' || line[k] == '-')) ++k;
          if (k < n && std::isdigit(static_cast<unsigned char>(line[k]))) {
            j = k;
            while (j < n && std::isdigit(static_cast<unsigned char>(line[j]))) {
              ++j;
            }
          }
        }
      }
      pushSpan(i, j - i, YabColorRole::Number);
      i = j;
      continue;
    }

    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
      size_t j = i;
      while (j < n && isIdentChar(line[j])) ++j;
      std::string word = line.substr(i, j - i);
      std::string lw = toLowerAscii(word);

      // Comments starting with rem / doc / docu
      if (lw == "rem" || lw == "doc" || lw == "docu") {
        pushSpan(i, n - i, YabColorRole::Comment);
        break;
      }

      // Dotted neoui.CONST / neonet.CONST highlight as Sdk
      if (j < n && line[j] == '.' && (lw == "neoui" || lw == "neonet")) {
        size_t k = j + 1;
        while (k < n && isIdentChar(line[k])) ++k;
        std::string qualified = line.substr(i, k - i);
        YabColorRole qr = roleForWordToken(qualified, "", true);
        if (qr == YabColorRole::Sdk) {
          pushSpan(i, k - i, YabColorRole::Sdk);
          i = k;
          continue;
        }
      }

      // Check two-word Yabasic keywords (end sub, end switch, end if, line input,
      // clear screen, clear window, open window, close window, open printer,
      // close printer, new curve, close curve, window origin, on goto, on gosub,
      // on interrupt)
      if (j < n && line[j] == ' ') {
        size_t s2 = j + 1;
        while (s2 < n && line[s2] == ' ') ++s2;
        size_t e2 = s2;
        while (e2 < n && isIdentChar(line[e2])) ++e2;
        if (e2 > s2) {
          std::string two = lw + " " + toLowerAscii(line.substr(s2, e2 - s2));
          if (two == "end sub" || two == "end switch" || two == "end if" ||
              two == "line input" || two == "clear screen" ||
              two == "clear window" || two == "open window" ||
              two == "close window" || two == "open printer" ||
              two == "close printer" || two == "new curve" ||
              two == "close curve" || two == "window origin" ||
              two == "on goto" || two == "on gosub" ||
              two == "on interrupt") {
            YabColorRole tr = roleForWordToken(two, "", false);
            pushSpan(i, e2 - i, tr);
            i = e2;
            continue;
          }
        }
      }

      YabColorRole wr = roleForWordToken(word, "", false);
      pushSpan(i, j - i, wr);
      i = j;
      continue;
    }

    // Stream handle #1 -> highlight '#'+digits as Builtin
    if (c == '#' && i + 1 < n &&
        std::isdigit(static_cast<unsigned char>(line[i + 1]))) {
      size_t j = i + 1;
      while (j < n && std::isdigit(static_cast<unsigned char>(line[j]))) ++j;
      pushSpan(i, j - i, YabColorRole::Builtin);
      i = j;
      continue;
    }

    pushSpan(i, 1, YabColorRole::Punct);
    ++i;
  }
}

inline YabValidationIssue validateYabBuffer(
    const std::vector<std::string>& lines) {
  struct OpenBlock {
    YabBlockKind kind;
    int line;
  };
  std::vector<OpenBlock> stack;

  auto blockLabel = [](YabBlockKind k) -> const char* {
    switch (k) {
      case YabBlockKind::If: return "if";
      case YabBlockKind::For: return "for";
      case YabBlockKind::While: return "while";
      case YabBlockKind::Repeat: return "repeat";
      case YabBlockKind::Do: return "do";
      case YabBlockKind::Sub: return "sub";
      case YabBlockKind::Switch:
      case YabBlockKind::SwitchCase: return "switch";
    }
    return "block";
  };

  for (int lnIdx = 0; lnIdx < static_cast<int>(lines.size()); ++lnIdx) {
    int lineNo = lnIdx + 1;
    const std::string& ln = lines[lnIdx];

    // Check unclosed string literal & unbalanced parentheses outside comments/strings
    bool leading = true;
    bool inStr = false;
    std::vector<int> parenStack;
    std::string curWord;

    for (size_t i = 0; i < ln.size(); ++i) {
      char c = ln[i];
      if (inStr) {
        if (c == '\\' && i + 1 < ln.size()) {
          ++i;
        } else if (c == '"') {
          inStr = false;
        }
        continue;
      }
      if (leading) {
        if (std::isspace(static_cast<unsigned char>(c))) continue;
        leading = false;
        if (c == '#' || c == '\'') break;
      }
      if (c == '/' && i + 1 < ln.size() && ln[i + 1] == '/') break;
      if (c == '"') {
        curWord.clear();
        inStr = true;
        continue;
      }
      if (isIdentChar(c)) {
        curWord.push_back(c);
        std::string lw = toLowerAscii(curWord);
        bool nextId = (i + 1 < ln.size() && isIdentChar(ln[i + 1]));
        if (!nextId && (lw == "rem" || lw == "doc" || lw == "docu")) {
          curWord.clear();
          break;
        }
      } else {
        curWord.clear();
        if (c == '(') {
          parenStack.push_back(lineNo);
        } else if (c == ')') {
          if (parenStack.empty()) {
            return {false, lineNo,
                    "Line " + std::to_string(lineNo) + ": unexpected ')'"};
          }
          parenStack.pop_back();
        }
      }
    }
    if (inStr) {
      return {false, lineNo,
              "Line " + std::to_string(lineNo) + ": unclosed string '\"'"};
    }
    if (!parenStack.empty()) {
      return {false, lineNo,
              "Line " + std::to_string(lineNo) + ": unclosed '('"};
    }

    // Validate block nesting statement by statement
    std::vector<std::vector<std::string>> stmts;
    extractStatementsOnLine(ln, &stmts);
    for (const auto& w : stmts) {
      if (w.empty()) continue;
      const std::string& w0 = w[0];
      if (w0 == "sub" || (w0 == "export" && w.size() >= 2 && w[1] == "sub")) {
        stack.push_back({YabBlockKind::Sub, lineNo});
      } else if (w0 == "for") {
        stack.push_back({YabBlockKind::For, lineNo});
      } else if (w0 == "while") {
        stack.push_back({YabBlockKind::While, lineNo});
      } else if (w0 == "repeat") {
        stack.push_back({YabBlockKind::Repeat, lineNo});
      } else if (w0 == "do") {
        stack.push_back({YabBlockKind::Do, lineNo});
      } else if (w0 == "switch") {
        stack.push_back({YabBlockKind::Switch, lineNo});
      } else if (w0 == "if") {
        bool hasThen = false;
        for (size_t k = 1; k < w.size(); ++k) {
          if (w[k] == "then") hasThen = true;
        }
        if (hasThen) {
          stack.push_back({YabBlockKind::If, lineNo});
          for (size_t k = 1; k < w.size(); ++k) {
            if (w[k] == "fi" || w[k] == "endif" ||
                (w[k] == "end" && k + 1 < w.size() && w[k + 1] == "if")) {
              if (stack.empty() || stack.back().kind != YabBlockKind::If) {
                return {false, lineNo,
                        "Line " + std::to_string(lineNo) + ": unexpected '" +
                            w[k] + "'"};
              }
              stack.pop_back();
            }
          }
        }
      } else if (w0 == "else" || w0 == "elsif" || w0 == "elseif") {
        if (stack.empty() || stack.back().kind != YabBlockKind::If) {
          return {false, lineNo,
                  "Line " + std::to_string(lineNo) + ": '" + w0 +
                      "' without matching 'if'"};
        }
        for (size_t k = 1; k < w.size(); ++k) {
          if (w[k] == "fi" || w[k] == "endif" ||
              (w[k] == "end" && k + 1 < w.size() && w[k + 1] == "if")) {
            if (stack.empty() || stack.back().kind != YabBlockKind::If) {
              return {false, lineNo,
                      "Line " + std::to_string(lineNo) + ": unexpected '" +
                          w[k] + "'"};
            }
            stack.pop_back();
          }
        }
      } else if (w0 == "endif" || w0 == "fi" ||
                 (w0 == "end" && w.size() >= 2 && w[1] == "if")) {
        if (stack.empty() || stack.back().kind != YabBlockKind::If) {
          return {false, lineNo,
                  "Line " + std::to_string(lineNo) + ": '" + w0 +
                      "' without matching 'if'"};
        }
        stack.pop_back();
      } else if (w0 == "next") {
        if (stack.empty() || stack.back().kind != YabBlockKind::For) {
          return {false, lineNo,
                  "Line " + std::to_string(lineNo) +
                      ": 'next' without matching 'for'"};
        }
        stack.pop_back();
      } else if (w0 == "wend") {
        if (stack.empty() || stack.back().kind != YabBlockKind::While) {
          return {false, lineNo,
                  "Line " + std::to_string(lineNo) +
                      ": 'wend' without matching 'while'"};
        }
        stack.pop_back();
      } else if (w0 == "until") {
        if (stack.empty() || stack.back().kind != YabBlockKind::Repeat) {
          return {false, lineNo,
                  "Line " + std::to_string(lineNo) +
                      ": 'until' without matching 'repeat'"};
        }
        stack.pop_back();
      } else if (w0 == "loop") {
        if (stack.empty() || stack.back().kind != YabBlockKind::Do) {
          return {false, lineNo,
                  "Line " + std::to_string(lineNo) +
                      ": 'loop' without matching 'do'"};
        }
        stack.pop_back();
      } else if (w0 == "end" && w.size() >= 2 && w[1] == "sub") {
        if (stack.empty() || stack.back().kind != YabBlockKind::Sub) {
          return {false, lineNo,
                  "Line " + std::to_string(lineNo) +
                      ": 'end sub' without matching 'sub'"};
        }
        stack.pop_back();
      } else if (w0 == "end" && w.size() >= 2 && w[1] == "switch") {
        if (stack.empty() || stack.back().kind != YabBlockKind::Switch) {
          return {false, lineNo,
                  "Line " + std::to_string(lineNo) +
                      ": 'end switch' without matching 'switch'"};
        }
        stack.pop_back();
      } else if (w0 == "case" || w0 == "default") {
        if (stack.empty() || stack.back().kind != YabBlockKind::Switch) {
          return {false, lineNo,
                  "Line " + std::to_string(lineNo) + ": '" + w0 +
                      "' outside 'switch'"};
        }
      }
    }
  }

  if (!stack.empty()) {
    const auto& ob = stack.back();
    return {false, ob.line,
            std::string("Line ") + std::to_string(ob.line) + ": unclosed '" +
                blockLabel(ob.kind) + "'"};
  }
  return {true, 0, "Syntax OK (" + std::to_string(lines.size()) + " lines)"};
}

inline YabRunMode classifyYabRunMode(const std::vector<std::string>& lines) {
  bool hasImportNeoui = false;
  bool hasOpenWindow = false;
  bool hasTerminalIo = false;
  std::vector<std::vector<std::string>> stmts;
  for (const auto& ln : lines) {
    extractStatementsOnLine(ln, &stmts);
    for (const auto& w : stmts) {
      if (w.empty()) continue;
      for (size_t i = 0; i < w.size(); ++i) {
        if (w[i] == "import" && i + 1 < w.size() && w[i + 1] == "neoui") {
          hasImportNeoui = true;
        } else if (w[i] == "open" && i + 1 < w.size() && w[i + 1] == "window") {
          hasOpenWindow = true;
        } else if ((w[i] == "clear" && i + 1 < w.size() &&
                    w[i + 1] == "screen") ||
                   w[i] == "inkey$" || w[i] == "input") {
          hasTerminalIo = true;
        }
      }
    }
  }
  if (hasOpenWindow) return YabRunMode::WindowPty;
  if (hasImportNeoui && !hasTerminalIo) return YabRunMode::DirectGui;
  return YabRunMode::ConsoleSt;
}

inline int parseYabErrorLine(const std::string& stderrText) {
  std::string low = toLowerAscii(stderrText);
  size_t pos = 0;
  while ((pos = low.find("line ", pos)) != std::string::npos) {
    size_t j = pos + 5;
    while (j < low.size() && low[j] == ' ') ++j;
    int num = 0;
    bool hasDigit = false;
    while (j < low.size() &&
           std::isdigit(static_cast<unsigned char>(low[j]))) {
      hasDigit = true;
      num = num * 10 + (low[j] - '0');
      ++j;
    }
    if (hasDigit && num > 0) return num;
    pos += 5;
  }
  return 0;
}

inline std::string firstMeaningfulErrorLine(const std::string& stderrText) {
  std::istringstream iss(stderrText);
  std::string line;
  std::string firstNonEmpty;
  while (std::getline(iss, line)) {
    std::string tr = trimAscii(line);
    if (tr.empty()) continue;
    if (firstNonEmpty.empty()) firstNonEmpty = tr;
    std::string low = toLowerAscii(tr);
    if (low.find("error") != std::string::npos ||
        low.find("line ") != std::string::npos) {
      return tr;
    }
  }
  return firstNonEmpty;
}

struct YabEditSnapshot {
  std::vector<std::string> lines;
  int cursorRow = 0;
  size_t cursorCol = 0;
};

class YabBuffer {
 public:
  std::vector<std::string> lines;
  int cursorRow = 0;
  size_t cursorCol = 0;
  bool modified = false;
  int errorLine = 0;
  std::string filePath;

  YabBuffer() { resetEmpty(); }

  void resetEmpty() {
    lines.clear();
    lines.push_back("");
    cursorRow = 0;
    cursorCol = 0;
    modified = false;
    errorLine = 0;
    undoStack_.clear();
  }

  void setTextContent(const std::vector<std::string>& newLines, bool markDirty) {
    lines = newLines;
    if (lines.empty()) lines.push_back("");
    cursorRow = 0;
    cursorCol = 0;
    modified = markDirty;
    errorLine = 0;
    undoStack_.clear();
  }

  bool loadFromFile(const std::string& path, std::string* errOut = nullptr) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
      if (errOut) *errOut = "Cannot open file";
      return false;
    }
    std::vector<std::string> loaded;
    std::string ln;
    while (loaded.size() < 8000 && std::getline(in, ln)) {
      if (!ln.empty() && ln.back() == '\r') ln.pop_back();
      for (char& c : ln) {
        if (c == '\0') c = ' ';
      }
      loaded.push_back(std::move(ln));
    }
    if (loaded.empty()) loaded.push_back("");
    filePath = path;
    setTextContent(loaded, false);
    return true;
  }

  bool saveToFile(const std::string& path, std::string* errOut = nullptr) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      if (errOut) *errOut = "Save failed (read-only)";
      return false;
    }
    if (!(lines.size() == 1 && lines[0].empty())) {
      for (const auto& ln : lines) {
        out.write(ln.data(), static_cast<std::streamsize>(ln.size()));
        out.put('\n');
      }
    }
    out.flush();
    if (!out.good()) {
      if (errOut) *errOut = "Write error";
      return false;
    }
    filePath = path;
    modified = false;
    return true;
  }

  void clampCursor() {
    if (lines.empty()) lines.push_back("");
    cursorRow = std::clamp(cursorRow, 0, static_cast<int>(lines.size()) - 1);
    cursorCol = clampUtf8(lines[cursorRow], cursorCol);
  }

  void moveLeft() {
    clampCursor();
    if (cursorCol > 0) {
      cursorCol = prevUtf8(lines[cursorRow], cursorCol);
    } else if (cursorRow > 0) {
      --cursorRow;
      cursorCol = lines[cursorRow].size();
    }
  }

  void moveRight() {
    clampCursor();
    if (cursorCol < lines[cursorRow].size()) {
      cursorCol = nextUtf8(lines[cursorRow], cursorCol);
    } else if (cursorRow + 1 < static_cast<int>(lines.size())) {
      ++cursorRow;
      cursorCol = 0;
    }
  }

  void moveHome() {
    clampCursor();
    cursorCol = 0;
  }

  void moveEnd() {
    clampCursor();
    cursorCol = lines[cursorRow].size();
  }

  void moveUp() {
    clampCursor();
    if (cursorRow > 0) {
      --cursorRow;
      cursorCol = clampUtf8(lines[cursorRow], cursorCol);
    }
  }

  void moveDown() {
    clampCursor();
    if (cursorRow + 1 < static_cast<int>(lines.size())) {
      ++cursorRow;
      cursorCol = clampUtf8(lines[cursorRow], cursorCol);
    }
  }

  void jumpToLine(int line1Based) {
    clampCursor();
    cursorRow = std::clamp(line1Based - 1, 0,
                           static_cast<int>(lines.size()) - 1);
    const std::string& ln = lines[cursorRow];
    size_t col = 0;
    while (col < ln.size() && ln[col] == ' ') ++col;
    cursorCol = col;
  }

  void pushUndo() {
    if (undoStack_.size() >= 40) undoStack_.erase(undoStack_.begin());
    undoStack_.push_back({lines, cursorRow, cursorCol});
  }

  bool undo() {
    if (undoStack_.empty()) return false;
    YabEditSnapshot snap = std::move(undoStack_.back());
    undoStack_.pop_back();
    lines = std::move(snap.lines);
    if (lines.empty()) lines.push_back("");
    cursorRow = snap.cursorRow;
    cursorCol = snap.cursorCol;
    clampCursor();
    modified = true;
    return true;
  }

  bool canUndo() const { return !undoStack_.empty(); }

  void maybeAutoDedentCurrentLine() {
    clampCursor();
    int dedentSteps = computeDedentStepsOnLine(lines, cursorRow);
    if (dedentSteps <= 0) return;
    std::string& ln = lines[cursorRow];
    int targetIndent =
        std::max(0, computeIndentSpacesBeforeLine(lines, cursorRow) -
                        dedentSteps * 2);
    int curLead = 0;
    while (curLead < static_cast<int>(ln.size()) && ln[curLead] == ' ') {
      ++curLead;
    }
    if (curLead > targetIndent) {
      int removeCount = curLead - targetIndent;
      ln.erase(0, static_cast<size_t>(removeCount));
      if (cursorCol >= static_cast<size_t>(removeCount)) {
        cursorCol -= static_cast<size_t>(removeCount);
      } else {
        cursorCol = 0;
      }
    }
  }

  // Try to expand a completed function name right before cursor when user
  // finishes it via '$' or Space. Returns true if expansion handled the trigger.
  bool tryExpandManualFunction(char triggerChar,
                               const std::vector<YabSymbol>& userSubs) {
    clampCursor();
    std::string& ln = lines[cursorRow];
    if (isCursorInStringOrComment(ln, cursorCol)) return false;

    // Never auto-call when declaring/jumping to a subroutine name
    std::string linePre = toLowerAscii(trimAscii(ln.substr(0, cursorCol)));
    if (linePre.rfind("sub ", 0) == 0 || linePre.rfind("export sub ", 0) == 0 ||
        linePre.rfind("goto ", 0) == 0 || linePre.rfind("gosub ", 0) == 0 ||
        linePre.rfind("label ", 0) == 0) {
      return false;
    }

    size_t startId = cursorCol;
    while (startId > 0 && isIdentChar(ln[startId - 1])) --startId;
    if (startId >= cursorCol) return false;
    if (startId > 0 && ln[startId - 1] == '.') return false;

    std::string word = ln.substr(startId, cursorCol - startId);
    const YabSymbol* sym = findSymbolByName(word, userSubs);
    if (!sym || !sym->manualAutoParen) return false;
    if (sym->kind != YabKind::FuncArgs && sym->kind != YabKind::FuncZero &&
        sym->kind != YabKind::UserSub) {
      return false;
    }
    if (cursorCol < ln.size() && ln[cursorCol] == '(') return false;

    if (triggerChar == '$') {
      if (word.empty() || word.back() != '$') return false;
    } else if (triggerChar == ' ') {
      // Only trigger on Space if word does not end with '$' (already handled)
      if (!word.empty() && word.back() == '$') return false;
    } else {
      return false;
    }

    ln.insert(cursorCol, "()");
    if (sym->insMode == YabInsertMode::ParenAfter) {
      cursorCol += 2;
    } else {
      cursorCol += 1;
    }
    modified = true;
    return true;
  }

  void insertChar(char ch, const std::vector<YabSymbol>& userSubs,
                  bool fromMultiTapCycle = false) {
    clampCursor();
    pushUndo();
    errorLine = 0;
    std::string& ln = lines[cursorRow];

    if (!fromMultiTapCycle && ch == ' ') {
      // Expand completed non-$ function on Space before inserting space,
      // or snap closing block keyword indent on Space.
      if (tryExpandManualFunction(' ', userSubs)) return;
      maybeAutoDedentCurrentLine();
      ln = lines[cursorRow];
    }

    bool inStrOrCom = isCursorInStringOrComment(ln, cursorCol);
    if (!fromMultiTapCycle && !inStrOrCom && ch == '(') {
      ln.insert(cursorCol, "()");
      cursorCol += 1;
      modified = true;
      return;
    }
    if (!fromMultiTapCycle && !inStrOrCom && ch == ')' &&
        cursorCol < ln.size() && ln[cursorCol] == ')') {
      cursorCol += 1;
      return;
    }

    ln.insert(cursorCol, 1, ch);
    cursorCol += 1;
    modified = true;

    if (!fromMultiTapCycle && ch == '$') {
      (void)tryExpandManualFunction('$', userSubs);
    }
  }

  void insertRawString(const std::string& str) {
    clampCursor();
    pushUndo();
    errorLine = 0;
    lines[cursorRow].insert(cursorCol, str);
    cursorCol += str.size();
    modified = true;
  }

  void insertNewline() {
    clampCursor();
    pushUndo();
    errorLine = 0;
    maybeAutoDedentCurrentLine();
    std::string& ln = lines[cursorRow];
    std::string tail = ln.substr(cursorCol);
    ln.erase(cursorCol);

    std::vector<YabBlockKind> stack;
    for (int i = 0; i <= cursorRow; ++i) {
      advanceBlockStackForLine(lines[i], &stack);
    }
    int indentSpaces = static_cast<int>(stack.size()) * 2;
    std::string nextLn(static_cast<size_t>(indentSpaces), ' ');
    nextLn += tail;
    lines.insert(lines.begin() + cursorRow + 1, std::move(nextLn));
    cursorRow += 1;
    cursorCol = static_cast<size_t>(indentSpaces);
    modified = true;
  }

  void backspace() {
    clampCursor();
    errorLine = 0;
    std::string& ln = lines[cursorRow];
    if (cursorCol == 0) {
      if (cursorRow == 0) return;
      pushUndo();
      size_t prevLen = lines[cursorRow - 1].size();
      lines[cursorRow - 1] += ln;
      lines.erase(lines.begin() + cursorRow);
      --cursorRow;
      cursorCol = prevLen;
      modified = true;
      return;
    }

    pushUndo();
    // Delete empty paired () together
    if (cursorCol >= 1 && cursorCol < ln.size() && ln[cursorCol - 1] == '(' &&
        ln[cursorCol] == ')') {
      ln.erase(cursorCol - 1, 2);
      cursorCol -= 1;
      modified = true;
      return;
    }

    // Smart 2-space outdent when backspacing within even-aligned leading spaces
    bool onlySpacesBefore = true;
    for (size_t i = 0; i < cursorCol; ++i) {
      if (ln[i] != ' ') {
        onlySpacesBefore = false;
        break;
      }
    }
    if (onlySpacesBefore && cursorCol >= 2 && (cursorCol % 2 == 0)) {
      ln.erase(cursorCol - 2, 2);
      cursorCol -= 2;
      modified = true;
      return;
    }

    size_t prev = prevUtf8(ln, cursorCol);
    ln.erase(prev, cursorCol - prev);
    cursorCol = prev;
    modified = true;
  }

  void replaceTrailingCharForMultiTap(char ch) {
    clampCursor();
    std::string& ln = lines[cursorRow];
    if (cursorCol > 0) {
      size_t prev = prevUtf8(ln, cursorCol);
      ln.erase(prev, cursorCol - prev);
      cursorCol = prev;
    }
    ln.insert(cursorCol, 1, ch);
    cursorCol += 1;
    modified = true;
  }

  void applyCandidate(const YabSymbol& sym) {
    clampCursor();
    pushUndo();
    errorLine = 0;
    std::string& ln = lines[cursorRow];

    bool alreadyFollowedByParen =
        (cursorCol < ln.size() && ln[cursorCol] == '(');
    std::string text = sym.insertText;
    size_t newCursorOffset = text.size();

    if (sym.insMode == YabInsertMode::ParenInside) {
      if (!alreadyFollowedByParen) {
        text += "()";
        newCursorOffset = sym.insertText.size() + 1;
      }
    } else if (sym.insMode == YabInsertMode::ParenAfter) {
      if (!alreadyFollowedByParen) {
        text += "()";
        newCursorOffset = sym.insertText.size() + 2;
      }
    } else if (sym.insMode == YabInsertMode::TrailingSpace) {
      if (cursorCol >= ln.size() || ln[cursorCol] != ' ') {
        text += " ";
        newCursorOffset = text.size();
      }
    }

    ln.insert(cursorCol, text);
    cursorCol += newCursorOffset;
    modified = true;

    if (isBlockCloserOrMid(sym.lowerName)) {
      maybeAutoDedentCurrentLine();
    }
  }

  void deleteForward() {
    clampCursor();
    errorLine = 0;
    std::string& ln = lines[cursorRow];
    if (cursorCol < ln.size()) {
      pushUndo();
      size_t nxt = nextUtf8(ln, cursorCol);
      ln.erase(cursorCol, nxt - cursorCol);
      modified = true;
    } else if (cursorRow + 1 < static_cast<int>(lines.size())) {
      pushUndo();
      ln += lines[cursorRow + 1];
      lines.erase(lines.begin() + cursorRow + 1);
      modified = true;
    }
  }

  void duplicateCurrentLine() {
    clampCursor();
    pushUndo();
    std::string copy = lines[cursorRow];
    lines.insert(lines.begin() + cursorRow + 1, std::move(copy));
    ++cursorRow;
    cursorCol = std::min(cursorCol, lines[cursorRow].size());
    modified = true;
  }

  void deleteCurrentLine() {
    clampCursor();
    pushUndo();
    if (lines.size() == 1) {
      lines[0].clear();
      cursorCol = 0;
    } else {
      lines.erase(lines.begin() + cursorRow);
      if (cursorRow >= static_cast<int>(lines.size())) {
        cursorRow = static_cast<int>(lines.size()) - 1;
      }
      cursorCol = clampUtf8(lines[cursorRow], cursorCol);
    }
    modified = true;
  }

  void indentCurrentLine() {
    clampCursor();
    pushUndo();
    lines[cursorRow].insert(0, "  ");
    cursorCol += 2;
    modified = true;
  }

  void dedentCurrentLine() {
    clampCursor();
    pushUndo();
    std::string& ln = lines[cursorRow];
    size_t rem = 0;
    while (rem < 2 && rem < ln.size() && ln[rem] == ' ') ++rem;
    if (rem > 0) {
      ln.erase(0, rem);
      cursorCol = (cursorCol >= rem) ? (cursorCol - rem) : 0;
      modified = true;
    }
  }

 private:
  std::vector<YabEditSnapshot> undoStack_;
};

inline std::vector<std::string> getYabTemplate(int templateIdx) {
  if (templateIdx == 1) {
    // NeoUI App template
    return {
      "#!/usr/bin/yabasic",
      "import neoui",
      "",
      "if neoui_init(\"myapp\", 0) = 0 then",
      "  print \"Failed to open NeoUI\"",
      "  exit 1",
      "fi",
      "",
      "count = 0",
      "sub render()",
      "  neoui_begin_frame()",
      "  neoui_draw_header(\"star\", neoui.TEXT_YELLOW, \"My App\", neoui_theme_name$())",
      "  neoui_draw_list_row(0, 44, 38, 1, \"plus\", neoui.TEXT_GREEN, \"Counter\", \"Up/Down/OK to adjust\", str$(count))",
      "  neoui_draw_softkeys(\"Toast\", \"Add\", \"Quit\")",
      "  neoui_end_frame()",
      "end sub",
      "",
      "render()",
      "running = 1",
      "while running",
      "  ev = neoui_poll_event(250)",
      "  dirty = 0",
      "  while ev <> neoui.EV_NONE and running",
      "    dirty = 1",
      "    if ev = neoui.EV_CLOSE_REQ or ev = neoui.EV_SOFTKEY_RIGHT then",
      "      running = 0",
      "    elsif ev = neoui.EV_SOFTKEY_LEFT then",
      "      neoui_show_toast(\"Count: \" + str$(count), 1200)",
      "    elsif ev = neoui.EV_KEY_PRESS then",
      "      k = neoui_event_key()",
      "      if k = neoui.KEY_OK or k = neoui.KEY_UP then count = count + 1 fi",
      "      if k = neoui.KEY_DOWN then count = count - 1 fi",
      "      if k = neoui.KEY_BACK or k = neoui.KEY_END then running = 0 fi",
      "    fi",
      "    if running then",
      "      ev = neoui_poll_event(0)",
      "    else",
      "      ev = neoui.EV_NONE",
      "    fi",
      "  wend",
      "  if dirty and running then render() fi",
      "wend",
      "neoui_shutdown()"
    };
  }
  if (templateIdx == 2) {
    // NeoNet HTTPS template
    return {
      "#!/usr/bin/yabasic",
      "import neonet",
      "",
      "r = neonet_init()",
      "url$ = \"https://example.com/\"",
      "body$ = neonet_get$(url$)",
      "print \"Status: \", neonet_status(), \" Bytes: \", neonet_body_len()",
      "if neonet_last_code() <> 0 then",
      "  print \"Error: \", neonet_error$()",
      "else",
      "  print left$(body$, 160)",
      "fi",
      "r = neonet_cleanup()"
    };
  }
  if (templateIdx == 3) {
    // Graphics X11 window template
    return {
      "#!/usr/bin/yabasic",
      "clear screen",
      "open window 224, 256",
      "cx = 112",
      "cy = 112",
      "cidx = 0",
      "running = 1",
      "while running",
      "  backcolor 16, 20, 28",
      "  clear window",
      "  if cidx = 0 then color 244, 208, 63 fi",
      "  if cidx = 1 then color 102, 217, 239 fi",
      "  if cidx = 2 then color 166, 226, 46 fi",
      "  if cidx = 3 then color 253, 151, 31 fi",
      "  for r = 16 to 64 step 16",
      "    circle cx, cy, r",
      "  next r",
      "  line cx - 8, cy to cx + 8, cy",
      "  line cx, cy - 8 to cx, cy + 8",
      "  color 230, 230, 230",
      "  text 14, 230, \"D-Pad:Move  OK:Color\"",
      "  text 14, 246, \"Back/0:Exit\"",
      "  k$ = inkey$",
      "  if k$ = \"up\" or k$ = \"2\" then cy = max(32, cy - 12) fi",
      "  if k$ = \"down\" or k$ = \"8\" then cy = min(192, cy + 12) fi",
      "  if k$ = \"left\" or k$ = \"4\" then cx = max(32, cx - 12) fi",
      "  if k$ = \"right\" or k$ = \"6\" then cx = min(192, cx + 12) fi",
      "  if k$ = \"enter\" or k$ = \"5\" or k$ = \"f1\" then cidx = mod(cidx + 1, 4) fi",
      "  if k$ = \"esc\" or k$ = \"0\" or k$ = \"q\" or k$ = \"Q\" then running = 0 fi",
      "wend",
      "close window"
    };
  }
  // 0: Minimal console template
  return {
    "#!/usr/bin/yabasic",
    "",
    "print \"Hello Bananarchy!\"",
    "for i = 1 to 5",
    "  print \"i = \", i, \" sq = \", i * i",
    "next i"
  };
}

}  // namespace bananarchy::yabide

#endif  // BANANARCHY_YAB_IDE_H
