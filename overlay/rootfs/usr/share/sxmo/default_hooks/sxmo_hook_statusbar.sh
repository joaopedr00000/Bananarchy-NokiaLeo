#!/bin/sh
# configversion: bcbb01ae41a24f018e11f41c6b2668c6
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# we disable shellcheck SC2154 (unreferenced variable used)
# shellcheck disable=SC2154

if [ "${1:-}" = "periodics" ]; then
  [ -f /tmp/bananarchy_screen_locked ] && exit 0
  if [ -r /sys/class/backlight/backlight/brightness ]; then
    read -r _br < /sys/class/backlight/backlight/brightness 2>/dev/null || _br=1
    case "$_br" in ''|0|-*) exit 0 ;; esac
  fi
fi

# include common definitions
# shellcheck source=configs/default_hooks/sxmo_hook_icons.sh
if [ "${1:-}" != "time" ]; then
  . sxmo_hook_icons.sh
fi
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

# You can modify the statusbar ordering and feel here.
# Note that order number runs from 0 (far left) to 100 (far
# right). Our preference is to have "static" icons on the
# right and "variable" icons (that come and go) on the left.

set_time() {
  unset TZ
  _time_val=" $(date "+${SXMO_STATUS_DATE_FORMAT:-%H:%M}")"
  _time_dir="${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo_status/${SXMO_STATUS_NAME:-default}"
  if [ -d "$_time_dir" ]; then
    _time_file="$_time_dir/099-time"
    _old_time=""
    [ -r "$_time_file" ] && { IFS= read -r _old_time < "$_time_file" 2>/dev/null || _old_time=""; }
    if [ "$_old_time" != "$_time_val" ]; then
      printf '%s\n' "$_time_val" > "${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo_status/.time.$$" && \
        mv -f "${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo_status/.time.$$" "$_time_file"
    fi
  else
    sxmobar -a time 99 "$_time_val"
  fi
}

set_state() {
  if [ ! -f "$SXMO_STATE" ]; then
    return
  fi

  if sxmo_jobs.sh running proximity_lock -q; then
    sxmobar -a -e bold -f orange state 90 "$icon_state_proximity" # circle with dot
    return
  fi

  cur_state=""
  read -r cur_state < "$SXMO_STATE" 2>/dev/null || true
  case "$cur_state" in
    screenoff)
      sxmobar -a -e bold -f red state 90 "$icon_state_screenoff" # filled circle
      ;;
    lock)
      sxmobar -a -e bold -f red state 90 "$icon_state_lock" # open circle with slash
      ;;
    unlock)
      sxmobar -d state
      ;;
  esac
}

