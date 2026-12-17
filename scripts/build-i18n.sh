#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Validate, compile, and sync Bananarchy 8-language gettext catalogs (.po -> .mo).
set -eu

BASE_DIR="$(cd "$(dirname "$0")/.." && pwd)"
LANGS="es de fr nl pt ru uk zh_CN"
MODE="build"

for arg in "$@"; do
  case "$arg" in
    --check|-c)
      MODE="check"
      ;;
    -h|--help)
      cat <<'EOF'
Usage: scripts/build-i18n.sh [--check]
Compiles po/<lang>.po into prebuilt/i18n/usr/share/locale/<lang>/LC_MESSAGES/bananarchy.mo
and syncs into overlay/rootfs/usr/share/locale/<lang>/LC_MESSAGES/bananarchy.mo.
EOF
      exit 0
      ;;
    *)
      printf 'Usage: %s [--check]\n' "$0" >&2
      exit 2
      ;;
  esac
done

for cmd in msgfmt python3 cmp; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    printf 'build-i18n.sh: missing required command: %s\n' "$cmd" >&2
    exit 1
  fi
done

if [ "$MODE" = "check" ]; then
  TMP_POT="$(mktemp /tmp/bananarchy-pot-check.XXXXXX)"
  trap 'rm -f "$TMP_POT"' EXIT INT TERM
  python3 "$BASE_DIR/scripts/extract-pot.py" -o "$TMP_POT" >/dev/null
  if [ ! -f "$BASE_DIR/po/bananarchy.pot" ] || ! cmp -s "$BASE_DIR/po/bananarchy.pot" "$TMP_POT"; then
    printf 'FAIL: po/bananarchy.pot is stale compared to scripts/extract-pot.py\n' >&2
    exit 1
  fi

  for lang in $LANGS; do
    PO_FILE="$BASE_DIR/po/$lang.po"
    PRE_MO="$BASE_DIR/prebuilt/i18n/usr/share/locale/$lang/LC_MESSAGES/bananarchy.mo"
    OVL_MO="$BASE_DIR/overlay/rootfs/usr/share/locale/$lang/LC_MESSAGES/bananarchy.mo"
    if [ ! -f "$PO_FILE" ]; then
      printf 'FAIL: missing PO catalog: %s\n' "$PO_FILE" >&2
      exit 1
    fi
    STATS="$(LC_ALL=C msgfmt --check --check-format --statistics -o /dev/null "$PO_FILE" 2>&1)" || {
      printf 'FAIL: msgfmt check failed for %s: %s\n' "$PO_FILE" "$STATS" >&2
      exit 1
    }
    case "$STATS" in
      *fuzzy*|*untranslated*)
        printf 'FAIL: incomplete PO catalog %s (%s)\n' "$PO_FILE" "$STATS" >&2
        exit 1
        ;;
    esac
    if [ ! -s "$PRE_MO" ] || [ ! -s "$OVL_MO" ]; then
      printf 'FAIL: missing compiled MO for %s (%s / %s)\n' "$lang" "$PRE_MO" "$OVL_MO" >&2
      exit 1
    fi
    if ! cmp -s "$PRE_MO" "$OVL_MO"; then
      printf 'FAIL: MO drift between prebuilt and overlay for %s\n' "$lang" >&2
      exit 1
    fi
  done
  printf '[i18n] All 8 PO/MO catalogs and po/bananarchy.pot verified OK.\n'
  exit 0
fi

for lang in $LANGS; do
  PO_FILE="$BASE_DIR/po/$lang.po"
  PRE_MO="$BASE_DIR/prebuilt/i18n/usr/share/locale/$lang/LC_MESSAGES/bananarchy.mo"
  OVL_MO="$BASE_DIR/overlay/rootfs/usr/share/locale/$lang/LC_MESSAGES/bananarchy.mo"
  if [ ! -f "$PO_FILE" ]; then
    printf 'build-i18n.sh: missing PO file: %s\n' "$PO_FILE" >&2
    exit 1
  fi
  mkdir -p "$(dirname "$PRE_MO")" "$(dirname "$OVL_MO")"
  STATS="$(LC_ALL=C msgfmt --check --check-format --statistics -o "$PRE_MO" "$PO_FILE" 2>&1)"
  chmod 0644 "$PRE_MO"
  cp -f "$PRE_MO" "$OVL_MO"
  chmod 0644 "$OVL_MO"
  printf '[i18n] %s: %s\n' "$lang" "$STATS"
done

"$BASE_DIR/scripts/sync-prebuilt-overlay.sh"
