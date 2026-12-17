#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Bananarchy Networks wrapper — routes to native xnetworks DWM plugin
if command -v xnetworks >/dev/null 2>&1 && [ -n "${DISPLAY:-}" ]; then
  exec xnetworks "$@"
fi
exec /usr/bin/dwm-plugin networks "$@"
