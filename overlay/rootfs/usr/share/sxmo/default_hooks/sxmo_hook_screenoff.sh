#!/bin/sh
# configversion: 66b67db06146e3b2dd3ae9a6f1411c5e
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

# This hook is called when the system reaches a screenoff state

STATE_FILE="${SXMO_STATE:-$XDG_RUNTIME_DIR/sxmo.state}"
cur_state=""
[ -r "$STATE_FILE" ] && { read -r cur_state < "$STATE_FILE" 2>/dev/null || true; }
[ "$cur_state" != "screenoff" ] && exit 0
if [ "$(cat /usr/share/bananarchy/lid-profile 2>/dev/null || true)" = "flip" ] &&
   [ "$(cat /run/bananarchy/lid-state 2>/dev/null || true)" = "open" ]; then
  if [ -r /run/bananarchy/lid-open-ms ]; then
    _now_ms="$(awk '{printf "%.0f\n", $1 * 1000}' /proc/uptime 2>/dev/null || true)"
    _open_ms=""
    IFS= read -r _open_ms < /run/bananarchy/lid-open-ms 2>/dev/null || _open_ms=""
    if [ -n "$_now_ms" ] && [ -n "$_open_ms" ] &&
       [ "$_now_ms" -ge "$_open_ms" ] 2>/dev/null &&
       [ $((_now_ms - _open_ms)) -lt 2500 ] 2>/dev/null; then
      exit 0
    fi
  fi
fi

printf '1\n' > /tmp/bananarchy_screen_locked

if [ -z "$SXMO_DISABLE_LEDS" ]; then
  sxmo_led.sh blink red blue &
fi

case "$SXMO_WM" in
  dwm)
    if ! sxmo_jobs.sh running proximity_lock -q; then
      sxmo_dmenu.sh close
    fi
    xlocker screenoff >/dev/null 2>&1 &
    ;;
esac

if [ "$cur_state" = "screenoff" ]; then
  sxmo_wm.sh display off
fi
if [ -z "$SXMO_NO_VIRTUAL_KEYBOARD" ]; then
  sxmo_wm.sh inputevent touchscreen off
fi

sxmo_jobs.sh stop idle_locker

# U2: enter deep standby after BANANARCHY_SUSPEND_GRACE seconds of screen-off.
if [ ! -f /etc/bananarchy-no-deep-standby ]; then
  ( /usr/bin/sxmo_autosuspend.sh >/dev/null 2>&1 & \
    printf '%s\n' "$!" > /tmp/bananarchy_autosuspend.pid )
fi

wait
