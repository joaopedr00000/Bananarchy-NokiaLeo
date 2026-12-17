#!/bin/sh
# configversion: 8ab90a06ea6971affb4f1854b3361e09
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# This script will output the content of the contextual menu
# It should stdout the title as the first line followed by the entries

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh
# shellcheck source=configs/default_hooks/sxmo_hook_icons.sh
. sxmo_hook_icons.sh
[ -r /usr/share/sxmo/bananarchy-i18n.sh ] && . /usr/share/sxmo/bananarchy-i18n.sh || { ba_tr() { printf '%s\n' "$1"; }; ba_tr_n() { [ "${3:-1}" = "1" ] && printf '%s\n' "$1" || printf '%s\n' "$2"; }; }

WMCLASS="$1"
WMNAME="$2"

superd_service_isrunning() {
	superctl status "$1" | grep -q started
}

sxmo_service_isrunning() {
	sxmo_jobs.sh running "$1" -q
}

bt_is_unblocked() {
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
	rfkill list bluetooth -no ID,SOFT,HARD 2>/dev/null | grep -vq " blocked"
}

case "$WMCLASS" in
	scripts)
		# Scripts menu
		CHOICES="$(sxmo_hook_scripts.sh)"
		WINNAME="$(ba_tr "Scripts")"
		;;
	applications)
		# Apps menu
		CHOICES="$(sxmo_hook_apps.sh)"
		WINNAME="$(ba_tr "Apps")"
		;;
	modem)
		# modem related
		CHOICES="
			$icon_plk $(ba_tr "Modem PIN") ^ 0 ^ sxmo_unlocksim.sh
			$icon_phn $(ba_tr "Modem Monitor") $(
				superd_service_isrunning sxmo_modemmonitor &&
				printf %b "$icon_ton ^ 1 ^ superctl stop sxmo_modemmonitor" ||
				printf %b "$icon_tof ^ 1 ^ superctl start sxmo_modemmonitor"
			) && sxmo_hook_statusbar.sh modem
			$icon_inf $(ba_tr "Modem Info") ^ 0 ^ sxmo_modeminfo.sh
			$icon_phl $(ba_tr "Modem Log") ^ 0 ^ sxmo_modemlog.sh
		"
		WINNAME="$(ba_tr "Modem")"
		;;
	config)
		# System Control menu
		CHOICES="
			$icon_plk $(ba_tr "Passcode") ^ 0 ^ xpasscode
			$icon_cfg $(ba_tr "Blackbox") ^ 0 ^ xblackbox
			$icon_cfg $(ba_tr "Themes") ^ 0 ^ xthemes
			$icon_cfg $(ba_tr "Language") ^ 0 ^ xlocale
			$icon_cfg $(ba_tr "Keyboard") ^ 0 ^ xkbd
			$icon_aru $(ba_tr "Brightness") ^ 1 ^ sxmo_brightness.sh up
			$icon_ard $(ba_tr "Brightness") ^ 1 ^ sxmo_brightness.sh down
			$icon_bth $(ba_tr "Bluetooth") $(
				bt_is_unblocked &&
				printf %b "$icon_ton" ||  printf %b "$icon_tof";
				printf %b "^ 1 ^ doas sxmo_bluetoothtoggle.sh && sxmo_hook_statusbar.sh bluetooth"
			)
			$icon_clk $(ba_tr "Change Timezone") ^ 1 ^ sxmo_timezonechange.sh
			$icon_zzz $(ba_tr "Auto-suspend") $(
				[ -e "$XDG_CACHE_HOME"/sxmo/sxmo.nosuspend ] && printf "%s" "$icon_tof" || printf "%s" "$icon_ton"
			) ^ 1 ^ (rm $XDG_CACHE_HOME/sxmo/sxmo.nosuspend 2>/dev/null || touch $XDG_CACHE_HOME/sxmo/sxmo.nosuspend)
			$icon_inf $(ba_tr "Extended Logging") $(
				[ -e /tmp/bananarchy_ext_logging ] && printf "%s" "$icon_ton" || printf "%s" "$icon_tof"
			) ^ 1 ^ bananarchy-engmenu-ctl logging toggle
			$icon_trm $(ba_tr "Hooks") ^ 0 ^ sxmo_hookmenu.sh
			$icon_cfg $(ba_tr "Suspend Blockers") ^ 0 ^ sxmo_terminal.sh sxmo_debug_suspend.sh
			$icon_inf $(ba_tr "Log") ^ 0 ^ sxmo_terminal.sh tail -n 100 -f /tmp/sxmo.log
			$icon_inf $(ba_tr "Version") ^ 0 ^ sxmo_terminal.sh sxmo_version.sh --block
		"
		WINNAME="$(ba_tr "Config")"
		;;
	power)
		# Power menu
		CHOICES="
			$icon_lck $(ba_tr "Lock") ^ 0 ^ sxmo_state.sh set lock
			$icon_lck $(ba_tr "Lock (Screen off)") ^ 0 ^ sxmo_state.sh set screenoff
			$icon_rld $(ba_tr "Reboot") ^ 0 ^ confirm_tr Reboot && sxmo_power.sh reboot
			$icon_rld $(ba_tr "Reboot to loader") ^ 0 ^ confirm_tr Bootloader && sxmo_power.sh bootloader
			$icon_pwr $(ba_tr "Poweroff") ^ 0 ^ confirm_tr Poweroff && sxmo_power.sh poweroff
		"
		WINNAME="$(ba_tr "Power")"
		;;
	*mpv*)
		# MPV
		CHOICES="
			$icon_pau $(ba_tr "Pause") ^ 0 ^ sxmo_type -k Space
			$icon_fbw $(ba_tr "Seek") ^ 1 ^ sxmo_type -k Left
			$icon_ffw $(ba_tr "Seek") ^ 1 ^ sxmo_type -k Right
			$icon_aru $(ba_tr "App Volume Up") ^ 1 ^ sxmo_type 0
			$icon_ard $(ba_tr "App Volume Down") ^ 1 ^ sxmo_type 9
			$icon_aru $(ba_tr "Speed up") ^ 1 ^ sxmo_type -k bracketRight
			$icon_ard $(ba_tr "Speed down") ^ 1 ^ sxmo_type -k bracketLeft
			$icon_cam $(ba_tr "Screenshot") ^ 1 ^ sxmo_type s
			$icon_itm $(ba_tr "Loopmark") ^ 1 ^ sxmo_type l
			$icon_inf $(ba_tr "Info") ^ 1 ^ sxmo_type i
			$icon_inf $(ba_tr "Seek Info") ^ 1 ^ sxmo_type o
		"
		WINNAME=Mpv
		;;
	io.bassi.amberol)
		CHOICES="
			$icon_pau $(ba_tr "Play/Pause") ^ 0 ^ playerctl play-pause
			$icon_prv $(ba_tr "Previous Track") ^ 1 ^ playerctl previous
			$icon_nxt $(ba_tr "Next Track") ^ 1 ^ playerctl next
		"
		WINNAME=Amberol
		;;
	*feh*)
		# Feh
		CHOICES="
			$icon_arr $(ba_tr "Next") ^ 1 ^ sxmo_type -k Space
			$icon_arl $(ba_tr "Previous") ^ 1 ^ sxmo_type -k BackSpace
			$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type -k up
			$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type -k down
			$icon_exp $(ba_tr "Zoom to fit") ^ 1 ^ sxmo_type -k slash
			$icon_shr $(ba_tr "Zoom to fill") ^ 1 ^ sxmo_type '!'
			$icon_rol $(ba_tr "Rotate") ^ 1 ^ sxmo_type -k less
			$icon_ror $(ba_tr "Rotate") ^ 1 ^ sxmo_type -k greater
			$icon_a2y $(ba_tr "Flip") ^ 1 ^ sxmo_type -k underscore
			$icon_a2x $(ba_tr "Mirror") ^ 1 ^ sxmo_type -k bar
			$icon_inf $(ba_tr "Toggle filename") ^ 1 ^ sxmo_type d
		"
		WINNAME=Feh
		;;
	*sxiv*)
		# Sxiv
		CHOICES="
			$icon_arr $(ba_tr "Next") ^ 1 ^ sxmo_type -k Space
			$icon_arl $(ba_tr "Previous") ^ 1 ^ sxmo_type -k BackSpace
			$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type -k equal
			$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type -k minus
			$icon_rol $(ba_tr "Rotate") ^ 1 ^ sxmo_type -k less
			$icon_ror $(ba_tr "Rotate") ^ 1 ^ sxmo_type -k greater
			$icon_a2y $(ba_tr "Flip") ^ 1 ^ sxmo_type -k question
			$icon_a2x $(ba_tr "Mirror") ^ 1 ^ sxmo_type -k bar
			$icon_grd $(ba_tr "Thumbnail") ^ 0 ^ sxmo_type -k Return
		"
		WINNAME=Sxiv
		;;
	*imv*)
		# imv
		CHOICES="
			$icon_arr $(ba_tr "Next") ^ 1 ^ sxmo_type.sh -k Right
			$icon_arl $(ba_tr "Previous") ^ 1 ^ sxmo_type.sh -k Left
			$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type.sh -k i
			$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type.sh -k minus
			$icon_exp $(ba_tr "Zoom to fit") ^ 1 ^ sxmo_type.sh -k r
			$icon_ror $(ba_tr "Rotate") ^ 1 ^ sxmo_type.sh -M ctrl r
			$icon_inf $(ba_tr "Toggle filename") ^ 1 ^ sxmo_type.sh -k d
			$icon_cls $(ba_tr "Quit") ^ 0 ^ sxmo_type.sh -k q
		"
		WINNAME=Imv
		;;
	*kasts*)
		CHOICES="
			$icon_mus $(ba_tr "Audio") ^ 0 ^ sxmo_audio.sh
			$icon_bth $(ba_tr "Bluetooth") ^ 0 ^ sxmo_bluetoothmenu.sh
			"
		WINNAME="Kasts"
		;;
	*sthotkeys*)
		#  St hotkeys
		CHOICES="
			$(ba_tr "Send Ctrl-C") ^ 0 ^ sxmo_type -M Ctrl -k c
			$(ba_tr "Send Ctrl-Z") ^ 0 ^ sxmo_type -M Ctrl -k z
			$(ba_tr "Send Ctrl-L") ^ 0 ^ sxmo_type -M Ctrl -k l
			$(ba_tr "Send Ctrl-D") ^ 0 ^ sxmo_type -M Ctrl -k d
			$(ba_tr "Send Ctrl-A") ^ 0 ^ sxmo_type -M Ctrl -k a
			$(ba_tr "Send Ctrl-B") ^ 0 ^ sxmo_type -M Ctrl -k b
			$(ba_tr "Send ESC:w") ^ 0 ^ sxmo_type -k Escape -s 300 -M Shift -k semicolon -m Shift -k w -k Return
			$(ba_tr "Send ESC:wq") ^ 0 ^ sxmo_type -k Escape -s 300 -M Shift -k semicolon -m Shift -k w -k q -k Return
			$(ba_tr "Send ESC:wq!") ^ 0 ^ sxmo_type -k Escape -s 300 -M Shift -k semicolon -m Shift -k q -k exclam -k Return
		"
		WINNAME=St
		;;
	st|st-*|xterm*|*terminal*|org.gnome.vte.application|org.gnome.vte.app.gtk4|*alacritty*)

		# These git commands only launch the editor.
		case "$WMNAME" in
			*"git add"*|*"git bugreport"*|*"git commit"*|*"git merge"*|*"git notes"*|*"git rebase"*|*"git replace"*|*"git send-email"*|*"git svn"*)
				WMNAME="$WMCLASS $EDITOR"
				;;
		esac

		# First we try to handle the app running inside the terminal:
		case " $WMNAME " in
		*" vi "*|*" vim "*|*" vis "*|*" nvim "*|*neovim*|*kakoune*)
			#Vim in foot
			CHOICES="
				$icon_cls $(ba_tr "Save and Quit") ^ 0 ^ sxmo_type -k Escape -s 300 ':wq' -k Return
				$icon_sav $(ba_tr "Save") ^ 0 ^ sxmo_type -k Escape -s 300 ':w' -k Return
				$icon_cls $(ba_tr "Quit without saving") ^ 0 ^ sxmo_type -k Escape -s 300 ':q!' -k Return
				$icon_aru $(ba_tr "Scroll up") ^ 1 ^ sxmo_type -M Ctrl u
				$icon_ard $(ba_tr "Scroll down") ^ 1 ^ sxmo_type -M Ctrl d
				$icon_trm $(ba_tr "Command prompt") ^ 0 ^ sxmo_type -k Escape -s 300 ':'
				$icon_pst $(ba_tr "Paste Selection") ^ 0 ^ sxmo_type -k Escape -s 300 -k quotedbl -k asterisk -k p
				$icon_pst $(ba_tr "Paste Clipboard") ^ 0 ^ sxmo_type -k Escape -s 300 -k quotedbl -k plus -k p
				$icon_fnd $(ba_tr "Search") ^ 0 ^ sxmo_type -k Escape -s 300 /
				$icon_arr $(ba_tr "Next buffer") ^ 1 ^ sxmo_type -k Escape -s 300 ':bn' -k Return
				$icon_arl $(ba_tr "Previous buffer") ^ 1 ^ sxmo_type -k Escape -s 300 ':bp' -k Return
				$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type -k Prior
				$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type -k Next
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=Vim
			;;
		*nano*)
			#Nano in foot
			CHOICES="
				$icon_aru $(ba_tr "Scroll up") ^ 1 ^ sxmo_type -k Prior
				$icon_ard $(ba_tr "Scroll down") ^ 1 ^ sxmo_type -k Next
				$icon_sav $(ba_tr "Save") ^ 0 ^ sxmo_type -M Ctrl o
				$icon_cls $(ba_tr "Quit") ^ 0 ^ sxmo_type -M Ctrl x
				$icon_pst $(ba_tr "Paste") ^ 0 ^ sxmo_type -M Ctrl u
				$icon_itm $(ba_tr "Type complete") ^ 0 ^ sxmo_type -M Shift -M Ctrl u
				$icon_cpy $(ba_tr "Copy complete") ^ 0 ^ sxmo_type -M Shift -M Ctrl i
				$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type -k Prior
				$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type -k Next
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=Nano
			;;
		*micro*)
			#Micro
			CHOICES="
				$icon_aru $(ba_tr "Scroll up") ^ 1 ^ sxmo_type -k Prior
				$icon_ard $(ba_tr "Scroll down") ^ 1 ^ sxmo_type -k Next
				$icon_prv $(ba_tr "Previous Tab") ^ 1 ^ sxmo_type -M Alt , -m Alt
				$icon_nxt $(ba_tr "Next Tab") ^ 1 ^ sxmo_type -M Alt . -m Alt
				$icon_sav $(ba_tr "Save") ^ 1 ^ sxmo_type -M Ctrl s -m Ctrl
				$icon_cls $(ba_tr "Quit") ^ 0 ^ sxmo_type -M Ctrl q -m Ctrl
				$icon_fnd $(ba_tr "Find") ^ 0 ^ sxmo_type -M Ctrl f -m Ctrl
				$icon_fnd $(ba_tr "Find Previous") ^ 1 ^ sxmo_type -M Ctrl p -m Ctrl
				$icon_fnd $(ba_tr "Find Next") ^ 1 ^ sxmo_type -M Ctrl n -m Ctrl
				$icon_trm $(ba_tr "Command Bar") ^ 0 ^ sxmo_type -M Ctrl e -m Ctrl
				$icon_cpy $(ba_tr "Copy") ^ 0 ^ sxmo_type -M Ctrl c -m Ctrl
				$icon_pst $(ba_tr "Paste") ^ 0 ^ sxmo_type -M Ctrl v -m Ctrl
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=Micro
			;;
		*tuir*)
			#tuir (reddit client) in foot
			CHOICES="
				$icon_aru $(ba_tr "Previous") ^ 1 ^ sxmo_type k
				$icon_ard $(ba_tr "Next") ^ 1 ^ sxmo_type j
				$icon_aru $(ba_tr "Scroll up") ^ 1 ^ sxmo_type -k Prior
				$icon_ard $(ba_tr "Scroll down") ^ 1 ^ sxmo_type -k Next
				$icon_ret $(ba_tr "Open") ^ 0 ^ sxmo_type o
				$icon_arl $(ba_tr "Back") ^ 0 ^ sxmo_type h
				$icon_arr $(ba_tr "Comments") ^ 0 ^ sxmo_type l
				$icon_edt $(ba_tr "Post") ^ 0 ^ sxmo_type c
				$icon_rld $(ba_tr "Refresh") ^ 0 ^ sxmo_type r
				$icon_cls $(ba_tr "Quit") ^ 0 ^ sxmo_type q
				$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type -k Prior
				$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type -k Next
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=tuir
			;;
		*w3m*)
			#w3m
			CHOICES="
				$icon_arl $(ba_tr "Back") ^ 1 ^ sxmo_type b
				$icon_glb $(ba_tr "Goto URL") ^ 1 ^ sxmo_type u
				$icon_arr $(ba_tr "Next Link") ^ 1 ^ sxmo_type -k Tab
				$icon_arl $(ba_tr "Previous Link") ^ 1 ^ sxmo_type -M Shift -k Tab
				$icon_tab $(ba_tr "Open tab") ^ 0 ^ sxmo_type t
				$icon_cls $(ba_tr "Close tab") ^ 0 ^ sxmo_type -M Ctrl q
				$icon_itm $(ba_tr "Next tab") ^ 1 ^ sxmo_type -k braceRight
				$icon_itm $(ba_tr "Previous tab") ^ 1 ^ sxmo_type -k braceLeft
				$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type -k Prior
				$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type -k Next
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=w3m
			;;
		*ncmpcpp*)
			#ncmpcpp
			CHOICES="
				$icon_lst $(ba_tr "Playlist") ^ 0 ^ sxmo_type 1
				$icon_fnd $(ba_tr "Browser") ^ 0 ^ sxmo_type 2
				$icon_fnd $(ba_tr "Search") ^ 0 ^ sxmo_type 3
				$icon_nxt $(ba_tr "Next track") ^ 0 ^ sxmo_type -k greater
				$icon_prv $(ba_tr "Previous track") ^ 0 ^ sxmo_type -k less
				$icon_pau $(ba_tr "Pause") ^ 0 ^ sxmo_type p
				$icon_stp $(ba_tr "Stop") ^ 0 ^ sxmo_type s
				$icon_rld $(ba_tr "Toggle repeat") ^ 0 ^ sxmo_type r
				$icon_sfl $(ba_tr "Toggle random") ^ 0 ^ sxmo_type z
				$icon_itm $(ba_tr "Toggle consume") ^ 0 ^ sxmo_type R
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=ncmpcpp
			;;
		*aerc*)
			#aerc
			CHOICES="
				$icon_pau $(ba_tr "Archive") ^ 1 ^ sxmo_type ':archive flat' -k Return
				$icon_nxt $(ba_tr "Next Tab") ^ 0 ^ sxmo_type ':next-tab' -k Return
				$icon_prv $(ba_tr "Previous Tab") ^ 0 ^ sxmo_type ':prev-tab' -k Return
				$icon_cls $(ba_tr "Close Tab") ^ 0 ^ sxmo_type ':close' -k Return
				$icon_itm $(ba_tr "Next Part") ^ 1 ^ sxmo_type ':next-part' -k Return
				$icon_trm $(ba_tr "xdg-open Part") ^ 0 ^ sxmo_type ':open' -k Return
			"
			WINNAME=aerc
			;;
		*less*|*"git blame"*|*"git diff"*|*"git grep"*|*"git help"*|*"git log"*|*"git stash"*|*"git tag"*|*"git var"*)
			#less
			CHOICES="
				$icon_arr $(ba_tr "Page next") ^ 1 ^ sxmo_type ':n' -k Return
				$icon_arl $(ba_tr "Page previous") ^ 1 ^ sxmo_type ':p' -k Return
				$icon_cls $(ba_tr "Quit") ^ 0 ^ sxmo_type q
				$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type -M Ctrl +
				$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type -M Ctrl -k Minus
				$icon_aru $(ba_tr "Scroll up") ^ 1 ^ sxmo_type -k Prior
				$icon_ard $(ba_tr "Scroll down") ^ 1 ^ sxmo_type -k Next
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=less
			;;
		*git*)
			# git am, branch, config, tag (and other commands which launch both).
			CHOICES="
				$icon_fil $(printf "$(ba_tr "%s menu")" "${PAGER:-less}") ^ 0 ^ sxmo_appmenu.sh $WMCLASS '${PAGER:-less}'
				$icon_edt $(printf "$(ba_tr "%s menu")" "$EDITOR") ^ 0 ^ sxmo_appmenu.sh $WMCLASS '$EDITOR'
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=git
			;;
		*senpai*)
			CHOICES="
				$icon_aru $(ba_tr "Scroll up") ^ 1 ^ sxmo_type -k Prior
				$icon_ard $(ba_tr "Scroll down") ^ 1 ^ sxmo_type -k Next
				$icon_ac1 $(ba_tr "Previous Buffer") ^ 1 ^ sxmo_type -M Alt -k Left
				$icon_ac4 $(ba_tr "Next Buffer") ^ 1 ^ sxmo_type -M Alt -k Right
				$icon_lst $(ba_tr "Toggle Channels") ^ 0 ^ sxmo_type -k F7
				$icon_usr $(ba_tr "Toggle Members") ^ 0 ^ sxmo_type -k F8
			"
			WINNAME=senpai
			;;
		*weechat*)
			#weechat
			CHOICES="
				$icon_msg $(ba_tr "Hotlist Next") ^ 1 ^ sxmo_type -M Alt a
				$icon_arl $(ba_tr "History Previous") ^ 1 ^ sxmo_type -M Alt -k Less
				$icon_arr $(ba_tr "History Next") ^ 1 ^ sxmo_type -M Alt -k Greater
				$icon_trm $(ba_tr "Buffer") ^ 0 ^ sxmo_type '/buffer '
				$icon_aru $(ba_tr "Scroll up") ^ 1 ^ sxmo_type -k Prior
				$icon_ard $(ba_tr "Scroll down") ^ 1 ^ sxmo_type -k Next
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=weechat
			;;
		*" sms "*|*"missed call"*)
			number="$(printf "%s\n" "$WMNAME" | xargs -0 pnc find | tr -d '\n')"
			#sms
			CHOICES="
				$icon_msg $(ba_tr "Conversation") ^ 0 ^ sxmo_terminal.sh sxmo_modemtext.sh conversationloop $number
				$icon_msg $(ba_tr "Reply") ^ 0 ^ sxmo_modemtext.sh sendtextmenu $number
				$icon_phn $(ba_tr "Call") ^ 0 ^ sxmo_modemdial.sh $number
				$([ -d "$SXMO_LOGDIR/$number/attachments" ] && echo "$icon_att $(ba_tr "View Attachments") ^ 1 ^ sxmo_files.sh $SXMO_LOGDIR/$number/attachments --date-sort")
				$(

				found_numbers="$(printf %s "$number" | xargs -I{} pnc find "{}")"
				printf "%s\n" "$found_numbers" | while read -r line; do
					sxmo_contacts.sh --name "$line" | grep -q '???' && printf '%s %s ^ 1 ^ sxmo_contactmenu.sh newcontact %s\n' "$icon_usr" "$(printf "$(ba_tr "Add %s")" "$line")" "$line"
				done
				# if this is a group chain, then allow to add entire chain as a contact too
				if [ "$(printf "%s\n" "$found_numbers" | wc -l)" -gt 1 ]; then
					sxmo_contacts.sh --name "$number" | grep -q '???' && printf '%s %s ^ 1 ^ sxmo_contactmenu.sh newcontact %s\n' "$icon_usr" "$(printf "$(ba_tr "Add %s")" "$number")" "$number"
				fi

				)
				$icon_aru $(ba_tr "Scroll up") ^ 1 ^ sxmo_type -M Shift -M Ctrl b
				$icon_ard $(ba_tr "Scroll down") ^ 1 ^ sxmo_type -M Shift -M Ctrl f
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME="$(ba_tr "Phone")"
			;;
		*cmus*)
			# cmus
			# requires `:set set_term_title=false` in cmus to match the application
			CHOICES="
				$icon_itm $(ba_tr "Play") ^ 0 ^ cmus-remote -p
				$icon_pau $(ba_tr "Pause") ^ 0 ^ cmus-remote -u
				$icon_stp $(ba_tr "Stop") ^ 0 ^ cmus-remote -s
				$icon_nxt $(ba_tr "Next track") ^ 0 ^ cmus-remote -n
				$icon_prv $(ba_tr "Previous track") ^ 0 ^ cmus-remote -r
				$icon_rld $(ba_tr "Toggle repeat") ^ 0 ^ cmus-remote -R
				$icon_sfl $(ba_tr "Toggle random") ^ 0 ^ cmus-remote -S
				$icon_mnu $(ba_tr "Terminal menu") ^ 0 ^ sxmo_appmenu.sh $WMCLASS
			"
			WINNAME=cmus
			;;
		*iamb*)
			CHOICES="
				$icon_aru $(ba_tr "Page Up") ^ 1 ^ sxmo_type.sh -k Escape -M Ctrl -k b
				$icon_tab $(ba_tr "Toggle Selection") ^ 0 ^ sxmo_type.sh -k Escape -M Ctrl -k W m
				$icon_ard $(ba_tr "Page Down") ^ 1 ^ sxmo_type.sh -k Escape -M Ctrl -k f
				$icon_ret $(ba_tr "Reply To Message") ^ 0 ^ sxmo_type.sh -k Escape :reply -k Return
				$icon_tab $(ba_tr "New Tab") ^ 0 ^ sxmo_type.sh -k Escape :tab rooms -k Return
				$icon_arl $(ba_tr "Previous Tab") ^ 0 ^ sxmo_type.sh -k Escape :tabp -k Return
				$icon_arr $(ba_tr "Next Tab") ^ 0 ^ sxmo_type.sh -k Escape :tabn -k Return
				$icon_cls $(ba_tr "Close Tab") ^ 0 ^ sxmo_type.sh -k Escape :tabclose -k Return
				$icon_win $(ba_tr "Split View") ^ 0 ^ sxmo_type.sh -k Escape :split -k Return
				$icon_win $(ba_tr "Split View Vertical") ^ 0 ^ sxmo_type.sh -k Escape :vsplit -k Return
				$icon_msg $(ba_tr "All Chats") ^ 0 ^ sxmo_type.sh -k Escape :chats -k Return
				$icon_msg $(ba_tr "Direct Messages") ^ 0 ^ sxmo_type.sh -k Escape :dms -k Return
				$icon_grp $(ba_tr "Rooms") ^ 0 ^ sxmo_type.sh -k Escape :rooms -k Return
				$icon_glb $(ba_tr "Spaces") ^ 0 ^ sxmo_type.sh -k Escape :spaces -k Return
				$icon_sav $(ba_tr "Download") ^ 0 ^ sxmo_type.sh -k Escape :download -k Return
				$icon_cls $(ba_tr "Close View/Quit") ^ 0 ^ sxmo_type.sh -k Escape :quit -k Return
			"
			WINNAME=iamb
			;;
		*)
			# Now we fallback to the default terminal menu
			case "$WMCLASS" in
				st|st-*)
					CHOICES="
						$icon_trm $(ba_tr "New Terminal") ^ 0 ^ sxmo_terminal.sh
						$icon_cls $(ba_tr "Close Terminal") ^ 0 ^ sxmo_killwindow.sh
						$icon_itm $(ba_tr "Type complete") ^ 0 ^ sxmo_type -M Ctrl -M Shift -k u
						$icon_itm $(ba_tr "Toggle Selmode") ^ 0 ^ sxmo_type -M Ctrl -M Shift -k s
						$icon_cpy $(ba_tr "Copy complete") ^ 0 ^ sxmo_type -M Ctrl -M Shift -k i
						$icon_cpy $(ba_tr "Copy selection") ^ 0 ^ sxmo_type -M Ctrl -M Shift -k c
						$icon_pst $(ba_tr "Paste") ^ 0 ^ sxmo_type -M Ctrl -M Shift -k v
						$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type -M Ctrl -M Shift -k Prior
						$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type -M Ctrl -M Shift -k Next
						$icon_aru $(ba_tr "Scroll up") ^ 1 ^ sxmo_type -M Ctrl -M Shift -k b
						$icon_ard $(ba_tr "Scroll down") ^ 1 ^ sxmo_type -M Ctrl -M Shift -k f
						$icon_a2x $(ba_tr "Invert") ^ 1 ^ sxmo_type -M Ctrl -M Shift -k x
						$icon_kbd $(ba_tr "Hotkeys") ^ 0 ^ sxmo_appmenu.sh sthotkeys
					"
					WINNAME=St
					;;
				*terminal*|org.gnome.vte.application|org.gnome.vte.app.gtk4)
					CHOICES="$icon_kbd $(ba_tr "Hotkeys") ^ 0 ^ sxmo_appmenu.sh sthotkeys"
					WINNAME="$(ba_tr "Terminal")"
					;;
				*alacritty*)
					CHOICES="
						$icon_cpy $(ba_tr "Copy") ^ 0 ^ sxmo_type -M Shift -M Ctrl c
						$icon_pst $(ba_tr "Paste") ^ 0 ^ sxmo_type -M Shift -M Ctrl v
						$icon_vim $(ba_tr "VI Mode") ^ 0 ^ sxmo_type -M Ctrl -M Shift -k Space
						$icon_fnd $(ba_tr "Search Forward") ^ 0 ^ sxmo_type -M Ctrl -M Shift -k f
						$icon_fnd $(ba_tr "Search Backward") ^ 0 ^ sxmo_type -M Ctrl -M Shift -k b
						$icon_aru $(ba_tr "Search Previous") ^ 0 ^ sxmo_type -k Enter
						$icon_ard $(ba_tr "Search Next") ^ 0 ^ sxmo_type -M Shift -k Enter
						$icon_kbd $(ba_tr "Hotkeys") ^ 0 ^ sxmo_appmenu.sh sthotkeys
					"
					WINNAME=Alacritty
					;;
			esac
		esac
		;;
	*okular*)
		# Okular
		CHOICES="
			$icon_cfg $(ba_tr "Touch") $(
				sxmo_wm.sh inputevent touchscreen | grep -q on && \
				printf %b "$icon_ton ^ 0 ^ sxmo_wm.sh inputevent touchscreen off" || \
				printf %b "$icon_tof ^ 0 ^ sxmo_wm.sh inputevent touchscreen on"
			)
		$icon_cfg $(ba_tr "Fullscreen") ^ 0 ^ sxmo_type -k Ctrl -k Shift -k F
		$icon_cfg $(ba_tr "Menubar") ^ 0 ^ sxmo_type -k Ctrl -k M
		$icon_cfg $(ba_tr "Toolbars") ^ 0 ^ sxmo_type -k F7
		$icon_cfg $(ba_tr "SXMO Bar") ^ 0 ^ sxmo_wm.sh togglebar
		"
		WINNAME=Xournal
		;;
	*xournal*)
		# Xournalpp
		CHOICES="
			$icon_cfg $(ba_tr "Touch") $(
				sxmo_wm.sh inputevent touchscreen | grep -q on && \
				printf %b "$icon_ton ^ 0 ^ sxmo_wm.sh inputevent touchscreen off" || \
				printf %b "$icon_tof ^ 0 ^ sxmo_wm.sh inputevent touchscreen on"
			)
			$icon_flt $(ba_tr "Open") ^ 0 ^ sxmo_type -k Ctrl -k o
			$icon_zmi $(ba_tr "Zoom") ^ 1 ^ sxmo_type -k Ctrl -k plus
			$icon_zmo $(ba_tr "Zoom") ^ 1 ^ sxmo_type -k Ctrl -k minus
			$icon_zmi $(ba_tr "Next Page") ^ 1 ^ sxmo_type -k Next
			$icon_zmo $(ba_tr "Prev Page") ^ 1 ^ sxmo_type -k Prior
			$icon_cfg $(ba_tr "Menubar") ^ 0 ^ sxmo_type -k F10
			$icon_cfg $(ba_tr "Toolbars") ^ 0 ^ sxmo_type -k F9
			$icon_cfg $(ba_tr "SXMO Bar") ^ 0 ^ sxmo_wm.sh togglebar
		"
		WINNAME=Xournal
		;;
	*zathura*)
		# Zathura
		CHOICES="
			$icon_flt $(ba_tr "Open") ^ 0 ^ sxmo_type -k o
			$icon_zmi $(ba_tr "Zoom") ^ 1 ^ sxmo_type -k plus
			$icon_zmo $(ba_tr "Zoom") ^ 1 ^ sxmo_type -k minus
			$icon_arl $(ba_tr "History") ^ 1 ^ sxmo_type -M Ctrl -k o
			$icon_arr $(ba_tr "History") ^ 1 ^ sxmo_type -M Ctrl -k i
			$icon_cfg $(ba_tr "Invert") ^ 0 ^ sxmo_type -M Ctrl -k r
			$icon_flt $(ba_tr "Index") ^ 0 ^ sxmo_type -k Tab
			$icon_cfg $(ba_tr "Fit") ^ 0 ^ sxmo_type -k a
			$icon_cfg $(ba_tr "Width mode") ^ 0 ^ sxmo_type -k s
		"
		WINNAME=Zathura
		;;
	*netsurf*)
		# Netsurf
		CHOICES="
			$icon_flt $(ba_tr "Pipe URL") ^ 0 ^ sxmo_urlhandler.sh
			$icon_lnk $(ba_tr "Enter URL") ^ 0 ^ sxmo_type.sh -M Ctrl -k l
			$icon_zmi $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Ctrl -k plus
			$icon_zmo $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Ctrl -k minus
			$icon_arl $(ba_tr "History") ^ 1 ^ sxmo_type -M Alt -k Left
			$icon_arr $(ba_tr "History") ^ 1 ^ sxmo_type -M Alt -k Right
		"
		WINNAME=Netsurf
		;;
	*surf*)
		# Surf
		CHOICES="
			$icon_glb $(ba_tr "Navigate") ^ 0 ^ sxmo_type -M Ctrl g
			$icon_lnk $(ba_tr "Link Menu") ^ 0 ^ sxmo_type -M Ctrl d
			$icon_flt $(ba_tr "Pipe URL") ^ 0 ^ sxmo_urlhandler.sh
			$icon_fnd $(ba_tr "Search Page") ^ 0 ^ sxmo_type -M Ctrl f
			$icon_fnd $(ba_tr "Find Next") ^ 0 ^ sxmo_type -M Ctrl n
			$icon_zmi $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Shift -M Ctrl k
			$icon_zmo $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Shift -M Ctrl j
			$icon_aru $(ba_tr "Scroll") ^ 1 ^ sxmo_type -M Shift -k Space
			$icon_ard $(ba_tr "Scroll") ^ 1 ^ sxmo_type -k Space
			$icon_itm $(ba_tr "JS Toggle") ^ 1 ^ sxmo_type -M Shift -M Ctrl s
			$icon_arl $(ba_tr "History") ^ 1 ^ sxmo_type -M Ctrl h
			$icon_arr $(ba_tr "History") ^ 1 ^ sxmo_type -M Ctrl l
			$icon_rld $(ba_tr "Refresh") ^ 0 ^ sxmo_type -M Shift -M Ctrl r
		"
		WINNAME=Surf
		;;
	*falkon*)
		# Falkon
		CHOICES="
			$icon_flt $(ba_tr "Pipe URL") ^ 0 ^ sxmo_urlhandler.sh
			$icon_tab $(ba_tr "New Tab") ^ 0 ^ sxmo_type -M Ctrl t
			$icon_win $(ba_tr "New Window") ^ 0 ^ sxmo_type -M Ctrl n
			$icon_cls $(ba_tr "Close Tab") ^ 0 ^ sxmo_type -M Ctrl w
			$icon_zmi $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Ctrl -k plus
			$icon_zmo $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Ctrl -k minus
			$icon_arl $(ba_tr "History") ^ 1 ^ sxmo_type -M Alt -k Left
			$icon_arr $(ba_tr "History") ^ 1 ^ sxmo_type -M Alt -k Right
			$icon_win $(ba_tr "Home") ^ 0 ^ sxmo_type -M Alt -k Home
			$icon_zmo $(ba_tr "Full Screen") ^ 0 ^ sxmo_type -k F11
			$icon_rld $(ba_tr "Refresh") ^ 0 ^ sxmo_type -M Shift -M Ctrl r
		"
		WINNAME=Falkon
		;;
	*firefox*|*navigator*)
		# Firefox
		CHOICES="
			$icon_flt $(ba_tr "Pipe URL") ^ 0 ^ sxmo_urlhandler.sh
			$icon_tab $(ba_tr "New Tab") ^ 0 ^ sxmo_type -M Ctrl t
			$icon_win $(ba_tr "New Window") ^ 0 ^ sxmo_type -M Ctrl n
			$icon_cls $(ba_tr "Close Tab") ^ 0 ^ sxmo_type -M Ctrl w
			$icon_zmi $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Ctrl -k plus
			$icon_zmo $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Ctrl -k minus
			$icon_arl $(ba_tr "History") ^ 1 ^ sxmo_type -M Alt -k Left
			$icon_arr $(ba_tr "History") ^ 1 ^ sxmo_type -M Alt -k Right
			$icon_win $(ba_tr "Home") ^ 0 ^ sxmo_type -M Alt -k Home
			$icon_zmo $(ba_tr "Full Screen") ^ 0 ^ sxmo_type -k F11
			$icon_rld $(ba_tr "Refresh") ^ 0 ^ sxmo_type -M Shift -M Ctrl r
		"
		WINNAME=Firefox
		;;
	*krita*)
		# Krita
		CHOICES="
			$icon_fnd $(ba_tr "Open") ^ 0 ^ sxmo_type -M Ctrl o
			$icon_sav $(ba_tr "Save") ^ 0 ^ sxmo_type -M Ctrl s
			$icon_pst $(ba_tr "Paste") ^ 0 ^ sxmo_type -M Ctrl v
			$icon_del $(ba_tr "Delete") ^ 0 ^ sxmo_type -k Delete
			$icon_win $(ba_tr "Select") ^ 0 ^ sxmo_type -M Ctrl r
			$icon_modem_disabled $(ba_tr "Deselect") ^ 0 ^ sxmo_type -M Ctrl -M Shift a
			$icon_wn2 $(ba_tr "Crop") ^ 0 ^ sxmo_type c
			$icon_flt $(ba_tr "Fill") ^ 0 ^ sxmo_type f
			$icon_modem_connected $(ba_tr "Gradient") ^ 0 ^ sxmo_type g
			$icon_dof $(ba_tr "HSV Adjust") ^ 0 ^ sxmo_type -M Ctrl u
			$icon_cls $(ba_tr "Close Image") ^ 0 ^ sxmo_type -M Ctrl w
		"
		WINNAME=Krita
		;;
	*vimb*)
		CHOICES="
			$icon_glb $(ba_tr "Navigate") ^ 0 ^ sxmo_type -k Escape o
			$icon_zmi $(ba_tr "Zoom") ^ 1 ^ sxmo_type -k Escape zi
			$icon_zmo $(ba_tr "Zoom") ^ 1 ^ sxmo_type -k Escape zo
			$icon_arl $(ba_tr "History") ^ 1 ^ sxmo_type -M Ctrl o
			$icon_arr $(ba_tr "History") ^ 1 ^ sxmo_type -M Ctrl i
			$icon_rld $(ba_tr "Refresh") ^ 0 ^ sxmo_type -k Escape r
		"
		WINNAME=Vimb
		;;
	*geopard*)
		# Geopard
		CHOICES="
			$icon_flt $(ba_tr "Pipe URL") ^ 0 ^ sxmo_urlhandler.sh
			$icon_pls $(ba_tr "New Tab") ^ 0 ^ sxmo_type -M Ctrl t
			$icon_cls $(ba_tr "Close Tab") ^ 0 ^ sxmo_type -M Ctrl w
			$icon_bok $(ba_tr "Open Bookmarks") ^ 0 ^ sxmo_type -M Ctrl b
			$icon_pls $(ba_tr "Add Bookmark") ^ 0 ^ sxmo_type -M Ctrl d
			$icon_edt $(ba_tr "Edit Bookmarks") ^ 0 ^ sxmo_terminal.sh $EDITOR ~/.local/share/geopard/bookmarks.gemini
			$icon_zmi $(ba_tr "Increase Font Size") ^ 1 ^ sxmo_type -M Ctrl -k plus
			$icon_zmo $(ba_tr "Decrease Font Size") ^ 1 ^ sxmo_type -M Ctrl -k minus
			$icon_arl $(ba_tr "History Back") ^ 1 ^ sxmo_type -M Alt -k Left
			$icon_arr $(ba_tr "History Forward") ^ 1 ^ sxmo_type -M Alt -k Right
			$icon_fnd $(ba_tr "URL Bar") ^ 0 ^ sxmo_type -k F6
			$icon_rld $(ba_tr "Refresh") ^ 0 ^ sxmo_type -k F6 -k Return
			"
		WINNAME=Geopard
		;;
	*lagrange*)
		# Lagrange
		CHOICES="
			$icon_mnu $(ba_tr "Toggle sidebar") ^ 0 ^ sxmo_type -M Shift -M Ctrl p
			$icon_bok $(ba_tr "Open bookmarks") ^ 0 ^ sxmo_type -M Ctrl l && sxmo_type 'about:bookmarks' -k Return
			$icon_pls $(ba_tr "Add bookmark") ^ 0 ^ sxmo_type -M Ctrl d
			$icon_zmi $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Ctrl -k equal
			$icon_zmo $(ba_tr "Zoom") ^ 1 ^ sxmo_type -M Ctrl -k minus
			$icon_aru $(ba_tr "Parent dir") ^ 1 ^ sxmo_type -M Alt -k Up
			$icon_arl $(ba_tr "History") ^ 1 ^ sxmo_type -M Alt -k Left
			$icon_arr $(ba_tr "History") ^ 1 ^ sxmo_type -M Alt -k Right
			$icon_rld $(ba_tr "Refresh") ^ 0 ^ sxmo_type -M Ctrl r
		"
		WINNAME=Lagrange
		;;
	org.gnome.maps)
	CHOICES="
		$icon_gps $(ba_tr "Toggle Geoclue") ^ 0 ^ superctl status geoclue-agent |grep started >/dev/null && superctl stop geoclue-agent || superctl start geoclue-agent
		$icon_zmi $(ba_tr "Zoom in") ^ 1 ^ sxmo_type -M ctrl =
		$icon_zmo $(ba_tr "Zoom out") ^ 1 ^ sxmo_type -M ctrl -k minus
		$icon_fnd $(ba_tr "Explore POI") ^ 0 ^ sxmo_type -M ctrl -M Shift F
		$icon_fnd $(ba_tr "Search") ^ 0 ^ sxmo_type -M ctrl f
		$icon_lst $(ba_tr "Show last results") ^ 0 ^ sxmo_type -M ctrl r
		$icon_map $(ba_tr "Toggle route planner") ^ 0 ^ sxmo_type -M ctrl d
		$icon_gps $(ba_tr "Show current location") ^ 0 ^ sxmo_type -M ctrl l
		"
		WINNAME="$(ba_tr "Maps")"
		;;
	*mepo*)
		# Mepo
		# The choices / hotkeys for the contextmenu are generated through mepo's
		# own scripting to be in congruence since the same menu can be launched
		# via mepo's UI as well, this compatibility is available as of mepo 0.4
		CHOICES="$(mepo_ui_central_menu.sh menuoptions | awk -F^ '{ print $1 "^ 0 ^ sxmo_type" $3  }')"
		WINNAME=Mepo
		;;
	*foxtrot*)
		# Foxtrot GPS
		CHOICES="
			$icon_zmi $(ba_tr "Zoom") ^ 1 ^ sxmo_type i
			$icon_zmo $(ba_tr "Zoom") ^ 1 ^ sxmo_type o
			$icon_itm $(ba_tr "Panel Toggle") ^ 1 ^ sxmo_type m
			$icon_itm $(ba_tr "GPSD Toggle") ^ 1 ^ sxmo_type a
		"
		WINNAME="$(ba_tr "Maps")"
		;;
	*badwolf*)
		# Badwolf Browser
		CHOICES="
			$icon_tab $(ba_tr "New Tab") ^ 0 ^ sxmo_type -M Ctrl -k t
			$icon_cls $(ba_tr "Close Tab") ^ 0 ^ sxmo_type -M Alt -k d
			$icon_fnd $(ba_tr "Reset Zoom") ^ 0 ^ sxmo_type -M Ctrl -k 0
			$icon_arr $(ba_tr "History") ^ 1 ^ sxmo_type -M Ctrl ]
			$icon_arl $(ba_tr "History") ^ 1 ^ sxmo_type -M Ctrl [
			$icon_arr $(ba_tr "Next Tab") ^ 1 ^ sxmo_type -M Alt -k Right
			$icon_arl $(ba_tr "Previous Tab") ^ 1 ^ sxmo_type -M Alt -k Left
			$icon_rld $(ba_tr "Refresh") ^ 0 ^ sxmo_type -M Shift -M Ctrl -k r
			$icon_fnd $(ba_tr "Search") ^ 0 ^ sxmo_type -M Shift -M Ctrl -k f
			$icon_arr $(ba_tr "Next (Search)") ^ 0 ^ sxmo_type -M Shift -M Ctrl -k g
			$icon_arl $(ba_tr "Previous (Search)") ^ 0 ^ sxmo_type -M Shift -M Ctrl -M Shift -k g
			$icon_flt $(ba_tr "URL Bar") ^ 0 ^ sxmo_type -M Shift -M Ctrl l
			$icon_fnd $(ba_tr "Open Web Inspector") ^ 0 ^ sxmo_type -k F12
		"
		WINNAME=Badwolf
		;;
	*acme*)
		# Acme
		CHOICES="
			$icon_mse $(ba_tr "2 (Right) [2s delay]") ^ 0 ^ sleep 2 && xdotool click 3
			$icon_mse $(ba_tr "3 (Middle) [2s delay]") ^ 0 ^ sleep 2 && xdotool click 2
			$icon_itm $(ba_tr "Autocomplete") ^ 0 ^ sxmo_type.sh -M Ctrl -k f
			$icon_exp $(ba_tr "Select Last Typed Text") ^ 0 ^ sxmo_type.sh -M Escape
			$icon_del $(ba_tr "Delete To Start Of Line") ^ 0 ^ sxmo_type.sh -M Ctrl -k U
			$icon_arl $(ba_tr "Move To Start Of Line") ^ 0 ^ sxmo_type.sh -M Ctrl -k A
			$icon_arr $(ba_tr "Move To End Of Line") ^ 0 ^ sxmo_type.sh -M Ctrl -k E
		"
		WINNAME=Acme
		;;
	*mupdf*)
		# Mupdf
		CHOICES="
			$icon_nxt $(ba_tr "Next Page") ^ 0 ^ sxmo_type -k Space
			$icon_prv $(ba_tr "Previous Page") ^ 0 ^ sxmo_type -k b
			$icon_chk $(ba_tr "Mark Page") ^ 0 ^ sxmo_type -k m
			$icon_ret $(ba_tr "Pop To Last Mark") ^ 0 ^ sxmo_type -k t
			$icon_zmi $(ba_tr "Zoom In") ^ 1 ^ sxmo_type -k +
			$icon_zmo $(ba_tr "Zoom Out") ^ 1 ^ sxmo_type -k -
			$icon_fnd $(ba_tr "Fit Width") ^ 0 ^ sxmo_type -k W
			$icon_fnd $(ba_tr "Fit Height") ^ 0 ^ sxmo_type -k H
			$icon_fnd $(ba_tr "Zoom To Fit") ^ 0 ^ sxmo_type -k Z
			$icon_fnd $(ba_tr "Reset Zoom") ^ 0 ^ sxmo_type -k z
			$icon_rol $(ba_tr "Rotate Counterclockwise") ^ 0 ^ sxmo_type -k [
			$icon_ror $(ba_tr "Rotate Clockwise") ^ 0 ^ sxmo_type -k ]
			$icon_fnd $(ba_tr "Search") ^ 0 ^ sxmo_type -k /
		"
		WINNAME=Mupdf
		;;
	*tabbed*)
		# Tabbed
		CHOICES="
			$icon_tab $(ba_tr "New Tab") ^ 0 ^ sxmo_type.sh -M Ctrl -M Shift -M Enter
			$icon_arl $(ba_tr "Previous Tab") ^ 1 ^ sxmo_type.sh -M Ctrl -M Shift -k h
			$icon_arr $(ba_tr "Next Tab") ^ 1 ^ sxmo_type.sh -M Ctrl -M Shift -k l
			$icon_arl $(ba_tr "Move Tab Left") ^ 1 ^ sxmo_type.sh -M Ctrl -M Shift -k j
			$icon_arr $(ba_tr "Move Tab Right") ^ 1 ^ sxmo_type.sh -M Ctrl -M Shift -k k
			$icon_mnu $(ba_tr "Menu Prompt") ^ 0 ^ sxmo_type.sh -M Ctrl -k U0060
			$icon_cls $(ba_tr "Close Tab") ^ 0 ^ sxmo_type.sh -M Ctrl -k q
		"
		WINNAME=Tabbed
		;;
	*links*)
		# Links Browser
		CHOICES="
			$icon_mnu $(ba_tr "Menu") ^ 0 ^ sxmo_type.sh -k Escape
			$icon_ret $(ba_tr "Follow Link") ^ 0 ^ sxmo_type.sh -k Enter
			$icon_arl $(ba_tr "History") ^ 1 ^ sxmo_type.sh -k z
			$icon_arr $(ba_tr "History") ^ 1 ^ sxmo_type.sh -k x
			$icon_glb $(ba_tr "Enter URL") ^ 0 ^ sxmo_type.sh -k g
			$icon_glb $(ba_tr "Edit Current URL") ^ 0 ^ sxmo_type.sh -k G
			$icon_glb $(ba_tr "View Highlighted URL") ^ 0 ^ sxmo_type.sh -M Ctrl -k g
			$icon_cam $(ba_tr "Toggle Images") ^ 0 ^ sxmo_type.sh -k U002A
			$icon_aru $(ba_tr "Scroll Up") ^ 1 ^ sxmo_type.sh -k p
			$icon_ard $(ba_tr "Scroll Down") ^ 1 ^ sxmo_type.sh -k l
			$icon_arl $(ba_tr "Scroll Left") ^ 1 ^ sxmo_type.sh -k U005B
			$icon_arr $(ba_tr "Scroll Right") ^ 1 ^ sxmo_type.sh -k U005D
		"
		WINNAME=Links
		;;
	*)
		# Default system menu (no matches)
		CHOICES="
			$icon_trm $(ba_tr "Terminal") ^ 0 ^ st -e ${SHELL:-/bin/sh}
			$icon_grd $(ba_tr "Apps") ^ 0 ^ sxmo_appmenu.sh applications
			$icon_grd $(ba_tr "Scripts") ^ 0 ^ sxmo_appmenu.sh scripts
			$icon_dir $(ba_tr "Files") ^ 0 ^ xfiles
			$icon_phn $(ba_tr "Dialer") ^ 0 ^ xdialer
			$icon_phl $(ba_tr "Call Log") ^ 0 ^ xcalllog
			$icon_msg $(ba_tr "Texts") ^ 0 ^ xsms
			$icon_usr $(ba_tr "Contacts") ^ 0 ^ xcontacts
			$icon_bel $(ba_tr "Alarms") ^ 0 ^ xalarm
			$icon_cal $(ba_tr "Calendar") ^ 0 ^ xcalendar
			$(
				bt_is_unblocked &&
				printf %b "$icon_bth $(ba_tr "Bluetooth") ^ 1 ^ sxmo_bluetoothmenu.sh"
			)
			$icon_cam $(ba_tr "Camera") ^ 0 ^ xcamera
			$icon_scn $(ba_tr "QR Scanner") ^ 0 ^ xqr
			$(
				[ ! -e /tmp/bananarchy_duress_mode ] &&
				printf %b "$icon_2fa $(ba_tr "BAuth 2FA") ^ 0 ^ xbauth"
			)
			$icon_clc $(ba_tr "Calculator") ^ 0 ^ xrpn
			$(
				[ ! -e /tmp/bananarchy_duress_mode ] &&
				printf %b "$icon_trm $(ba_tr "Yabasic IDE") ^ 0 ^ xyab"
			)
			$(
				brightness=""
				if [ -r /sys/class/leds/white:torch/brightness ]; then
					read -r brightness < /sys/class/leds/white:torch/brightness 2>/dev/null || brightness=""
				elif [ -r /sys/class/leds/white:flash/brightness ]; then
					read -r brightness < /sys/class/leds/white:flash/brightness 2>/dev/null || brightness=""
				fi
				if [ -n "$brightness" ]; then
					printf "%s %s " "$icon_fll" "$(ba_tr "Flashlight")"
					[ "$brightness" -gt 0 ] 2>/dev/null &&
						printf %b "$icon_ton" ||  printf %b "$icon_tof";
					printf %b "^ 1 ^ sxmo_flashtoggle.sh"
				fi
			)
			$icon_net $(ba_tr "Networks") ^ 0 ^ sxmo_networks.sh
			$icon_mus $(ba_tr "Audio") ^ 0 ^ sxmo_audio.sh
			$icon_phn $(ba_tr "Modem") ^ 0 ^ sxmo_appmenu.sh modem
			$icon_win $(ba_tr "Windows") ^ 0 ^ sxmo_wmmenu.sh
			$icon_cfg $(ba_tr "Config") ^ 0 ^ sxmo_appmenu.sh config
			$icon_pwr $(ba_tr "Power") ^ 0 ^ sxmo_appmenu.sh power
		"
		WINNAME="$(ba_tr "Sys")"
		;;
esac

printf "%b\n" "$WINNAME"
printf "%b\n" "$CHOICES"
