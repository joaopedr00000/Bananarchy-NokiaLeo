#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only

BPATH="/sys/class/backlight/backlight/brightness"
MPATH="/sys/class/backlight/backlight/max_brightness"
CFGDIR="${XDG_CONFIG_HOME:-${HOME:-/home/user}/.config}/sxmo"
CFGFILE="$CFGDIR/brightness"

MAX_BL=14
[ -r "$MPATH" ] && { read -r MAX_BL < "$MPATH" 2>/dev/null || true; }
[ "${MAX_BL:-0}" -ge 1 ] 2>/dev/null || MAX_BL=14

CUR_BL="$MAX_BL"
if [ -r "$BPATH" ]; then
  read -r CUR_BL < "$BPATH" 2>/dev/null || true
fi
if [ "${CUR_BL:-0}" -lt 1 ] 2>/dev/null; then
  if [ -r /tmp/sxmo_saved_brightness ]; then
    read -r CUR_BL < /tmp/sxmo_saved_brightness 2>/dev/null || true
  elif [ -r "$CFGFILE" ]; then
    read -r CUR_BL < "$CFGFILE" 2>/dev/null || true
  fi
fi
[ "${CUR_BL:-0}" -ge 1 ] 2>/dev/null || CUR_BL="$MAX_BL"

STEP=$(( MAX_BL / 14 ))
[ "$STEP" -lt 1 ] && STEP=1

case "${1:-}" in
  up)
    NEXT_BL=$(( CUR_BL + STEP ))
    ;;
  down)
    NEXT_BL=$(( CUR_BL - STEP ))
    ;;
  set)
    NEXT_BL="${2:-$CUR_BL}"
    ;;
  get|"")
    printf '%s\n' "$CUR_BL"
    exit 0
    ;;
  *)
    NEXT_BL="$CUR_BL"
    ;;
esac

[ "$NEXT_BL" -gt "$MAX_BL" ] 2>/dev/null && NEXT_BL="$MAX_BL"
[ "$NEXT_BL" -lt 1 ] 2>/dev/null && NEXT_BL=1

mkdir -p "$CFGDIR" 2>/dev/null || true
printf '%s\n' "$NEXT_BL" > /tmp/sxmo_saved_brightness 2>/dev/null || true
printf '%s\n' "$NEXT_BL" > "$CFGFILE" 2>/dev/null || true
printf '0\n' > /sys/class/backlight/backlight/bl_power 2>/dev/null || true
printf '%s\n' "$NEXT_BL" > "$BPATH" 2>/dev/null || true
