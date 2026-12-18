#!/usr/bin/env python3
"""Host regression tests for Bananarchy 8-language i18n, PO/MO catalogs, libneoui, and shell CLI."""

from __future__ import annotations

import hashlib
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

BASE = pathlib.Path(__file__).resolve().parent.parent
LANGS = ["es", "de", "fr", "nl", "pt", "ru", "uk", "zh_CN"]
EXPECTED_NPLURALS = {
    "es": 2,
    "de": 2,
    "fr": 2,
    "nl": 2,
    "pt": 2,
    "ru": 3,
    "uk": 3,
    "zh_CN": 1,
}

C_FMT_RE = re.compile(
    r"%(?:([1-9]\d*)\$)?[-+ #0']*(?:\*|\d+)?(?:\.(?:\*|\d+))?(hh|h|ll|l|j|z|t|L)?([diuoxXfFeEgGaAcspn])"
)


def fail(msg: str) -> int:
    sys.stderr.write(f"[fail] {msg}\n")
    return 1


def unquote_po(s: str) -> str:
    assert s.startswith('"') and s.endswith('"'), f"Invalid PO string: {s!r}"
    inner = s[1:-1]
    out: list[str] = []
    i = 0
    while i < len(inner):
        if inner[i] == "\\" and i + 1 < len(inner):
            nxt = inner[i + 1]
            if nxt == "n":
                out.append("\n")
            elif nxt == "t":
                out.append("\t")
            elif nxt == "r":
                out.append("\r")
            elif nxt == "\\":
                out.append("\\")
            elif nxt == '"':
                out.append('"')
            else:
                out.append("\\" + nxt)
            i += 2
        else:
            out.append(inner[i])
            i += 1
    return "".join(out)


def parse_po(text: str) -> list[dict]:
    entries = []
    for raw_block in re.split(r"\n{2,}", text.strip()):
        flags: list[str] = []
        msgctxt = None
        msgid = None
        msgid_plural = None
        msgstrs: dict[int, str] = {}
        cur_field = None
        cur_idx = None
        for ln in raw_block.splitlines():
            st = ln.strip()
            if not st:
                continue
            if st.startswith("#,"):
                flags.extend([f.strip() for f in st[2:].split(",") if f.strip()])
            elif st.startswith("#"):
                continue
            elif st.startswith("msgctxt "):
                cur_field = "msgctxt"
                msgctxt = unquote_po(st[len("msgctxt "):].strip())
            elif st.startswith("msgid "):
                cur_field = "msgid"
                msgid = unquote_po(st[len("msgid "):].strip())
            elif st.startswith("msgid_plural "):
                cur_field = "msgid_plural"
                msgid_plural = unquote_po(st[len("msgid_plural "):].strip())
            elif re.match(r"^msgstr\[(\d+)\]\s+", st):
                m = re.match(r"^msgstr\[(\d+)\]\s+(.*)$", st)
                assert m is not None
                cur_field = "msgstr_n"
                cur_idx = int(m.group(1))
                msgstrs[cur_idx] = unquote_po(m.group(2).strip())
            elif st.startswith("msgstr "):
                cur_field = "msgstr"
                cur_idx = 0
                msgstrs[0] = unquote_po(st[len("msgstr "):].strip())
            elif st.startswith('"'):
                chunk = unquote_po(st)
                if cur_field == "msgctxt":
                    msgctxt = (msgctxt or "") + chunk
                elif cur_field == "msgid":
                    msgid = (msgid or "") + chunk
                elif cur_field == "msgid_plural":
                    msgid_plural = (msgid_plural or "") + chunk
                elif cur_field in ("msgstr", "msgstr_n") and cur_idx is not None:
                    msgstrs[cur_idx] += chunk
            else:
                raise ValueError(f"Unrecognized PO line: {ln!r}")
        if msgid is not None:
            entries.append({
                "flags": flags,
                "msgctxt": msgctxt,
                "msgid": msgid,
                "msgid_plural": msgid_plural,
                "msgstrs": msgstrs,
            })
    return entries


def extract_c_specs(s: str):
    no_pct = s.replace("%%", "\x00")
    specs = []
    pos_used = False
    non_pos_used = False
    for m in C_FMT_RE.finditer(no_pct):
        pos = m.group(1)
        lmod = m.group(2) or ""
        conv = "d" if m.group(3) == "i" else m.group(3)
        if pos is not None:
            pos_used = True
            specs.append((int(pos), lmod, conv))
        else:
            non_pos_used = True
            specs.append((None, lmod, conv))
    return specs, pos_used, non_pos_used, no_pct.count("%")


