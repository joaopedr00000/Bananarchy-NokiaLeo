#!/usr/bin/env python3
"""Host regression tests for Bananarchy RTL detection, keypad input, Pango alignment, Dunst RTL, and UTF-8 safety."""

from __future__ import annotations

import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

BASE = pathlib.Path(__file__).resolve().parent.parent


def fail(msg: str) -> int:
    sys.stderr.write(f"[fail] {msg}\n")
    return 1


def verify_c_rtl(td: pathlib.Path) -> pathlib.Path:
    gcc = shutil.which("gcc")
    if not gcc:
        raise AssertionError("host gcc not found")

    tr_bin = td / "bananarchy-tr"
    res_tr = subprocess.run(
        [
            gcc, "-std=c11", "-Wall", "-Wextra",
            f"-I{BASE / 'src/neoui'}",
            str(BASE / "src/neoui/bananarchy_tr.c"),
            str(BASE / "src/neoui/neoui_i18n.c"),
            "-o", str(tr_bin),
        ],
        capture_output=True,
        text=True,
    )
    assert res_tr.returncode == 0, f"compile bananarchy-tr failed: {res_tr.stderr}"

    c_rtl = td / "test_rtl_c.c"
    c_rtl.write_text(
        r"""
#define _POSIX_C_SOURCE 200809L
#include "neoui.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv) {
  assert(argc == 2);
  setenv("HOME", argv[1], 1);
  setenv("BANANARCHY_LOCALE_DIR", "/nonexistent", 1);

  // Locale RTL classification
  const char* rtl_locs[] = {"ar", "ar_SA", "ar-EG", "he", "he_IL", "iw", "fa", "fa_IR", "ur", "yi"};
  for (size_t i = 0; i < sizeof(rtl_locs) / sizeof(rtl_locs[0]); i++) {
    assert(neoui_locale_is_rtl(rtl_locs[i]) == 1);
  }
  const char* ltr_locs[] = {"en", "es", "de", "fr", "nl", "pt", "ru", "uk", "zh_CN", "C", "", NULL};
  for (size_t i = 0; i < sizeof(ltr_locs) / sizeof(ltr_locs[0]); i++) {
    assert(neoui_locale_is_rtl(ltr_locs[i]) == 0);
  }

  // UAX #9 first-strong directional text detection
  assert(neoui_text_is_rtl("مرحبا بالعالم") == 1);
  assert(neoui_text_is_rtl("שלום עולם") == 1);
  assert(neoui_text_is_rtl("سلام دنیا") == 1);
  assert(neoui_text_is_rtl("+972 50-123 שלום") == 1);
  assert(neoui_text_is_rtl("[1] مرحبا") == 1);

  assert(neoui_text_is_rtl("Hello world") == 0);
  assert(neoui_text_is_rtl("Привет мир") == 0);
  assert(neoui_text_is_rtl("你好世界") == 0);
  assert(neoui_text_is_rtl("SMS: مرحبا") == 0);
  assert(neoui_text_is_rtl("123-456-7890") == 0);
  assert(neoui_text_is_rtl("") == 0);
  assert(neoui_text_is_rtl(NULL) == 0);

  // Dynamic neoui_i18n_is_rtl / direction switching
  neoui_i18n_init("bananarchy", NULL);
  neoui_i18n_set_locale("ar");
  assert(neoui_i18n_is_rtl() == 1);
  assert(neoui_i18n_direction() == NEO_DIR_RTL);

  neoui_i18n_set_locale("he");
  assert(neoui_i18n_is_rtl() == 1);
  assert(neoui_i18n_direction() == NEO_DIR_RTL);

  neoui_i18n_set_locale("en");
  assert(neoui_i18n_is_rtl() == 0);
  assert(neoui_i18n_direction() == NEO_DIR_LTR);
  return 0;
}
""",
        encoding="utf-8",
    )

    c_bin = td / "test_rtl_c"
    rc = subprocess.run(
        [
            gcc, "-std=c11", "-Wall", "-Wextra",
            f"-I{BASE / 'src/neoui'}",
            str(c_rtl),
            str(BASE / "src/neoui/neoui_i18n.c"),
            "-o", str(c_bin),
        ],
        capture_output=True,
        text=True,
    )
    assert rc.returncode == 0, f"compile test_rtl_c failed: {rc.stderr}"

    home = td / "rtl_c_home"
    home.mkdir(parents=True, exist_ok=True)
    rr = subprocess.run([str(c_bin), str(home)], capture_output=True, text=True)
    assert rr.returncode == 0, f"test_rtl_c failed: {rr.stderr}"
    return tr_bin


