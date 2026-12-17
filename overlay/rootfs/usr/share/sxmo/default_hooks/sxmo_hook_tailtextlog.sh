#!/bin/sh
# configversion: 10dbe6b2a440db545baeeef27c58e076
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

if command -v xsms >/dev/null 2>&1; then
  exec xsms tailtextlog "$@"
fi
exec /usr/bin/dwm-plugin sms tailtextlog "$@"
