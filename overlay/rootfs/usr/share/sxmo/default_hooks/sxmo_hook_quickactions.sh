#!/bin/sh
# configversion: abf430b9c661f8b4f955feb586077187

# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2025 Sxmo Contributors

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh
# shellcheck source=configs/default_hooks/sxmo_hook_icons.sh
. sxmo_hook_icons.sh
[ -r /usr/share/sxmo/bananarchy-i18n.sh ] && . /usr/share/sxmo/bananarchy-i18n.sh || { ba_tr() { printf '%s\n' "$1"; }; ba_tr_n() { [ "${3:-1}" = "1" ] && printf '%s\n' "$1" || printf '%s\n' "$2"; }; }

lbl_close="$(ba_tr "Close Menu")"
lbl_screenoff="$(ba_tr "Screen Off")"
lbl_bt="$(ba_tr "Bluetooth")"
lbl_prev="$(ba_tr "Previous")"
lbl_pause="$(ba_tr "Pause")"
lbl_play="$(ba_tr "Play")"
lbl_next="$(ba_tr "Next")"
lbl_flash="$(ba_tr "Flashlight")"
lbl_wifi="$(ba_tr "Wifi")"

# WARNING: The menus in this script will be displayed over the lockscreen

player_options() {
	case "$(playerctl status 2>/dev/null)" in
		"") ;; # no player found
		*"Playing"*) cat - <<-EOF
			$icon_arl $lbl_prev
			$icon_pau $lbl_pause
			$icon_arr $lbl_next
			EOF
			;;
		*) printf "%s %s" "$icon_itm" "$lbl_play" ;;
	esac
}

while true
do
	PICKED="$(grep . <<-EOF | sxmo_dmenu.sh --show-over-lockscreen
	$icon_cls $lbl_close
	$icon_pwr $lbl_screenoff
	$icon_bth $lbl_bt $(rfkill list bluetooth | grep "yes" >/dev/null \
		&& printf %b "$icon_tof" \
		||  printf %b "$icon_ton")
	$(player_options)
	$(if brightness="$(brightnessctl -l -m | grep -e "white:torch" -e "white:flash" | cut -d ',' -f 3)" && [ -n "$brightness" ]; then
		printf "%s %s " "$icon_fll" "$lbl_flash"
		[ "$brightness" -gt 0 ] &&
			printf %b "$icon_ton" || printf %b "$icon_tof";
	fi)
	$icon_wifi_signal_4 $lbl_wifi $(rfkill list wifi | grep "yes" >/dev/null \
		&& printf %b "$icon_tof" \
		|| printf %b "$icon_ton")
EOF
)"

	case "$PICKED" in
		"$icon_cls $lbl_close"|'') exit 0 ;;
		"$icon_bth $lbl_bt"*) doas sxmo_bluetoothtoggle.sh ;;
		"$icon_arl $lbl_prev") playerctl previous ;;
		"$icon_pau $lbl_pause") playerctl pause ;;
		"$icon_itm $lbl_play") playerctl play ;;
		"$icon_arr $lbl_next") playerctl next ;;
		"$icon_pwr $lbl_screenoff") sxmo_state.sh set screenoff && exit 0;;
		"$icon_fll $lbl_flash"*) sxmo_flashtoggle.sh ;;
		"$icon_wifi_signal_4 $lbl_wifi"*) doas sxmo_wifitoggle.sh ;;
	esac
done
