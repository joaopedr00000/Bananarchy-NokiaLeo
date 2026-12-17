#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

export HOME="${HOME:-/home/user}"
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/10000}"
export PATH="${XDG_CONFIG_HOME:-$HOME/.config}/sxmo/hooks:/usr/share/sxmo/default_hooks:/usr/local/bin:/usr/bin:/bin:/sbin:/usr/sbin:$PATH"

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

set -e

REQ_SIM_SLOT="${SXMO_SIM_SLOT:-}"
FORCE_BLACKBOX="${SXMO_FORCE_BLACKBOX:-0}"
CALLSCREEN_FIFO="${BANANARCHY_CALLSCREEN_FIFO:-/tmp/dwm_plugin_callscreen.fifo}"
while [ $# -gt 0 ]; do
  case "$1" in
    --sim)
      REQ_SIM_SLOT="${2:-}"
      shift 2
      ;;
    --blackbox)
      FORCE_BLACKBOX=1
      shift
      ;;
    --)
      shift
      break
      ;;
    *)
      break
      ;;
  esac
done

resolve_sim_state() {
  UIM_ST=""
  if [ -r /tmp/sxmo_sim_slots ]; then
    UIM_ST="$(cat /tmp/sxmo_sim_slots 2>/dev/null || true)"
  fi
  if [ -z "$UIM_ST" ]; then
    UIM_ST="$(doas -n /usr/libexec/msm-modem-uim-selection slots 2>/dev/null || /usr/libexec/msm-modem-uim-selection slots 2>/dev/null || true)"
  fi
  PRIM_SLOT="$(printf "%s\n" "$UIM_ST" | awk -F= '/^PRIMARY_GW_SLOT=/ {print $2; exit}')"
  SEC_SLOT="$(printf "%s\n" "$UIM_ST" | awk -F= '/^SECONDARY_GW_SLOT=/ {print $2; exit}')"
  PREF_SLOT="$(printf "%s\n" "$UIM_ST" | awk -F= '/^PREFERRED_SLOT=/ {print $2; exit}')"
  DUAL_ACTIVE="$(printf "%s\n" "$UIM_ST" | awk -F= '/^DUAL_SIM_ACTIVE=/ {print $2; exit}')"
  [ -n "$PRIM_SLOT" ] || PRIM_SLOT="1"
  [ -n "$SEC_SLOT" ] || SEC_SLOT="0"
  [ -n "$PREF_SLOT" ] || PREF_SLOT="$PRIM_SLOT"
  [ -n "$DUAL_ACTIVE" ] || DUAL_ACTIVE="0"
}

is_emergency_number() {
  case "$1" in
    112|911|999|000|110|118|119|998) return 0 ;;
    *) return 1 ;;
  esac
}

ims_read_kv() {
  awk -F= -v k="$1" '$1 == k { gsub(/\047/, "", $2); print $2; exit }' "$2" 2>/dev/null || true
}

ims_should_prefer_userspace() {
  _slot="$1"
  _emerg="$2"
  _st="${BANANARCHY_IMS_STATE_PATH:-/run/bananarchy/ims/state.env}"
  _cf="${BANANARCHY_IMS_CONF_PATH:-/etc/bananarchy/ims.conf}"
  [ -r "$_st" ] || return 1
  IMS_VOWIFI_REG="$(ims_read_kv VOWIFI_REGISTERED "$_st")"
  IMS_VOLTE_REG="$(ims_read_kv VOLTE_REGISTERED "$_st")"
  IMS_VOLTE_BACK="$(ims_read_kv VOLTE_BACKEND "$_st")"
  IMS_NET4G="$(ims_read_kv NETWORK_4G_ONLY "$_st")"
  IMS_SIM="$(ims_read_kv VOWIFI_SIM "$_st")"
  IMS_WFC_PREF="$(ims_read_kv wfc_preference "$_cf")"
  [ -n "$IMS_SIM" ] || IMS_SIM="1"
  [ -n "$IMS_WFC_PREF" ] || IMS_WFC_PREF="cellular_preferred"
  if [ "$_emerg" = "1" ]; then
    return 1
  fi
  [ "$_slot" = "$IMS_SIM" ] || return 1
  if [ "$IMS_VOWIFI_REG" = "1" ]; then
    case "$IMS_WFC_PREF" in
      wifi_only|wifi_preferred) return 0 ;;
      *) [ "$IMS_NET4G" = "1" ] && return 0 ;;
    esac
  fi
  if [ "$IMS_VOLTE_BACK" = "userspace" ] && [ "$IMS_VOLTE_REG" = "1" ]; then
    return 0
  fi
  return 1
}