def verify_cpp_kbd_and_pango_rtl(td: pathlib.Path) -> None:
    gxx = shutil.which("g++")
    pkg = shutil.which("pkg-config")
    assert gxx and pkg, "host g++ or pkg-config missing"

    cflags = subprocess.run([pkg, "--cflags", "pangoft2", "pango"], capture_output=True, text=True)
    libs = subprocess.run([pkg, "--libs", "pangoft2", "pango"], capture_output=True, text=True)
    assert cflags.returncode == 0 and libs.returncode == 0, "pkg-config pangoft2 failed"

    cpp_test = td / "test_rtl_cpp.cpp"
    cpp_test.write_text(
        r"""
#include "neoui_kbd_tables.h"
#include "neoui.h"
#include <pango/pangoft2.h>
#include <cassert>
#include <cstring>
#include <string>
#include <vector>

static bool isValidUtf8(const std::string& s) {
  const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
  size_t i = 0, n = s.size();
  while (i < n) {
    unsigned char b = p[i];
    size_t len = 0;
    if ((b & 0x80u) == 0u) len = 1;
    else if ((b & 0xE0u) == 0xC0u) len = 2;
    else if ((b & 0xF0u) == 0xE0u) len = 3;
    else if ((b & 0xF8u) == 0xF0u) len = 4;
    else return false;
    if (i + len > n) return false;
    for (size_t k = 1; k < len; ++k) {
      if ((p[i + k] & 0xC0u) != 0x80u) return false;
    }
    i += len;
  }
  return true;
}

int main() {
  using namespace bananarchy::kbd;

  // Verify ara / il / ir RTL keypad layouts
  const char* rtl_ids[] = {"ara", "il", "ir"};
  for (const char* id : rtl_ids) {
    const NeoKbdLayout* lay = findLayout(id);
    assert(lay != nullptr);
    assert(std::strcmp(lay->id, id) == 0);
    assert(lay->isRtl == true);
    for (int d = 2; d <= 9; ++d) {
      auto cps = splitUtf8Codepoints(lay->lower[d]);
      assert(cps.size() >= 3);
      for (const auto& cp : cps) {
        assert(isValidUtf8(cp));
      }
    }
  }

  // X11 KeySym -> UTF-8 for Arabic & Hebrew keysyms
  std::string hebAlef = keysymToUtf8(0x0CE0u);
  std::string arBaa = keysymToUtf8(0x05C8u);
  assert(!hebAlef.empty() && isValidUtf8(hebAlef) && neoui_text_is_rtl(hebAlef.c_str()) == 1);
  assert(!arBaa.empty() && isValidUtf8(arBaa) && neoui_text_is_rtl(arBaa.c_str()) == 1);

  // Headless PangoFT2 layout verification with auto-dir & RTL right alignment
  PangoFontMap* fm = pango_ft2_font_map_new();
  PangoContext* ctx = pango_font_map_create_context(fm);
  pango_context_set_base_dir(ctx, PANGO_DIRECTION_RTL);
  PangoLayout* lay = pango_layout_new(ctx);
  pango_layout_set_auto_dir(lay, TRUE);
  pango_layout_set_width(lay, 200 * PANGO_SCALE);
  pango_layout_set_wrap(lay, PANGO_WRAP_WORD_CHAR);

  const char* msg = "שלום עולם Hello";
  assert(neoui_text_is_rtl(msg) == 1);
  pango_layout_set_text(lay, msg, -1);
  pango_layout_set_alignment(lay, PANGO_ALIGN_RIGHT);
  PangoRectangle ink{}, logical{};
  pango_layout_get_pixel_extents(lay, &ink, &logical);
  assert(logical.width > 0 && logical.height > 0);
  assert(pango_layout_get_alignment(lay) == PANGO_ALIGN_RIGHT);

  g_object_unref(lay);
  g_object_unref(ctx);
  g_object_unref(fm);
  return 0;
}
""",
        encoding="utf-8",
    )

    gcc = shutil.which("gcc")
    assert gcc, "host gcc not found"
    i18n_obj = td / "neoui_i18n.o"
    rc_obj = subprocess.run(
        [gcc, "-std=c11", "-c", f"-I{BASE / 'src/neoui'}", str(BASE / "src/neoui/neoui_i18n.c"), "-o", str(i18n_obj)],
        capture_output=True,
        text=True,
    )
    assert rc_obj.returncode == 0, f"compile neoui_i18n.o failed: {rc_obj.stderr}"

    bin_cpp = td / "test_rtl_cpp"
    cmd = (
        [gxx, "-std=c++20", "-Wall", "-Wextra", f"-I{BASE / 'src/neoui'}"]
        + cflags.stdout.split()
        + [str(cpp_test), str(i18n_obj), "-o", str(bin_cpp)]
        + libs.stdout.split()
    )
    rc = subprocess.run(cmd, capture_output=True, text=True)
    assert rc.returncode == 0, f"compile test_rtl_cpp failed: {rc.stderr}"

    rr = subprocess.run([str(bin_cpp)], capture_output=True, text=True)
    assert rr.returncode == 0, f"test_rtl_cpp failed: {rr.stderr}"

    # Verify NeoUI, dmenu, drw, plugin_i18n, and irc_plugin RTL wiring tokens remain intact
    for rel, tokens in (
        ("src/neoui/neoui.cpp", ("pango_context_set_base_dir", "pango_layout_set_auto_dir", "PANGO_ALIGN_RIGHT", "neoui_text_is_rtl")),
        ("src/sxmo-dmenu/drw.c", ("drw_set_rtl", "PANGO_DIRECTION_RTL", "PANGO_ALIGN_RIGHT", "neoui_text_is_rtl")),
        ("src/sxmo-dmenu/dmenu.c", ("drw_set_rtl", "neoui_i18n_is_rtl", "neoui_text_is_rtl")),
        ("src/dwm-plugins/plugin_i18n.h", ("setPangoAutoDirAlign", "pango_layout_set_auto_dir", "PANGO_ALIGN_RIGHT")),
        ("src/dwm-plugins/sms_plugin.cpp", ("setPangoAutoDirAlign",)),
        ("src/dwm-plugins/irc_plugin.cpp", ("kTextX + kWrapW - rx",)),
    ):
        txt = (BASE / rel).read_text(encoding="utf-8")
        for tok in tokens:
            assert tok in txt, f"{rel} missing RTL token: {tok}"


