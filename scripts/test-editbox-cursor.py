#!/usr/bin/env python3
"""Host regression tests for mid-text UTF-8 cursor movement and edit-box behavior."""

from __future__ import annotations

import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

BASE = pathlib.Path(__file__).resolve().parent.parent


def fail(msg: str) -> int:
    sys.stderr.write(f"[fail] {msg}\n")
    return 1


def check_static_source_invariants() -> None:
    # 1. Applets that previously mapped Left Arrow to Backspace must move cursor instead.
    left_move_checks = {
        "src/dwm-plugins/sms_plugin.cpp": ["TextCursor::moveLeft", "moveCursorVertically"],
        "src/dwm-plugins/contacts_plugin.cpp": ["TextCursor::moveLeft", "nameTap.moveLeftInto"],
        "src/dwm-plugins/dialer_plugin.cpp": ["TextCursor::moveLeft(number", "TextCursor::moveLeft(ussdReplyInput"],
        "src/dwm-plugins/calllog_plugin.cpp": ["TextCursor::moveLeft(addBlockInput"],
        "src/dwm-plugins/privacy_plugin.cpp": ["editTap.moveLeftInto(targetStr)"],
        "src/dwm-plugins/engmenu_plugin.cpp": ["TextCursor::moveLeft(editBuf", "TextCursor::moveLeft(hex"],
    }
    for rel, needles in left_move_checks.items():
        txt = (BASE / rel).read_text(encoding="utf-8")
        for n in needles:
            assert n in txt, f"{rel} missing expected cursor movement token: {n}"

    assert "case XK_Left:\n            case XK_KP_Left:\n              if (!searchQuery.empty()) {\n                popUtf8Char" not in (
        BASE / "src/dwm-plugins/contacts_plugin.cpp"
    ).read_text(encoding="utf-8")
    assert "if (dch == '*' || sym == XK_BackSpace || sym == XK_Delete ||\n              sym == XK_Left" not in (
        BASE / "src/dwm-plugins/engmenu_plugin.cpp"
    ).read_text(encoding="utf-8")

    # 2. Tabbed plugins must guard Left/Right tab switching when editing text.
    tab_guard_checks = {
        "src/dwm-plugins/tox_plugin.cpp": ["chatEditing", "XK_Tab", "neoui_input_handle_key_event"],
        "src/dwm-plugins/irc_plugin.cpp": ["chatEditing", "XK_Tab", "neoui_input_handle_key_event"],
        "src/dwm-plugins/quagr_plugin.cpp": ["composeEditing", "XK_Tab", "neoui_input_handle_key_event", "detailScrollLine"],
        "src/dwm-plugins/email_plugin.cpp": ["composeEditing", "XK_Tab", "neoui_input_handle_key_event"],
        "src/dwm-plugins/sip_plugin.cpp": ["dialEditing", "XK_Tab", "neoui_input_handle_key_event"],
        "src/dwm-plugins/modem_plugin.cpp": ["atTap.moveLeftInto(atInput)", "atFocusRow == 0"],
        "src/dwm-plugins/passcode_plugin.cpp": ["TextCursor::moveLeft(fields[focusIdx]", "XK_Tab"],
    }
    for rel, needles in tab_guard_checks.items():
        txt = (BASE / rel).read_text(encoding="utf-8")
        for n in needles:
            assert n in txt, f"{rel} missing expected tab/cursor guard: {n}"

    # 3. dmenu.c horizontal Left / Home / mid-tap Right symmetry.
    dmenu_txt = (BASE / "src/sxmo-dmenu/dmenu.c").read_text(encoding="utf-8")
    assert re.search(r"case XK_Home:\s+if\s*\(cursor > 0\)", dmenu_txt), "dmenu.c XK_Home must move cursor to 0 first"
    assert re.search(r"case XK_Left:\s+if\s*\(cursor > 0\)", dmenu_txt), "dmenu.c XK_Left must move cursor left when cursor > 0"
    assert "int t9_was_active = 0;" in dmenu_txt and "if (t9_was_active)" in dmenu_txt, (
        "dmenu.c must commit active T9 tap on XK_Right without skipping ahead"
    )


