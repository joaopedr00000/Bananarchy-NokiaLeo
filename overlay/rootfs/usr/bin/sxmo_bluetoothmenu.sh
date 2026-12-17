#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Bananarchy Bluetooth menu wrapper — routes to native xnetworks Bluetooth tab
if command -v xnetworks >/dev/null 2>&1 && [ -n "${DISPLAY:-}" ]; then
  exec xnetworks bluetooth
fi
exec /usr/bin/dwm-plugin networks bluetooth
