#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
if command -v xmodem >/dev/null 2>&1 && [ -n "${DISPLAY:-}" ]; then
  exec xmodem log
fi
. sxmo_common.sh
sxmo_terminal.sh sh -c "tail -n9999 -f $SXMO_LOGDIR/modemlog.tsv"
