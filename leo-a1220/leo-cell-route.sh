#!/bin/sh
# A default route via Wi-Fi does not confirm cellular service.
for family in -4 -6; do
  ip "$family" route show default | grep -Eq 'dev (wwan|rmnet|bam-dmux|ppp|usb_rmnet)' && exit 0
done
exit 2
