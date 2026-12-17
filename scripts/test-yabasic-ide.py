#!/usr/bin/env python3
"""Verify the offline Yabasic IDE engine (yab_ide.h), plugin ELFs, and menu/file integration."""

import html
import os
import re
import struct
import subprocess
import sys
import tempfile

BASE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def collect_expected_doc_symbols():
    htm_path = os.path.join(BASE, "rootfs/usr/share/doc/yabasic/yabasic.htm")
    expected = set()
    if os.path.exists(htm_path):
        with open(htm_path, "r", encoding="utf-8", errors="replace") as f:
            htm = f.read()
        i7 = htm.find('id="chapter_ref_words"')
        chap7 = htm[i7:]
        toc_end = chap7.find('<section class="section"')
        toc7 = chap7[:toc_end]
        raw_titles = re.findall(
            r'<span class="refentrytitle"><a href="#ref_[^"]+">(.*?)</a></span>',
            toc7,
            re.S,
        )
        for rt in raw_titles:
            t = html.unescape(re.sub(r"<[^>]+>", "", rt).strip())
            if t.startswith("logical "):
                t = t.replace("logical ", "")
            if t.startswith("print or") or "frnbf_ and" in t or t == "** or ^":
                continue
            t = t.replace("()", "").strip()
            if t == "print colour":
                t = "colour"
            if not any(c.isalpha() for c in t):
                continue
            expected.add(t.lower())

    for mod in ("neoui", "neonet"):
        yp = os.path.join(BASE, f"overlay/rootfs/home/user/Projects/{mod}.yab")
        with open(yp, "r", encoding="utf-8") as f:
            src = f.read()
        for m in re.findall(r"^\s*export\s+sub\s+([a-zA-Z0-9_$]+)", src, re.M):
            expected.add(m.lower())
    return sorted(expected)


