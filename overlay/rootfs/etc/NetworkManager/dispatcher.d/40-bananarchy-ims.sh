#!/bin/sh
# Notify bananarchy-imsd on interface up/down/connectivity changes without blocking NM.
IFACE="${1:-any}"
EVENT="${2:-change}"
IMS_STATE="${BANANARCHY_IMS_STATE_PATH:-/run/bananarchy/ims/state.env}"

case "$EVENT" in
  dhcp4-change|dhcp6-change|connectivity-change)
    if [ -r "$IMS_STATE" ] && \
       grep -q '^VOLTE_ACTIVE=0$' "$IMS_STATE" 2>/dev/null && \
       grep -q '^VOWIFI_ACTIVE=0$' "$IMS_STATE" 2>/dev/null; then
      exit 0
    fi
    ;;
esac

case "$EVENT" in
  up|down|connectivity-change|dhcp4-change|dhcp6-change)
    case "$IFACE" in
      wlan*|wwan*|rmnet*|tun_ims)
        /usr/bin/bananarchy-imsctl notify "$IFACE" "$EVENT" >/dev/null 2>&1 &
        ;;
    esac
    ;;
esac
exit 0
