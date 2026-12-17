# Bananarchy-NokiaLeo

Experimental Nokia 6300 4G-only derivative of [Luxferre's Bananarchy Linux](https://code.luxferre.top/luxferre/bananarchy).

**Status:** source imported; four offline target checks passed. No hardware-verified image or release yet. Do not flash an unverified build.

## Target

- Nokia 6300 4G (`nokia-leo`), Qualcomm MSM8909, ARMv7 Cortex-A7, 512 MB RAM.
- 240×320 GC9305 display and physical T9 keypad.
- Linux 6.12 / Alpine armv7 / postmarketOS-derived Sxmo.
- Device tree: `qcom-msm8909-nokia-leo.dtb`.
- Panel firmware: `nokia,leo-gc9305-hlt-24-panel.bin`.
- Firehose: `8k.mbn` (shared with Sparkler; not a hardware identity check).

## Build on Linux

Requires Docker, Python 3, C compiler and host GLib utilities, access to Alpine/postmarketOS repositories, and sufficient disk space.

```sh
python3 scripts/test-leo-target.py
./scripts/check-rebuild.sh --for-rebuild nokia-leo
./rebuild-image.sh nokia-leo --mkinitfs
./prepare-release.sh nokia-leo
```

Expected outputs: `images/bananarchy-nokia-leo.img` and `images/boot-bananarchy-nokia-leo.img`. These commands are development targets, not verified installation instructions. The broader Firehose regression check remains unresolved.

## Validation gates

1. Confirm the exact device variant and obtain recoverable stock backups before any writes.
2. Verify LEO-specific lk2nd/aboot compatibility, boot logs and rootfs handoff.
3. Test display, keypad, USB networking and SSH.
4. Test SIM, calls, SMS, mobile data, Wi-Fi, Bluetooth, audio, charging, suspend/resume, microSD and camera.
5. Measure RAM, CPU, responsiveness and idle drain before releasing.

The EDL CLI accepts LEO only but cannot independently identify the physical handset. The stock system superblock is preserved by default; flashing still risks irreversible data loss or bricking.

## Source and attribution

Upstream revision: `0196610d82da2353ed048d295fff54c61f81c502`, retrieved by the import workflow. Local adaptations are recorded in [port/leo.patch](port/leo.patch). See [upstream README](README.upstream.md), [MANUAL](MANUAL.md), [SDK](SDK.md) and [MANIFESTO](MANIFESTO.md) for historical documentation, not LEO installation instructions. Shared device assets remain for build dependencies. Original licensing and credits are retained; review redistribution terms for proprietary firmware before releasing.
