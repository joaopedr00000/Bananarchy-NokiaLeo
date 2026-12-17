#!/bin/sh
# configversion: 01fd10d27b7d66531ea7ecb4f92ce00d
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# This script is executed (asynchronously) when you discard an incoming call
# i.e., click Hangup on Pickup menu when call is coming in (without picking
# up the call).

# kill existing ring playback
/usr/bin/bananarchy-cover-event.sh ended >/dev/null 2>&1 || true
rm -f /tmp/sxmo_call_ringing 2>/dev/null || true
sxmo_jobs.sh stop ringing
killall -q -TERM bananarchy-melody sxmo_vibrate pw-play mpv 2>/dev/null || true
/usr/bin/sxmo_timer.sh stop_ringing >/dev/null 2>&1 || true
if [ -p /tmp/dwm_plugin_alarm.fifo ] && [ -e /tmp/xalarm_ringing.pid ]; then
  timeout 1 sh -c 'printf "DISMISS\n" > /tmp/dwm_plugin_alarm.fifo' >/dev/null 2>&1 || true
fi
if [ -p /tmp/dwm_plugin_calendar.fifo ] && [ -e /tmp/xcalendar_alarm.pid ]; then
  timeout 1 sh -c 'printf "DISMISS\n" > /tmp/dwm_plugin_calendar.fifo' >/dev/null 2>&1 || true
fi
rpids="$(pgrep -f '[s]xmo_hook_ring\.sh|[p]w-play.*ring|[m]pv.*ring' 2>/dev/null || true)"
[ -n "$rpids" ] && kill -TERM $rpids 2>/dev/null || true

sxmo_playerctl.sh resume_all
