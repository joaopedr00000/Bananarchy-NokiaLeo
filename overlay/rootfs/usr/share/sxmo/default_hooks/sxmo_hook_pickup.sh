#!/bin/sh
# configversion: 2c55ea6c81d96a9c2873a0b92fef4f74
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# This script is executed (asynchronously) when you pick up an incoming call

# kill existing ring playback

# Keep the outer cover panel in sync with the call state.
/usr/bin/bananarchy-cover-event.sh active >/dev/null 2>&1 || true
rm -f /tmp/sxmo_call_ringing 2>/dev/null || true
sxmo_jobs.sh stop ringing
killall -q -TERM bananarchy-melody sxmo_vibrate pw-play mpv 2>/dev/null || true
rpids="$(pgrep -f '[s]xmo_hook_ring\.sh|[p]w-play.*ring|[m]pv.*ring' 2>/dev/null || true)"
[ -n "$rpids" ] && kill -TERM $rpids 2>/dev/null || true

# Pause all player automatically
sxmo_playerctl.sh pause_all
