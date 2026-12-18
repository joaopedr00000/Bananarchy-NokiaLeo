#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Synchronize kernel rfkill and NetworkManager radio state.
set -u
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
RFKILL="${BANANARCHY_RFKILL:-rfkill}"
NMCLI="${BANANARCHY_NMCLI:-nmcli}"
AIRPLANE_FLAG="${BANANARCHY_AIRPLANE_FLAG:-/run/bananarchy/airplane-mode}"
WIFI_STATE_FILE="${BANANARCHY_WIFI_STATE_FILE:-/home/user/.config/sxmo/wifi_enabled}"
persist_state() {
  [ "${BANANARCHY_WIFI_PERSIST:-1}" = 1 ] || return 0
  state_dir="$(dirname "$WIFI_STATE_FILE")"
  mkdir -p "$state_dir" || return 1
  tmp="$WIFI_STATE_FILE.tmp.$$"
  printf '%s\n' "$1" > "$tmp" || { rm -f "$tmp"; return 1; }
  chmod 0644 "$tmp" || { rm -f "$tmp"; return 1; }
  chown user:user "$tmp" 2>/dev/null || true
  mv -f "$tmp" "$WIFI_STATE_FILE"
}
on() {
  if [ -e "$AIRPLANE_FLAG" ]; then
    printf 'bananarchy: Wi-Fi is disabled while Airplane Mode is active\n' >&2
    return 1
  fi
  "$RFKILL" unblock wlan || "$RFKILL" unblock wifi || return 1
  # Unblocking rfkill alone does not clear NetworkManager's persisted WifiEnabled=false.
  if command -v "$NMCLI" >/dev/null 2>&1; then
    LC_ALL=C "$NMCLI" --wait 10 radio wifi on || return 1
  fi
}
off() {
  if command -v "$NMCLI" >/dev/null 2>&1; then
    LC_ALL=C "$NMCLI" --wait 10 radio wifi off || true
  fi
  "$RFKILL" block wlan
}
case "${1:-}" in
  on) on && persist_state 1 ;;
  off) off && persist_state 0 ;;
  restore)
    [ -r "$WIFI_STATE_FILE" ] || exit 0
    IFS= read -r wifi_state < "$WIFI_STATE_FILE" || exit 1
    case "$wifi_state" in
      1|on|ON|yes|YES|true|TRUE) on ;;
      0|off|OFF|no|NO|false|FALSE) off ;;
      *) printf 'bananarchy: invalid saved Wi-Fi state\n' >&2; exit 1 ;;
    esac
    ;;
  *)
    if [ "$(LC_ALL=C "$NMCLI" radio wifi 2>/dev/null)" = enabled ]; then
      off && persist_state 0
    else
      on && persist_state 1
    fi ;;
esac
