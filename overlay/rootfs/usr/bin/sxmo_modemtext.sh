#!/bin/sh
if command -v xsms >/dev/null 2>&1; then
  exec xsms "$@"
fi
exec /usr/bin/dwm-plugin sms "$@"
