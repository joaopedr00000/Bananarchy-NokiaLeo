#!/bin/sh
# configversion: 6363277a2c0b710bfa69218635da22d0
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

# U2: cancel a pending deep-standby job after resume.
if [ -r /tmp/bananarchy_autosuspend.pid ]; then
  read -r _as_pid < /tmp/bananarchy_autosuspend.pid 2>/dev/null || _as_pid=""
  [ -n "$_as_pid" ] && kill "$_as_pid" 2>/dev/null || true
  rm -f /tmp/bananarchy_autosuspend.pid
fi

if [ -z "$SXMO_NO_MODEM" ]; then
  MMCLI="$(mmcli -m any -J 2>/dev/null)"
  if [ -z "$MMCLI" ]; then
    sxmo_notify_user.sh "Modem crashed! 30s recovery."
    sxmo_wakelock.sh lock sxmo_modem_crashed 30s
  fi
fi

# Add here whatever you want to do
