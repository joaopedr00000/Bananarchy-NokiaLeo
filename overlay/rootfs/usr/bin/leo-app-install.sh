#!/bin/sh
# Only install curated native packages from already configured signed APK repositories.
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
[ "$(id -u)" = 0 ] && [ "$#" = 1 ] || exit 2
case "$1" in lynx|mc|nnn|ncdu|calcurse|irssi) ;; *) exit 2;; esac
exec /sbin/apk add --no-cache "$1"
