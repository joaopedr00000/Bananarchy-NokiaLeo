#!/usr/bin/env python3
"""Extract translatable C/C++ and POSIX shell strings into po/bananarchy.pot."""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent

CPP_DIRS = [
    "src/neoui",
    "src/sxmo-dmenu",
    "src/sxmo-dwm",
    "src/xdrawer",
    "src/dwm-plugins",
    "src/bananarchy-daemons",
]

SH_DIRS = [
    "overlay/rootfs/usr/bin",
    "overlay/rootfs/usr/share/sxmo",
]

CPP_EXTS = {".c", ".cpp", ".h", ".hpp"}
SH_SKIP_NAMES = {"bananarchy-i18n.sh"}

XGETTEXT_KEYWORDS = [
    "_",
    "N_",
    "C_:1c,2",
    "P_:1,2",
    "CP_:1c,2,3",
    "neoui_tr",
    "neoui_tr_ctx:1c,2",
    "neoui_trn:1,2",
    "neoui_trn_ctx:1c,2,3",
    "neoui_tr_noop",
]


def iter_cpp_files() -> list[pathlib.Path]:
    files: list[pathlib.Path] = []
    for rel in CPP_DIRS:
        base = ROOT / rel
        if not base.exists():
            continue
        for p in sorted(base.rglob("*")):
            if p.is_file() and p.suffix in CPP_EXTS:
                files.append(p)
    return sorted(set(files))


def iter_shell_files() -> list[pathlib.Path]:
    files: list[pathlib.Path] = []
    for rel in SH_DIRS:
        base = ROOT / rel
        if not base.exists():
            continue
        for p in sorted(base.rglob("*")):
            if not p.is_file() or p.name in SH_SKIP_NAMES:
                continue
            files.append(p)
    return sorted(set(files))


def read_shell_arg(text: str, pos: int) -> tuple[str | None, int, bool]:
    """Read one shell quoted string literal starting after whitespace.

    Returns (decoded_text, next_pos, has_dynamic_expansion).
    If no quoted literal begins at pos, returns (None, pos, False).
    """
    n = len(text)
    while pos < n and text[pos] in " \t":
        pos += 1
    if pos >= n or text[pos] not in ('"', "'"):
        return None, pos, False

    quote = text[pos]
    pos += 1
    out: list[str] = []
    dynamic = False

    if quote == "'":
        while pos < n and text[pos] != "'":
            out.append(text[pos])
            pos += 1
        if pos >= n:
            return None, pos, True
        return "".join(out), pos + 1, False

    # Double-quoted POSIX shell literal
    while pos < n:
        ch = text[pos]
        if ch == '"':
            return "".join(out), pos + 1, dynamic
        if ch == "\\":
            pos += 1
            if pos >= n:
                break
            nxt = text[pos]
            if nxt in ('"', "\\", "$", "`"):
                out.append(nxt)
            elif nxt == "\n":
                pass
            else:
                out.append("\\")
                out.append(nxt)
            pos += 1
            continue
        if ch in ("$", "`"):
            dynamic = True
        out.append(ch)
        pos += 1

    return None, pos, True


CALL_RE = re.compile(r"(?<![A-Za-z0-9_])ba_tr(_ctx|_n)?(?=[ \t])")


