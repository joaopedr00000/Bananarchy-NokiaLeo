#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Synchronize kernel rfkill and NetworkManager radio state.
set -u
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
AIRPLANE_FLAG="${BANANARCHY_AIRPLANE_FLAG:-/run/bananarchy/airplane-mode}"
on() {
  if [ -e "$AIRPLANE_FLAG" ]; then
    printf 'bananarchy: Wi-Fi is disabled while Airplane Mode is active\n' >&2
    return 1
  fi
  rfkill unblock wlan || rfkill unblock wifi || return 1
  # Unblocking rfkill alone does not clear NetworkManager's persisted WifiEnabled=false.
  if command -v nmcli >/dev/null 2>&1; then
    LC_ALL=C nmcli --wait 10 radio wifi on || return 1
  fi
}
off() {
  if command -v nmcli >/dev/null 2>&1; then
    LC_ALL=C nmcli --wait 10 radio wifi off || true
  fi
  rfkill block wlan
}
case "${1:-}" in
  on) on ;;
  off) off ;;
  *)
    if [ "$(LC_ALL=C nmcli radio wifi 2>/dev/null)" = enabled ]; then off; else on; fi ;;
esac