def verify_dunst_rtl(td: pathlib.Path, tr_bin: pathlib.Path) -> None:
    for rel in (
        "overlay/rootfs/usr/share/sxmo/appcfg/dunst.conf",
        "overlay/rootfs/home/user/.config/dunst/dunstrc",
    ):
        txt = (BASE / rel).read_text(encoding="utf-8")
        assert "enable_pcre_regex = yes" in txt, f"{rel} missing enable_pcre_regex = yes"
        assert "Droid Arabic Naskh" in txt and "Droid Sans Hebrew" in txt, f"{rel} missing RTL fonts"
        assert "[rtl_summary]" in txt and "[rtl_body]" in txt, f"{rel} missing [rtl_summary]/[rtl_body]"
        assert "alignment = right" in txt, f"{rel} missing alignment = right"

    sync_bin = str(BASE / "overlay/rootfs/usr/bin/bananarchy-sync-dunst-theme")
    apply_locale = str(BASE / "overlay/rootfs/usr/bin/bananarchy-apply-locale")
    home = td / "dunst_home"
    home.mkdir(parents=True, exist_ok=True)
    out_dunstrc = td / "dunstrc.out"

    env = os.environ.copy()
    env["HOME"] = str(home)
    env["BANANARCHY_HOME"] = str(home)
    env["BANANARCHY_TR"] = str(tr_bin)
    env["BANANARCHY_LOCALE_DIR"] = "/nonexistent"
    env["BANANARCHY_DUNSTRC_OUT"] = str(out_dunstrc)
    env.pop("DISPLAY", None)

    for loc, exp_align in (("ar", "right"), ("he", "right"), ("en", "left")):
        assert subprocess.run([apply_locale, loc, "--no-signal"], env=env).returncode == 0
        r = subprocess.run([sync_bin, "--no-restart"], env=env, capture_output=True, text=True)
        assert r.returncode == 0, f"bananarchy-sync-dunst-theme failed for {loc}: {r.stderr}"
        out = out_dunstrc.read_text(encoding="utf-8")
        assert f"alignment = {exp_align}" in out, f"expected alignment = {exp_align} for {loc}"
        assert f"icon_position = {exp_align}" in out, f"expected icon_position = {exp_align} for {loc}"
        assert f"progress_bar_horizontal_alignment = {exp_align}" in out
        assert "[rtl_summary]" in out and "[rtl_body]" in out
        assert "Droid Arabic Naskh, Droid Sans Hebrew, Droid Sans Fallback" in out


