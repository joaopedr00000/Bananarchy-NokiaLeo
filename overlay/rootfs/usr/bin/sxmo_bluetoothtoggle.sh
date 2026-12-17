#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

if [ "$(id -u)" != "0" ]; then
  exec doas -n /usr/bin/sxmo_bluetoothtoggle.sh "$@"
fi

. sxmo_common.sh

on() {
  if [ -e "${BANANARCHY_AIRPLANE_FLAG:-/run/bananarchy/airplane-mode}" ]; then
    printf 'bananarchy: Bluetooth is disabled while Airplane Mode is active\n' >&2
    return 1
  fi
  rfkill unblock bluetooth
  modprobe -q uhid hidp uinput rfcomm bnep xpad af_alg algif_hash algif_skcipher algif_rng algif_aead 2>/dev/null || true
  chgrp input /dev/uinput 2>/dev/null || true
  chmod 0660 /dev/uinput 2>/dev/null || true

  if [ -d /run/systemd/system ]; then
    systemctl start bluetooth
    systemctl enable bluetooth
  else
    rc-service bluetooth start
    rc-update add bluetooth
  fi
  sleep 0.4
  if [ -s /etc/bananarchy/bt_mac ] && [ -x /usr/bin/bananarchy-engmenu-ctl ]; then
    /usr/bin/bananarchy-engmenu-ctl apply-boot >/dev/null 2>&1 || true
  fi
  timeout 2 bluetoothctl power on >/dev/null 2>&1 || true
  /usr/bin/bananarchy-bt-le-enable.sh >/dev/null 2>&1 || true
  timeout 2 /usr/bin/btmgmt -i hci0 class 2 3 >/dev/null 2>&1 || true

  bt_name=""
  if [ -r /home/user/.config/sxmo/bt_name ]; then
    IFS= read -r bt_name < /home/user/.config/sxmo/bt_name 2>/dev/null || true
  fi
  if [ -z "$bt_name" ]; then
    bt_name="$(hostname 2>/dev/null || cat /etc/hostname 2>/dev/null || printf "Bananarchy")"
  fi
  if [ -n "$bt_name" ]; then
    timeout 2 bluetoothctl system-alias "$bt_name" >/dev/null 2>&1 || true
  fi

  bt_disc="0"
  if [ -r /home/user/.config/sxmo/bt_discoverable ]; then
    IFS= read -r bt_disc < /home/user/.config/sxmo/bt_discoverable 2>/dev/null || true
  fi
  timeout 2 bluetoothctl pairable-timeout 0 >/dev/null 2>&1 || true
  timeout 2 bluetoothctl pairable on >/dev/null 2>&1 || true
  timeout 2 bluetoothctl discoverable-timeout 60 >/dev/null 2>&1 || true
  case "$bt_disc" in
    1|on|ON|yes|YES|true|TRUE)
      timeout 2 bluetoothctl discoverable on >/dev/null 2>&1 || true
      ;;
    *)
      timeout 2 bluetoothctl discoverable off >/dev/null 2>&1 || true
      ;;
  esac

  mkdir -p /home/user/.config/sxmo
  printf '1\n' > /home/user/.config/sxmo/bt_enabled
  chown 10000:10000 /home/user/.config/sxmo /home/user/.config/sxmo/bt_enabled 2>/dev/null || true
  /usr/bin/bananarchy-bt-obex start >/dev/null 2>&1 || true
}

off() {
  if [ -r /tmp/bananarchy_bt_obex.pid ]; then
    _obpid="$(head -n1 /tmp/bananarchy_bt_obex.pid 2>/dev/null || true)"
    if [ -n "$_obpid" ] && kill -0 "$_obpid" 2>/dev/null; then
      /usr/bin/bananarchy-bt-obex stop >/dev/null 2>&1 || true
    fi
  fi
  if pidof -s bluetoothd >/dev/null 2>&1; then
    timeout 2 bluetoothctl disconnect >/dev/null 2>&1 || true
    timeout 2 /usr/bin/btmgmt -i hci0 power off >/dev/null 2>&1 || true
    if [ -d /run/systemd/system ]; then
      systemctl stop bluetooth
      systemctl disable bluetooth
    else
      rc-service bluetooth stop
      rc-update del bluetooth
    fi
    btpid="$(pidof -s bluetoothd 2>/dev/null || true)"
    if [ -n "$btpid" ]; then
      kill -KILL $(pidof bluetoothd) 2>/dev/null || true
    fi
  fi
  rfkill block bluetooth
  rm -f /home/user/.config/sxmo/bt_enabled /tmp/bananarchy_bt_obex.pid /run/bananarchy/bt-obex/ctrl_ready /run/bananarchy/bt-obex/bt_state.tsv 2>/dev/null || true
}

case "${1:-toggle}" in
  on)
    on
    ;;
  off)
    off
    ;;
  status)
    if rfkill list bluetooth -no ID,SOFT,HARD | grep -vq " blocked" && pidof -s bluetoothd >/dev/null 2>&1; then
      echo "on"
    else
      echo "off"
    fi
    ;;
  *) # toggle
    if rfkill list bluetooth -no ID,SOFT,HARD | grep -vq " blocked" && pidof -s bluetoothd >/dev/null 2>&1; then
      off
    else
      on
    fi
    ;;
esac