# from right to left: indicate signal, technologies, mm state
set_modem() {
  _run_dir="${BANANARCHY_RUNDIR:-/run/bananarchy}"
  if [ -e "$_run_dir/airplane-mode" ]; then
    sxmobar -a -f orange -b default -t normal modem-state 10 "${icon_pln:-󰀝}"
    sxmobar -d modem-tech 2>/dev/null || true
    sxmobar -d modem-signal 2>/dev/null || true
    sxmobar -d ims-status 2>/dev/null || true
    return
  fi
  if [ -e "$_run_dir/cell-off" ]; then
    sxmobar -a -f orange -b default -t normal modem-state 10 "$icon_modem_disabled"
    sxmobar -d modem-tech 2>/dev/null || true
    sxmobar -d modem-signal 2>/dev/null || true
    return
  fi
  MMCLI="$(mmcli -m any -J 2>/dev/null)"

  bgcolor=default
  fgcolor=default
  style=normal

  if [ -z "$MMCLI" ]; then
    MODEMSTATE="nomodem"
  else
    MODEMSTATE="$(printf %s "$MMCLI" | jq -r .modem.generic.state)"
  fi

  if [ "$MODEMSTATE" = "failed" ] || [ "$MODEMSTATE" = "nomodem" ]; then
    uim_st="$(doas -n /usr/libexec/msm-modem-uim-selection status 2>/dev/null || /usr/libexec/msm-modem-uim-selection status 2>/dev/null || true)"
    if printf "%s\n" "$uim_st" | grep -qE "SLOT[12]_PIN1_STATE=(enabled-not-verified|blocked)|SLOT[12]_APP_STATE=(pin1|puk1)"; then
      MODEMSTATE="locked"
    fi
  fi

  case "$MODEMSTATE" in
    nomodem)
      fgcolor=red
      MODEMSTATECMP="$icon_modem_nomodem"
      ;;
    locked)
      fgcolor=red
      MODEMSTATECMP="$icon_modem_locked"
      ;;
    initializing)
      fgcolor=red
      MODEMSTATECMP="$icon_modem_initializing"
      ;;
    disabled) # low power state
      fgcolor=red
      MODEMSTATECMP="$icon_modem_disabled"
      ;;
    disabling)
      fgcolor=red
      MODEMSTATECMP="$icon_modem_disabling"
      ;;
    enabling) # modem enabled but neither registered (cell) nor connected (data)
      fgcolor=red
      MODEMSTATECMP="$icon_modem_enabling"
      ;;
    enabled)
      fgcolor=red
      MODEMSTATECMP="$icon_modem_enabled"
      ;;
    searching) # i.e. registering
      fgcolor=red
      MODEMSTATECMP="$icon_modem_searching"
      ;;
    registered) # i.e. phone but no data
      fgcolor=orange
      MODEMSTATECMP="$icon_modem_registered"
      ;;
    connecting)
      fgcolor=orange
      MODEMSTATECMP="$icon_modem_connecting"
      ;;
    disconnecting) # i.e., going back to registered state
      fgcolor=orange
      MODEMSTATECMP="$icon_modem_disconnecting"
      ;;
    connected)
      MODEMSTATECMP="$icon_modem_connected"
      ;;
    *)
      # FAILED, UNKNOWN
      # see https://www.freedesktop.org/software/ModemManager/doc/latest/ModemManager/ModemManager-Flags-and-Enumerations.html#MMModemState
      fgcolor=red
      MODEMSTATECMP="$icon_modem_failed" # cell with !
      sxmo_log "WARNING: MODEMSTATE: $MODEMSTATE"
      ;;
  esac

  sxmobar -a -f "$fgcolor" -b "$bgcolor" -t "$style" \
    modem-state 10 "$MODEMSTATECMP"

  if [ "$MODEMSTATE" = nomodem ] || [ "$MODEMSTATE" = locked ] || [ "$MODEMSTATE" = failed ] || [ "$MODEMSTATE" = unknown ]; then
    sxmobar -d modem-tech
    sxmobar -d modem-signal
    return
  fi

  MODEMTECHCMP="$icon_modem_notech"
  bgcolor=default
  fgcolor=default
  style=normal

  # see https://www.freedesktop.org/software/ModemManager/api/latest/ModemManager-Flags-and-Enumerations.html#MMModemAccessTechnology
  USEDTECHS="$(printf %s "$MMCLI" | jq -r '.modem.generic."access-technologies"[]? // empty' 2>/dev/null)"
    case "$USEDTECHS" in
      *5gnr*)
        MODEMTECHCMP="$icon_modem_fiveg"
        ;;
      *lte*) # lte, lte_nb_iot, lte_cat_m
        MODEMTECHCMP="$icon_modem_fourg"
        ;;
      *umts*|*hsupa*|*hsdpa*|*1xrtt*|*evdo*)
        MODEMTECHCMP="$icon_modem_threeg"
        ;;
      *hspa_plus*)
        MODEMTECHCMP="$icon_modem_hspa_plus" # 3g
        ;;
      *hspa*)
        MODEMTECHCMP="$icon_modem_hspa" # 3g
        ;;
      *edge*)
        MODEMTECHCMP="E" # 2G+
        ;;
      *pots*)
        MODEMTECHCMP="P" # 0G
        ;;
      *gsm*) # gsm, gsm_compact
        MODEMTECHCMP="$icon_modem_twog"
        ;;
      *gprs*)
        MODEMTECHCMP="G" # 2G
        ;;
      *)
        sxmo_log "WARNING: USEDTECHS: $USEDTECHS"
        fgcolor=red
        ;;
    esac

  if [ "$MODEMSTATE" != failed ] && [ "$MODEMSTATE" != unknown ]; then
    sxmobar -a -f "$fgcolor" -b "$bgcolor" -t "$style" \
    modem-tech 11 "$MODEMTECHCMP"
  fi

  IMS_STATE_FILE="${BANANARCHY_IMS_STATE_PATH:-/run/bananarchy/ims/state.env}"
  IMS_BADGE=""
  if [ -r "$IMS_STATE_FILE" ]; then
    if grep -q '^VOWIFI_REGISTERED=1$' "$IMS_STATE_FILE" 2>/dev/null; then
      IMS_BADGE="VoWiFi"
    elif grep -q '^VOLTE_REGISTERED=1$' "$IMS_STATE_FILE" 2>/dev/null; then
      IMS_BADGE="VoLTE"
    fi
  fi
  if [ -n "$IMS_BADGE" ]; then
    sxmobar -a -f "$fgcolor" -b "$bgcolor" -t "$style" ims-status 13 "$IMS_BADGE"
  else
    sxmobar -d ims-status 2>/dev/null || true
  fi

  MODEMSIGNALCMP="$icon_modem_signal_0"
  bgcolor=default
  fgcolor=default
  style=normal

  case "$MODEMSTATE" in
    registered|connected|connecting|disconnecting)
      MODEMSIGNAL="$(printf %s "$MMCLI" | jq -r '.modem.generic."signal-quality".value // 0' 2>/dev/null)"
      case "$MODEMSIGNAL" in
        ''|*[!0-9]*) MODEMSIGNAL=0 ;;
      esac
      if [ "$MODEMSIGNAL" -lt 33 ]; then
        MODEMSIGNALCMP="$icon_modem_signal_1"
      elif [ "$MODEMSIGNAL" -lt 66 ]; then
        MODEMSIGNALCMP="$icon_modem_signal_2"
      else
        MODEMSIGNALCMP="$icon_modem_signal_3"
      fi
    ;;
  esac

  if [ "$MODEMSTATE" != failed ] && [ "$MODEMSTATE" != unknown ]; then
    sxmobar -a -f "$fgcolor" -b "$bgcolor" -t "$style" \
    modem-signal 12 "$MODEMSIGNALCMP"
  fi
}

