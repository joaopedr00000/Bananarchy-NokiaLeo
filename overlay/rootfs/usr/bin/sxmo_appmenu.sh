#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

if [ "${1:-}" = "--fallback" ]; then
	shift
elif [ -p /tmp/dwm_plugin_dmenu.fifo ]; then
	case "${1:-}" in
		""|sys|applications|scripts|modem|config|power|games|sthotkeys)
			exec dmenu "${1:-ctx}"
			;;
	esac
fi

# include common definitions
# shellcheck source=configs/default_hooks/sxmo_hook_icons.sh
. sxmo_hook_icons.sh
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh
[ -r /usr/share/sxmo/bananarchy-i18n.sh ] && . /usr/share/sxmo/bananarchy-i18n.sh || { ba_tr() { printf '%s\n' "$1"; }; ba_tr_n() { [ "${3:-1}" = "1" ] && printf '%s\n' "$1" || printf '%s\n' "$2"; }; }

unalias dmenu 2>/dev/null || true
unalias bemenu 2>/dev/null || true

confirm() {
	_yes="$(ba_tr "Yes")"
	_no="$(ba_tr "No")"
	PICKED="$(printf '%s\n%s\n' "$_yes" "$_no" | run_dmenu -p "$(printf "$(ba_tr "Confirm %s")" "$1")")"

	if [ "$PICKED" = "$_yes" ]; then
		return 0
	else
		return 1
	fi
}

confirm_tr() {
	confirm "$(ba_tr "$1")"
}

run_dmenu() {
	if [ "${SXMO_WM:-dwm}" = "dwm" ] && command -v dmenu >/dev/null 2>&1; then
		dmenu -c -l "${SXMO_DMENU_PORTRAIT_LINES:-10}" "$@"
	else
		sxmo_dmenu.sh "$@"
	fi
}

supertoggle_daemon() {
	if superctl status "$1" | grep -q started; then
		superctl stop "$1"
		sxmo_notify_user.sh "$(printf "$(ba_tr "%s Stopped")" "$1")"
	else
		superctl start "$1"
		sxmo_notify_user.sh "$(printf "$(ba_tr "%s Started")" "$1")"
	fi
}

toggle_daemon() {
	name="$1"
	shift

	if sxmo_jobs.sh running "$1" -q; then
		sxmo_jobs.sh stop "$@"
		notify-send "$(printf "$(ba_tr "%s Stopped")" "$name")"
	else
		sxmo_jobs.sh start "$@" &
		notify-send "$(printf "$(ba_tr "%s Started")" "$name")"
	fi
}

sxmo_type() {
	sxmo_type.sh -s 200 "$@"
}

get_focused_window() {
	if [ -r "${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo.focusedwin" ]; then
		{
			read -r WMCLASS || WMCLASS=""
			read -r WMNAME || WMNAME=""
		} < "${XDG_RUNTIME_DIR:-/run/user/10000}/sxmo.focusedwin"
		return
	fi
	exec 0<<EOF
$(sxmo_wm.sh focusedwindow -r)
EOF
	read -r WMCLASS
	read -r WMNAME
}

has_tracked_calls() {
  [ -d "$XDG_RUNTIME_DIR/sxmo_calls" ] || return 1
  for f in "$XDG_RUNTIME_DIR/sxmo_calls"/*; do
    [ -e "$f" ] || continue
    base="${f%.*}"
    ext="${f##*.}"
    case "$ext" in
      pickedupcall|initiatedcall|ringing-in|dialing|ringing-out|active|held|waiting)
        return 0
        ;;
      monitoredcall)
        if [ ! -e "${base}.discardedcall" ] && \
           [ ! -e "${base}.hangedupcall" ] && \
           [ ! -e "${base}.terminated" ] && \
           [ ! -e "${base}.blockedcall" ]; then
          return 0
        fi
        ;;
    esac
  done
  return 1
}

call_entries() {
	has_tracked_calls || return 0
	shown_incall_menu=
	sxmo_modemcall.sh list_active_calls | while read -r line; do
		case "$line" in
			*"(ringing-in)")
				CALLID="${line%% *}"
				CALLID="${CALLID##*/}"
				NUMBER="$(sxmo_modemcall.sh vid_to_number "$CALLID")"
				CONTACT="$(sxmo_contacts.sh --name "$NUMBER")"

				printf "%s %s %s ^ 0 ^ sxmo_jobs.sh start incall_menu sxmo_modemcall.sh incoming_call_menu %s\n" \
					"$icon_phn" "$(ba_tr "Incoming call")" "$CONTACT" "$CALLID"
				;;
			*)
				[ -n "$shown_incall_menu" ] && continue
				shown_incall_menu=1
				printf "%s %s ^ 0 ^ sxmo_jobs.sh start incall_menu sxmo_modemcall.sh incall_menu\n" \
					"$icon_phn" "$(ba_tr "Incall Menu")"
				;;
		esac
	done
}