ims_dial_userspace() {
  _num="$1"
  _slot="$2"
  _ctl="${BANANARCHY_IMS_CTL:-/usr/bin/bananarchy-imsctl}"
  [ -x "$_ctl" ] || return 1
  _tag="VOWIFI${_slot}"
  [ "${IMS_VOWIFI_REG:-0}" = "1" ] || _tag="VOLTE${_slot}"
  _out_verb="OUTGOING"
  [ "${FORCE_BLACKBOX:-0}" = "1" ] && _out_verb="OUTGOING_BB"
  if [ -p "$CALLSCREEN_FIFO" ]; then
    printf "%s - %s %s\n" "$_out_verb" "$_num" "$_tag" > "$CALLSCREEN_FIFO" 2>/dev/null || true
  elif command -v xcallscreen >/dev/null 2>&1; then
    xcallscreen outgoing "-" "$_num" "$_tag" >/dev/null 2>&1 || true
  fi
  if [ "${FORCE_BLACKBOX:-0}" = "1" ]; then
    _out="$("$_ctl" call-dial-bb "$_num" 2>/dev/null || true)"
  else
    _out="$("$_ctl" call-dial "$_num" 2>/dev/null || true)"
  fi
  _cid="$(printf '%s\n' "$_out" | awk '/^OK / { print $2; exit }')"
  [ -n "$_cid" ] || return 1
  _safe_cid="$(printf '%s' "$_cid" | tr ':/' '__')"
  touch "$XDG_RUNTIME_DIR/sxmo_calls/${_safe_cid}.initiatedcall" 2>/dev/null || true
  if [ -p "$CALLSCREEN_FIFO" ]; then
    printf "%s %s %s %s\n" "$_out_verb" "$_cid" "$_num" "$_tag" > "$CALLSCREEN_FIFO" 2>/dev/null || true
  elif command -v xcallscreen >/dev/null 2>&1; then
    xcallscreen outgoing "$_cid" "$_num" "$_tag" >/dev/null 2>&1 || true
  fi
  sxmo_hook_dial.sh || true
  sxmo_modemaudio.sh setup_audio || true
  sxmo_hook_statusbar.sh state &
  return 0
}