def run_cpp_harness():
    expected = collect_expected_doc_symbols()
    cpp_src = r'''
#include <cassert>
#include <iostream>
#include <set>
#include <string>
#include <vector>
#include "src/dwm-plugins/yab_ide.h"

using namespace bananarchy::yabide;

static int findRank(const std::vector<YabCandidate>& cands, const std::string& name) {
  std::string low = toLowerAscii(name);
  for (size_t i = 0; i < cands.size(); ++i) {
    if (cands[i].sym.lowerName == low) return static_cast<int>(i);
  }
  return -1;
}

static void assertSpan(const std::vector<YabTokenSpan>& spans,
                       const std::string& line,
                       const std::string& tok,
                       YabColorRole role) {
  for (const auto& s : spans) {
    if (line.substr(s.start, s.len) == tok && s.role == role) return;
  }
  std::cerr << "Missing span '" << tok << "' with role " << static_cast<int>(role)
            << " in line: " << line << "\n";
  std::abort();
}

int main(int argc, char** argv) {
  // 1. Verify full Yabasic 2.91 + NeoUI + NeoNet builtin coverage passed in argv
  std::set<std::string> have;
  for (const auto& s : getBuiltinSymbols()) {
    have.insert(s.lowerName);
  }
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--") break;
    if (have.find(argv[i]) == have.end()) {
      std::cerr << "Missing builtin symbol: " << argv[i] << "\n";
      return 2;
    }
  }

  // 2. Validate every shipped .yab script after "--"
  int fileStart = argc;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--") {
      fileStart = i + 1;
      break;
    }
  }
  for (int i = fileStart; i < argc; ++i) {
    YabBuffer b;
    std::string err;
    assert(b.loadFromFile(argv[i], &err));
    auto res = validateYabBuffer(b.lines);
    if (!res.ok) {
      std::cerr << "Shipped file failed validation: " << argv[i]
                << " -> " << res.message << "\n";
      return 3;
    }
  }

  // 3. Verify #YAB T9 matching, segment-initials, $ filter, context boosts, fallbacks
  std::vector<YabSymbol> emptySubs;
  YabEditContext emptyCtx;

  auto cPrint = queryYabT9("77468", false, emptyCtx, emptySubs);
  assert(!cPrint.empty() && cPrint[0].sym.lowerName == "print");

  auto cIf = queryYabT9("43", false, emptyCtx, emptySubs);
  assert(!cIf.empty() && cIf[0].sym.lowerName == "if");

  auto cFor = queryYabT9("367", false, emptyCtx, emptySubs);
  assert(!cFor.empty() && cFor[0].sym.lowerName == "for");

  // Segment-initials T9: neoui_draw_header = 634, neoui_begin_frame = 623,
  // foreign_function_call = 332, clear screen = 27, end sub = 37
  assert(findRank(queryYabT9("634", false, emptyCtx, emptySubs), "neoui_draw_header") == 0);
  assert(findRank(queryYabT9("623", false, emptyCtx, emptySubs), "neoui_begin_frame") == 0);
  assert(findRank(queryYabT9("332", false, emptyCtx, emptySubs), "foreign_function_call") >= 0);
  assert(findRank(queryYabT9("27", false, emptyCtx, emptySubs), "clear screen") >= 0);
  assert(findRank(queryYabT9("37", false, emptyCtx, emptySubs), "end sub") >= 0);

  // '$' filter excludes non-string functions (len) and keeps left$
  auto cStrOnly = queryYabT9("53", true, emptyCtx, emptySubs);
  assert(findRank(cStrOnly, "left$") >= 0);
  assert(findRank(cStrOnly, "len") < 0);

  // Context boosts: import -> neoui/neonet, if no then -> then, for no to -> to, open for -> next
  YabBuffer ctxBuf;
  ctxBuf.setTextContent({"import "}, false);
  ctxBuf.cursorRow = 0;
  ctxBuf.cursorCol = 7;
  auto ctxImp = analyzeEditContext(ctxBuf.lines, ctxBuf.cursorRow, ctxBuf.cursorCol);
  assert(findRank(queryYabT9("636", false, ctxImp, emptySubs), "neoui") == 0);

  ctxBuf.setTextContent({"if x = 1 "}, false);
  ctxBuf.cursorCol = 9;
  auto ctxThen = analyzeEditContext(ctxBuf.lines, 0, 9);
  assert(findRank(queryYabT9("84", false, ctxThen, emptySubs), "then") == 0);

  ctxBuf.setTextContent({"for i = 1 "}, false);
  ctxBuf.cursorCol = 10;
  auto ctxTo = analyzeEditContext(ctxBuf.lines, 0, 10);
  assert(findRank(queryYabT9("86", false, ctxTo, emptySubs), "to") == 0);

  ctxBuf.setTextContent({"for i = 1 to 10", "  print i", "  "}, false);
  ctxBuf.cursorRow = 2;
  ctxBuf.cursorCol = 2;
  auto ctxNext = analyzeEditContext(ctxBuf.lines, 2, 2);
  assert(ctxNext.expectNext);
  assert(findRank(queryYabT9("6", false, ctxNext, emptySubs), "next") == 0);

  // 1-digit single-char fallbacks sit at tail of single-digit query
  auto c4 = queryYabT9("4", false, emptyCtx, emptySubs);
  assert(c4.size() >= 5);
  assert(c4.back().isFallback && c4.back().sym.name == "4");
  assert(findRank(c4, "i") > 0);

  // User sub extraction + callable T9 lookup
  std::vector<std::string> subSrc = {
    "sub draw_score(a, b)",
    "  print a + b",
    "end sub",
    "sub idle_tick()",
    "end sub"
  };
  auto uSubs = scanUserSubs(subSrc);
  assert(uSubs.size() == 2);
  assert(uSubs[0].name == "draw_score" && uSubs[0].insMode == YabInsertMode::ParenInside);
  assert(uSubs[1].name == "idle_tick" && uSubs[1].insMode == YabInsertMode::ParenAfter);
  assert(findRank(queryYabT9("37", false, emptyCtx, uSubs), "draw_score") >= 0);

  // 4. Verify auto-parentheses on T9 insert and manual type-in
  {
    YabBuffer b;
    const YabSymbol* sinSym = findSymbolByName("sin", emptySubs);
    const YabSymbol* leftSym = findSymbolByName("left$", emptySubs);
    const YabSymbol* bfSym = findSymbolByName("neoui_begin_frame", emptySubs);
    const YabSymbol* dateSym = findSymbolByName("date$", emptySubs);
    const YabSymbol* printSym = findSymbolByName("print", emptySubs);
    assert(sinSym && leftSym && bfSym && dateSym && printSym);

    b.applyCandidate(*sinSym);
    assert(b.lines[0] == "sin()" && b.cursorCol == 4);

    b.resetEmpty();
    b.applyCandidate(*leftSym);
    assert(b.lines[0] == "left$()" && b.cursorCol == 6);

    b.resetEmpty();
    b.applyCandidate(*bfSym);
    assert(b.lines[0] == "neoui_begin_frame()" && b.cursorCol == 19);

    b.resetEmpty();
    b.applyCandidate(*dateSym);
    assert(b.lines[0] == "date$" && b.cursorCol == 5);

    b.resetEmpty();
    b.applyCandidate(*printSym);
    assert(b.lines[0] == "print " && b.cursorCol == 6);

    // Manual '$': left$ -> left$(|), time$ -> time$, neoui_theme_name$ -> neoui_theme_name$()|
    b.resetEmpty();
    for (char ch : std::string("left$")) b.insertChar(ch, emptySubs, false);
    assert(b.lines[0] == "left$()" && b.cursorCol == 6);

    b.resetEmpty();
    for (char ch : std::string("neoui_theme_name$")) b.insertChar(ch, emptySubs, false);
    assert(b.lines[0] == "neoui_theme_name$()" && b.cursorCol == 19);

    b.resetEmpty();
    for (char ch : std::string("t$ = time$")) b.insertChar(ch, emptySubs, false);
    assert(b.lines[0] == "t$ = time$" && b.cursorCol == 10);

    // Manual Space completion: sin + Space -> sin(|), int + e stays "interval ",
    // "and " stays "and ", "sub sin " does not expand
    b.resetEmpty();
    for (char ch : std::string("x = sin ")) b.insertChar(ch, emptySubs, false);
    assert(b.lines[0] == "x = sin()" && b.cursorCol == 8);

    b.resetEmpty();
    for (char ch : std::string("interval = int")) b.insertChar(ch, emptySubs, false);
    assert(b.lines[0] == "interval = int");
    b.insertChar(' ', emptySubs, false);
    assert(b.lines[0] == "interval = int()" && b.cursorCol == 15);

    b.resetEmpty();
    for (char ch : std::string("if a and ")) b.insertChar(ch, emptySubs, false);
    assert(b.lines[0] == "if a and ");

    b.resetEmpty();
    for (char ch : std::string("sub sin ")) b.insertChar(ch, emptySubs, false);
    assert(b.lines[0] == "sub sin ");

    // Auto-pair '(' + overtype ')' + smart backspace inside ()
    b.resetEmpty();
    b.insertChar('(', emptySubs, false);
    assert(b.lines[0] == "()" && b.cursorCol == 1);
    b.insertChar('x', emptySubs, false);
    b.insertChar(')', emptySubs, false);
    assert(b.lines[0] == "(x)" && b.cursorCol == 3);

    b.resetEmpty();
    b.insertChar('(', emptySubs, false);
    b.backspace();
    assert(b.lines[0] == "" && b.cursorCol == 0);
  }

  // 5. Verify 2-space auto-indentation & auto-dedent + non-indenting single-line/open-for cases
  {
    YabBuffer b;
    b.resetEmpty();
    b.insertRawString("if x > 0 then");
    b.insertNewline();
    assert(b.lines.size() == 2 && b.lines[1] == "  " && b.cursorCol == 2);

    b.insertRawString("for i = 1 to 3");
    b.insertNewline();
    assert(b.lines[2] == "    " && b.cursorCol == 4);

    // Next dedents from 4 to 2 spaces
    const YabSymbol* nextSym = findSymbolByName("next", emptySubs);
    assert(nextSym);
    b.applyCandidate(*nextSym);
    assert(b.lines[2] == "  next" && b.cursorCol == 6);
    b.insertNewline();
    assert(b.lines[3] == "  " && b.cursorCol == 2);

    // Else / fi dedents cleanly
    const YabSymbol* elseSym = findSymbolByName("else", emptySubs);
    const YabSymbol* fiSym = findSymbolByName("fi", emptySubs);
    assert(elseSym && fiSym);
    b.applyCandidate(*elseSym);
    assert(b.lines[3] == "else" && b.cursorCol == 4);
    b.insertNewline();
    assert(b.lines[4] == "  " && b.cursorCol == 2);
    b.applyCandidate(*fiSym);
    assert(b.lines[4] == "fi");
    b.insertNewline();
    assert(b.lines[5] == "");

    // Open "file" for reading as #1 must NOT indent, short if and single-line if..then..fi must NOT indent
    b.resetEmpty();
    b.insertRawString("open \"f\" for reading as #1");
    b.insertNewline();
    assert(b.lines[1] == "");

    b.insertRawString("if (x = 1) print x");
    b.insertNewline();
    assert(b.lines[2] == "");

    b.insertRawString("if x = 0 then x = 1 fi");
    b.insertNewline();
    assert(b.lines[3] == "");

    // Smart 2-space backspace
    b.resetEmpty();
    b.insertRawString("    ");
    b.cursorCol = 4;
    b.backspace();
    assert(b.lines[0] == "  " && b.cursorCol == 2);
  }

  // 6. Verify syntax highlighting token roles
  {
    std::vector<YabTokenSpan> sp;
    std::string l1 = "# comment line";
    tokenizeYabLine(l1, &sp);
    assert(sp.size() == 1 && sp[0].role == YabColorRole::Comment);

    std::string l2 = "  if x = 0x1A or s$ = \"hi\" then print #1, neoui.TEXT_YELLOW, neoui_init() // end";
    tokenizeYabLine(l2, &sp);
    assertSpan(sp, l2, "if", YabColorRole::Keyword);
    assertSpan(sp, l2, "0x1A", YabColorRole::Number);
    assertSpan(sp, l2, "\"hi\"", YabColorRole::String);
    assertSpan(sp, l2, "then", YabColorRole::Keyword);
    assertSpan(sp, l2, "print", YabColorRole::Builtin);
    assertSpan(sp, l2, "#1", YabColorRole::Builtin);
    assertSpan(sp, l2, "neoui.TEXT_YELLOW", YabColorRole::Sdk);
    assertSpan(sp, l2, "neoui_init", YabColorRole::Sdk);
    assertSpan(sp, l2, "// end", YabColorRole::Comment);
  }

  // 7. Verify validator error reporting + Yabasic stderr line parser
  {
    auto rStr = validateYabBuffer({"print \"unclosed"});
    assert(!rStr.ok && rStr.line == 1);

    auto rIf = validateYabBuffer({"x = 1", "if x = 1 then", "  print x"});
    assert(!rIf.ok && rIf.line == 2);

    auto rFor = validateYabBuffer({"for i = 1 to 5", "  next j", "next k"});
    assert(!rFor.ok && rFor.line == 3);

    assert(parseYabErrorLine("---Error in scratch.yab, line 17: syntax error") == 17);
    assert(parseYabErrorLine("line 9 has seen no 'endif' at end of program") == 9);
  }

  // 8. Validate starter templates & classifyYabRunMode()
  {
    for (int tidx = 0; tidx <= 3; ++tidx) {
      auto tlines = getYabTemplate(tidx);
      auto tres = validateYabBuffer(tlines);
      if (!tres.ok) {
        std::cerr << "Template " << tidx << " failed validation: "
                  << tres.message << "\n";
        return 4;
      }
    }
    assert(classifyYabRunMode(getYabTemplate(0)) == YabRunMode::ConsoleSt);
    assert(classifyYabRunMode(getYabTemplate(1)) == YabRunMode::DirectGui);
    assert(classifyYabRunMode(getYabTemplate(2)) == YabRunMode::ConsoleSt);
    assert(classifyYabRunMode(getYabTemplate(3)) == YabRunMode::WindowPty);
    assert(classifyYabRunMode({"import neoui", "input_focus = 0", "neoui_init(\"a\", 0)"}) == YabRunMode::DirectGui);
    assert(classifyYabRunMode({"import neoui", "clear screen", "print \"hi\""}) == YabRunMode::ConsoleSt);
  }

  // 9. Verify interactive "Next:" idle suggestion contexts + auto-dedent + userSubs
  {
    std::vector<YabSymbol> noSubs;
    auto cImp = analyzeEditContext({"import "}, 0, 7);
    auto hImp = getIdleHintSuggestions(cImp, noSubs);
    assert(!hImp.empty() && hImp[0]->lowerName == "neoui");

    auto cIf = analyzeEditContext({"if x = 1 "}, 0, 9);
    auto hIf = getIdleHintSuggestions(cIf, noSubs);
    assert(!hIf.empty() && hIf[0]->lowerName == "then");

    auto cFor = analyzeEditContext({"for i = 1 "}, 0, 10);
    auto hFor = getIdleHintSuggestions(cFor, noSubs);
    assert(!hFor.empty() && hFor[0]->lowerName == "to");

    YabBuffer b;
    b.setTextContent({"if x = 1 then", "  "}, false);
    b.cursorRow = 1;
    b.cursorCol = 2;
    auto cBlk = analyzeEditContext(b.lines, b.cursorRow, b.cursorCol);
    auto hBlk = getIdleHintSuggestions(cBlk, noSubs);
    assert(!hBlk.empty() && hBlk[0]->lowerName == "endif");
    b.applyCandidate(*hBlk[0]);
    assert(b.lines[1] == "endif");

    auto uSubs = scanUserSubs({"sub draw_box()", "end sub"});
    auto cTop = analyzeEditContext({""}, 0, 0);
    auto hTop = getIdleHintSuggestions(cTop, uSubs);
    bool foundSub = false;
    for (const auto* s : hTop) {
      if (s->lowerName == "draw_box") foundSub = true;
    }
    assert(foundSub);
  }

  std::cout << "[ok] C++20 Yabasic IDE engine tests passed ("
            << have.size() << " builtin entries)\n";
  return 0;
}
'''

    shipped = [
        os.path.join(BASE, f"overlay/rootfs/home/user/Projects/{fn}")
        for fn in ("bulls_cows.yab", "neonet.yab", "neonet_demo.yab",
                   "neoui.yab", "neoui_demo.yab")
    ]
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "test_yab.cpp")
        exe = os.path.join(td, "test_yab")
        with open(src, "w", encoding="utf-8") as f:
            f.write(cpp_src)
        subprocess.run(
            ["g++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
             f"-I{BASE}", src, "-o", exe],
            check=True,
        )
        res = subprocess.run([exe] + expected + ["--"] + shipped,
                             check=True, text=True, capture_output=True)
        print(res.stdout.strip())