# $1 = type (wifi, tun)
# $2 = interface name (wlan0, tun0)
set_wifi() {

  if /usr/sbin/rfkill list wifi 2>/dev/null | grep -q "yes"; then
    sxmobar -d wifi-status
    return
  fi

  CONN="$(nmcli -t con show --active)"

  if ! printf %b "$CONN" | cut -d':' -f3 | grep -q wireless; then
    sxmobar -a -f red wifi-status 30 "$icon_wifi_disconnected"
    return
  fi

  # we simply assume Hotspot as first bit of name
  # for hotspot as this is what we create.
  if printf %b "$CONN" | grep -q ^Hotspot; then
    sxmobar -a wifi-status 30 "$icon_wfh"
    return
  fi

  # if they have a vpn nmcli c shown --active should also list:
  # tun0              ef5fcce9-fdae-4ffe-a540-b16fc7b42852  tun   tun0
  if printf %b "$CONN" | cut -d':' -f3 | grep -q -E "^tun$|^wireguard$"; then
    wifivpn=1
  else
    wifivpn=0
  fi

  wifi_signal="$(nmcli -f IN-USE,SIGNAL,SSID device wifi list --rescan no 2>/dev/null | awk '/^\*/{if (NR!=1) {print $2}}')"
  if [ -z "$wifi_signal" ]; then
    icon_wif="$icon_wifi_signal_exclam"
  elif [ "$wifi_signal" -lt 20 ]; then
    if [ "$wifivpn" -eq 1 ]; then
      icon_wif="$icon_wifi_key_signal_0"
    else
      icon_wif="$icon_wifi_signal_0"
    fi
  elif [ "$wifi_signal" -lt 40 ]; then
    if [ "$wifivpn" -eq 1 ]; then
      icon_wif="$icon_wifi_key_signal_1"
    else
      icon_wif="$icon_wifi_signal_1"
    fi
  elif [ "$wifi_signal" -lt 60 ]; then
    if [ "$wifivpn" -eq 1 ]; then
      icon_wif="$icon_wifi_key_signal_2"
    else
      icon_wif="$icon_wifi_signal_2"
    fi
  elif [ "$wifi_signal" -lt 80 ]; then
    if [ "$wifivpn" -eq 1 ]; then
      icon_wif="$icon_wifi_key_signal_3"
    else
      icon_wif="$icon_wifi_signal_3"
    fi
  else
    if [ "$wifivpn" -eq 1 ]; then
      icon_wif="$icon_wifi_key_signal_4"
    else
      icon_wif="$icon_wifi_signal_4"
    fi
  fi

  sxmobar -a wifi-status 30 "$icon_wif"
}