dial_number() {
  NUMBER="$(printf "%s" "$1" | tr -cd '+0-9*#')"
  if [ -z "$NUMBER" ]; then
    return 1
  fi

  rm -f /tmp/sxmo_hangup_requested 2>/dev/null || true

  IS_EMERG=0
  is_emergency_number "$NUMBER" && IS_EMERG=1
  [ "$IS_EMERG" = "1" ] && FORCE_BLACKBOX=0
  OUT_VERB="OUTGOING"
  [ "$FORCE_BLACKBOX" = "1" ] && OUT_VERB="OUTGOING_BB"

  # on pinephone if you attempt to make a call while in a call, modem crashes
  if [ "$(cat /tmp/sxmo_active_call 2>/dev/null)" = "1" ] && sxmo_modemcall.sh list_active_calls | grep -q .; then
    sxmo_notify_user.sh "Cannot make call while in a call (for now)."
    return 0
  fi

  resolve_sim_state
  [ -f /tmp/sxmo_hangup_requested ] && return 0
  TARGET_SIM="$REQ_SIM_SLOT"

  # If 2 SIMs are active and no SIM was chosen yet, prompt via xcallscreen
  if [ -z "$TARGET_SIM" ] && [ "$DUAL_ACTIVE" = "1" ]; then
    if [ -p "$CALLSCREEN_FIFO" ]; then
      if [ "$FORCE_BLACKBOX" = "1" ]; then
        printf "PROMPT_SIM_BB %s\n" "$NUMBER" > "$CALLSCREEN_FIFO" 2>/dev/null || true
      else
        printf "PROMPT_SIM %s\n" "$NUMBER" > "$CALLSCREEN_FIFO" 2>/dev/null || true
      fi
      return 0
    elif command -v xcallscreen >/dev/null 2>&1; then
      xcallscreen >/dev/null 2>&1 || true
      return 0
    fi
    TARGET_SIM="$PREF_SLOT"
  fi
  [ -n "$TARGET_SIM" ] || TARGET_SIM="$PRIM_SLOT"

  if ims_should_prefer_userspace "$TARGET_SIM" "$IS_EMERG"; then
    if ims_dial_userspace "$NUMBER" "$TARGET_SIM"; then
      return 0
    fi
    [ "${IMS_WFC_PREF:-}" = "wifi_only" ] && {
      if command -v xcallscreen >/dev/null 2>&1; then
        xcallscreen ended >/dev/null 2>&1 || true
      fi
      sxmo_notify_user.sh --urgency=critical "VoWiFi call failed (wifi_only mode)"
      return 1
    }
  fi

  # Secondary GW SIM call via QMI VOICE sub=1
  if [ "$TARGET_SIM" = "$SEC_SLOT" ] && [ "$SEC_SLOT" != "0" ]; then
    sxmo_log "Attempting to dial on Secondary GW (SIM $TARGET_SIM): $NUMBER"
    if [ -p "$CALLSCREEN_FIFO" ]; then
      printf "%s - %s SIM%s\n" "$OUT_VERB" "$NUMBER" "$TARGET_SIM" > "$CALLSCREEN_FIFO" 2>/dev/null || true
    elif command -v xcallscreen >/dev/null 2>&1; then
      xcallscreen outgoing "-" "$NUMBER" >/dev/null 2>&1 || true
    fi
    if ! CALLID="$(doas -n /usr/libexec/msm-modem-uim-selection call-dial "$TARGET_SIM" "$NUMBER" 2>/dev/null || /usr/libexec/msm-modem-uim-selection call-dial "$TARGET_SIM" "$NUMBER" 2>/dev/null)"; then
      if [ ! -f /tmp/sxmo_hangup_requested ]; then
        if command -v xcallscreen >/dev/null 2>&1; then
          xcallscreen ended >/dev/null 2>&1 || true
        fi
        sxmo_notify_user.sh --urgency=critical "We failed to initiate call on SIM $TARGET_SIM"
        return 1
      fi
      return 0
    fi
    if [ -f /tmp/sxmo_hangup_requested ]; then
      doas -n /usr/libexec/msm-modem-uim-selection call-hangup "$CALLID" >/dev/null 2>&1 || true
      return 0
    fi
    rm -f "$XDG_RUNTIME_DIR/sxmo_calls/${CALLID}.terminated" \
      "$XDG_RUNTIME_DIR/sxmo_calls/${CALLID}.hangedupcall" \
      "$XDG_RUNTIME_DIR/sxmo_calls/${CALLID}.discardedcall" 2>/dev/null || true
    touch "$XDG_RUNTIME_DIR/sxmo_calls/${CALLID}.initiatedcall"
    if [ -p "$CALLSCREEN_FIFO" ]; then
      printf "%s %s %s SIM%s\n" "$OUT_VERB" "$CALLID" "$NUMBER" "$TARGET_SIM" > "$CALLSCREEN_FIFO" 2>/dev/null || true
    fi
    sxmo_hook_dial.sh || true
    sxmo_modemaudio.sh setup_audio || true
    sxmo_hook_statusbar.sh state &
    return 0
  fi

  sxmo_log "Attempting to dial (SIM $TARGET_SIM): $NUMBER"
  if [ -p "$CALLSCREEN_FIFO" ]; then
    printf "%s - %s SIM%s\n" "$OUT_VERB" "$NUMBER" "$TARGET_SIM" > "$CALLSCREEN_FIFO" 2>/dev/null || true
  elif command -v xcallscreen >/dev/null 2>&1; then
    xcallscreen outgoing "-" "$NUMBER" >/dev/null 2>&1 || true
  fi

  CALLID="$(
    mmcli -m any --voice-create-call="number=$NUMBER" 2>/dev/null |
    grep -Eo "Call/[0-9]+" |
    grep -oE "[0-9]+" || true
  )"
  if [ -z "$CALLID" ]; then
    mmcli -m any -e >/dev/null 2>&1 || true
    mmcli -m any --3gpp-register-home >/dev/null 2>&1 || true
    sleep 1
    [ -f /tmp/sxmo_hangup_requested ] && return 0
    CALLID="$(
      mmcli -m any --voice-create-call="number=$NUMBER" 2>/dev/null |
      grep -Eo "Call/[0-9]+" |
      grep -oE "[0-9]+" || true
    )"
  fi
  if [ -z "$CALLID" ]; then
    if [ ! -f /tmp/sxmo_hangup_requested ]; then
      if [ "$IS_EMERG" = "1" ] && [ "${IMS_VOWIFI_REG:-0}" = "1" ]; then
        if ims_dial_userspace "$NUMBER" "$TARGET_SIM"; then
          return 0
        fi
      fi
      if command -v xcallscreen >/dev/null 2>&1; then
        xcallscreen ended >/dev/null 2>&1 || true
      fi
      sxmo_notify_user.sh --urgency=critical "We failed to initiate call"
      return 1
    fi
    return 0
  fi

  if [ -f /tmp/sxmo_hangup_requested ]; then
    mmcli -m any -o "$CALLID" --hangup >/dev/null 2>&1 || true
    mmcli -m any --voice-delete-call="$CALLID" >/dev/null 2>&1 || true
    return 0
  fi

  # cleanup all dangling event files, ignore errors
  rm -f "$XDG_RUNTIME_DIR/sxmo_calls/$CALLID."* 2>/dev/null || true
  touch "$XDG_RUNTIME_DIR/sxmo_calls/${CALLID}.initiatedcall"
  sxmo_log "Starting call with CALLID: $CALLID"
  if [ -p "$CALLSCREEN_FIFO" ]; then
    printf "%s %s %s SIM%s\n" "$OUT_VERB" "$CALLID" "$NUMBER" "$TARGET_SIM" > "$CALLSCREEN_FIFO" 2>/dev/null || true
  elif command -v xcallscreen >/dev/null 2>&1; then
    xcallscreen outgoing "$CALLID" "$NUMBER" >/dev/null 2>&1 || true
  fi

  if ! mmcli -m any -o "$CALLID" --start >/dev/null 2>&1; then
    rm -f "$XDG_RUNTIME_DIR/sxmo_calls/$CALLID."* 2>/dev/null || true
    mmcli -m any --voice-delete-call="$CALLID" >/dev/null 2>&1 || true
    if [ ! -f /tmp/sxmo_hangup_requested ]; then
      if command -v xcallscreen >/dev/null 2>&1; then
        xcallscreen ended >/dev/null 2>&1 || true
      fi
      sxmo_notify_user.sh --urgency=critical "We failed to start the call"
      return 1
    fi
    return 0
  fi

  if [ -f /tmp/sxmo_hangup_requested ]; then
    mmcli -m any -o "$CALLID" --hangup >/dev/null 2>&1 || true
    mmcli -m any --voice-delete-call="$CALLID" >/dev/null 2>&1 || true
    rm -f "$XDG_RUNTIME_DIR/sxmo_calls/$CALLID."* 2>/dev/null || true
    return 0
  fi

  {
    mkdir -p "$SXMO_LOGDIR" &&
      printf "%s\tcall_start\t%s\t[SIM %s]\n" "$(date +%FT%H:%M:%S%z)" "$NUMBER" "$TARGET_SIM" >> "$SXMO_LOGDIR/modemlog.tsv"
  } 2>/dev/null || true

  sxmo_log "Invoking dial hook"
  sxmo_hook_dial.sh || true
  sxmo_modemaudio.sh setup_audio || true
  sxmo_hook_statusbar.sh state &
}

