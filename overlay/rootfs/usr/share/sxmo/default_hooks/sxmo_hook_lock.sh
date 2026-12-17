#!/bin/sh
# configversion: 70028f54f5d7428d4e3178de5c98978b
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

# This hook is called when the system reaches a locked state

STATE_FILE="${SXMO_STATE:-$XDG_RUNTIME_DIR/sxmo.state}"
cur_state=""
[ -r "$STATE_FILE" ] && { read -r cur_state < "$STATE_FILE" 2>/dev/null || true; }
[ "$cur_state" = "unlock" ] && exit 0

printf '1\n' > /tmp/bananarchy_screen_locked

if [ -z "$SXMO_DISABLE_LEDS" ]; then
  sxmo_led.sh blink blue &
fi

case "$SXMO_WM" in
  dwm)
    if ! sxmo_jobs.sh running proximity_lock -q; then
      sxmo_dmenu.sh close
    fi
    [ -f "$XDG_RUNTIME_DIR/xlocker.pid" ] || xlocker >/dev/null 2>&1 &
    ;;
esac

if [ -z "$SXMO_DISABLE_LEDS" ]; then
  sxmo_jobs.sh stop periodic_blink
fi
sxmo_jobs.sh stop periodic_wakelock_check
sxmo_jobs.sh stop idle_locker

wait