# $1 = type (wifi, tun)
# $2 = interface name (wlan0, tun0)
set_ethernet() {
  conname="$(nmcli -t device show "$2" | grep ^GENERAL.CONNECTION | cut -d: -f2-)"
  if [ "$conname" = "--" ]; then
    # not used device
    sxmobar -d ethernet-status-"$2" 30
    return
  fi

  if nmcli -t connection show "$conname" | grep ^ipv4.method | grep -q :shared; then
    sxmobar -a ethernet-status-"$2" 30 "$icon_lnk"
  else
    sxmobar -d ethernet-status-"$2" 30
  fi
}

# $1: type (reported by nmcli, e.g., wifi, tun)
# $2: interface name (reported by nmcli, e.g., wlan0, tun0)
set_network() {
  case "$1" in
    wifi|tun) set_wifi "$@" ;;
    ethernet) set_ethernet "$@" ;;
  esac
}

set_battery() {
  name="$1"
  state="$2"
  percentage="$3"

  fgcolor=default
  bgcolor=default
  style=normal
  BATCMP=

  case "$state" in
    fully-charged)
        BATCMP="$icon_bat_c_full"
        ;;
    charging)
      if [ "$percentage" -lt 10 ]; then
        BATCMP="$icon_bat_c_0"
      elif [ "$percentage" -lt 20 ]; then
        BATCMP="$icon_bat_c_10"
      elif [ "$percentage" -lt 30 ]; then
        BATCMP="$icon_bat_c_20"
      elif [ "$percentage" -lt 40 ]; then
        BATCMP="$icon_bat_c_30"
      elif [ "$percentage" -lt 50 ]; then
        BATCMP="$icon_bat_c_40"
      elif [ "$percentage" -lt 60 ]; then
        BATCMP="$icon_bat_c_50"
      elif [ "$percentage" -lt 70 ]; then
        BATCMP="$icon_bat_c_60"
      elif [ "$percentage" -lt 80 ]; then
        BATCMP="$icon_bat_c_70"
      elif [ "$percentage" -lt 90 ]; then
        BATCMP="$icon_bat_c_80"
      elif [ "$percentage" -lt 95 ]; then
        BATCMP="$icon_bat_c_90"
      else
        # Treat 'Full' status as same as 'fully-charged'
        fgcolor=green
        BATCMP="$icon_bat_c_full"
      fi
      ;;
    discharging)
      if [ "$percentage" -lt 10 ]; then
        fgcolor=red
        BATCMP="$icon_bat_warning"
      elif [ "$percentage" -lt 20 ]; then
        fgcolor=red
        BATCMP="$icon_bat_10"
      elif [ "$percentage" -lt 30 ]; then
        fgcolor=orange
        BATCMP="$icon_bat_20"
      elif [ "$percentage" -lt 40 ]; then
        fgcolor=orange
        BATCMP="$icon_bat_30"
      elif [ "$percentage" -lt 50 ]; then
        fgcolor=orange
        BATCMP="$icon_bat_40"
      elif [ "$percentage" -lt 60 ]; then
        BATCMP="$icon_bat_50"
      elif [ "$percentage" -lt 70 ]; then
        BATCMP="$icon_bat_60"
      elif [ "$percentage" -lt 80 ]; then
        BATCMP="$icon_bat_70"
      elif [ "$percentage" -lt 90 ]; then
        BATCMP="$icon_bat_80"
      elif [ "$percentage" -lt 95 ]; then
        BATCMP="$icon_bat_90"
      else
        # Treat 'Full' status as same as 'fully-charged'
        BATCMP="$icon_bat_full"
      fi
      ;;
  esac

  sxmobar -a -t "$style" -b "$bgcolor" -f "$fgcolor" \
    "battery-icon-$name" 40 "$BATCMP"

  if [ -z "$SXMO_BAR_SHOW_BAT_PER" ]; then
    sxmobar -d "battery-status-$name"
  else
    sxmobar -a "battery-status-$name" 41 "$percentage%"
  fi
}

