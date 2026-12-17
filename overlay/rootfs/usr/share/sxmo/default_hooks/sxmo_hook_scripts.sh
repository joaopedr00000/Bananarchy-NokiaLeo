#!/bin/sh
# configversion: 79862f7af2e87209475e387e7abd17c0
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# This script will output the content of the scripts menu

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh
# shellcheck source=configs/default_hooks/sxmo_hook_icons.sh
. sxmo_hook_icons.sh

SCRIPTS_CACHE="${XDG_RUNTIME_DIR:-/tmp}/sxmo_scripts.cache"
APPSCRIPTS_DIR="$(xdg_data_path sxmo/appscripts)"
if [ -f "$SCRIPTS_CACHE" ] && [ ! "$0" -nt "$SCRIPTS_CACHE" ] && \
   [ ! "$APPSCRIPTS_DIR" -nt "$SCRIPTS_CACHE" ] && \
   { [ ! -e "$XDG_CONFIG_HOME/sxmo/userscripts" ] || [ ! "$XDG_CONFIG_HOME/sxmo/userscripts" -nt "$SCRIPTS_CACHE" ]; }; then
	cat "$SCRIPTS_CACHE"
	exit 0
fi

exec 3>&1 > "$SCRIPTS_CACHE.tmp"
trap 'mv -f "$SCRIPTS_CACHE.tmp" "$SCRIPTS_CACHE" 2>/dev/null; cat "$SCRIPTS_CACHE" >&3 2>/dev/null' EXIT

write_line() {
	printf "%s ^ 0 ^ %s\n" "$1" "$2"
}

get_title() {
	title=""
	while IFS= read -r line; do
		case "$line" in
			"# title=\""*"\"")
				title="${line#*# title=\"}"
				title="${title%\"*}"
				title="$(eval "printf '%s' \"$title\"" 2>/dev/null || printf '%s' "$title")"
				break
				;;
		esac
	done < "$1"
	if [ -n "$title" ]; then
		printf "%s\n" "$title"
	else
		printf "%s %s\n" "$icon_itm" "${1##*/}"
	fi
}

if [ -f "$XDG_CONFIG_HOME/sxmo/userscripts" ]; then
	cat "$XDG_CONFIG_HOME/sxmo/userscripts"
elif [ -d "$XDG_CONFIG_HOME/sxmo/userscripts" ]; then
	find -L "$XDG_CONFIG_HOME/sxmo/userscripts" -type f -o -type l | sort -f | while read -r script; do
		title="$(get_title "$script")"
		write_line "$title" "$script"
	done
	write_line "$icon_cfg Edit Userscripts" "sxmo_terminal.sh $EDITOR $XDG_CONFIG_HOME/sxmo/userscripts/*"
fi

# System Scripts
if [ -n "$APPSCRIPTS_DIR" ]; then
	find "$APPSCRIPTS_DIR" -type f -o -type l | sort -f | while read -r script; do
		case "${script##*/}" in
			sxmo_record.sh|sxmo_screenshot.sh|sxmo_websearch.sh|sxmo_youtube*.sh)
				continue
				;;
		esac
		title="$(get_title "$script")"
		write_line "$title" "$script"
	done
fi