def load_ttf_cmap(ttf_path):
    with open(ttf_path, "rb") as f:
        data = f.read()
    num_tables = struct.unpack(">H", data[4:6])[0]
    cmap_off = None
    for i in range(num_tables):
        off = 12 + i * 16
        if data[off:off + 4] == b"cmap":
            cmap_off = struct.unpack(">II", data[off + 8:off + 16])[0]
            break
    if cmap_off is None:
        return set()
    num_sub = struct.unpack(">H", data[cmap_off + 2:cmap_off + 4])[0]
    cps = set()
    for i in range(num_sub):
        soff = cmap_off + 4 + i * 8
        sub_rel = struct.unpack(">I", data[soff + 4:soff + 8])[0]
        sub = cmap_off + sub_rel
        fmt = struct.unpack(">H", data[sub:sub + 2])[0]
        if fmt == 4:
            seg_count = struct.unpack(">H", data[sub + 6:sub + 8])[0] // 2
            end_off = sub + 14
            start_off = end_off + 2 * seg_count + 2
            delta_off = start_off + 2 * seg_count
            range_off = delta_off + 2 * seg_count
            for s in range(seg_count):
                ec = struct.unpack(">H", data[end_off + 2 * s:end_off + 2 * s + 2])[0]
                sc = struct.unpack(">H", data[start_off + 2 * s:start_off + 2 * s + 2])[0]
                delta = struct.unpack(">h", data[delta_off + 2 * s:delta_off + 2 * s + 2])[0]
                ro = struct.unpack(">H", data[range_off + 2 * s:range_off + 2 * s + 2])[0]
                if sc == 0xFFFF:
                    continue
                for cp in range(sc, ec + 1):
                    if ro == 0:
                        gid = (cp + delta) & 0xFFFF
                    else:
                        idx_off = range_off + 2 * s + ro + 2 * (cp - sc)
                        gid = struct.unpack(">H", data[idx_off:idx_off + 2])[0]
                        if gid != 0:
                            gid = (gid + delta) & 0xFFFF
                    if gid != 0:
                        cps.add(cp)
        elif fmt == 12:
            ngroups = struct.unpack(">I", data[sub + 12:sub + 16])[0]
            goff = sub + 16
            for g in range(ngroups):
                sc, ec, _ = struct.unpack(">III", data[goff + 12 * g:goff + 12 * g + 12])
                for cp in range(sc, ec + 1):
                    cps.add(cp)
    return cps


