#!/bin/sh
# configversion: 6231f22a7daf07776a7cfc2c108d4a7a
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# This script is executed before reboot and poweroff the system
#
# The following parameters are provided:
# $1 = Action (poweroff or reboot)

brightnessctl -d camera:flash set 0 >/dev/null 2>&1 || true
brightnessctl -d white:torch set 0 >/dev/null 2>&1 || true
brightnessctl -d white:kbd_backlight set 0 >/dev/null 2>&1 || true
brightnessctl -d backlight set 0 >/dev/null 2>&1 || true
sync

