#!/bin/sh
# Wait for a grace period after screen-off, then enter deep standby once (U2).
# The write to /sys/power/state blocks until resume, so this job exits after
# one suspend cycle; sxmo_hook_unlock.sh/postwake.sh cancel it on wake.
[ -f /etc/bananarchy-no-deep-standby ] && exit 0
sleep "${BANANARCHY_SUSPEND_GRACE:-60}"
br=1
[ -r /sys/class/backlight/backlight/brightness ] && \
  { read -r br < /sys/class/backlight/backlight/brightness 2>/dev/null || br=1; }
case "$br" in ''|*[!0-9]*) br=1 ;; esac
[ "$br" -eq 0 ] || exit 0
exec /usr/bin/bananarchy-deep-standby.sh