def check_icons_and_fonts():
    with open(os.path.join(BASE, "src/neoui/neoui.cpp"), encoding="utf-8") as f:
        neoui_src = f.read()
    m = re.search(r"static const IconPair kIcons\[\]\s*=\s*\{(.*?)\};", neoui_src, re.S)
    assert m, "could not find kIcons[] in src/neoui/neoui.cpp"

    icon_map = {}
    for key, esc in re.findall(r'\{"([^"]+)"\s*,\s*"([^"]+)"\}', m.group(1)):
        raw = bytes(int(h, 16) for h in re.findall(r"\\x([0-9a-fA-F]{2})", esc))
        assert raw, f"non-UTF8 hex literal for neoui_icon '{key}': {esc}"
        ch = raw.decode("utf-8")
        assert len(ch) == 1 and ord(ch) > 127, (
            f"neoui_icon '{key}' did not decode to a single non-ASCII glyph: {esc}"
        )
        icon_map[key.lower()] = ord(ch)

    ttf_path = os.path.join(
        BASE, "rootfs/usr/share/fonts/dejavu-sans-mono-nerd/DejaVuSansMNerdFont-Regular.ttf"
    )
    if os.path.isfile(ttf_path):
        cps = load_ttf_cmap(ttf_path)
        for key, cp in sorted(icon_map.items()):
            assert cp in cps, (
                f"neoui_icon '{key}' codepoint U+{cp:04X} missing from {ttf_path}"
            )

    with open(os.path.join(BASE, "src/dwm-plugins/yab_plugin.cpp"), encoding="utf-8") as f:
        yab_src = f.read()
    collapsed = re.sub(r'"\s+"', "", yab_src)
    mi = re.search(r'const char\*\s*mItems\s*=\s*"([^"]+)"', collapsed)
    mk = re.search(r'const char\*\s*mIcons\s*=\s*"([^"]+)"', collapsed)
    assert mi and mk, "could not parse mItems/mIcons in src/dwm-plugins/yab_plugin.cpp"
    items = [x.strip() for x in mi.group(1).split("|")]
    icons = [x.strip() for x in mk.group(1).split("|")]
    assert len(items) == len(icons) == 14, (
        f"IDE menu items/icons mismatch: {len(items)} items vs {len(icons)} icons"
    )
    for label, ic in zip(items, icons):
        assert ic.lower() in icon_map, (
            f"XYab menu item '{label}' icon '{ic}' missing from neoui_icon kIcons[]"
        )

    with open(os.path.join(BASE, "SDK.md"), encoding="utf-8") as f:
        sdk = f.read()
    sec = re.search(r"### 2\.5 Built-in Nerd Font icon names.*?\n---\n", sdk, re.S)
    assert sec, "could not find section 2.5 in SDK.md"
    for doc_icon in re.findall(r'`"([^"]+)"`', sec.group(0)):
        assert doc_icon.lower() in icon_map, (
            f"SDK.md icon '{doc_icon}' missing from neoui_icon kIcons[]"
        )


