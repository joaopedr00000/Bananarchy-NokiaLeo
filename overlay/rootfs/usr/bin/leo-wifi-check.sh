#!/bin/sh
# Only recover the active station. Leave hotspots and manually assigned IPs alone.
set -eu
export LC_ALL=C
if [ "${1:-}" = cellular ]; then
  # QMI control port (qrtr0) and the data interface may have different names.
  for family in -4 -6; do
    ip "$family" route show default | grep -Eq 'dev (wwan|rmnet|bam-dmux|ppp|usb_rmnet)' && exit 0
  done
  exit 2
fi
dev=$(nmcli -t -f DEVICE,TYPE,STATE dev status | awk -F: '$2=="wifi" && $3=="connected"{print $1;exit}')
[ -n "$dev" ] || exit 1
uuid=$(nmcli -g GENERAL.CON-UUID dev show "$dev")
[ -n "$uuid" ] || exit 1
[ "$(nmcli -g 802-11-wireless.mode con show uuid "$uuid")" != ap ] || exit 1
has_route() {
  ip -4 route show default dev "$dev" | grep -q '^default' ||
  ip -6 route show default dev "$dev" | grep -q '^default'
}
has_dns() {
  nmcli -g IP4.DNS,IP6.DNS dev show "$dev" | grep -q '[0-9a-fA-F]'
}
if [ "$(nmcli -g ipv4.method con show uuid "$uuid")" = auto ]; then
  nmcli con modify uuid "$uuid" connection.autoconnect yes connection.autoconnect-retries 0 \
    802-11-wireless.powersave 2 ipv4.dhcp-client-id mac ipv4.route-metric 50 ipv4.dns-priority 40
  if ! has_route || ! has_dns; then
    nmcli --wait 45 con up uuid "$uuid" ifname "$dev" >/dev/null
  fi
fi
has_route || exit 2
has_dns || exit 3
# Let NetworkManager restart its caching resolver after suspend or an AP change.
if ! timeout 5 getent hosts example.org >/dev/null 2>&1; then
  nmcli general reload dns-full >/dev/null
  timeout 6 getent hosts example.org >/dev/null 2>&1 || exit 3
fi