def extract_shell_entries(files: list[pathlib.Path]) -> list[tuple[str | None, str, str | None, str]]:
    """Return list of (msgctxt, msgid, msgid_plural, file:line)."""
    entries: list[tuple[str | None, str, str | None, str]] = []
    for p in files:
        try:
            raw = p.read_bytes()
        except OSError:
            continue
        if b"\x00" in raw:
            continue
        try:
            txt = raw.decode("utf-8")
        except UnicodeDecodeError:
            continue
        if "ba_tr" not in txt:
            continue

        rel = p.relative_to(ROOT).as_posix()
        # Skip function fallback definition header like: ba_tr() {
        for m in CALL_RE.finditer(txt):
            # Avoid matching "bananarchy-i18n.sh" or "ba_tr()" definitions
            end_kw = m.end()
            if txt[end_kw : end_kw + 2] == "()":
                continue
            line_no = txt.count("\n", 0, m.start()) + 1
            # Do not parse inside single-line shell comments `# ...`
            line_start = txt.rfind("\n", 0, m.start()) + 1
            prefix = txt[line_start : m.start()]
            if prefix.lstrip().startswith("#"):
                continue

            suffix = m.group(1) or ""
            pos = end_kw
            if suffix == "":
                s1, pos, dyn1 = read_shell_arg(txt, pos)
                if s1 is not None and not dyn1 and s1 != "":
                    entries.append((None, s1, None, f"{rel}:{line_no}"))
            elif suffix == "_ctx":
                ctx, pos, dyn_c = read_shell_arg(txt, pos)
                s1, pos, dyn1 = read_shell_arg(txt, pos)
                if ctx is not None and s1 is not None and not dyn_c and not dyn1 and s1 != "":
                    entries.append((ctx, s1, None, f"{rel}:{line_no}"))
            elif suffix == "_n":
                s1, pos, dyn1 = read_shell_arg(txt, pos)
                s2, pos, dyn2 = read_shell_arg(txt, pos)
                if (
                    s1 is not None
                    and s2 is not None
                    and not dyn1
                    and not dyn2
                    and s1 != ""
                    and s2 != ""
                ):
                    entries.append((None, s1, s2, f"{rel}:{line_no}"))
    return entries


def extract_neoui_date_entries() -> list[tuple[str | None, str, str | None, str]]:
    """Extract array-backed weekday/month context strings from neoui_i18n.c."""
    src_path = ROOT / "src/neoui/neoui_i18n.c"
    txt = src_path.read_text(encoding="utf-8")
    rel = src_path.relative_to(ROOT).as_posix()

    weekdays = ("Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday")
    weekdays_abbr = ("Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat")
    months = (
        "January", "February", "March", "April", "May", "June",
        "July", "August", "September", "October", "November", "December",
    )
    months_abbr = (
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    )
    for token in weekdays + weekdays_abbr + months + months_abbr:
        assert f'"{token}"' in txt, f"Expected date token {token!r} missing from {rel}"

    wday_line = txt.count("\n", 0, txt.index("neoui_weekday_name(")) + 1
    mon_line = txt.count("\n", 0, txt.index("neoui_month_name(")) + 1
    entries: list[tuple[str | None, str, str | None, str]] = []
    for s in weekdays:
        entries.append(("weekday", s, None, f"{rel}:{wday_line}"))
    for s in weekdays_abbr:
        entries.append(("weekday_abbr", s, None, f"{rel}:{wday_line}"))
    for s in months:
        entries.append(("month", s, None, f"{rel}:{mon_line}"))
    for s in months_abbr:
        entries.append(("month_abbr", s, None, f"{rel}:{mon_line}"))
    return entries


def po_quote(s: str) -> str:
    esc = (
        s.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("\r", "\\r")
        .replace("\t", "\\t")
    )
    if "\n" not in esc:
        return f'"{esc}"'
    parts = esc.split("\n")
    lines = ['""']
    for i, part in enumerate(parts):
        suffix = "\\n" if i < len(parts) - 1 else ""
        if part or suffix:
            lines.append(f'"{part}{suffix}"')
    return "\n".join(lines)


def write_shell_pot(
    entries: list[tuple[str | None, str, str | None, str]], out_path: pathlib.Path
) -> None:
    grouped: dict[tuple[str | None, str, str | None], list[str]] = {}
    for ctx, msgid, plural, loc in entries:
        grouped.setdefault((ctx, msgid, plural), []).append(loc)

    out: list[str] = [
        'msgid ""',
        'msgstr ""',
        '"Project-Id-Version: bananarchy 1.0\\n"',
        '"Report-Msgid-Bugs-To: bananarchy@local\\n"',
        '"POT-Creation-Date: 2026-12-16 00:00+0000\\n"',
        '"PO-Revision-Date: YEAR-MO-DA HO:MI+ZONE\\n"',
        '"Last-Translator: FULL NAME <EMAIL@ADDRESS>\\n"',
        '"Language-Team: LANGUAGE <LL@li.org>\\n"',
        '"Language: \\n"',
        '"MIME-Version: 1.0\\n"',
        '"Content-Type: text/plain; charset=UTF-8\\n"',
        '"Content-Transfer-Encoding: 8bit\\n"',
        '"Plural-Forms: nplurals=2; plural=(n != 1);\\n"',
        "",
    ]
    for (ctx, msgid, plural), locs in grouped.items():
        for loc in locs:
            out.append(f"#: {loc}")
        if ctx is not None:
            out.append(f"msgctxt {po_quote(ctx)}")
        out.append(f"msgid {po_quote(msgid)}")
        if plural is not None:
            out.append(f"msgid_plural {po_quote(plural)}")
            out.append('msgstr[0] ""')
            out.append('msgstr[1] ""')
        else:
            out.append('msgstr ""')
        out.append("")
    out_path.write_text("\n".join(out), encoding="utf-8")