def check_artifacts_and_wiring():
    check_icons_and_fonts()
    for rel in (
        "src/dwm-plugins/yab_ide.h",
        "src/dwm-plugins/yab_plugin.cpp",
        "src/dwm-plugins/yab_x11_preload.c",
        "prebuilt/sxmo-x11/usr/lib/libyab-x11.so",
        "overlay/rootfs/usr/lib/libyab-x11.so",
        "prebuilt/sxmo-x11/usr/lib/dwm/plugins/yab.so",
        "overlay/rootfs/usr/lib/dwm/plugins/yab.so",
        "prebuilt/sxmo-x11/usr/lib/dwm/plugins/files.so",
        "overlay/rootfs/usr/lib/dwm/plugins/files.so",
        "prebuilt/sxmo-x11/usr/lib/dwm/plugins/dmenu.so",
        "overlay/rootfs/usr/lib/dwm/plugins/dmenu.so",
        "prebuilt/sxmo-x11/usr/bin/dwm-plugin",
        "overlay/rootfs/usr/bin/dwm-plugin",
    ):
        p = os.path.join(BASE, rel)
        assert os.path.isfile(p) and os.path.getsize(p) > 0, f"missing artifact: {p}"

    for rel in (
        "prebuilt/sxmo-x11/usr/bin/xyab",
        "prebuilt/sxmo-x11/usr/bin/yab",
        "overlay/rootfs/usr/bin/xyab",
        "overlay/rootfs/usr/bin/yab",
    ):
        p = os.path.join(BASE, rel)
        assert os.path.islink(p) and os.readlink(p) == "dwm-plugin", f"bad symlink: {p}"

    for elf in (
        "prebuilt/sxmo-x11/usr/lib/libyab-x11.so",
        "overlay/rootfs/usr/lib/libyab-x11.so",
        "prebuilt/sxmo-x11/usr/lib/dwm/plugins/yab.so",
        "prebuilt/sxmo-x11/usr/lib/dwm/plugins/files.so",
        "prebuilt/sxmo-x11/usr/lib/dwm/plugins/dmenu.so",
        "prebuilt/sxmo-x11/usr/bin/dwm-plugin",
    ):
        p = os.path.join(BASE, elf)
        out = subprocess.check_output(["file", p], text=True)
        assert "ELF 32-bit LSB" in out and "ARM" in out, f"unexpected ELF: {out}"

    with open(os.path.join(BASE, "src/dwm-plugins/yab_plugin.cpp"), encoding="utf-8") as f:
        ysrc = f.read()
    for needle in ("nextBarActive", "NEO_KEY_STAR"):
        assert needle in ysrc, f"missing Next-bar wiring in yab_plugin.cpp: {needle}"
    assert "kYabTapIdleStar" not in ysrc, "obsolete kYabTapIdleStar still present"

    with open(os.path.join(BASE, "src/dwm-plugins/files_plugin.cpp"), encoding="utf-8") as f:
        fsrc = f.read()
    for needle in ("openInYabasicIde", "Open in Yabasic IDE", 'sendPluginCommand("yab",'):
        assert needle in fsrc, f"missing xfiles wiring: {needle}"

    with open(os.path.join(BASE, "src/sxmo-dmenu/dmenu.c"), encoding="utf-8") as f:
        dsrc = f.read()
    for needle in ("@plugin:yab", "xyab.pid", "/tmp/dwm_plugin_yab.fifo"):
        assert needle in dsrc, f"missing dmenu wiring: {needle}"

    print("[ok] test-yabasic-ide.py: C++20 engine, ARMv7 ELFs, xfiles, and menu wiring passed")


if __name__ == "__main__":
    run_cpp_harness()
    if "--unit-only" not in sys.argv:
        check_artifacts_and_wiring()