set_notifications() {
  [ -z "$SXMO_DISABLE_LEDS" ] && return
  NNOTIFICATIONS="$(find "$SXMO_NOTIFDIR" -type f | wc -l)"
  if [ "$NNOTIFICATIONS" = 0 ]; then
    sxmobar -d notifs
  else
    sxmobar -a -f red notifs 5 "!: $NNOTIFICATIONS"
  fi
}

set_volume() {
  VOLCMP=""
  _cfg_dir="${XDG_CONFIG_HOME:-$HOME/.config}/sxmo"
  _mic_m=0
  [ -r /tmp/sxmo_mic_muted ] && read -r _mic_m < /tmp/sxmo_mic_muted 2>/dev/null || _mic_m=0
  if [ "$_mic_m" = "1" ]; then
    VOLCMP="$icon_mmc"
  else
    _in_dev=""
    [ -r /tmp/sxmo_audio_in_device ] && read -r _in_dev < /tmp/sxmo_audio_in_device 2>/dev/null || _in_dev=""
    case "$_in_dev" in
      *Headset*)
        VOLCMP="$icon_hst"
        ;;
    esac
  fi

  _out_m=0
  [ -r /tmp/sxmo_out_muted ] && read -r _out_m < /tmp/sxmo_out_muted 2>/dev/null || _out_m=0
  _out_dev=""
  [ -r /tmp/sxmo_audio_out_device ] && read -r _out_dev < /tmp/sxmo_audio_out_device 2>/dev/null || _out_dev=""
  if [ -z "$_out_dev" ] && [ -r "$_cfg_dir/audio_out_device" ]; then
    read -r _out_dev < "$_cfg_dir/audio_out_device" 2>/dev/null || _out_dev=""
  fi
  case "$_out_dev" in
    *[Bb]luetooth*|*[Bb]luez*)
      _vf="$_cfg_dir/bluetooth_vol"
      _defv=80
      _dev_icon="$icon_hdp"
      ;;
    *[Hh]eadphone*|*[Hh]eadset*)
      _vf="$_cfg_dir/headphones_vol"
      _defv=80
      _dev_icon="$icon_hdp"
      ;;
    *[Ee]arpiece*)
      _vf="$_cfg_dir/earpiece_vol"
      _defv=85
      _dev_icon="$icon_ear"
      ;;
    *)
      _vf="$_cfg_dir/speaker_vol"
      _defv=85
      _dev_icon=""
      ;;
  esac
  VOL="$_defv"
  [ -r "$_vf" ] && read -r VOL < "$_vf" 2>/dev/null || VOL="$_defv"
  case "$VOL" in
    ''|*[!0-9-]*) VOL="$_defv" ;;
  esac

  if [ "$_out_m" = "1" ] || [ "$VOL" -le 0 ]; then
    VOLCMP="${VOLCMP:+$VOLCMP }$icon_mut"
  else
    [ -n "$_dev_icon" ] && VOLCMP="${VOLCMP:+$VOLCMP }$_dev_icon"
    if [ "$VOL" -gt 66 ]; then
      VOLCMP="${VOLCMP:+$VOLCMP }$icon_spk"
    elif [ "$VOL" -gt 33 ]; then
      VOLCMP="${VOLCMP:+$VOLCMP }$icon_spm"
    elif [ "$VOL" -ge 0 ]; then
      VOLCMP="${VOLCMP:+$VOLCMP }$icon_spl"
    fi
  fi
  sxmobar -a volume 50 "$VOLCMP"
}

set_notch() {
  if [ -n "$SXMO_NOTCH" ] && ! pidof peanutbutter > /dev/null; then
    sxmobar -a notch "${SXMO_NOTCH_PRIO:-29}" "$SXMO_NOTCH"
  else
    sxmobar -d notch
  fi
}

set_inputmethod() {
  im_file="${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo_t9_mode"
  if [ -r "$im_file" ]; then
    read -r im_mode < "$im_file" 2>/dev/null || im_mode="[abc]"
  else
    im_mode="[abc]"
  fi
  [ -n "$im_mode" ] || im_mode="[abc]"
  sxmobar -a input-method 5 "$im_mode"
}

is_screen_dark() {
  _st=""
  [ -r "$SXMO_STATE" ] && { read -r _st < "$SXMO_STATE" 2>/dev/null || true; }
  _bl=1
  [ -r /sys/class/backlight/backlight/brightness ] && { read -r _bl < /sys/class/backlight/backlight/brightness 2>/dev/null || _bl=1; }
  if [ "$_st" = "screenoff" ] || [ "${_bl:-1}" -le 0 ] 2>/dev/null; then
    return 0
  fi
  return 1
}

