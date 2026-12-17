#!/bin/sh
# configversion: 26b9fe022a43d084906232c0de6739dd
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

# This script is executed after receiving a text, mms, or vvm.
# It delegates to sxmo_hook_notification.sh so SMS and system notifications
# share the configured Notification / SMS sound (~/.config/sxmo/notif_sound)
# and vibration settings without playing duplicate alerts.

# shellcheck source=scripts/core/sxmo_common.sh
. sxmo_common.sh

exec sxmo_hook_notification.sh --sms "$@"
