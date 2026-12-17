# Bananarchy-NokiaLeo

Experimental Nokia 6300 4G (`nokia-leo`) port of [Luxferre's Bananarchy Linux](https://code.luxferre.top/luxferre/bananarchy).

**Status:** initial repository setup; source import and hardware validation pending. No installable or verified release. Do not flash unverified images.

Target: Qualcomm MSM8909, ARMv7 Cortex-A7, 512 MB RAM, 240×320 GC9305 panel and physical T9 keypad. Linux 6.12 / Alpine armv7 / Sxmo.

Source snapshot from the supplied archive: `0196610d82da2353ed048d295fff54c61f81c502`.

The port will preserve upstream attribution and licensing, restrict build and flash targets to Nokia LEO, and retain shared device assets required for the boot chain. Bootloader compatibility, EDL safety, display/keypad, USB/SSH, modem and power management require validation before any release.