dial_ussd() {
  USSD="$1"
  sxmo_log "Dialling USSD: $USSD"
  SIM_ARG=""
  if [ -n "$REQ_SIM_SLOT" ]; then
    SIM_ARG="--sim $REQ_SIM_SLOT"
  fi
  # shellcheck disable=SC2086
  OUTPUT="$(doas -n /usr/libexec/msm-modem-uim-selection ussd initiate $SIM_ARG "$USSD" 2>/dev/null || /usr/libexec/msm-modem-uim-selection ussd initiate $SIM_ARG "$USSD" 2>/dev/null || true)"
  if [ -z "$OUTPUT" ]; then
    DBUS_MODEM="$(mmcli -J -L 2>/dev/null | jq -r '."modem-list"[]' 2>/dev/null | head -n1)"
    MM_BUS="org.freedesktop.ModemManager1"
    USSD_IFACE="org.freedesktop.ModemManager1.Modem.Modem3gpp.Ussd"
    if [ -n "$DBUS_MODEM" ]; then
      OUTPUT="$(busctl --json=short call "$MM_BUS" "$DBUS_MODEM" "$USSD_IFACE" Initiate "s" "$USSD" 2>/dev/null | jq -r '.data[]' 2>/dev/null || true)"
    fi
  fi
  if [ -n "$OUTPUT" ]; then
    sxmo_notify_user.sh "USSD ($USSD): $OUTPUT"
  else
    sxmo_notify_user.sh --urgency=critical "USSD request failed ($USSD)"
  fi
}

