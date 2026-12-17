#!/bin/sh
# NetworkManager dispatcher: refresh or park NTP sources when connections change.
# The helper throttles and waits for chronyd, so run it without blocking NM.
case "${1:-}" in
  usb*) exit 0 ;;
esac

case "${2:-}" in
  down|vpn-down)
    /usr/bin/bananarchy-time-sync.sh network-down >/dev/null 2>&1 &
    ;;
  up|dhcp4-change|dhcp6-change|dns-change|connectivity-change|vpn-up)
    [ -e /run/bananarchy/airplane-mode ] && exit 0
    /usr/bin/bananarchy-time-sync.sh network-up >/dev/null 2>&1 &
    ;;
esac
exit 0
