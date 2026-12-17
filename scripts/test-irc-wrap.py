#!/usr/bin/env python3
"""Host regression test for xirc chat line wrapping, sanitization, and scrollback."""

import pathlib
import shutil
import subprocess
import sys
import tempfile

BASE = pathlib.Path(__file__).resolve().parent.parent
IRC_WRAP_H = BASE / "src/dwm-plugins/irc_wrap.h"
IRC_CPP = BASE / "src/dwm-plugins/irc_plugin.cpp"


def fail(msg):
  sys.stderr.write(f"[fail] {msg}\n")
  return 1


def main():
  if not IRC_WRAP_H.is_file():
    return fail("missing src/dwm-plugins/irc_wrap.h")
  if not IRC_CPP.is_file():
    return fail("missing src/dwm-plugins/irc_plugin.cpp")

  irc_txt = IRC_CPP.read_text(encoding="utf-8")
  for tok in (
    '#include "irc_wrap.h"',
    "wrapIrcMessageWithPango",
    "formatIrcMessageText",
    "computeChatViewport",
    "neoui_set_clip",
    "neoui_reset_clip",
    "neoui_draw_scrollbar",
    "wrappedThemeGen",
  ):
    if tok not in irc_txt:
      return fail(f"irc_plugin.cpp missing expected wrapping integration token: {tok}")

  gxx = shutil.which("g++")
  pkg = shutil.which("pkg-config")
  if not gxx or not pkg:
    return fail("host g++ or pkg-config missing")

  pc_cflags = subprocess.run(
    [pkg, "--cflags", "pangoft2", "pango"],
    capture_output=True, text=True
  )
  pc_libs = subprocess.run(
    [pkg, "--libs", "pangoft2", "pango"],
    capture_output=True, text=True
  )
  if pc_cflags.returncode != 0 or pc_libs.returncode != 0:
    return fail("pkg-config pangoft2 pango failed on host")

  cpp_test = r"""
#include <pango/pangoft2.h>
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "irc_wrap.h"

using namespace bananarchy;

static int measureWidth(PangoLayout* layout, const std::string& text) {
  pango_layout_set_width(layout, -1);
  pango_layout_set_indent(layout, 0);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
  pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));
  PangoRectangle ink{}, logical{};
  pango_layout_get_pixel_extents(layout, &ink, &logical);
  return logical.width;
}

int main() {
  // 1. Control code stripping and UTF-8 sanitization.
  std::string dirty = "\x03" "04red\x03 \x03" "12,01color\x03 \x04" "ff00aa,112233hex\x04 "
                      "\x02" "bold\x02 \x1d" "ital\x1d \x1f" "under\x1f \x0f" "ok\t\n\x07";
  std::string clean = sanitizeIrcDisplayText(dirty);
  assert(clean == "red color hex bold ital under ok  ");

  std::string utf8Valid = "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 caf\xc3\xa9 \xf0\x9f\x9a\x80";
  assert(sanitizeIrcDisplayText(utf8Valid) == utf8Valid);

  std::string utf8Bad = std::string("a\xff\xfe") + "b\xc3\x28" + "c";
  assert(sanitizeIrcDisplayText(utf8Bad) == "a??b?(c");

  // 2. Message formatting.
  assert(formatIrcMessageText("12:34", "alice", "hello") == "12:34 <alice> hello");
  assert(formatIrcMessageText("12:34", "*", "alice waves") == "12:34 * alice waves");

  // 3. Real PangoFT2 word+char wrapping with hanging indent.
  PangoFontMap* fm = pango_ft2_font_map_new();
  assert(fm != nullptr);
  PangoContext* ctx = pango_font_map_create_context(fm);
  assert(ctx != nullptr);
  PangoLayout* layout = pango_layout_new(ctx);
  assert(layout != nullptr);

  PangoFontDescription* desc = pango_font_description_from_string("Sans 8");
  pango_layout_set_font_description(layout, desc);
  pango_font_description_free(desc);

  // Short line remains single line.
  auto shortLines = wrapIrcMessageWithPango(layout, "12:34 <bob> ok", 228, 8);
  assert(shortLines.size() == 1);
  assert(shortLines[0] == "12:34 <bob> ok");

  // Multi-word long message wraps cleanly without losing words.
  std::string longMsg =
      "12:34 <alice> This is a much longer IRC message that should wrap across "
      "several lines so the entire sentence can be read on a 240px screen";
  auto wrapped = wrapIrcMessageWithPango(layout, longMsg, 228, 8);
  assert(wrapped.size() >= 3);
  std::string rejoined;
  for (size_t i = 0; i < wrapped.size(); ++i) {
    if (i > 0) rejoined += " ";
    rejoined += wrapped[i];
    int w = measureWidth(layout, wrapped[i]);
    int limit = (i == 0) ? 228 : (228 - 8);
    if (w > limit) {
      std::fprintf(stderr, "line %zu width %d exceeds limit %d: '%s'\n",
                   i, w, limit, wrapped[i].c_str());
      return 2;
    }
  }
  assert(rejoined == longMsg);

  // Long unbroken URL wraps by character (PANGO_WRAP_WORD_CHAR) with all chars intact.
  std::string urlMsg =
      "12:34 <bob> https://example.com/very/long/path/with/many/segments/that/cannot/possibly/fit/on/one/228px/line";
  auto urlWrapped = wrapIrcMessageWithPango(layout, urlMsg, 228, 8);
  assert(urlWrapped.size() >= 2);
  std::string urlConcat;
  for (size_t i = 0; i < urlWrapped.size(); ++i) {
    if (i == 0 && !urlWrapped[0].empty() && urlWrapped[0].back() == ' ') {
      urlConcat += urlWrapped[0];
    } else if (i > 0 && urlConcat == "12:34 <bob>") {
      urlConcat += " " + urlWrapped[i];
    } else {
      urlConcat += urlWrapped[i];
    }
    int w = measureWidth(layout, urlWrapped[i]);
    int limit = (i == 0) ? 228 : (228 - 8);
    assert(w <= limit);
  }
  assert(urlConcat == urlMsg);

  // Verify layout state is cleanly restored after wrapIrcMessageWithPango.
  auto afterStateCheck = wrapIrcMessageWithPango(layout, longMsg, 228, 8);
  assert(afterStateCheck.size() >= 3);
  assert(pango_layout_get_width(layout) == -1);
  assert(pango_layout_get_indent(layout) == 0);

  // 4. Viewport scrolling and clamping across wrapped lines.
  int scroll = 5;
  int start = computeChatViewport(6, 10, scroll);
  assert(scroll == 0 && start == 0);

  scroll = 0;
  start = computeChatViewport(25, 10, scroll);
  assert(scroll == 0 && start == 15);

  scroll = 5;
  start = computeChatViewport(25, 10, scroll);
  assert(scroll == 5 && start == 10);

  scroll = 999;
  start = computeChatViewport(25, 10, scroll);
  assert(scroll == 15 && start == 0);

  g_object_unref(layout);
  g_object_unref(ctx);
  g_object_unref(fm);
  return 0;
}
"""

  with tempfile.TemporaryDirectory(prefix="bananarchy-irc-wrap-") as td:
    td_path = pathlib.Path(td)
    src = td_path / "test_irc_wrap.cpp"
    exe = td_path / "test_irc_wrap"
    src.write_text(cpp_test, encoding="utf-8")
    cmd = (
      [gxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
       "-I", str(IRC_WRAP_H.parent)]
      + pc_cflags.stdout.split()
      + [str(src), "-o", str(exe)]
      + pc_libs.stdout.split()
    )
    bld = subprocess.run(cmd, capture_output=True, text=True)
    if bld.returncode != 0:
      return fail(f"failed to compile test_irc_wrap.cpp:\n{bld.stderr}")
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    if run.returncode != 0:
      return fail(f"test_irc_wrap failed (rc={run.returncode}):\n{run.stderr}")

  print("[ok] xirc Pango line wrapping, mIRC/UTF-8 sanitization, and scroll viewport checks passed")
  return 0


if __name__ == "__main__":
  sys.exit(main())
