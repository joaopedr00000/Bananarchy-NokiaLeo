#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# include common definitions
# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh
[ -r /usr/share/sxmo/bananarchy-i18n.sh ] && . /usr/share/sxmo/bananarchy-i18n.sh || { ba_tr() { printf '%s\n' "$1"; }; ba_tr_n() { [ "${3:-1}" = "1" ] && printf '%s\n' "$1" || printf '%s\n' "$2"; }; }

change_alpine() {
	zone="$1"
	case "$zone" in
		''|/*|*[!A-Za-z0-9_+./-]*)
			printf '%s\n' "$(ba_tr "Invalid timezone")" >&2
			return 2
			;;
	esac
	case "/$zone/" in
		*/../*|*/./*)
			printf '%s\n' "$(ba_tr "Invalid timezone")" >&2
			return 2
			;;
	esac
	printf "$(ba_tr "Changing timezone to %s")\n" "$zone"

	if ! doas -n /usr/sbin/setup-timezone -z "$zone"; then
		notify-send "Data e hora" "$(ba_tr "Could not change timezone")" 2>/dev/null || true
		return 1
	fi
	configured="$(cat /etc/timezone 2>/dev/null || true)"
	localtime="$(readlink /etc/localtime 2>/dev/null || true)"
	if [ "$configured" != "$zone" ] || \
		[ "$localtime" != "/etc/zoneinfo/$zone" ] && \
		[ "$localtime" != "/usr/share/zoneinfo/$zone" ]; then
		notify-send "Data e hora" "$(ba_tr "Timezone was not applied")" 2>/dev/null || true
		return 1
	fi
	if [ -x /usr/bin/bananarchy-time-sync.sh ]; then
		/usr/bin/bananarchy-time-sync.sh refresh-ui >/dev/null 2>&1 || true
	else
		sxmo_hook_statusbar.sh time
	fi

	printf '%s\n' "$(ba_tr "Timezone changed ok")"
}

menu() {
	zoneinfo_dir=$(xdg_data_path zoneinfo)
	T="$(
		find "$zoneinfo_dir" -type f |
		sed  "s#^${zoneinfo_dir}/##g" |
		sort |
		sxmo_dmenu.sh -p "$(ba_tr "Timezone")" -i
	)" || exit 0
	sxmo_terminal.sh "$0" "$T"
}

if [ $# -gt 0 ]; then
	trap "read -r" EXIT
	set -e

	change_alpine "$@"
else
	menu
fi
