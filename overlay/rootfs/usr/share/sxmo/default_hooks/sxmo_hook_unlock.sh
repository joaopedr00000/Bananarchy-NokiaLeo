#!/bin/sh
# configversion: 5697e0579ea20a4a6b8dc05f5814d0c6
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

# This hook is called when the system becomes unlocked again

if [ -z "$SXMO_DISABLE_LEDS" ]; then
  sxmo_led.sh blink red green &
fi

sxmo_wm.sh display on
# Refresh the clock synchronously: periodics are suppressed while dark and
# dmenu republishes the root status from these files as soon as it opens.
sxmo_hook_statusbar.sh time >/dev/null 2>&1 || true
( sxmo_hook_statusbar.sh state_change >/dev/null 2>&1 & )
if [ -z "$SXMO_NO_VIRTUAL_KEYBOARD" ]; then
  sxmo_wm.sh inputevent touchscreen on
fi

if [ -z "$SXMO_DISABLE_LEDS" ]; then
  sxmo_jobs.sh stop periodic_blink
fi
sxmo_jobs.sh stop periodic_wakelock_check

# Re-enable automatic screen-off on idle to save battery. Locking stays
# explicit (the user locks only on request); we only blank the display.
# U2: cancel a pending deep-standby job on wake.
if [ -r /tmp/bananarchy_autosuspend.pid ]; then
  read -r _as_pid < /tmp/bananarchy_autosuspend.pid 2>/dev/null || _as_pid=""
  [ -n "$_as_pid" ] && kill "$_as_pid" 2>/dev/null || true
  rm -f /tmp/bananarchy_autosuspend.pid
fi

# U1: idle blanking is now driven by dwm's own evdev input timer, which
# resets on every real key press.  sxmo_idle.sh/xprintidle raced with dwm's
# evdev handling and turned the screen back off immediately after a wake.
# Create ~/.cache/sxmo/sxmo.noidle to disable it entirely.
sxmo_jobs.sh stop idle_locker 2>/dev/null || true
# The idle-blank path arms a delayed trusted screenoff transition; a real
# unlock must cancel it or locker.so would re-lock the freshly woken panel.
/usr/bin/bananarchy-idle-lock.sh cancel >/dev/null 2>&1 || true

wait
