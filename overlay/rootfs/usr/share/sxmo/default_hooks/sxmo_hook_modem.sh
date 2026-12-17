#!/bin/sh
# configversion: 5af98b088d38ff15338bc0e0a9fe9d33
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# This hook is called when the ModemManager1.Modem signals a StateChanged

# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

# see networkmanager documentation for state names
# oldstate="$1"
newstate="$2"
# reason="$3" # 0 or 1

sxmo_debug "$2 (old: $1 [reason: $3])"

open_sim_unlock_ui() {
  (
    uim_st="$(doas -n /usr/libexec/msm-modem-uim-selection status 2>/dev/null || /usr/libexec/msm-modem-uim-selection status 2>/dev/null || true)"
    if printf "%s\n" "$uim_st" | grep -q "^MODEM_AVAILABLE=1$"; then
      if ! printf "%s\n" "$uim_st" | grep -qE "SLOT[12]_PIN1_STATE=(enabled-not-verified|blocked)|SLOT[12]_APP_STATE=(pin1|puk1)"; then
        sxmo_log "QMI UIM reports no SIM requires PIN/PUK; skipping unlock UI."
        exit 0
      fi
    fi
    i=0
    while [ "$i" -lt 40 ] && [ ! -p /tmp/dwm_plugin_modem.fifo ]; do
      sleep 0.2
      i=$((i + 1))
    done
    if command -v xmodem >/dev/null 2>&1; then
      DISPLAY="${DISPLAY:-:0}" xmodem unlock >/dev/null 2>&1 &
    elif ! pgrep -f "sxmo_unlocksim.sh" >/dev/null; then
      sxmo_unlocksim.sh &
    fi
  ) &
}

case "$newstate" in
  "locked")
    sxmo_log "State is locked. Opening SIM PIN/PUK unlock dialog."
    open_sim_unlock_ui
    ;;
  "failed")
    sxmo_log "State is failed. Checking QMI UIM status for SIM2/PIN lock."
    (
      uim_st="$(doas -n /usr/libexec/msm-modem-uim-selection status 2>/dev/null || /usr/libexec/msm-modem-uim-selection status 2>/dev/null || true)"
      if printf "%s\n" "$uim_st" | grep -qE "SLOT[12]_PIN1_STATE=(enabled-not-verified|blocked)|SLOT[12]_APP_STATE=(pin1|puk1)"; then
        sxmo_log "QMI UIM reports locked SIM while ModemManager state is failed; opening unlock UI."
        open_sim_unlock_ui
      elif printf "%s\n" "$uim_st" | grep -qE "SLOT[12]_STATE=(present|error)" && printf "%s\n" "$uim_st" | grep -q "^PRIMARY_GW_SLOT=0$"; then
        now_ts="$(date +%s 2>/dev/null || echo 0)"
        last_ts="$(cat /tmp/sxmo_modem_reprov.stamp 2>/dev/null || echo 0)"
        if [ $((now_ts - last_ts)) -ge 25 ]; then
          echo "$now_ts" > /tmp/sxmo_modem_reprov.stamp
          sxmo_log "Unprovisioned SIM detected in failed state; running msm-modem-uim-selection boot."
          doas -n /usr/libexec/msm-modem-uim-selection boot >/dev/null 2>&1 || true
          sxmo_hook_statusbar.sh modem >/dev/null 2>&1 || true
        fi
      fi
    ) &
    ;;
  "disabled")
    sxmo_log "State is disabled. Enabling modem and registering on network."
    (
      mmcli -m any -e >/dev/null 2>&1 || true
      sleep 1
      mmcli -m any --3gpp-register-home >/dev/null 2>&1 || true
      sxmo_hook_statusbar.sh modem >/dev/null 2>&1 || true
    ) &
    ;;
  "enabling")
    sxmo_log "State is enabling. Clearing stale call files."
    rm "$XDG_RUNTIME_DIR"/sxmo_calls/* 2>/dev/null || true
    rm -f "$SXMO_NOTIFDIR"/incomingcall* 2>/dev/null || true
    ;;
  "enabled")
    sxmo_log "State is enabled. Requesting 3GPP network registration."
    (
      mmcli -m any --3gpp-register-home >/dev/null 2>&1 || true
      sxmo_hook_statusbar.sh modem >/dev/null 2>&1 || true
    ) &
    ;;
  "registered"|"connected")
    sxmo_log "State is $newstate. Checking for calls and messages."

    # kill the pin-entry dmenu if still open
    pkill -f sxmo_unlocksim.sh 2>/dev/null || true

    if [ -x /usr/bin/bananarchy-power-policy.sh ]; then
      /usr/bin/bananarchy-power-policy.sh modem-ready >/dev/null 2>&1 &
    fi
    if [ -x /usr/bin/bananarchy-imsctl ]; then
      /usr/bin/bananarchy-imsctl notify modem "$newstate" >/dev/null 2>&1 &
    fi

    sxmo_modem.sh checkforfinishedcalls
    sxmo_modem.sh checkforincomingcalls
    sxmo_modem.sh checkfornewtexts
    sxmo_modem.sh checkforstucksms
    if [ -f "${SXMO_MMS_BASE_DIR:-"$HOME"/.mms/modemmanager}/mms" ]; then
      sxmo_mms.sh checkforlostmms
    fi
    ;;
esac