def normalize_pot_header(pot_text: str) -> str:
    pot_text = re.sub(
        r'"POT-Creation-Date: [^"]*\\n"',
        lambda _m: '"POT-Creation-Date: 2026-12-16 00:00+0000\\n"',
        pot_text,
        count=1,
    )
    pot_text = re.sub(
        r'"Content-Type: text/plain; charset=CHARSET\\n"',
        lambda _m: '"Content-Type: text/plain; charset=UTF-8\\n"',
        pot_text,
        count=1,
    )
    return pot_text


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "-o",
        "--output",
        default=str(ROOT / "po/bananarchy.pot"),
        help="Output POT path (default: po/bananarchy.pot)",
    )
    args = parser.parse_args()
    out_pot = pathlib.Path(args.output).resolve()
    out_pot.parent.mkdir(parents=True, exist_ok=True)

    cpp_files = iter_cpp_files()
    sh_files = iter_shell_files()
    if not cpp_files:
        sys.stderr.write("error: no C/C++ source files found\n")
        return 1

    with tempfile.TemporaryDirectory() as td:
        td_path = pathlib.Path(td)
        cpp_pot = td_path / "cpp.pot"
        sh_pot = td_path / "sh.pot"
        merged_pot = td_path / "merged.pot"

        rel_cpp = [p.relative_to(ROOT).as_posix() for p in cpp_files]
        cmd_xg = [
            "xgettext",
            "--language=C++",
            "--from-code=UTF-8",
            "--no-wrap",
            "--sort-by-file",
            "--add-comments=TRANSLATORS:",
            "--package-name=bananarchy",
            "--package-version=1.0",
            "--msgid-bugs-address=bananarchy@local",
            f"--output={cpp_pot}",
        ]
        for kw in XGETTEXT_KEYWORDS:
            cmd_xg.append(f"-k{kw}")
        cmd_xg.extend(rel_cpp)

        res_xg = subprocess.run(cmd_xg, cwd=ROOT, capture_output=True, text=True)
        if res_xg.returncode != 0:
            sys.stderr.write(res_xg.stderr)
            return res_xg.returncode

        sh_entries = extract_shell_entries(sh_files)
        date_entries = extract_neoui_date_entries()
        write_shell_pot(sh_entries + date_entries, sh_pot)

        cmd_cat = [
            "msgcat",
            "--use-first",
            "--sort-by-file",
            "--no-wrap",
            f"--output={merged_pot}",
            str(cpp_pot),
            str(sh_pot),
        ]
        res_cat = subprocess.run(cmd_cat, cwd=ROOT, capture_output=True, text=True)
        if res_cat.returncode != 0:
            sys.stderr.write(res_cat.stderr)
            return res_cat.returncode

        normalized = normalize_pot_header(merged_pot.read_text(encoding="utf-8"))
        out_pot.write_text(normalized, encoding="utf-8")

    res_chk = subprocess.run(
        ["msgfmt", "--check-format", "-o", "/dev/null", str(out_pot)],
        capture_output=True,
        text=True,
    )
    if res_chk.returncode != 0:
        sys.stderr.write("msgfmt --check-format failed:\n" + res_chk.stderr)
        return res_chk.returncode

    try:
        disp = out_pot.relative_to(ROOT)
    except ValueError:
        disp = out_pot
    print(f"Generated {disp} from {len(cpp_files)} C/C++ and {len(sh_files)} shell files")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