count_notifications() {
	n=0
	if [ -d "$SXMO_NOTIFDIR" ]; then
		for f in "$SXMO_NOTIFDIR"/*; do
			[ -f "$f" ] && n=$((n + 1))
		done
	fi
	printf "%s" "$n"
}

bt_is_unblocked_fast() {
	for rfk in /sys/class/rfkill/rfkill*; do
		[ -r "$rfk/type" ] || continue
		read -r rtype < "$rfk/type" 2>/dev/null || continue
		if [ "$rtype" = "bluetooth" ]; then
			read -r soft < "$rfk/soft" 2>/dev/null || soft=0
			read -r hard < "$rfk/hard" 2>/dev/null || hard=0
			[ "$soft" = "0" ] && [ "$hard" = "0" ] && return 0
			return 1
		fi
	done
	return 1
}

fast_sys_choices() {
	WINNAME="$(ba_tr "Sys")"
	_bt_line=""
	if bt_is_unblocked_fast; then
		_bt_line="$icon_bth $(ba_tr "Bluetooth")^1^sxmo_bluetoothmenu.sh
"
	fi
	_flash_line=""
	_bl=""
	if [ -r /sys/class/leds/white:torch/brightness ]; then
		read -r _bl < /sys/class/leds/white:torch/brightness 2>/dev/null || _bl=""
	elif [ -r /sys/class/leds/white:flash/brightness ]; then
		read -r _bl < /sys/class/leds/white:flash/brightness 2>/dev/null || _bl=""
	fi
	if [ -n "$_bl" ]; then
		if [ "$_bl" -gt 0 ] 2>/dev/null; then
			_flash_line="$icon_fll $(ba_tr "Flashlight") $icon_ton^1^sxmo_flashtoggle.sh
"
		else
			_flash_line="$icon_fll $(ba_tr "Flashlight") $icon_tof^1^sxmo_flashtoggle.sh
"
		fi
	fi
	CHOICES="$icon_trm $(ba_tr "Terminal")^0^st -e ${SHELL:-/bin/sh}
$icon_grd $(ba_tr "Apps")^0^sxmo_appmenu.sh applications
$icon_gam $(ba_tr "Games")^0^sxmo_appmenu.sh games
$icon_grd $(ba_tr "Scripts")^0^sxmo_appmenu.sh scripts
$icon_dir $(ba_tr "Files")^0^xfiles
$icon_phn $(ba_tr "Dialer")^0^xdialer
$icon_phl $(ba_tr "Call Log")^0^xcalllog
$icon_msg $(ba_tr "Texts")^0^xsms
$icon_usr $(ba_tr "Contacts")^0^xcontacts
$icon_bel $(ba_tr "Alarms")^0^xalarm
$icon_cal $(ba_tr "Calendar")^0^xcalendar
${_bt_line}$icon_cam $(ba_tr "Camera")^0^xcamera
$icon_scn $(ba_tr "QR Scanner")^0^xqr
$([ ! -e /tmp/bananarchy_duress_mode ] && printf '%s\n' "$icon_2fa $(ba_tr "BAuth 2FA")^0^xbauth")
$icon_clc $(ba_tr "Calculator")^0^xrpn
$([ ! -e /tmp/bananarchy_duress_mode ] && printf '%s\n' "$icon_trm $(ba_tr "Yabasic IDE")^0^xyab")
${_flash_line}$icon_net $(ba_tr "Networks")^0^sxmo_networks.sh
$icon_mus $(ba_tr "Audio")^0^sxmo_audio.sh
$icon_phn $(ba_tr "Modem")^0^sxmo_appmenu.sh modem
$icon_win $(ba_tr "Windows")^0^sxmo_wmmenu.sh
$icon_cfg $(ba_tr "Themes")^0^xthemes
$icon_cfg $(ba_tr "Config")^0^sxmo_appmenu.sh config
$icon_pwr $(ba_tr "Power")^0^sxmo_appmenu.sh power"
}

getprogchoices() {
	case "$WMCLASS" in
		""|sys)
			fast_sys_choices
			;;
		applications)
			WINNAME="$(ba_tr "Apps")"
			if [ -s "${XDG_RUNTIME_DIR:-/tmp}/sxmo_apps.cache" ]; then
				CHOICES="$(cat "${XDG_RUNTIME_DIR:-/tmp}/sxmo_apps.cache")"
			else
				CHOICES="$(sxmo_hook_apps.sh)"
			fi
			;;
		games)
			WINNAME="$(ba_tr "Games")"
			CHOICES="$(sxmo_hook_games.sh)"
			;;
		scripts)
			WINNAME="$(ba_tr "Scripts")"
			if [ -s "${XDG_RUNTIME_DIR:-/tmp}/sxmo_scripts.cache" ]; then
				CHOICES="$(cat "${XDG_RUNTIME_DIR:-/tmp}/sxmo_scripts.cache")"
			else
				CHOICES="$(sxmo_hook_scripts.sh)"
			fi
			;;
		power)
			WINNAME="$(ba_tr "Power")"
			CHOICES="$icon_lck $(ba_tr "Lock")^0^sxmo_state.sh set lock
$icon_lck $(ba_tr "Lock (Screen off)")^0^sxmo_state.sh set screenoff
$icon_rld $(ba_tr "Reboot")^0^confirm_tr Reboot && sxmo_power.sh reboot
$icon_rld $(ba_tr "Reboot to loader")^0^confirm_tr Bootloader && sxmo_power.sh bootloader
$icon_pwr $(ba_tr "Poweroff")^0^confirm_tr Poweroff && sxmo_power.sh poweroff"
			;;
		modem)
			WINNAME="$(ba_tr "Modem")"
			CHOICES="$icon_plk $(ba_tr "Modem PIN")^0^sxmo_unlocksim.sh
$icon_inf $(ba_tr "Modem Info")^0^sxmo_modeminfo.sh
$icon_phl $(ba_tr "Modem Log")^0^sxmo_modemlog.sh"
			;;
		config)
			WINNAME="$(ba_tr "Config")"
			_bt_icon="$icon_tof"
			bt_is_unblocked_fast && _bt_icon="$icon_ton"
			_susp_icon="$icon_ton"
			[ -e "${XDG_CACHE_HOME:-$HOME/.cache}/sxmo/sxmo.nosuspend" ] && _susp_icon="$icon_tof"
			_log_icon="$icon_tof"
			[ -e "/tmp/bananarchy_ext_logging" ] && _log_icon="$icon_ton"
			_air_icon="$icon_tof"
			[ -e "/run/bananarchy/airplane-mode" ] && _air_icon="$icon_ton"
			_cell_icon="$icon_tof"
			[ -e "/run/bananarchy/cell-off" ] && _cell_icon="$icon_ton"
			CHOICES="$icon_plk $(ba_tr "Passcode")^0^xpasscode
$icon_cfg $(ba_tr "Blackbox")^0^xblackbox
$icon_cfg $(ba_tr "Themes")^0^xthemes
$icon_cfg $(ba_tr "Language")^0^xlocale
$icon_cfg $(ba_tr "Keyboard")^0^xkbd
$icon_aru $(ba_tr "Brightness")^1^sxmo_brightness.sh up
$icon_ard $(ba_tr "Brightness")^1^sxmo_brightness.sh down
$icon_pln $(ba_tr "Airplane mode") $_air_icon^1^doas bananarchy-airplane-ctl airplane toggle
$icon_mdd $(ba_tr "Cell-off mode") $_cell_icon^1^doas bananarchy-airplane-ctl cell-off toggle
$icon_bth $(ba_tr "Bluetooth") $_bt_icon^1^doas sxmo_bluetoothtoggle.sh && sxmo_hook_statusbar.sh bluetooth
$icon_clk $(ba_tr "Change Timezone")^1^sxmo_timezonechange.sh
$icon_zzz $(ba_tr "Auto-suspend") $_susp_icon^1^(rm ${XDG_CACHE_HOME:-$HOME/.cache}/sxmo/sxmo.nosuspend 2>/dev/null || touch ${XDG_CACHE_HOME:-$HOME/.cache}/sxmo/sxmo.nosuspend)
$icon_inf $(ba_tr "Extended Logging") $_log_icon^1^bananarchy-engmenu-ctl logging toggle
$icon_trm $(ba_tr "Hooks")^0^sxmo_hookmenu.sh
$icon_cfg $(ba_tr "Suspend Blockers")^0^sxmo_terminal.sh sxmo_debug_suspend.sh
$icon_inf $(ba_tr "Log")^0^sxmo_terminal.sh tail -n 100 -f /tmp/sxmo.log
$icon_inf $(ba_tr "Version")^0^sxmo_terminal.sh sxmo_version.sh --block"
			;;
        *)
            RES="$(sxmo_hook_contextmenu.sh "$WMCLASS" "$WMNAME")"
            if [ -n "$RES" ]; then
                nl='
'
                WINNAME="${RES%%"$nl"*}"
                CHOICES="${RES#*"$nl"}"
            fi
            CHOICES="$CHOICES
$icon_gam $(ba_tr "Games")^0^sxmo_appmenu.sh games"
            ;;
	esac

	_lbl_sys="$(ba_tr "Sys")"
	if [ "$WINNAME" = "$_lbl_sys" ] || [ "$WINNAME" = "Sys" ]; then
		NNOTIFICATIONS="$(count_notifications)"
		if [ "$NNOTIFICATIONS" -gt 0 ]; then
			CHOICES="$icon_bel $(printf "$(ba_tr "Notifications (%s)")" "$NNOTIFICATIONS")^0^sxmo_notifs.sh menu
$CHOICES"
		fi
	fi

	if has_tracked_calls; then
		CHOICES="$(call_entries)
$CHOICES"
	fi

	case "$WINNAME" in
		*"$_lbl_sys"*|*Sys*) ;;
		*)
			CHOICES="$CHOICES
$icon_mnu $(ba_tr "System Menu")^0^sxmo_appmenu.sh sys"
			;;
	esac

	CHOICES="$CHOICES
$icon_cls $(ba_tr "Close Menu")^0^quit"

	case "$WMCLASS" in
		""|sys|applications|scripts|power|modem|config)
			;;
		*)
			CHOICES="$(printf "%s\n" "$CHOICES" | awk 'NF {$1=$1; print}')"
			;;
	esac
}

quit() {
	exit 0
}

mainloop() {
	getprogchoices
	PICKED="$(
		printf "%s\n" "$CHOICES" |
		cut -d'^' -f1 |
		run_dmenu -i -p "$WINNAME"
	)" || quit

	CHOICE="$(printf "%s\n" "$CHOICES" | awk -F '^' -v picked="$PICKED" \
		'$1 == picked || $1 == picked " " {print $2 "^" $3; exit}'
	)"

	LOOP="${CHOICE%%^*}"
	CMD="${CHOICE#*^}"
	CMD="${CMD#"${CMD%%[![:space:]]*}"}"

	if [ -z "$CHOICE" ] || [ -z "$CMD" ]; then
		printf "%s\n" "sxmo_appmenu: Fallback: unknown choice <$PICKED> to contextmenu_fallback hook">&2
		sxmo_hook_contextmenu_fallback.sh "$WINNAME" "$PICKED"
		quit
	fi

	case "$CMD" in
		"sxmo_appmenu.sh "*)
			set -- ${CMD#sxmo_appmenu.sh }
			WMCLASS="$1"
			WMNAME="$2"
			return 0
			;;
	esac

	eval "$CMD"

	case "$LOOP" in
		*1*) ;;
		*) quit ;;
	esac
}

if [ -z "$SHELLSPEC_PATH" ]; then
	if [ $# -gt 0 ] ; then
		WMCLASS="$1"
		WMNAME="$2"
	else
		get_focused_window
	fi

	while true; do
		mainloop
	done
fi