def verify_pot_and_catalogs(td: pathlib.Path) -> None:
    pot_path = BASE / "po/bananarchy.pot"
    if not pot_path.is_file():
        raise AssertionError("missing po/bananarchy.pot")

    tmp_pot = td / "fresh.pot"
    res = subprocess.run(
        [sys.executable, str(BASE / "scripts/extract-pot.py"), "-o", str(tmp_pot)],
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        raise AssertionError(f"extract-pot.py failed: {res.stderr}")
    if pot_path.read_bytes() != tmp_pot.read_bytes():
        raise AssertionError("po/bananarchy.pot is out of date vs scripts/extract-pot.py")

    chk_pot = subprocess.run(
        ["msgfmt", "--check-format", "-o", "/dev/null", str(pot_path)],
        capture_output=True,
        text=True,
    )
    if chk_pot.returncode != 0:
        raise AssertionError(f"msgfmt --check-format failed on POT: {chk_pot.stderr}")

    pot_entries = [e for e in parse_po(pot_path.read_text(encoding="utf-8")) if e["msgid"] != ""]
    pot_keys = {(e["msgctxt"], e["msgid"]): e for e in pot_entries}
    for ctx_req in ("weekday", "weekday_abbr", "month", "month_abbr", "compass", "date_fmt"):
        if not any(e["msgctxt"] == ctx_req for e in pot_entries):
            raise AssertionError(f"po/bananarchy.pot missing context {ctx_req!r}")
    for req_id in ("Default (NTP Pool)", "15 s", "30 seconds", "Show password"):
        if (None, req_id) not in pot_keys:
            raise AssertionError(f"po/bananarchy.pot missing dmenu option {req_id!r}")

    for lang in LANGS:
        po_path = BASE / f"po/{lang}.po"
        if not po_path.is_file():
            raise AssertionError(f"missing {po_path}")

        env = os.environ.copy()
        env["LC_ALL"] = "C"
        mf = subprocess.run(
            ["msgfmt", "--check", "--check-format", "--statistics", "-o", "/dev/null", str(po_path)],
            capture_output=True,
            text=True,
            env=env,
        )
        stats = (mf.stderr or mf.stdout).strip()
        if mf.returncode != 0:
            raise AssertionError(f"msgfmt failed for {lang}: {stats}")
        if "fuzzy" in stats or "untranslated" in stats:
            raise AssertionError(f"{lang}.po has incomplete translations: {stats}")

        po_entries = [e for e in parse_po(po_path.read_text(encoding="utf-8")) if e["msgid"] != ""]
        po_map = {(e["msgctxt"], e["msgid"]): e for e in po_entries}
        if set(po_map.keys()) != set(pot_keys.keys()):
            missing = sorted(map(repr, set(pot_keys) - set(po_map)))
            extra = sorted(map(repr, set(po_map) - set(pot_keys)))
            raise AssertionError(f"{lang}.po key mismatch vs POT: missing={missing}, extra={extra}")

        npl = EXPECTED_NPLURALS[lang]
        for key, pe in pot_keys.items():
            e = po_map[key]
            assert "fuzzy" not in e["flags"], f"{lang}: fuzzy flag on {key}"
            slots = npl if pe["msgid_plural"] is not None else 1
            if sorted(e["msgstrs"].keys()) != list(range(slots)):
                raise AssertionError(f"{lang} plural slot mismatch on {key}: {sorted(e['msgstrs'].keys())} != {slots}")

            src_id = pe["msgid"]
            is_c_fmt = "c-format" in pe["flags"]
            no_c_fmt = "no-c-format" in pe["flags"]
            is_date_fmt = pe["msgctxt"] == "date_fmt"

            for si in range(slots):
                tr = e["msgstrs"][si]
                assert tr != "", f"{lang} empty translation for {key} slot {si}"
                cur_src = pe["msgid_plural"] if (si > 0 and pe["msgid_plural"] is not None) else src_id
                assert tr.count("|") == cur_src.count("|"), f"{lang} pipe mismatch for {key}: {tr!r}"
                if "|" in cur_src and " | " not in cur_src:
                    assert all(seg != "" for seg in tr.split("|")), f"{lang} empty pipe seg: {tr!r}"
                assert cur_src.startswith(" ") == tr.startswith(" "), f"{lang} leading space {key}: {tr!r}"
                assert cur_src.endswith(" ") == tr.endswith(" "), f"{lang} trailing space {key}: {tr!r}"
                assert cur_src.startswith("\n") == tr.startswith("\n"), f"{lang} leading nl {key}: {tr!r}"
                assert cur_src.endswith("\n") == tr.endswith("\n"), f"{lang} trailing nl {key}: {tr!r}"

                if is_date_fmt:
                    clean = tr.replace("%%", "")
                    for idx_p in range(len(clean)):
                        if clean[idx_p] == "%":
                            assert idx_p + 1 < len(clean) and clean[idx_p + 1] in "WDMNY", f"{lang} bad date_fmt {tr!r}"
                    continue

                src_specs, _, _, _ = extract_c_specs(cur_src)
                tr_specs, tr_pos, tr_non_pos, tr_bare_pct = extract_c_specs(tr)
                if is_c_fmt or src_specs:
                    if is_c_fmt:
                        assert tr_bare_pct <= len(tr_specs), f"{lang} bare % in {tr!r}"
                        assert cur_src.count("%%") == tr.count("%%"), f"{lang} %% count in {tr!r}"
                    assert not (tr_pos and tr_non_pos), f"{lang} mixed positional specs in {tr!r}"
                    src_types = [(l, c) for _, l, c in src_specs]
                    if tr_pos:
                        by_pos = {p: (l, c) for p, l, c in tr_specs}
                        assert sorted(by_pos.keys()) == list(range(1, len(src_types) + 1))
                        assert [by_pos[i] for i in range(1, len(src_types) + 1)] == src_types
                    else:
                        assert [(l, c) for _, l, c in tr_specs] == src_types, f"{lang} spec mismatch {key}: {tr!r}"
                elif not no_c_fmt:
                    assert not tr_specs, f"{lang} unexpected format spec in {tr!r}"

        pre_mo = BASE / f"prebuilt/i18n/usr/share/locale/{lang}/LC_MESSAGES/bananarchy.mo"
        ovl_mo = BASE / f"overlay/rootfs/usr/share/locale/{lang}/LC_MESSAGES/bananarchy.mo"
        if not pre_mo.is_file() or not ovl_mo.is_file():
            raise AssertionError(f"missing compiled .mo for {lang}")
        raw_pre = pre_mo.read_bytes()
        raw_ovl = ovl_mo.read_bytes()
        if hashlib.sha256(raw_pre).hexdigest() != hashlib.sha256(raw_ovl).hexdigest():
            raise AssertionError(f"prebuilt vs overlay .mo drift for {lang}")
        if len(raw_pre) < 28:
            raise AssertionError(f"truncated .mo for {lang}")
        magic = struct.unpack("<I", raw_pre[:4])[0]
        if magic not in (0x950412DE, 0xDE120495):
            raise AssertionError(f"invalid GNU MO magic 0x{magic:08x} for {lang}")


def verify_host_c_runtime(td: pathlib.Path) -> pathlib.Path:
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
    if res_tr.returncode != 0:
        raise AssertionError(f"failed to compile host bananarchy-tr: {res_tr.stderr}")

    c_test = td / "test_neoui_i18n.c"
    c_test.write_text(
        r"""
#define _POSIX_C_SOURCE 200809L
#include "neoui.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int has_text(const char* s) { return s && s[0] != '\0'; }

int main(int argc, char** argv) {
  assert(argc == 3);
  const char* localedir = argv[1];
  const char* home = argv[2];
  setenv("HOME", home, 1);
  setenv("BANANARCHY_LOCALE_DIR", localedir, 1);
  assert(neoui_i18n_init("bananarchy", localedir) == 1);

  const char* langs[] = {"es", "de", "fr", "nl", "pt", "ru", "uk", "zh_CN"};
  for (size_t i = 0; i < sizeof(langs) / sizeof(langs[0]); i++) {
    assert(neoui_i18n_set_locale(langs[i]) == 1);
    assert(strcmp(neoui_i18n_locale(), langs[i]) == 0);

    // UI strings must translate cleanly and differ from English source
    const char* cfg = neoui_tr("Config");
    const char* cancel = neoui_tr("Cancel");
    const char* kbd = neoui_tr("Keyboard");
    const char* lang_lbl = neoui_tr("Language");
    const char* sys_menu = neoui_tr("System Menu");
    const char* tabs = neoui_tr("Inbox|Compose|Accounts");
    const char* ntp = neoui_tr("Default (NTP Pool)");
    const char* sec30 = neoui_tr("30 seconds");
    assert(has_text(cfg) && strcmp(cfg, "Config") != 0);
    assert(has_text(cancel) && strcmp(cancel, "Cancel") != 0);
    assert(has_text(kbd) && strcmp(kbd, "Keyboard") != 0);
    assert(has_text(lang_lbl) && strcmp(lang_lbl, "Language") != 0);
    assert(has_text(sys_menu) && strcmp(sys_menu, "System Menu") != 0);
    assert(has_text(tabs) && strchr(tabs, '|') != NULL);
    assert(strcmp(tabs, "Inbox|Compose|Accounts") != 0);
    assert(has_text(ntp) && strcmp(ntp, "Default (NTP Pool)") != 0);
    assert(has_text(sec30) && strcmp(sec30, "30 seconds") != 0);

    // Date & compass context lookups
    const char* cw = neoui_tr_ctx("compass", "W");
    const char* mon = neoui_weekday_name(1, 0);
    const char* mon_abbr = neoui_weekday_name(1, 1);
    const char* jan = neoui_month_name(0, 0);
    const char* short_d = neoui_format_date_short(3, 16, 11, 2026);
    assert(has_text(cw) && has_text(mon) && has_text(mon_abbr) && has_text(jan) && has_text(short_d));
    assert(strcmp(mon, "Monday") != 0);
    assert(strcmp(jan, "January") != 0);
    if (strcmp(langs[i], "zh_CN") == 0) {
      assert(strstr(short_d, "2026年12月16日") != NULL);
    }

    // LC_NUMERIC=C invariant (never format decimal comma)
    char nbuf[32];
    snprintf(nbuf, sizeof(nbuf), "%.2f", 1.5);
    assert(strcmp(nbuf, "1.50") == 0);
  }

  // Slavic 3-form plurals in ru & uk (1 != 2 != 5)
  const char* slavic[] = {"ru", "uk"};
  for (size_t i = 0; i < 2; i++) {
    assert(neoui_i18n_set_locale(slavic[i]) == 1);
    char p1[64], p2[64], p5[64], p11[64], p21[64], p22[64], p25[64];
    snprintf(p1, sizeof(p1), "%s", neoui_trn("%d item", "%d items", 1));
    snprintf(p2, sizeof(p2), "%s", neoui_trn("%d item", "%d items", 2));
    snprintf(p5, sizeof(p5), "%s", neoui_trn("%d item", "%d items", 5));
    snprintf(p11, sizeof(p11), "%s", neoui_trn("%d item", "%d items", 11));
    snprintf(p21, sizeof(p21), "%s", neoui_trn("%d item", "%d items", 21));
    snprintf(p22, sizeof(p22), "%s", neoui_trn("%d item", "%d items", 22));
    snprintf(p25, sizeof(p25), "%s", neoui_trn("%d item", "%d items", 25));
    assert(strcmp(p1, p2) != 0 && strcmp(p2, p5) != 0 && strcmp(p1, p5) != 0);
    assert(strcmp(p5, p11) == 0);
    assert(strcmp(p1, p21) == 0);
    assert(strcmp(p2, p22) == 0);
    assert(strcmp(p5, p25) == 0);
  }

  // French n > 1 rule: n=0 and n=1 share singular; n=2 uses plural
  assert(neoui_i18n_set_locale("fr") == 1);
  char fr0[64], fr1[64], fr2[64];
  snprintf(fr0, sizeof(fr0), "%s", neoui_trn("%d item", "%d items", 0));
  snprintf(fr1, sizeof(fr1), "%s", neoui_trn("%d item", "%d items", 1));
  snprintf(fr2, sizeof(fr2), "%s", neoui_trn("%d item", "%d items", 2));
  assert(strcmp(fr0, fr1) == 0 && strcmp(fr1, fr2) != 0);

  // German/Spanish/Dutch/Portuguese n != 1 rule: n=0 uses plural, n=1 singular
  const char* n_ne_1[] = {"es", "de", "nl", "pt"};
  for (size_t i = 0; i < 4; i++) {
    assert(neoui_i18n_set_locale(n_ne_1[i]) == 1);
    char s0[64], s1[64], s2[64];
    snprintf(s0, sizeof(s0), "%s", neoui_trn("%d item", "%d items", 0));
    snprintf(s1, sizeof(s1), "%s", neoui_trn("%d item", "%d items", 1));
    snprintf(s2, sizeof(s2), "%s", neoui_trn("%d item", "%d items", 2));
    assert(strcmp(s1, s2) != 0 && strcmp(s0, s2) == 0);
  }

  // Chinese nplurals=1
  assert(neoui_i18n_set_locale("zh_CN") == 1);
  assert(strcmp(neoui_trn("%d item", "%d items", 0), neoui_trn("%d item", "%d items", 1)) == 0);
  assert(strcmp(neoui_trn("%d item", "%d items", 1), neoui_trn("%d item", "%d items", 5)) == 0);

  // English / C fallback returns original English msgid
  assert(neoui_i18n_set_locale("en") == 1);
  assert(strcmp(neoui_tr("Config"), "Config") == 0);
  assert(neoui_i18n_set_locale("C") == 1);
  assert(strcmp(neoui_tr("Cancel"), "Cancel") == 0);

  // Live reload from HOME/.config/bananarchy/locale.conf
  char confdir[512], confpath[512];
  snprintf(confdir, sizeof(confdir), "%s/.config/bananarchy", home);
  snprintf(confpath, sizeof(confpath), "%s/locale.conf", confdir);
  FILE* fp = fopen(confpath, "w");
  assert(fp != NULL);
  fprintf(fp, "locale=de\n");
  fclose(fp);
  assert(neoui_i18n_reload() == 1);
  assert(strcmp(neoui_i18n_locale(), "de") == 0);
  assert(strcmp(neoui_tr("Language"), "Sprache") == 0);
  assert(strcmp(neoui_tr("Config"), "Konfiguration") == 0);

  fp = fopen(confpath, "w");
  assert(fp != NULL);
  fprintf(fp, "locale=en\n");
  fclose(fp);
  assert(neoui_i18n_reload() == 1);
  assert(strcmp(neoui_i18n_locale(), "en") == 0);
  assert(strcmp(neoui_tr("Language"), "Language") == 0);
  return 0;
}
""",
        encoding="utf-8",
    )

    test_bin = td / "test_neoui_i18n"
    res_c = subprocess.run(
        [
            gcc, "-std=c11", "-Wall", "-Wextra",
            f"-I{BASE / 'src/neoui'}",
            str(c_test),
            str(BASE / "src/neoui/neoui_i18n.c"),
            "-o", str(test_bin),
        ],
        capture_output=True,
        text=True,
    )
    if res_c.returncode != 0:
        raise AssertionError(f"failed to compile test_neoui_i18n: {res_c.stderr}")

    fake_home = td / "c_home"
    (fake_home / ".config/bananarchy").mkdir(parents=True, exist_ok=True)
    run_c = subprocess.run(
        [str(test_bin), str(BASE / "overlay/rootfs/usr/share/locale"), str(fake_home)],
        capture_output=True,
        text=True,
    )
    if run_c.returncode != 0:
        raise AssertionError(f"test_neoui_i18n runtime failed:\n{run_c.stderr}\n{run_c.stdout}")

    return tr_bin


def verify_shell_and_cli(td: pathlib.Path, tr_bin: pathlib.Path) -> None:
    sh_home = td / "sh_home"
    sh_xdg = td / "xdg_rt"
    sh_home.mkdir(parents=True, exist_ok=True)
    sh_xdg.mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    env["HOME"] = str(sh_home)
    env["BANANARCHY_HOME"] = str(sh_home)
    env["XDG_RUNTIME_DIR"] = str(sh_xdg)
    env["BANANARCHY_TR"] = str(tr_bin)
    env["BANANARCHY_LOCALE_DIR"] = str(BASE / "overlay/rootfs/usr/share/locale")
    env.pop("DISPLAY", None)

    apply_locale = str(BASE / "overlay/rootfs/usr/bin/bananarchy-apply-locale")
    apply_kbd = str(BASE / "overlay/rootfs/usr/bin/bananarchy-apply-kbd")
    i18n_sh = str(BASE / "overlay/rootfs/usr/share/sxmo/bananarchy-i18n.sh")

    r_list = subprocess.run([apply_locale, "--list"], env=env, capture_output=True, text=True)
    assert r_list.returncode == 0, r_list.stderr
    for code in ["en"] + LANGS:
        assert re.search(rf"^{re.escape(code)}\t", r_list.stdout, re.M), f"Missing {code} in --list"

    # Switch to ru -> check locale.conf, locale.env, and dynamic shell ba_tr without restart
    r_ru = subprocess.run([apply_locale, "ru", "--no-signal"], env=env, capture_output=True, text=True)
    assert r_ru.returncode == 0, r_ru.stderr
    r_get = subprocess.run([apply_locale, "--get"], env=env, capture_output=True, text=True)
    assert r_get.returncode == 0 and r_get.stdout.strip() == "ru", f"--get gave {r_get.stdout!r}"
    env_txt = (sh_home / ".config/bananarchy/locale.env").read_text(encoding="utf-8")
    assert "LC_MESSAGES=ru_RU.UTF-8" in env_txt and "LC_NUMERIC=C" in env_txt

    dyn_script = (
        f'. "{i18n_sh}"\n'
        f's_ru="$(ba_tr "System Menu")"\n'
        f'c_ru="$(ba_tr_ctx compass W)"\n'
        f'p5_ru="$(ba_tr_n "%d item" "%d items" 5)"\n'
        f'"{apply_locale}" zh_CN --no-signal\n'
        f's_zh="$(ba_tr "System Menu")"\n'
        f'"{apply_locale}" en --no-signal\n'
        f's_en="$(ba_tr "System Menu")"\n'
        f'printf "%s\\n%s\\n%s\\n%s\\n%s\\n" "$s_ru" "$c_ru" "$p5_ru" "$s_zh" "$s_en"\n'
    )
    r_dyn = subprocess.run(["/bin/sh", "-c", dyn_script], env=env, capture_output=True, text=True)
    assert r_dyn.returncode == 0, r_dyn.stderr
    lines = r_dyn.stdout.splitlines()
    assert len(lines) == 5, f"Unexpected dynamic shell lines: {lines}"
    s_ru, c_ru, p5_ru, s_zh, s_en = lines
    assert s_ru == "Системное меню", f"Expected Russian 'Системное меню', got {s_ru!r}"
    assert c_ru == "З", f"Expected Russian West compass 'З', got {c_ru!r}"
    assert "%d" in p5_ru and p5_ru != "%d items"
    assert s_zh == "系统菜单", f"Expected Chinese '系统菜单', got {s_zh!r}"
    assert s_en == "System Menu", f"Expected English revert, got {s_en!r}"

    # Keyboard configurator CLI tests
    rk_list = subprocess.run([apply_kbd, "--list"], env=env, capture_output=True, text=True)
    assert rk_list.returncode == 0
    for kid in ("us", "es", "de", "fr", "nl", "pt", "br", "ru", "ua", "zh_pinyin", "ara", "il", "ir"):
        assert re.search(rf"^{re.escape(kid)}\t", rk_list.stdout, re.M), f"Missing layout {kid}"

    assert subprocess.run([apply_kbd, "--set", "ru", "--no-signal"], env=env, check=False).returncode == 0
    assert subprocess.run([apply_kbd, "--get"], env=env, capture_output=True, text=True).stdout.strip() == "ru"
    assert subprocess.run([apply_kbd, "--toggle", "ara", "--no-signal"], env=env, check=False).returncode == 0
    kbd_conf = (sh_home / ".config/bananarchy/keyboard.conf").read_text(encoding="utf-8")
    assert "layouts=us,ru,ara" in kbd_conf and "active=1" in kbd_conf

    assert subprocess.run([apply_kbd, "--cycle", "--no-signal"], env=env, check=False).returncode == 0
    assert subprocess.run([apply_kbd, "--get"], env=env, capture_output=True, text=True).stdout.strip() == "ara"

    rk_bad = subprocess.run([apply_kbd, "--set", "bogus_layout", "--no-signal"], env=env, capture_output=True, text=True)
    assert rk_bad.returncode != 0, "Expected invalid layout to fail"


def verify_binaries_and_wiring() -> None:
    pairs = [
        ("prebuilt/sxmo-x11/usr/lib/dwm/plugins/locale.so", "overlay/rootfs/usr/lib/dwm/plugins/locale.so"),
        ("prebuilt/sxmo-x11/usr/lib/dwm/plugins/kbd.so", "overlay/rootfs/usr/lib/dwm/plugins/kbd.so"),
        ("prebuilt/sxmo-x11/usr/bin/bananarchy-tr", "overlay/rootfs/usr/bin/bananarchy-tr"),
        ("prebuilt/fcitx5-t9/usr/lib/fcitx5/libt9.so", "overlay/rootfs/usr/lib/fcitx5/libt9.so"),
    ]
    for pre_rel, ovl_rel in pairs:
        pre = BASE / pre_rel
        ovl = BASE / ovl_rel
        assert pre.is_file(), f"missing {pre_rel}"
        assert ovl.is_file(), f"missing {ovl_rel}"
        assert hashlib.sha256(pre.read_bytes()).hexdigest() == hashlib.sha256(ovl.read_bytes()).hexdigest(), (
            f"drift between {pre_rel} and {ovl_rel}"
        )
    for lnk in (
        "prebuilt/sxmo-x11/usr/bin/xlocale",
        "prebuilt/sxmo-x11/usr/bin/xkbd",
        "overlay/rootfs/usr/bin/xlocale",
        "overlay/rootfs/usr/bin/xkbd",
    ):
        assert (BASE / lnk).is_symlink(), f"missing symlink {lnk}"

    t9_src = (BASE / "src/fcitx5-t9/src/t9.cpp").read_text(encoding="utf-8")
    assert '#include "neoui_kbd_tables.h"' in t9_src

    readelf = shutil.which("readelf")
    assert readelf, "readelf required to verify plugin symbol exports"
    for so_rel in (
        "prebuilt/sxmo-x11/usr/lib/dwm/plugins/locale.so",
        "prebuilt/sxmo-x11/usr/lib/dwm/plugins/kbd.so",
        "prebuilt/sxmo-x11/usr/lib/dwm/plugins/dmenu.so",
    ):
        sym_out = subprocess.check_output(
            [readelf, "--dyn-syms", "-W", str(BASE / so_rel)],
            text=True,
        )
        assert any(
            line.rstrip().endswith("dwm_plugin_entry") and " GLOBAL " in line and " DEFAULT " in line
            for line in sym_out.splitlines()
        ), f"{so_rel} missing exported GLOBAL DEFAULT dwm_plugin_entry symbol"

    kbd_src = (BASE / "src/dwm-plugins/kbd_plugin.cpp").read_text(encoding="utf-8")
    assert '"check|keyboard|refresh|close"' in kbd_src and "reload|close" not in kbd_src

    priv_src = (BASE / "overlay/rootfs/usr/bin/bananarchy-privacy-ctl").read_text(encoding="utf-8")
    assert 'chown 10000:10000 "$CONF_DIR"' in priv_src
    ovl_src = (BASE / "scripts/apply-bananarchy-overlay.sh").read_text(encoding="utf-8")
    assert ".config/bananarchy" in ovl_src
    runner_src = (BASE / "src/dwm-plugins/dwm_plugin_runner.c").read_text(encoding="utf-8")
    assert 'setenv("LC_ALL", "C.UTF-8", 1)' not in runner_src

    dmenu_src = (BASE / "src/sxmo-dmenu/dmenu.c").read_text(encoding="utf-8")
    assert '#include "dmenu_t9_cycle.h"' in dmenu_src
    assert "dmenu_t9_cycle_next(" in dmenu_src
    assert "neoui_kbd_tap_chars_at(" in dmenu_src


def verify_multilayout_cycling(td: pathlib.Path) -> None:
    gcc = shutil.which("gcc")
    gxx = shutil.which("g++")
    pkg = shutil.which("pkg-config")
    assert gcc and gxx and pkg, "gcc/g++/pkg-config required for multilayout cycling test"

    cflags = subprocess.check_output(
        [pkg, "--cflags", "x11", "xfixes", "xft", "pangoxft", "pango", "pangoft2", "fontconfig", "freetype2", "alsa", "libjpeg", "libpng"],
        text=True,
    ).split()
    libs = subprocess.check_output(
        [pkg, "--libs", "x11", "xfixes", "xft", "pangoxft", "pango", "pangoft2", "fontconfig", "freetype2", "alsa", "libjpeg", "libpng"],
        text=True,
    ).split()

    cpp_test = td / "test_multilayout_cycle.cpp"
    cpp_test.write_text(
        r"""
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "neoui.h"
#include "plugin_i18n.h"
#include "dmenu_t9_cycle.h"

using namespace bananarchy;

static std::string readFile(const std::string& p) {
  std::ifstream ifs(p);
  std::ostringstream ss;
  ss << ifs.rdbuf();
  return ss.str();
}

static void writeKbdConf(const std::string& home, const std::string& layouts,
                         int active) {
  std::string path = home + "/.config/bananarchy/keyboard.conf";
  FILE* fp = std::fopen(path.c_str(), "w");
  assert(fp != nullptr);
  std::fprintf(fp, "layouts=%s\nactive=%d\nxkb_options=\n", layouts.c_str(),
               active);
  std::fclose(fp);
  assert(neoui_kbd_reload() == 1);
}

static std::string dmenuBadge(int mode, int layIdx) {
  if (mode == T9_SYM) return "[Sym]";
  if (mode == T9_NUM) return "[123]";
  const char* lay = neoui_kbd_layout_at(layIdx);
  const char* sb = neoui_kbd_layout_badge_at(layIdx);
  if (std::strcmp(lay, "us") == 0) {
    if (mode == T9_SHIFT) return "[Abc]";
    if (mode == T9_UPPER) return "[ABC]";
    return "[abc]";
  }
  if (!neoui_kbd_is_cased_at(layIdx) || neoui_kbd_is_pinyin_at(layIdx)) {
    return std::string("[") + sb + "]";
  }
  if (std::strcmp(lay, "ru") == 0 || std::strcmp(lay, "ua") == 0) {
    const char* c = (mode == T9_SHIFT) ? "Абв" : (mode == T9_UPPER ? "АБВ" : "абв");
    return std::string("[") + sb + ":" + c + "]";
  }
  const char* c = (mode == T9_SHIFT) ? "Abc" : (mode == T9_UPPER ? "ABC" : "abc");
  return std::string("[") + sb + ":" + c + "]";
}

static void stepDmenuPound(int* mode, int* layIdx, int start) {
  int cased = neoui_kbd_is_cased_at(*layIdx) && !neoui_kbd_is_pinyin_at(*layIdx);
  dmenu_t9_cycle_next(mode, layIdx, start, neoui_kbd_layout_count(), cased);
}

int main(int argc, char** argv) {
  assert(argc == 2);
  std::string home = argv[1];
  setenv("HOME", home.c_str(), 1);
  setenv("BANANARCHY_HOME", home.c_str(), 1);
  setenv("BANANARCHY_LOCALE_DIR", "/nonexistent", 1);

  // 1. Single layout us: 5-state dmenu cycle
  writeKbdConf(home, "us", 0);
  {
    int m = T9_LOWER, li = neoui_kbd_active_index(), st = li;
    std::vector<std::string> seq{dmenuBadge(m, li)};
    for (int i = 0; i < 5; ++i) {
      stepDmenuPound(&m, &li, st);
      seq.push_back(dmenuBadge(m, li));
    }
    std::vector<std::string> exp{"[abc]", "[Abc]", "[ABC]", "[Sym]", "[123]", "[abc]"};
    assert(seq == exp);
  }

  // 2. Two layouts us,ua with active=1: full 8-state cycle & long-press rollback
  writeKbdConf(home, "us,ua", 1);
  assert(neoui_kbd_layout_count() == 2);
  assert(neoui_kbd_active_index() == 1);
  {
    int st = neoui_kbd_active_index();
    int li = st;
    int m = T9_LOWER;
    std::vector<std::string> seq{dmenuBadge(m, li)};
    for (int i = 0; i < 8; ++i) {
      stepDmenuPound(&m, &li, st);
      seq.push_back(dmenuBadge(m, li));
    }
    std::vector<std::string> exp{
      "[UA:абв]", "[UA:Абв]", "[UA:АБВ]", "[abc]", "[Abc]", "[ABC]", "[Sym]", "[123]", "[UA:абв]"
    };
    assert(seq == exp);
    // Ephemeral search cycle must not clobber keyboard.conf active index
    assert(readFile(home + "/.config/bananarchy/keyboard.conf").find("active=1") != std::string::npos);

    // Long-press '#' rollback from [UA:АБВ] -> [abc] back to [UA:АБВ]
    m = T9_UPPER;
    li = 1;
    int prevM = m, prevLi = li;
    stepDmenuPound(&m, &li, st);
    assert(li == 0 && m == T9_LOWER);
    m = prevM;
    li = prevLi;
    assert(dmenuBadge(m, li) == "[UA:АБВ]");
  }

  // 3. Five mixed layouts: us,de,ua,ara,zh_pinyin with active=2 (ua)
  writeKbdConf(home, "us,de,ua,ara,zh_pinyin", 2);
  assert(neoui_kbd_layout_count() == 5);
  assert(std::string(neoui_kbd_tap_chars_at(0, 2, 0)) == "abc2");
  assert(std::string(neoui_kbd_tap_chars_at(1, 2, 0)) == "a\xc3\xa4" "bc2");
  assert(std::string(neoui_kbd_tap_chars_at(2, 2, 0)) == "\xd0\xb0\xd0\xb1\xd0\xb2\xd0\xb3\xd2\x91" "2");
  assert(std::string(neoui_kbd_tap_chars_at(3, 2, 0)) == "\xd8\xa8\xd8\xaa\xd8\xab\xd8\xa9" "2");
  assert(std::string(neoui_kbd_tap_chars_at(4, 2, 0)) == "abc2");
  {
    int st = neoui_kbd_active_index();
    int li = st;
    int m = T9_LOWER;
    std::vector<std::string> seq{dmenuBadge(m, li)};
    for (int i = 0; i < 13; ++i) {
      stepDmenuPound(&m, &li, st);
      seq.push_back(dmenuBadge(m, li));
    }
    std::vector<std::string> exp{
      "[UA:абв]", "[UA:Абв]", "[UA:АБВ]",
      "[ع]", "[拼]",
      "[abc]", "[Abc]", "[ABC]",
      "[DE:abc]", "[DE:Abc]", "[DE:ABC]",
      "[Sym]", "[123]",
      "[UA:абв]"
    };
    assert(seq == exp);
  }

  // 4. NeoUI C API cycle checks (works whether host has USB keyboard or not)
  writeKbdConf(home, "us", 0);
  neoui_input_reset("");
  neoui_input_set_mode(NEO_INPUT_ABC_TITLE);
  bool hostExtKbd = (std::strncmp(neoui_input_mode_badge(), "[KBD", 4) == 0);
  {
    std::vector<int> modes{neoui_input_get_mode()};
    std::vector<std::string> badges{neoui_input_mode_badge()};
    for (int i = 0; i < 5; ++i) {
      neoui_input_cycle_mode();
      modes.push_back(neoui_input_get_mode());
      badges.emplace_back(neoui_input_mode_badge());
    }
    std::vector<int> expModes{
      NEO_INPUT_ABC_TITLE, NEO_INPUT_ABC_LOWER, NEO_INPUT_ABC_UPPER,
      NEO_INPUT_123, NEO_INPUT_SYM, NEO_INPUT_ABC_TITLE
    };
    assert(modes == expModes);
    std::vector<std::string> expBadges = hostExtKbd
        ? std::vector<std::string>{"[KBD]", "[KBD]", "[KBD]", "[KBD]", "[KBD]", "[KBD]"}
        : std::vector<std::string>{"[Abc]", "[abc]", "[ABC]", "[123]", "[Sym]", "[Abc]"};
    assert(badges == expBadges);
  }

  writeKbdConf(home, "us,ua", 1);
  neoui_input_reset("");
  neoui_input_set_mode(NEO_INPUT_ABC_TITLE);
  {
    std::vector<int> modes{neoui_input_get_mode()};
    std::vector<std::string> badges{neoui_input_mode_badge()};
    for (int i = 0; i < 8; ++i) {
      neoui_input_cycle_mode();
      modes.push_back(neoui_input_get_mode());
      badges.emplace_back(neoui_input_mode_badge());
    }
    std::vector<int> expModes{
      NEO_INPUT_ABC_TITLE, NEO_INPUT_ABC_LOWER, NEO_INPUT_ABC_UPPER,
      NEO_INPUT_ABC_TITLE, NEO_INPUT_ABC_LOWER, NEO_INPUT_ABC_UPPER,
      NEO_INPUT_123, NEO_INPUT_SYM, NEO_INPUT_ABC_TITLE
    };
    assert(modes == expModes);
    std::vector<std::string> expBadges = hostExtKbd
        ? std::vector<std::string>{
            "[KBD:UA]", "[KBD:UA]", "[KBD:UA]",
            "[KBD]", "[KBD]", "[KBD]",
            "[KBD:UA]", "[KBD:UA]", "[KBD:UA]"
          }
        : std::vector<std::string>{
            "[UA:Abc]", "[UA:abc]", "[UA:ABC]",
            "[Abc]", "[abc]", "[ABC]",
            "[123]", "[Sym]", "[UA:Abc]"
          };
    assert(badges == expBadges);
    assert(readFile(home + "/.config/bananarchy/keyboard.conf").find("active=1") != std::string::npos);
  }

  writeKbdConf(home, "us,de,ua,ara,zh_pinyin", 2);
  neoui_input_reset("");
  neoui_input_set_mode(NEO_INPUT_ABC_TITLE);
  {
    std::vector<int> modes{neoui_input_get_mode()};
    std::vector<std::string> badges{neoui_input_mode_badge()};
    for (int i = 0; i < 13; ++i) {
      neoui_input_cycle_mode();
      modes.push_back(neoui_input_get_mode());
      badges.emplace_back(neoui_input_mode_badge());
    }
    std::vector<int> expModes{
      NEO_INPUT_ABC_TITLE, NEO_INPUT_ABC_LOWER, NEO_INPUT_ABC_UPPER,
      NEO_INPUT_ABC_LOWER, NEO_INPUT_PINYIN,
      NEO_INPUT_ABC_TITLE, NEO_INPUT_ABC_LOWER, NEO_INPUT_ABC_UPPER,
      NEO_INPUT_ABC_TITLE, NEO_INPUT_ABC_LOWER, NEO_INPUT_ABC_UPPER,
      NEO_INPUT_123, NEO_INPUT_SYM,
      NEO_INPUT_ABC_TITLE
    };
    assert(modes == expModes);
    std::vector<std::string> expBadges = hostExtKbd
        ? std::vector<std::string>{
            "[KBD:UA]", "[KBD:UA]", "[KBD:UA]",
            "[KBD:ع]", "[KBD:拼]",
            "[KBD]", "[KBD]", "[KBD]",
            "[KBD:DE]", "[KBD:DE]", "[KBD:DE]",
            "[KBD:UA]", "[KBD:UA]",
            "[KBD:UA]"
          }
        : std::vector<std::string>{
            "[UA:Abc]", "[UA:abc]", "[UA:ABC]",
            "[ع]", "[拼]",
            "[Abc]", "[abc]", "[ABC]",
            "[DE:Abc]", "[DE:abc]", "[DE:ABC]",
            "[123]", "[Sym]",
            "[UA:Abc]"
          };
    assert(badges == expBadges);
  }

  // 5. PhoneMultiTap cycling, typing across layouts, and generation auto-sync
  writeKbdConf(home, "us,ua", 1);
  {
    PhoneMultiTap tap;
    std::string buf;
    tap.reset("", 0);
    assert(tap.modeBadge() == "[UA:Abc]");
    tap.cycleModeInto(buf);
    assert(tap.modeBadge() == "[UA:abc]");
    tap.feedKeypadDigitInto(buf, 2);  // 'а'
    assert(buf == "\xd0\xb0");
    tap.cycleModeInto(buf);  // [UA:ABC]
    assert(tap.modeBadge() == "[UA:ABC]");
    tap.feedKeypadDigitInto(buf, 3);  // 'Д'
    assert(buf == "\xd0\xb0\xd0\x94");
    tap.cycleModeInto(buf);  // [Abc]
    assert(tap.modeBadge() == "[Abc]");
    tap.cycleModeInto(buf);  // [abc]
    assert(tap.modeBadge() == "[abc]");
    tap.cycleModeInto(buf);  // [ABC]
    assert(tap.modeBadge() == "[ABC]");
    tap.feedKeypadDigitInto(buf, 2);  // 'A'
    assert(buf == "\xd0\xb0\xd0\x94" "A");
  }

  writeKbdConf(home, "us,de,ua,ara", 1);
  {
    PhoneMultiTap tap;
    tap.allowSym = true;
    std::string buf;
    tap.reset("", 0);
    std::vector<std::string> seq{tap.modeBadge()};
    for (int i = 0; i < 12; ++i) {
      tap.cycleModeInto(buf);
      seq.push_back(tap.modeBadge());
    }
    std::vector<std::string> exp{
      "[DE:Abc]", "[DE:abc]", "[DE:ABC]",
      "[UA:Abc]", "[UA:abc]", "[UA:ABC]",
      "[ع]",
      "[Abc]", "[abc]", "[ABC]",
      "[123]", "[sym]",
      "[DE:Abc]"
    };
    assert(seq == exp);

    // Reload keyboard.conf externally -> PhoneMultiTap auto-syncs generation
    writeKbdConf(home, "us,ru", 1);
    assert(tap.modeBadge() == "[RU:Abc]");
    tap.cycleModeInto(buf);
    assert(tap.modeBadge() == "[RU:abc]");
  }

  // 6. X11 KeySym -> UTF-8 helper for Cyrillic 'а' and Arabic 'ب'
  {
    char kbuf[16];
    int n1 = neoui_kbd_keysym_to_utf8(0x06C1UL, kbuf, sizeof(kbuf));
    assert(n1 == 2 && std::strcmp(kbuf, "\xd0\xb0") == 0);
    int n2 = neoui_kbd_keysym_to_utf8(0x05C8UL, kbuf, sizeof(kbuf));
    assert(n2 == 2 && std::strcmp(kbuf, "\xd8\xa8") == 0);
  }

  return 0;
}
""",
        encoding="utf-8",
    )

    i18n_obj = td / "neoui_i18n_ml.o"
    rc_obj = subprocess.run(
        [gcc, "-std=c11", "-O2", "-I", str(BASE / "src/neoui"), "-c",
         str(BASE / "src/neoui/neoui_i18n.c"), "-o", str(i18n_obj)],
        capture_output=True, text=True,
    )
    assert rc_obj.returncode == 0, f"neoui_i18n.c compile failed:\n{rc_obj.stderr}"

    ml_bin = td / "test_multilayout_cycle"
    rc_cpp = subprocess.run(
        [gxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Wno-unused-parameter",
         "-I", str(BASE / "src/neoui"),
         "-I", str(BASE / "src/dwm-plugins"),
         "-I", str(BASE / "src/sxmo-dmenu")]
        + cflags
        + [str(cpp_test), str(BASE / "src/neoui/neoui.cpp"), str(i18n_obj), "-o", str(ml_bin)]
        + libs + ["-lpthread", "-ldl"],
        capture_output=True, text=True,
    )
    assert rc_cpp.returncode == 0, f"test_multilayout_cycle compile failed:\n{rc_cpp.stderr}"

    ml_home = td / "ml_home"
    (ml_home / ".config/bananarchy").mkdir(parents=True, exist_ok=True)
    run = subprocess.run([str(ml_bin), str(ml_home)], capture_output=True, text=True)
    assert run.returncode == 0, f"test_multilayout_cycle failed (rc={run.returncode}):\n{run.stderr}\n{run.stdout}"


def main() -> int:
    try:
        with tempfile.TemporaryDirectory() as td_str:
            td = pathlib.Path(td_str)
            verify_pot_and_catalogs(td)
            tr_bin = verify_host_c_runtime(td)
            verify_shell_and_cli(td, tr_bin)
            verify_binaries_and_wiring()
            verify_multilayout_cycling(td)
    except AssertionError as exc:
        return fail(str(exc))

    print("[ok] All i18n POT/PO/MO, libneoui C runtime, dynamic shell menu, and Fcitx5/KBD tests passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