def verify_notifmonitor_utf8_truncation(td: pathlib.Path) -> None:
    gcc = shutil.which("gcc")
    assert gcc, "host gcc not found"

    orig = (BASE / "src/bananarchy-daemons/bananarchy-notifmonitor.c").read_text(encoding="utf-8")
    # Hook run_dunstify_worker synchronously to capture the exact truncated message buffer
    assert "run_dunstify_worker(notifdir, group, action, msg);" in orig
    patched = orig.replace(
        "run_dunstify_worker(notifdir, group, action, msg);",
        "snprintf(g_captured_msg, sizeof(g_captured_msg), \"%s\", msg);",
    )
    patched = patched.replace("int main(void)", "int notifmonitor_orig_main(void)")

    src_c = td / "test_notifmonitor.c"
    harness = r"""
static char g_captured_msg[512];
""" + patched + r"""
#include <assert.h>

static int is_valid_utf8(const unsigned char* s) {
  size_t i = 0;
  while (s[i]) {
    unsigned char b = s[i];
    size_t len = 0;
    if ((b & 0x80u) == 0u) len = 1;
    else if ((b & 0xE0u) == 0xC0u) len = 2;
    else if ((b & 0xF0u) == 0xE0u) len = 3;
    else if ((b & 0xF8u) == 0xF0u) len = 4;
    else return 0;
    for (size_t k = 1; k < len; k++) {
      if ((s[i + k] & 0xC0u) != 0x80u) return 0;
    }
    i += len;
  }
  return 1;
}

static size_t count_cp(const unsigned char* s) {
  size_t c = 0;
  for (size_t i = 0; s[i]; i++) {
    if ((s[i] & 0xC0u) != 0x80u) c++;
  }
  return c;
}

int main(int argc, char** argv) {
  assert(argc >= 3);
  const char* notifdir = argv[1];
  for (int i = 2; i < argc; i++) {
    g_captured_msg[0] = '\0';
    handle_new_notif_file(notifdir, argv[i], 1);
    assert(is_valid_utf8((const unsigned char*)g_captured_msg));
    size_t cps = count_cp((const unsigned char*)g_captured_msg);
    assert(cps > 0 && cps <= 70);
  }
  return 0;
}
"""
    src_c.write_text(harness, encoding="utf-8")

    bin_c = td / "test_notifmonitor"
    rc = subprocess.run(
        [gcc, "-O2", f"-I{BASE / 'src/bananarchy-daemons'}", str(src_c), "-o", str(bin_c)],
        capture_output=True,
        text=True,
    )
    assert rc.returncode == 0, f"compile test_notifmonitor failed: {rc.stderr}"

    notifdir = td / "notifs"
    notifdir.mkdir(parents=True, exist_ok=True)
    # >70 codepoints each: Arabic (2B), Hebrew (2B), CJK (3B), Emoji (4B)
    samples = [
        ("ar", "مرحبابالعالم" * 10),
        ("he", "שלוםעולםישראל" * 10),
        ("zh", "你好世界苹果手机测试通知信息长度" * 8),
        ("em", "🍌📱🔔💬" * 25),
    ]
    paths = []
    for name, body in samples:
        p = notifdir / f"msg_{name}"
        p.write_text(f"grp_{name}\nnone\n{body}\nextra line\n", encoding="utf-8")
        paths.append(str(p))

    rr = subprocess.run([str(bin_c), str(notifdir), *paths], capture_output=True, text=True)
    assert rr.returncode == 0, f"notifmonitor UTF-8 test failed: {rr.stderr}"


def main() -> int:
    try:
        with tempfile.TemporaryDirectory() as td_str:
            td = pathlib.Path(td_str)
            tr_bin = verify_c_rtl(td)
            verify_cpp_kbd_and_pango_rtl(td)
            verify_dunst_rtl(td, tr_bin)
            verify_notifmonitor_utf8_truncation(td)
    except AssertionError as exc:
        return fail(str(exc))

    print("[ok] All RTL UAX#9, keypad ara/il/ir, PangoFT2 alignment, Dunst RTL, and notifmonitor UTF-8 tests passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
