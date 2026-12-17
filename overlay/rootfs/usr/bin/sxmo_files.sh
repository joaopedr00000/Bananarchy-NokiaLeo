#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors
# title="$icon_dir Files"

case " $* " in
  *" --select-only "*)
    ;;
  *)
    if command -v xfiles >/dev/null 2>&1; then
      if [ $# -gt 0 ] && [ -d "$1" ]; then
        exec xfiles "$1"
      fi
      exec xfiles
    fi
    ;;
esac

. sxmo_common.sh

set -e

usage() {
  printf "%s <FILES> [--date-sort] [--reverse-sort] [--select-only] [-h help]\n" \
    "$(basename "$0")"
  exit 1
}

DIR="$HOME"
SORT=
REVERSE=
SELECTONLY=0

while [ -n "${1:-}" ]; do
  case "$1" in
    --select-only)
      SELECTONLY=1
      ;;
    --date-sort)
      SORT="--sort=t"
      ;;
    --reverse-sort)
      REVERSE="-r"
      ;;
    -h)
      usage
      ;;
    *)
      DIR="$1"
      ;;
  esac
  shift
done

cd "$DIR"

[ -r /usr/share/sxmo/bananarchy-i18n.sh ] && . /usr/share/sxmo/bananarchy-i18n.sh || { ba_tr() { printf '%s\n' "$1"; }; ba_tr_n() { [ "${3:-1}" = "1" ] && printf '%s\n' "$1" || printf '%s\n' "$2"; }; }

lbl_reload="$(ba_tr "Reload")"
lbl_open_term="$(ba_tr "Open in terminal")"
lbl_close_menu="$(ba_tr "Close Menu")"
lbl_sort_by="$(ba_tr "Sort By")"
lbl_cant="$(ba_tr "Can't do this")"

sort_loop() {
  lbl_sort_date="$(ba_tr "date")"
  lbl_sort_name="$(ba_tr "name")"
  lbl_sort_desc="$(ba_tr "desc")"
  lbl_sort_asc="$(ba_tr "asc")"
  CHOICES="$([ -z "$SORT" ] && printf '%s' "$lbl_sort_date" || printf '%s' "$lbl_sort_name")\n$([ -z "$REVERSE" ] && printf '%s' "$lbl_sort_desc" || printf '%s' "$lbl_sort_asc")\n"

  PICKED="$(
    printf %b "$CHOICES" |
    sxmo_dmenu.sh -p "$(ba_tr "Sort")" -i
  )"

  case "$PICKED" in
    "$lbl_sort_date")
      SORT="--sort=t"
      ;;
    "$lbl_sort_name")
      SORT=
      ;;
    "$lbl_sort_desc")
      REVERSE="-r"
      ;;
    "$lbl_sort_asc")
      REVERSE=
      ;;
  esac
}

while true; do
  # shellcheck disable=SC2086
  FILES="$(ls -1p $SORT $REVERSE)"
  CHOICES="$(printf '%s\n%s\n%s\n%s\n' "$lbl_reload" "$lbl_open_term" "$lbl_close_menu" "$lbl_sort_by"; printf %b '../\n*\n'"$FILES")"
  DIR="$(basename "$(pwd)")"
  TRUNCATED="$(printf %.7s "$DIR")"
  if [ "$DIR" != "$TRUNCATED" ]; then
    DIR="$TRUNCATED..."
  fi

  PICKED="$(
    printf %b "$CHOICES" |
    sxmo_dmenu.sh -p "$DIR" -i
  )"

  case "$PICKED" in
    "$lbl_sort_by")
      sort_loop
      ;;
    "$lbl_open_term")
      exec sxmo_terminal.sh
      ;;
    "$lbl_close_menu")
      exit 0
      ;;
    "$lbl_reload")
      continue
      ;;
    \*)
      if [ -n "$SELECTONLY" ]; then
        printf %s "$lbl_cant"
      else
        sxmo_open.sh -a ./*
      fi
      ;;
    *)
      [ -d "$PICKED" ] && cd "$PICKED" && continue
      if [ -f "$PICKED" ]; then
        if [ "$SELECTONLY" -eq 1 ]; then
          printf "%s" "$(pwd)/$PICKED" && exit
        else
          sxmo_open.sh -a "$PICKED"
        fi
      fi
      ;;
  esac
done
