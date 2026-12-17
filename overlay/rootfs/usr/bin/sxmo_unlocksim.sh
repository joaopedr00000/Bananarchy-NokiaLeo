#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Bananarchy SIM PIN/PUK unlock wrapper — routes to native xmodem plugin UI

if command -v xmodem >/dev/null 2>&1 && [ -n "${DISPLAY:-}" ]; then
  exec xmodem unlock
fi

# Fallback if X11 plugin is not running
. sxmo_common.sh
SIM="$(mmcli -m any 2>/dev/null | grep -oE 'SIM/([0-9]+)' | head -n1 | cut -d'/' -f2 || true)"
[ -z "$SIM" ] && exit 0
LOCKSTATE="$(mmcli -m any -K 2>/dev/null | grep 'modem.generic.unlock-required' | cut -d':' -f2 | tr -d ' ' || true)"
[ -r /usr/share/sxmo/bananarchy-i18n.sh ] && . /usr/share/sxmo/bananarchy-i18n.sh || { ba_tr() { printf '%s\n' "$1"; }; ba_tr_n() { [ "${3:-1}" = "1" ] && printf '%s\n' "$1" || printf '%s\n' "$2"; }; }
lbl_cancel="$(ba_tr "Cancel")"

case "$LOCKSTATE" in
  sim-pin)
    PIN="$(printf "0000\n1234\n%s\n" "$lbl_cancel" | sxmo_dmenu.sh -p "$(ba_tr "PIN")")"
    [ -z "$PIN" ] || [ "$PIN" = "$lbl_cancel" ] && exit 0
    mmcli -i "$SIM" --pin="$PIN"
    ;;
  sim-puk)
    PUK="$(printf "%s\n" "$lbl_cancel" | sxmo_dmenu.sh -p "$(ba_tr "PUK (8 digits)")")"
    [ -z "$PUK" ] || [ "$PUK" = "$lbl_cancel" ] && exit 0
    NEWPIN="$(printf "0000\n1234\n%s\n" "$lbl_cancel" | sxmo_dmenu.sh -p "$(ba_tr "New PIN")")"
    [ -z "$NEWPIN" ] || [ "$NEWPIN" = "$lbl_cancel" ] && exit 0
    mmcli -i "$SIM" --puk="$PUK" --pin="$NEWPIN"
    ;;
esac
