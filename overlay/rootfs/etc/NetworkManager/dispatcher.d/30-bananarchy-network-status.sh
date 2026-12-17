#!/bin/sh
# NetworkManager dispatcher: replace sxmo_networkmonitor's long-lived
# "nmcli device monitor" with event-driven Sxmo network/statusbar hooks.
# The helper re-executes as the X session user so status files stay owned by
# user:user. Double-fork so NetworkManager never waits for shell hooks.
is_screen_dark() {
  _lid="${BANANARCHY_LID_STATE:-/run/bananarchy/lid-state}"
  _blp="${BANANARCHY_BL_POWER_PATH:-/sys/class/backlight/backlight/bl_power}"
  _br="${BANANARCHY_BR_PATH:-/sys/class/backlight/backlight/brightness}"
  if [ -r "$_lid" ]; then
    _ls=""
    read -r _ls < "$_lid" 2>/dev/null || _ls=""
    [ "$_ls" = "closed" ] && return 0
  fi
  if [ -r "$_blp" ]; then
    _bp=""
    read -r _bp < "$_blp" 2>/dev/null || _bp=""
    [ -n "$_bp" ] && [ "$_bp" -ne 0 ] 2>/dev/null && return 0
  fi
  if [ -r "$_br" ]; then
    _bv=""
    read -r _bv < "$_br" 2>/dev/null || _bv=""
    [ -n "$_bv" ] && [ "$_bv" -le 0 ] 2>/dev/null && return 0
  fi
  return 1
}

case "${2:-}" in
  up|down|pre-up|pre-down|vpn-up|vpn-down|vpn-pre-up|vpn-pre-down) ;;
  connectivity-change|dhcp4-change|dhcp6-change|dns-change)
    is_screen_dark && exit 0
    ;;
  *) exit 0 ;;
esac
( su user -s /bin/sh -c \
    "/usr/bin/bananarchy-network-event.sh '$1' '$2'" \
    >/dev/null 2>&1 & ) 2>/dev/null || true
exit 0