dial_menu() {
  if [ -n "${DISPLAY:-}" ] && command -v xdialer >/dev/null 2>&1; then
    exec xdialer
  fi

  # Initial menu with recently contacted people
  [ -r /usr/share/sxmo/bananarchy-i18n.sh ] && . /usr/share/sxmo/bananarchy-i18n.sh || { ba_tr() { printf '%s\n' "$1"; }; ba_tr_n() { [ "${3:-1}" = "1" ] && printf '%s\n' "$1" || printf '%s\n' "$2"; }; }
  lbl_number="$(ba_tr "Number")"
  lbl_close="$(ba_tr "Close Menu")"
  lbl_more="$(ba_tr "More contacts")"
  lbl_ussd="$(ba_tr "Dial USSD")"

  NUMBER="$(
    grep . <<EOF | sxmo_dmenu.sh -p "$lbl_number" -i
$lbl_close
$lbl_more
$(sxmo_contacts.sh --no-groups)
EOF
  )"

  # Submenu with all contacts
  if [ "$NUMBER" = "$lbl_more" ]; then
    NUMBER="$(
      grep . <<EOF | sxmo_dmenu.sh -p "$lbl_number" -i
$lbl_close
$(sxmo_contacts.sh --all --no-groups)
EOF
    )"

  # USSD submenu
  elif [ "$NUMBER" = "$lbl_ussd" ] || [ "$NUMBER" = "Dial USSD" ]; then
    NUMBER="$(
      grep . <<EOF | sxmo_dmenu.sh -p "$lbl_number" -i
$lbl_close
EOF
    )"

    dial_ussd "$NUMBER"
    exit 0
  fi

  [ "$NUMBER" = "$lbl_close" ] && NUMBER=""
  NUMBER="$(printf "%s\n" "$NUMBER" | cut -d: -f2 | tr -d -- '- ')"
  if [ -z "$NUMBER" ] || [ "$NUMBER" = "CloseMenu" ]; then
    exit 0
  fi

  dial_number "$NUMBER"
}

if [ -n "${1:-}" ]; then
  case "$1" in
    \**\#|\#*\#)
      dial_ussd "$1"
      ;;
    *)
      dial_number "$1"
      ;;
  esac
else
  dial_menu
fi