def run_host_cpp_suite() -> None:
    gcc = shutil.which("gcc")
    gxx = shutil.which("g++")
    pkg = shutil.which("pkg-config")
    if not gcc or not gxx or not pkg:
        raise AssertionError("gcc/g++/pkg-config required on host")

    cflags = subprocess.check_output(
        [pkg, "--cflags", "x11", "xfixes", "xft", "pangoxft", "pango", "pangoft2", "fontconfig", "freetype2", "alsa", "libjpeg", "libpng"],
        text=True,
    ).split()
    libs = subprocess.check_output(
        [pkg, "--libs", "x11", "xfixes", "xft", "pangoxft", "pango", "pangoft2", "fontconfig", "freetype2", "alsa", "libjpeg", "libpng"],
        text=True,
    ).split()

    cpp_code = r"""
#include <pango/pangoft2.h>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <string>

#include "neoui.h"
#include "plugin_i18n.h"

using namespace bananarchy;

static void test_text_cursor_utf8() {
  std::string s = "Helo";
  size_t c = s.size();
  assert(!TextCursor::moveRight(s, c));
  assert(TextCursor::moveLeft(s, c));
  assert(c == 3);
  assert(TextCursor::insertAt(s, c, "l") == 1);
  assert(s == "Hello" && c == 4);

  assert(TextCursor::moveHome(c));
  assert(!TextCursor::moveHome(c));
  assert(!TextCursor::backspaceAt(s, c));
  assert(TextCursor::insertAt(s, c, "Hi ") == 3);
  assert(s == "Hi Hello" && c == 3);

  assert(TextCursor::moveEnd(s, c));
  assert(!TextCursor::deleteAt(s, c));
  assert(TextCursor::moveLeft(s, c));
  assert(TextCursor::deleteAt(s, c));
  assert(s == "Hi Hell" && c == 7);

  // Multi-byte Cyrillic, CJK, Arabic RTL, and 4-byte emoji
  std::string u = "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82";  // "Привет"
  size_t uc = u.size();
  assert(TextCursor::moveLeft(u, uc));  // before 'т' (2 bytes)
  assert(TextCursor::moveLeft(u, uc));  // before 'е'
  assert(TextCursor::insertAt(u, uc, "\xe4\xb8\xad") == 3);  // insert '中'
  assert(u == "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2" "\xe4\xb8\xad" "\xd0\xb5\xd1\x82");
  assert(TextCursor::deleteAt(u, uc));  // forward delete 'е'
  assert(u == "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2" "\xe4\xb8\xad" "\xd1\x82");
  assert(TextCursor::backspaceAt(u, uc));  // backspace '中'
  assert(u == "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd1\x82");

  // 4-byte emoji + Arabic RTL + maxBytes clamp
  std::string mix = "a\xf0\x9f\x9a\x80" "\xd9\x85" "b";  // a + rocket + م + b
  size_t mc = clampUtf8Cursor(mix, 3);  // inside rocket -> clamps backward to byte 1
  assert(mc == 1);
  assert(TextCursor::insertAt(mix, mc, "X", mix.size() + 1) == 1);
  assert(TextCursor::insertAt(mix, mc, "YZ", mix.size() + 1) == 0);
  assert(mix == "aX\xf0\x9f\x9a\x80\xd9\x85" "b");
}

static void test_phone_multitap_midtext() {
  PhoneMultiTap tap;
  std::string buf = "ac";
  tap.reset(buf, 1);
  assert(tap.cursor == 2);
  assert(tap.moveLeftInto(buf));
  assert(tap.cursor == 1);

  // Tap '2' twice -> 'a' -> 'b' inserted between 'a' and 'c' -> "abc"
  tap.feedKeypadDigitInto(buf, 2);
  assert(buf == "aac" && tap.cursor == 2 && tap.tapActive);
  tap.feedKeypadDigitInto(buf, 2);
  assert(buf == "abc" && tap.cursor == 2 && tap.tapActive);

  // Right while tapActive commits tap without advancing cursor over 'c'
  assert(tap.moveRightInto(buf));
  assert(!tap.tapActive && tap.cursor == 2 && buf == "abc");
  // Next Right advances cursor past 'c'
  assert(tap.moveRightInto(buf));
  assert(tap.cursor == 3);

  // Move to index 1, test deleteForwardInto & Pinyin commit at mid-text cursor
  tap.moveLeftInto(buf);
  tap.moveLeftInto(buf);
  assert(tap.cursor == 1);
  assert(tap.deleteForwardInto(buf));
  assert(buf == "ac" && tap.cursor == 1);

  tap.pinyinBuf = "ni";
  tap.pinyinCands = {"\xe4\xbd\xa0"};
  tap.pinyinCandIdx = 0;
  tap.pinyinComposing = true;
  assert(tap.commitPinyinInto(buf));
  assert(buf == "a\xe4\xbd\xa0" "c" && tap.cursor == 4);

  // Home + backspace returns false without touching text
  assert(tap.moveHomeInto(buf));
  assert(tap.cursor == 0);
  assert(!tap.backspaceInto(buf));
  assert(buf == "a\xe4\xbd\xa0" "c");
}

static void test_vertical_navigation_pango() {
  PangoFontMap* fm = pango_ft2_font_map_new();
  assert(fm != nullptr);
  PangoContext* ctx = pango_font_map_create_context(fm);
  assert(ctx != nullptr);
  PangoLayout* layout = pango_layout_new(ctx);
  assert(layout != nullptr);

  PangoFontDescription* desc = pango_font_description_from_string("Sans 9");
  pango_layout_set_font_description(layout, desc);
  pango_font_description_free(desc);

  for (int width : {112, 180, 216, 240}) {
    const std::string text = "Ação, conexão e informações\n" + std::string(90, 'W');
    layoutEditableText(layout, text, width);
    assert(pango_layout_get_line_count(layout) >= 3);
    for (int i = 0; i < pango_layout_get_line_count(layout); ++i) {
      PangoRectangle logical{};
      pango_layout_line_get_pixel_extents(pango_layout_get_line_readonly(layout, i),
                                          nullptr, &logical);
      assert(logical.width <= width - 2);
    }
    for (size_t i = 0; i <= text.size(); ++i) {
      if ((text[i] & 0xc0) == 0x80) continue;
      PangoRectangle caret{};
      pango_layout_get_cursor_pos(layout, (int)i, &caret, nullptr);
      assert(caret.x >= 0 && caret.x / PANGO_SCALE + 2 <= width);
    }
  }

  std::string body =
      "First line wraps around cleanly across narrow width\n"
      "Second line sits below the first line";
  size_t cur = 0;
  assert(!moveCursorVertically(layout, body, 140, cur, -1));
  assert(cur == 0);
  assert(moveCursorVertically(layout, body, 140, cur, +1));
  assert(cur > 0);
  size_t line2Cur = cur;
  int steps = 0;
  while (moveCursorVertically(layout, body, 140, cur, +1)) {
    assert(cur > line2Cur);
    line2Cur = cur;
    ++steps;
    assert(steps < 20);
  }
  assert(steps >= 1);
  // Up from bottom line succeeds
  assert(moveCursorVertically(layout, body, 140, cur, -1));
  assert(cur < line2Cur);

  g_object_unref(layout);
  g_object_unref(ctx);
  g_object_unref(fm);
}

static void test_neoui_cursor_c_api(const char* tmpHome) {
  setenv("HOME", tmpHome, 1);
  setenv("BANANARCHY_HOME", tmpHome, 1);
  setenv("BANANARCHY_LOCALE_DIR", "/nonexistent", 1);

  std::string initTxt = "Hello\xe4\xb8\x96\xe7\x95\x8c";  // "Hello世界"
  assert(neoui_input_reset(initTxt.c_str()) == 1);
  assert(neoui_input_get_cursor() == static_cast<int>(initTxt.size()));

  assert(neoui_input_move_left() == 1);
  assert(neoui_input_move_left() == 1);
  assert(neoui_input_get_cursor() == 5);

  assert(neoui_input_insert_utf8("\xf0\x9f\x8c\x8d") == 1);  // earth emoji
  assert(std::strcmp(neoui_input_get_text(), "Hello\xf0\x9f\x8c\x8d\xe4\xb8\x96\xe7\x95\x8c") == 0);
  assert(neoui_input_get_cursor() == 9);

  assert(neoui_input_delete_forward() == 1);  // removes '世'
  assert(std::strcmp(neoui_input_get_text(), "Hello\xf0\x9f\x8c\x8d\xe7\x95\x8c") == 0);
  assert(neoui_input_backspace() == 1);       // removes emoji
  assert(std::strcmp(neoui_input_get_text(), "Hello\xe7\x95\x8c") == 0);

  // Mid-rune byte clamp
  assert(neoui_input_set_cursor(7) == 5);
  assert(neoui_input_move_home() == 1);
  assert(neoui_input_get_cursor() == 0);
  assert(neoui_input_backspace() == 0);
  assert(neoui_input_move_end() == 1);
  assert(neoui_input_get_cursor() == static_cast<int>(std::strlen("Hello\xe7\x95\x8c")));
  assert(neoui_input_delete_forward() == 0);
}

int main(int argc, char** argv) {
  assert(argc == 2);
  test_text_cursor_utf8();
  test_phone_multitap_midtext();
  test_vertical_navigation_pango();
  test_neoui_cursor_c_api(argv[1]);
  return 0;
}
"""

    with tempfile.TemporaryDirectory(prefix="bananarchy-cursor-test-") as td:
        td_path = pathlib.Path(td)
        home_dir = td_path / "home"
        home_dir.mkdir()
        i18n_obj = td_path / "neoui_i18n.o"
        src = td_path / "test_cursor.cpp"
        exe = td_path / "test_cursor"
        src.write_text(cpp_code, encoding="utf-8")

        c_res = subprocess.run(
            [gcc, "-std=c11", "-O2", "-I", str(BASE / "src/neoui"), "-c",
             str(BASE / "src/neoui/neoui_i18n.c"), "-o", str(i18n_obj)],
            capture_output=True, text=True,
        )
        assert c_res.returncode == 0, f"neoui_i18n.c compile failed:\n{c_res.stderr}"

        cpp_res = subprocess.run(
            [gxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Wno-unused-parameter",
             "-I", str(BASE / "src/neoui"), "-I", str(BASE / "src/dwm-plugins")]
            + cflags
            + [str(src), str(BASE / "src/neoui/neoui.cpp"), str(i18n_obj),
               "-o", str(exe)]
            + libs + ["-lpthread", "-ldl"],
            capture_output=True, text=True,
        )
        assert cpp_res.returncode == 0, f"test_cursor compile failed:\n{cpp_res.stderr}"

        run = subprocess.run([str(exe), str(home_dir)], capture_output=True, text=True)
        assert run.returncode == 0, f"test_cursor failed (rc={run.returncode}):\n{run.stderr}"


def main() -> int:
    try:
        check_static_source_invariants()
        run_host_cpp_suite()
    except Exception as exc:
        return fail(str(exc))
    print("[ok] Edit-box mid-text UTF-8 cursor, vertical wrap nav, NeoUI C API, and plugin/dmenu checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
