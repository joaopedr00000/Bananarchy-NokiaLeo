#!/bin/sh
# configversion: 226734e9b1dd5ffb1a8c45a6c88bd741

# This script is executed (asynchronously) when you hangup an incoming call

# Keep the outer cover panel in sync with the call state.
/usr/bin/bananarchy-cover-event.sh ended >/dev/null 2>&1 || true
