#!/bin/sh
# configversion: 00000000000000000000000000000000
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2025 Bananarchy Contributors
# shellcheck disable=SC2154

# include common definitions
# shellcheck source=configs/default_hooks/sxmo_hook_icons.sh
export PATH="${HOME:-/home/user}/.local/bin:${HOME:-/home/user}/.config/sxmo/hooks:/usr/share/sxmo/default_hooks:$PATH"
. sxmo_hook_icons.sh

GAMES_CACHE="${XDG_RUNTIME_DIR:-/tmp}/sxmo_games.cache"
if [ -f "$GAMES_CACHE" ] && [ ! "$0" -nt "$GAMES_CACHE" ] && [ ! /usr/bin -nt "$GAMES_CACHE" ] && [ ! /usr/local/bin -nt "$GAMES_CACHE" ] && [ ! "${HOME:-/home/user}/.local/bin" -nt "$GAMES_CACHE" ]; then
	cat "$GAMES_CACHE"
	exit 0
fi

exec 3>&1 > "$GAMES_CACHE.tmp"
trap 'mv -f "$GAMES_CACHE.tmp" "$GAMES_CACHE" 2>/dev/null; cat "$GAMES_CACHE" >&3 2>/dev/null' EXIT

write_line() {
	printf "%s ^ 0 ^ %s\n" "$1" "$2"
}

write_line_app() {
	executable="$1"
	label="$2"
	command="$3"
	if command -v "$executable" >/dev/null; then
		write_line "$label" "$command"
	fi
}

write_line_app snake "$icon_gam Snake" "snake"
write_line_app tetris "$icon_gam Tetris" "tetris"
write_line_app scoundrel "$icon_gam Scoundrel" "scoundrel"
write_line_app gambatte "$icon_gam Game Boy (Gambatte)" "gambatte"
write_line_app remedy "$icon_gam ReMEdy (J2ME)" "remedy"
