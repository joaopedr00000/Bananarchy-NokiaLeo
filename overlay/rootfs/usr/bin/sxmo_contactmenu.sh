#!/bin/sh
if command -v xcontacts >/dev/null 2>&1; then
  exec xcontacts "$@"
fi
exec /usr/bin/dwm-plugin contacts "$@"
