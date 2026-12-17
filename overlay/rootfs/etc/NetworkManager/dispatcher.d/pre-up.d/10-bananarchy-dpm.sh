#!/bin/sh
# Ensure BAM-DMUX wwan0 and PS/APN prerequisites are ready before cellular connect.
[ "${1:-}" = "qrtr0" ] || [ "${1:-}" = "wwan0" ] || exit 0
case "${2:-}" in
  pre-up)
    /usr/bin/bananarchy-dpm.sh open
    ;;
esac
exit 0