sxmo_debug "$@"
force_bar=0
case "$1" in
  network)
    is_screen_dark && exit 0
    shift
    set_network "$@"
    ;;
  battery)
    shift
    set_battery "$@"
    # A charger/capacity event must republish both the charge icon and the
    # clock: sxmo_status.sh skips unchanged values, so force the root-name
    # refresh instead of relying on the file comparison alone.
    set_time
    force_bar=1
    ;;
  time)
    # Keep the status file current even while the panel is dark: the final
    # xsetroot publish below is still gated by ! is_screen_dark, so the
    # desktop clock is redrawn as soon as the screen wakes.
    set_time
    force_bar=1
    ;;
  modem)
    is_screen_dark && exit 0
    set_modem
    ;;
  volume)
    set_volume
    ;;
  state|notifications|notch|inputmethod)
    set_"$1"
    ;;
  state_change)
    set_state
    # Always refresh the time file, even if this state-change raced ahead of
    # display-on; dmenu reads these files directly after unlock.
    set_time
    force_bar=1
    # Refresh the charge icon unconditionally: the unlock hook can race ahead
    # of the backlight, so is_screen_dark() may still report a dark panel
    # while the statusbar is already being republished.
    sxmo_hook_battery.sh force 2>/dev/null || true
    if ! is_screen_dark; then
      set_inputmethod
      if [ -z "$SXMO_NO_MODEM" ]; then
        set_modem
      fi
      set_network wifi wlan0
    fi
    ;;
  refresh)
    # Lightweight post-sync refresh: after chronyd steps the clock (e.g.
    # from a 1970 RTC to network time), republish the clock and charge icon
    # without the modem/NetworkManager queries of state_change.
    set_time
    force_bar=1
    sxmo_hook_battery.sh force 2>/dev/null || true
    ;;
  airplane)
    if [ -z "${SXMO_NO_MODEM:-}" ]; then
      set_modem
    fi
    set_network wifi wlan0
    force_bar=1
    ;;
  periodics) # 300 s loop (U3): no QMI/D-Bus polls on every tick
    if is_screen_dark || [ -f /tmp/bananarchy_screen_locked ]; then
      exit 0
    fi
    set_time
    set_inputmethod
    set_notch
    set_state
    sxmo_hook_battery.sh 2>/dev/null || true
    ;;
  all)
    sxmobar -r
    set_inputmethod
    set_time
    if [ -z "$SXMO_NO_MODEM" ]; then
      set_modem
    fi
    if [ -z "$SXMO_NO_AUDIO" ]; then
      set_volume
    fi
    set_state
    set_notifications
    set_notch
    set_network wifi wlan0
    sxmo_hook_battery.sh force 2>/dev/null || true
    ;;
  *)
    exit # swallow it !
    ;;
esac

if ! is_screen_dark && [ "${SXMO_WM:-dwm}" = "dwm" ] && command -v xsetroot >/dev/null 2>&1; then
  _bar="$(sxmo_status.sh)"
  _bar_cache="${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo_status_bar_cache"
  _bar_prev=""
  [ -r "$_bar_cache" ] && { read -r _bar_prev < "$_bar_cache" 2>/dev/null || _bar_prev=""; }
  if [ "$force_bar" = "1" ] || [ "$_bar" != "$_bar_prev" ]; then
    _xset_ok=0
    if command -v timeout >/dev/null 2>&1; then
      DISPLAY="${DISPLAY:-:0}" timeout 2 xsetroot -name "$_bar" 2>/dev/null && _xset_ok=1
    else
      DISPLAY="${DISPLAY:-:0}" xsetroot -name "$_bar" 2>/dev/null && _xset_ok=1
    fi
    if [ "$_xset_ok" = "1" ]; then
      _bar_tmp="${_bar_cache}.tmp.$$"
      if printf '%s\n' "$_bar" > "$_bar_tmp" 2>/dev/null; then
        mv -f "$_bar_tmp" "$_bar_cache" 2>/dev/null || rm -f "$_bar_tmp" 2>/dev/null || true
      fi
    fi
  fi
fi
