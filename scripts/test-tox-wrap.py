#!/usr/bin/env python3
"""Host regression test for Tox chat word+char wrapping, sanitization, and tab/cursor guards."""

from __future__ import annotations

import pathlib
import shutil
import subprocess
import sys
import tempfile

BASE = pathlib.Path(__file__).resolve().parent.parent
IRC_WRAP_H = BASE / "src/dwm-plugins/irc_wrap.h"
TOX_CPP = BASE / "src/dwm-plugins/tox_plugin.cpp"


def fail(msg: str) -> int:
    sys.stderr.write(f"[fail] {msg}\n")
    return 1


def main() -> int:
    if not IRC_WRAP_H.is_file():
        return fail("missing src/dwm-plugins/irc_wrap.h")
    if not TOX_CPP.is_file():
        return fail("missing src/dwm-plugins/tox_plugin.cpp")

    tox_txt = TOX_CPP.read_text(encoding="utf-8")
    for tok in (
        '#include "irc_wrap.h"',
        "wrapIrcMessageWithPango",
        "sanitizeIrcDisplayText",
        "computeChatViewport",
        "neoui_set_clip",
        "neoui_reset_clip",
        "neoui_draw_scrollbar",
        "cachedThemeGen",
        "chatEditing",
        "XK_Tab",
        "neoui_input_handle_key_event",
    ):
        if tok not in tox_txt:
            return fail(f"tox_plugin.cpp missing expected wrapping/cursor integration token: {tok}")

    gxx = shutil.which("g++")
    pkg = shutil.which("pkg-config")
    if not gxx or not pkg:
        return fail("host g++ or pkg-config missing")

    pc_cflags = subprocess.run(
        [pkg, "--cflags", "pangoft2", "pango"],
        capture_output=True, text=True,
    )
    pc_libs = subprocess.run(
        [pkg, "--libs", "pangoft2", "pango"],
        capture_output=True, text=True,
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
  PangoFontMap* fm = pango_ft2_font_map_new();
  assert(fm != nullptr);
  PangoContext* ctx = pango_font_map_create_context(fm);
  assert(ctx != nullptr);
  PangoLayout* layout = pango_layout_new(ctx);
  assert(layout != nullptr);

  PangoFontDescription* desc = pango_font_description_from_string("Sans 8");
  pango_layout_set_font_description(layout, desc);
  pango_font_description_free(desc);

  // Tox chat width = 224 px, continuation indent = 8 px (kCacheWrapW / kCacheContIndent).
  constexpr int kWrapW = 224;
  constexpr int kIndent = 8;

  std::string longEnglish =
      "14:22 Peer: This is a long encrypted Tox peer message that exceeds the single "
      "224px line budget and must wrap across multiple rows cleanly so the whole message is legible";
  auto enLines = wrapIrcMessageWithPango(layout, longEnglish, kWrapW, kIndent);
  assert(enLines.size() >= 3);
  std::string rejoined;
  for (size_t i = 0; i < enLines.size(); ++i) {
    if (i > 0) rejoined += " ";
    rejoined += enLines[i];
    int w = measureWidth(layout, enLines[i]);
    int limit = (i == 0) ? kWrapW : (kWrapW - kIndent);
    if (w > limit) {
      std::fprintf(stderr, "line %zu width %d > %d: '%s'\n", i, w, limit, enLines[i].c_str());
      return 2;
    }
  }
  assert(rejoined == longEnglish);

  // Unbroken long token/URL + UTF-8 Cyrillic + Arabic RTL + CJK wrapping without overflow.
  std::string url =
      "14:23 Me: https://tox.chat/very/long/onion/or/bootstrap/path/that/must/wrap/cleanly/on/224px";
  auto urlLines = wrapIrcMessageWithPango(layout, url, kWrapW, kIndent);
  assert(urlLines.size() >= 2);
  for (size_t i = 0; i < urlLines.size(); ++i) {
    int limit = (i == 0) ? kWrapW : (kWrapW - kIndent);
    assert(measureWidth(layout, urlLines[i]) <= limit);
  }

  std::string intl =
      "14:24 Peer: "
      "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 "
      "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xd8\xa8\xd9\x83\xd9\x85 "
      "\xe4\xbd\xa0\xe5\xa5\xbd\xe4\xb8\x96\xe7\x95\x8c "
      "multilingual Tox message wrapping verification string across rows";
  auto intlLines = wrapIrcMessageWithPango(layout, intl, kWrapW, kIndent);
  assert(intlLines.size() >= 2);
  for (size_t i = 0; i < intlLines.size(); ++i) {
    int limit = (i == 0) ? kWrapW : (kWrapW - kIndent);
    assert(measureWidth(layout, intlLines[i]) <= limit);
  }

  assert(pango_layout_get_width(layout) == -1);
  assert(pango_layout_get_indent(layout) == 0);

  // Tox chat viewport scrollback behavior.
  int scrollBack = 0;
  assert(computeChatViewport(40, 12, scrollBack) == 28 && scrollBack == 0);
  scrollBack = 100;
  assert(computeChatViewport(40, 12, scrollBack) == 0 && scrollBack == 28);

  g_object_unref(layout);
  g_object_unref(ctx);
  g_object_unref(fm);
  return 0;
}
"""

    with tempfile.TemporaryDirectory(prefix="bananarchy-tox-wrap-") as td:
        td_path = pathlib.Path(td)
        src = td_path / "test_tox_wrap.cpp"
        exe = td_path / "test_tox_wrap"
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
            return fail(f"failed to compile test_tox_wrap.cpp:\n{bld.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            return fail(f"test_tox_wrap failed (rc={run.returncode}):\n{run.stderr}")

    print("[ok] Tox chat Pango word+char wrapping (224px), UTF-8 safety, and viewport checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
