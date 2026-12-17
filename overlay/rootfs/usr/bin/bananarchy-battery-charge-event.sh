#!/bin/sh
# Immediate charge-icon refresh on a USB/VBUS plug or unplug uevent.
#
# The battery hook's cache skips an unchanged state:percentage pair, and the
# charger's "online" / battery "status" sysfs attributes can still contain the
# old value when the uevent is delivered.  A plain `sxmo_hook_battery.sh udev`
# therefore leaves the status bar icon unchanged at exactly the moment the
# user plugs or unplugs the cable.  Force the icon once immediately, then
# re-read sysfs after a short delay.  The lock coalesces the burst of uevents
# that the PM8916 charger emits for a single plug/unplug.
set -u

HOOK="${BANANARCHY_BATTERY_HOOK:-/usr/share/sxmo/default_hooks/sxmo_hook_battery.sh}"
LOCK="${BANANARCHY_BATTERY_LOCK:-/run/bananarchy-battery-charge.lock}"
SEQ="${BANANARCHY_BATTERY_SEQ:-${LOCK}.seq}"
DELAY="${BANANARCHY_BATTERY_RECHECK_DELAY:-2}"

export DISPLAY="${DISPLAY:-:0}"
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/10000}"
export HOME="${HOME:-/home/user}"
export SXMO_WM="${SXMO_WM:-dwm}"
export SXMO_STATUS_NAME="${SXMO_STATUS_NAME:-default}"

force_refresh() {
  if command -v timeout >/dev/null 2>&1; then
    timeout 5 "$HOOK" force 9>&- >/dev/null 2>&1 || true
  else
    "$HOOK" force 9>&- >/dev/null 2>&1 || true
  fi
}

printf '%s-%s\n' "$(date +%s 2>/dev/null || echo 0)" "$$" > "$SEQ" 2>/dev/null || true
force_refresh

exec 9>"$LOCK" 2>/dev/null || exit 0
if ! flock -n 9 2>/dev/null; then
  exit 0
fi
(
  _iter=0
  while [ "$_iter" -lt 4 ]; do
    _seq1=""
    [ -r "$SEQ" ] && { IFS= read -r _seq1 < "$SEQ" 2>/dev/null || _seq1=""; }
    sleep "$DELAY" 2>/dev/null || true
    force_refresh
    _seq2=""
    [ -r "$SEQ" ] && { IFS= read -r _seq2 < "$SEQ" 2>/dev/null || _seq2=""; }
    [ "$_seq1" = "$_seq2" ] && break
    _iter=$((_iter + 1))
  done
) </dev/null >/dev/null 2>&1 &
exit 0
