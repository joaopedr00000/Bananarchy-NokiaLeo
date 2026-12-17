# Bananarchy Linux — agent guide

Keep this file short. Full details live in `README.md`, `MANUAL.md`, `SDK.md`, `CHANGELOG.md`,
`BATTERY-OPTIMIZATION-ANALYSIS.md`, `bootloader/lk2nd/README.md`, and `scripts/check-rebuild.sh`.

## Project scope

- Bananarchy is an `armv7` Alpine/postmarketOS hardfork for MSM8905/MSM8909 keypad feature phones with 240x320 non-touch
  SPI displays: `nokia-argon`, `nokia-beatles`, `nokia-coconut`, `nokia-sparkler`, and `nokia-leo`.
- The stack is X11-only: Xlibre, patched `sxmo-de-dwm`, preloaded C/C++ DWM plugins, NeoUI, `fcitx5-t9`, and Adreno 304
  Glamor/DRI3/GLX over `panel-mipi-dbi`. No Wayland compositor, backend, or viewer is shipped.
- Design targets are keypad-first 240x320 UI, <2 ms wake latency, and <95 MB idle RAM on 512 MB devices. The current
  public release is `a1205` / `airtrain` (with `a1220` / `nelson` upcoming); `scripts/version.sh` and
  `scripts/check-rebuild.sh` are authoritative.

## Source of truth and workflow

- Treat `prebuilt/` as the single source of truth for compiled artifacts and `scripts/rootfs-packages.txt` as the single
  source of truth for packages. `overlay/rootfs/` is a generated mirror; never hand-edit binaries there. Run
  `./scripts/sync-prebuilt-overlay.sh` after artifact changes.
- Treat `images/`, `rootfs/`, and build caches as local, gitignored outputs. Clean clones rebuild them from source;
  `scripts/check-rebuild.sh` pins physically verified hashes only when those local artifacts exist.
- Run `./scripts/check-rebuild.sh`, relevant `scripts/test-*.py` tests, `./scripts/sync-prebuilt-overlay.sh --check`,
  and `git diff --check` before claiming a source, artifact, docs, or release change is complete.
- Cross-compile inside rootless Docker. Main builders are `scripts/build-sxmo-x11.sh`, `build-dwm.sh`, `build-dmenu.sh`,
  `build-dwm-plugins.sh`, `build-bananarchy-daemons.sh`, `build-kernel-audio.sh`, `build-liblapse.sh`, `build-lk2nd-beatles.sh`, `build-lk2nd-coconut.sh`, `build-lk2nd-sparkler.sh`, `build-games.sh`,
  `build-fcitx5-t9.sh`, `build-i18n.sh`, and `build-xlibre.sh`.
- Use `scripts/build-dwm.sh` for dwm-only changes, `scripts/build-dmenu.sh` for dmenu-only changes, and `scripts/build-dwm-plugins.sh` for NeoUI/plugin rebuilds. Do
  not run a full `build-sxmo-x11.sh` casually: the shipped `dwm` binary contains cover IPC strings absent from source,
  so a full rebuild drifts `dwm`; restore or reconcile it.
- Rootfs/image tools are `scripts/bootstrap-rootfs.sh`, `scripts/apply-bananarchy-overlay.sh`,
  `scripts/compile-gsettings-schemas.sh`, `rebuild-image.sh`, `scripts/sync-beatles-bootfs.py --check`,
  `prepare-release.sh`, and `flash-edl.sh`.
- Rebuild the target images for `a1205` / `airtrain` with
  `BANANARCHY_VERSION=a1205 BANANARCHY_CODENAME=airtrain ./rebuild-image.sh nokia-argon --mkinitfs`,
  `BANANARCHY_VERSION=a1205 BANANARCHY_CODENAME=airtrain ./rebuild-image.sh nokia-beatles --mkinitfs`,
  `BANANARCHY_VERSION=a1205 BANANARCHY_CODENAME=airtrain ./rebuild-image.sh nokia-coconut --mkinitfs`, and
  `BANANARCHY_VERSION=a1205 BANANARCHY_CODENAME=airtrain ./rebuild-image.sh nokia-sparkler --mkinitfs`, and package
  release archives with `BANANARCHY_VERSION=a1205 BANANARCHY_CODENAME=airtrain ./prepare-release.sh <target>`. After a
  verified rebuild, update the pinned hashes in `scripts/check-rebuild.sh` and `CHANGELOG.md`; verify with `e2fsck -fn`,
  `debugfs`, bootfs sync, artifact sync, and `check-rebuild.sh`.
- Do not push to `origin` unless explicitly requested. Do not update pinned hashes or release claims without actual
  verification.

## Critical invariants

- Bluetooth requires `ControllerMode = dual`, `PairableTimeout = 0`, and `Class = 0x5a020c` (`btmgmt -i hci0 class 2 3`,
  `bredr on`, `ssp on`, `linksec on`, `bondable on`, `advertising off`, `le on`) in `etc/bluetooth/main.conf` and
  `bananarchy-bt-le-enable.sh`; BlueZ 5.87 rejects LE-only HOGP in `bredr` mode, and `a2dp_source` must stay out of
  `50-bluetooth.conf` so paired Android phones recognize Object Push rather than an audio sink. Keep `UserspaceHID=true`,
  `LEAutoSecurity=true`, `ClassicBondedOnly=false`, and `IdleTimeout=0` in `input.conf`. `bananarchy-bt-obex` must register
  a persistent `"KeyboardDisplay"` `Agent1` (never `"NoInputNoOutput"`) with `/run/bananarchy/bt-obex/pair_{prompt,decision}.tsv`
  and `xnetworks` `BtPairingPrompt` UI (auto-confirming Classic Audio headsets, prompting user confirmation/PIN/passkey
  for phones/keyboards, `50 s` `Pair` timeout, `--async-ui` non-blocking operations, phone `is_phone_or_computer_props` vs
  audio separation), power on, enable LE/SSP, select the LE bearer (`PreferredBearer = "le"`) for HID-over-GATT devices,
  select the BR/EDR bearer (`PreferredBearer = "bredr"`, public address preference, `ConnectProfile` fallback) for
  Classic Audio / dual-mode BT 5.x/6.x headsets, pair unbonded devices, forward `(AVRCP)` media keys to `xmusic`,
  handle both L2CAP `SOCK_SEQPACKET` and RFCOMM via `ObexPacketReader` with `xnetworks` incoming confirmation / target
  folder (`~/.config/sxmo/bt_obex_dir`) IPC, and keep discoverability hidden-by-default with a 60 s timeout
  (`bt_discoverable=0`, never `discoverable-timeout 0`). Keep all four `50-bluetooth.conf` copies synced with
  `bluez5.roles = [ a2dp_sink hsp_hs hfp_hf ]`, `bluez5.enable-msbc = false`, `bluez5.enable-lc3-a127 = false`,
  `bluez5.dummy-avrcp-player = true`, and `bluez5.a2dp.ldac.quality = "auto"` (no `a2dp_source`, `bap_*`, `hsp_ag`,
  `hfp_ag`, or `lc3` — WCN3620 SCO routes internally at 8 kHz CVSD to QDSP6 `INTERNAL_BT_SCO_RX`/`TX`).
  Keep `etc/conf.d/bluetooth` (`supervisor=supervise-daemon`, `retry="TERM/3/KILL/1"`,
  `--noplugin=hfp,bap,bass,mcp,vcp,micp,csip,ccp,tmap,gmap,asha,midi,neard`), exclude gateway UUIDs
  (`0000111f-`/`00001112-`/`0000110a-`) from `ReconnectUUIDs`, keep `duplicate-data off` in `bananarchy-bt-scan.sh`,
  cleanly disconnect/`btmgmt power off` in `sxmo_bluetoothtoggle.sh off`, and use `bananarchy-bt-obex`'s single-shot
  `ObjectManager` cache (`/run/bananarchy/bt-obex/bt_state.tsv` + `dump-state`, filtering `EPHEMERAL_DEV_PROPS`) in
  `networks.so` instead of per-device `bluetoothctl` storms so `bluetoothd` never enters EOF/dual-bearer busy loops.
  `util-linux-misc` and `bluez-btmgmt` support the live PTY scan wrapper; guard `scripts/test-bluetooth-{hid,scan,live-scan,headset,obex}.py`.
- WebKit requires explicit `glib` and `gsettings-desktop-schemas` packages. Because apk uses `--no-scripts`,
  `apply-bananarchy-overlay.sh` must run `compile-gsettings-schemas.sh`; without `gschemas.compiled`, the WebKit network
  process aborts. Keep the Webarchy renderer fallback.
- Do not change `CONFIG_PREEMPT*`, `CONFIG_PM_SLEEP`/`CONFIG_SUSPEND`, `CONFIG_SMP`, `CONFIG_MODVERSIONS`,
  `CONFIG_MODULE_UNLOAD`, `CONFIG_ENERGY_MODEL`, `CONFIG_PERF_EVENTS`, `CONFIG_FUNCTION_GRAPH_TRACER`, or `CONFIG_HZ`
  without rebuilding every pmaports module. `CONFIG_SUSPEND` stays off; deep suspend and long-lived pollers are
  intentionally not planned.
- Keep package and image hygiene: no top-level Rust packages such as `sudo-rs`, no Wayland UI, no on-device compiler
  (`gcc`, `g++`, `musl-dev`, `make`), no Janet runtime, no target `pkill` dependency, no `apk` call after
  `rebuild-image.sh` strips caches, and no `__pycache__` under `overlay/rootfs/`.
- Keep the core tools and runtime dependencies guarded by `check-rebuild.sh`. On-device scripting uses the Yabasic FFI
  SDK, so `yabasic`, `libffi`, `libneoui.so`, and `libcurl.so.4` must remain; Perl, Lua, optional Tcl extensions, and
  the sqlite CLI stay excluded.
- Keep power/network behaviour event-driven: `superctl disable sxmo_networkmonitor`, no long `nmcli device monitor`, no
  infinite wakelocks, no forced `sxmo.noidle`/`sxmo.nosuspend`, lz4 zram via `/usr/bin/zramstart`, and
  `vm.compaction_proactiveness=0`. Keep `rc-manager=file` + `dns=dnsmasq` in `20-bananarchy-dns.conf`, baseline
  `overlay/rootfs/etc/resolv.conf`, `0600` `USB_Networking.nmconnection` (`never-default=true`, `ignore-auto-dns=true`),
  `loopback` in `boot`, non-blocking `50-dns-filter.sh` (`dhcp4-change`/`dhcp6-change`/`dns-change`, no `logger -i` or
  `sleep` loops), non-leaking VPN `/etc/resolv.conf` pinning (`bananarchy-privacy-ctl sync-dns` without `127.0.0.1`), and
  `scripts/test-dns-resolution.py`. GPS resolves through `bananarchy-gps-modem.sh`, never `mmcli -m any`.
- Keep idle and autostart daemons as compiled C ARM ELF binaries (`bananarchy-lid`, `bananarchy-cover-idle`,
  `bananarchy-volume-keys`, `bananarchy-dsds`, `bananarchy-modemmonitor`, `bananarchy-soundmonitor`,
  `bananarchy-notifmonitor`, `bananarchy-run-aligned`, `bananarchy-session-loop`, `bananarchy-imsctl`,
  `bananarchy-imsd`) alongside `bananarchy-vowifi`, not Python or `/bin/sh` loops.
  Preserve `/run/bananarchy/lid-state`, the cover socket protocol (`ALARM` / `ALARM_CLEAR` cover alerts, `Volume` snooze, `Power` dismiss), `FBIOBLANK`, cover diagnostics,
  `should_skip_while_dark()`, `bananarchy-dsds --sig-hysteresis` (`QMI_NAS 0x0045` + `0x0050` RSSI/RSCP/RSRP/LTE report),
  `bananarchy-display-power-sync` (`CPU_GOV_PATH` + `sync_standby_policy` `screenoff`/`screenon` across dark/cover-lit/open),
  idempotent `standby.mode` + `rat_timer.pid` in `bananarchy-power-policy.sh`, `locker.so` `blankScreenBacklight`/`wakeScreenBacklight`
  power-policy sync, `30-bananarchy-network-status.sh` dark-screen dispatcher gating, True Airplane Mode (strictly cutting Cellular + Wi-Fi + Bluetooth) and separate Cell-Off Mode (`/usr/bin/bananarchy-airplane-ctl`), `chronyd` `/etc/chrony/sources.d/10-bananarchy-ntp.sources` + `Config -> NTP server` (`bananarchy-ntp-server-prompt.sh`), `usb0` USB tethering (`unudhcpd` exclusion via `/tmp/bananarchy_usb_tether.active`, dedicated `dnsmasq`, and isolated `table inet bananarchy_tether` NAT/MSS ruleset in `msm-modem-uim-selection`), Wi-Fi Hotspot (`bananarchy-hotspot` checking `inet 172.16.42.1/` on `usb0` + `50-tethering.sh` `sync-usb` handoff, `get-config`/`set-config` `0600` `/etc/bananarchy/hotspot.conf` + `xnetworks` `HotspotEditor`, `IPV6_MODE=auto|on|off` ULA `fd00:ba9a:50::1/64` + SLAAC RA + RDNSS + upstream `accept_ra=2` + `table inet bananarchy_hotspot` NAT66 vs `filter-AAAA` + IPv4-only DNS when upstream lacks global non-`wwan1` IPv6, `bananarchy-power-policy.sh` `HOTSPOT_ACTIVE` screen-off/RAT-park guard, `hostapd` + `iw` + dedicated `dnsmasq`, `scripts/test-wifi-hotspot.py`), kernel `CONFIG_NET_SCH_FQ_CODEL=y` / `CONFIG_DEFAULT_FQ_CODEL=y` default qdisc, `scripts/test-cover-idle.py`,
  `scripts/test-dsds-daemon.py`, `scripts/test-standby-power-policy.py`, `scripts/test-airplane-mode.py`, and `scripts/test-usb-tethering.py`.
- Keep IMS, VoLTE, VoWiFi, and mobile data (`wwan0`) invariants: `/etc/bananarchy/ims.conf` must ship with `volte_mode=auto`,
  `vowifi_mode=auto`, and `volte_auto_plmns=208-15,208-16` (disabled at 0% idle CPU unless connected to a strictly PS-only **4G-only** network excluding Combined
  EPS/IMSI `cs_attach == 1`, a matching `volte_auto_plmns` carrier, or explicitly enabled by the user; standby GSM RAT parking requires `VOWIFI_REGISTERED=1` and skips `volte_auto_plmns`/`NETWORK_4G_ONLY`), `QMI_IMSDCM` (`0x0302`) and QRTR (`close_qrtr()`, bounded child
  sync/check retries, parked/inactive Wi-Fi event skip, and `40-bananarchy-ims.sh` inactive DHCP/connectivity early exit) must
  stay closed/idle at 0% CPU alongside QRTR source node/port verification, `pdc.lock` + `schedule_pdc_settle()` isolated `pdc_ep` `QMI_PDC` transactions + `g_pdc_loaded_id` deduplication in `bananarchy-imsd`,
  keep `QMI_IMS_BIND(0)` (`0x0098`) / `QMI_IMSA_BIND` (`0x0033`) / `QMI_IMSA_REGISTER_IND` (`0x0022`) + `QMI_IMS_SET_SERVICES_ENABLED` (`0x008F` TLVs `0x10`/`0x14`/`0x18`/`0x1A`), `QMI_IMSA` WWAN=`1` vs WLAN=`0` RAT (`TLV 0x14`) & `REGISTERED=2` (`TLV 0x12`), `QMI_DSD` IMS bitmask `0x02`, `QMI_PDC` single-TLV `0x01` + `0x0022`/`0x002B` deactivate + IND waiting, real Qualcomm `0x00A1` `MCFG_TRL` (`op6` `mnoid` vs `op2`, `ims_firmware_find_match_plmn` + `ims_profile_auto_match_or_install` gated on active IMS + `QMI_DMS_UIM_GET_IMSI` fallback), and `QMI_IMSDCM` immediate `PDP_ACTIVATE` RSP + `Address Info` (`TLV 0x11`) IND,
  `bananarchy-ims-bearer.sh` must remain isolated from `wwan0` (supporting IPv6/IPv4/auto with `disable_ipv6=0` and `use_tempaddr=0` on `wwan1`, subshell cleanup, `3gpp-profile`-first PCO `0x0001` activation trying `--wds-bind-mux-data-port` / `QMI_WDS 0x00A2` bam-dmux before `a2-mux-rmnet2` `0x0E06` / `0x0089` fallback on a single WDS CID with `libmm-wds-bind.so` preloaded, table `204` `/64` prefix policy rules, and `bananarchy-imsctl wds-ensure-profile`/`wds-get-pcscf` raw `QMI_WDS` `0x0027`/`0x0028` `TLV 0x1F`/`0x22` + `0x002D` `TLV 0x2E` IPv6 P-CSCF fallback), `QMI_UIM` APDU lock serialization + real USIM `QMI_DMS_UIM_GET_IMSI` (`0x0043`) + `regBackoffMs` exponential registration backoff + IPv6/TCP/no-IPsec `--mode=volte` fallback (`sip_transport`, `sip_ipsec`) in
  `bananarchy-vowifi`, emergency calls (`112`/`911`) prioritizing cellular CS/VoLTE before VoWiFi fallback, Duress Mode gating in
  `bananarchy-imsctl`/`modem.so`/`files.so`, `/etc/init.d/modemmanager` and `msm-modem-uim-selection` (`sim_wait_time=8` USIM readiness, `set-radio-mode` `user_radio_mode` persistence + `0x001c` LTE restoration) preloading `libmm-wds-bind.so`
  (`PRIMARY` `QMI_WDS` binding without calling `QMI_DSD 0x004E` plus `mm_bearer_ip_config_set_address()` static-IP hook, with no stale `overlay/rootfs/usr/sbin/ModemManager` binary clobbering Alpine edge `-Dbuiltin_plugins=true`), `mobile-data-prep` / `10-bananarchy-dpm.sh` `restore-dsds` handling
  sticky `cs-only` Dual-SIM pausing, and `scripts/test-{lte-mobile-data,ims-mbn,imsd-volte,vowifi-swu-ims}.py` passing under
  `scripts/check-rebuild.sh`.
- Keep standby battery invariants from `0012-msm8909-standby-wifi-wcd-panel-ldo-bms.patch` and
  `bananarchy-power-policy.conf`: `CPU_RPM_SLEEP=0`, `CPU_L2_SLEEP=0`, `MODEM_DRX_MODE=0`, `WIFI_LISTEN_INTERVAL=8`,
  `WIFI_STANDBY_RAT=gsm`, `msm8916-wcd-analog` `s2` gating, `pm8916_bms_vm` `screen_off` S3 OCV mode, `0016-msm8909-bms-lbc-reconnect-status-fix.patch` (`pm8916_bms_vm` `STATUS1` FIFO clear + `pm8916_lbc_sync_online` live `USBIN_VALID` / `CHG_CTRL` pulse + `bananarchy-battery-charge-event.sh` `9>&-` / `.seq` recheck + `sxmo_hook_battery.sh` flock/post-publish cache + `sxmo_hook_statusbar.sh` `timeout 2 xsetroot`, `scripts/test-battery-charge-event.py`), `sdhci-msm`
  `vmmc`/`vqmmc` `set_load` (`200 mA` / `20 mA` HPM in `sdhci_msm_register_vreg()`, `sdhci_msm_set_vmmc()`, `msm_toggle_vqmmc()`, and `sdhci_msm_runtime_resume()`; `2 mA` / `0 mA` LPM in `sdhci_msm_runtime_suspend()`, paired with `regulator-allow-set-load;` on `l8`/`l11`/`l12` and `2.95 V` min/max `<0x2d0370>` on `l11` across DTS/DTBs with no static `regulator-system-load` on `l11`), removable-SD-only `MMC_CAP_AGGRESSIVE_PM` (without `MMC_CAP2_FULL_PWR_CYCLE`) + `pm_runtime_get_sync()` before `sdhci_remove_host()` in `sdhci-msm`, `qcom_q6v5_mss` `"mem"` in `proxy_clk_names`, `gcc_mss_q6_bimc_axi_clk` on `gcc_xo_data` with bootloader `0x45000 BIT(2)` cleared in `gcc_msm8909_probe()`, `opp-99999975` (`100 MHz` dark floor) across `qcom-msm8909.dtsi` and all 6 DTS files, and `msm8905-cam.c` RPM `l6`/`l17`
  regulator consumer voting (`regulator_get_optional`, never raw APSS SPMI writes on RPM LDOs).
- Keep the zero-lag plugin model: preloaded resident daemons guarded by lock/FIFO, `poll()` at 0% CPU, offscreen
  `240x296` Pixmaps at `Y=24`, `PluginTheme`, `RELOAD_THEME`, idle blank/lock helpers, the 350 ms `dwm` wake guard, and
  startup keyboard-grab cleanup without a background poller.
- Draw Pango/Xft wrapped text line by line with clipping and matching render rows for link focus. Use `smsTextMetrics()`
  for GSM-7/UCS-2 accounting; strip `[SIM n]` tags with `parseSmsHeaderLine()` and never write them back to `sms.txt`.
  Keep VoLTE duplicate MT-SMS suppression (`120 s` / `5 s` window in `sxmo_modem.sh`) and subscriber-key (`0*`/`+CC...`)
  thread/contact unification (`sxmo_same_subscriber_phone`, `sameSubscriberPhone` in `phone_data.h`, `scripts/test-sms-dedup-and-threads.py`).

## Hardware and release caveats

- The shipping 2720 Flip DTS/DTB is single-panel. The two-panel `/dev/fb1` layout is opt-in via
  `scripts/build-beatles-cover-panel.py`; rollback is `scripts/build-beatles-no-cover-dtb.py`. Do not make it default
  until gpio13 mux polarity and gpio21/gpio23 routing are physically probed: a live test darkened both screens.
  gpio13 polarity is now TE-probed (high = cover, low = internal), but the two-panel DT remains opt-in.
  The shipping image drives the external GC9305 through the kernel `panel-mipi-dbi-spi` driver while the flip is
  **closed only** (`bananarchy-cover-idle`); never claim gpio13/23 or send cover SPI traffic while the flip is open,
  gate initial activation on the main panel being DPMS-off, and always restore the mux on `LID OPEN`.
- The KaiOS 3.10 DTS and kernel driver give both panels shared CS0, gpio110 D/C and one active-high PMIC MPP2 PWM
  backlight (`kernel_backlight_invert = 0`, `kernel_backlight_level = 14`); gpio21 is TE and gpio23 is the external
  reset. Because the internal 240x320 TN panel is normally-white while the external 240x240 panel is normally-black,
  `cover_kernel_draw` wakes DRM with gpio13 low, paints the internal panel solid black via an X11 `override_redirect`
  cover window plus `/dev/fb0`, and leaves the internal GC9305 scanning black GRAM (`kernel_internal_sleep = 0`)
  behind gpio13 high so it blocks the shared backlight while the cover is lit. Keep the exact vendor external init
  firmware, the debugfs command replay, the gpio23 reset pulse, `/run/bananarchy/cover-backlight` (`0` = GRAM prep
  dark, `1` = cover lit, absent = dark/DPMS Off), `kernel_power_sync_helper` and `/run/bananarchy/cover-bl-force`.
  Plain udev events must stay idempotent; only the daemon's `force` mode may do the two-step PWM update, and every
  `xset dpms force` call must be bounded with `timeout 1` or a hung X client will flicker the active panel. On open,
  restore gpio13 low, duty 14, `bl_power=0`, DPMS On and re-init the internal panel. The legacy 8-bit/9-bit userspace
  paths, `PROBE` and `bananarchy-cover-probe.sh` remain rollback/sign-off tooling. `SET mux_closed_level 0` selects the
  internal panel, not the cover; `SET kernel_backlight_invert 0|1` and `SET kernel_internal_sleep 0|1` remain runtime
  knobs.
- Keep the internal beatles panel at 25 MHz, `dc_gpio = -1` for the spidev fallback, external-panel firmware and
  initramfs module lists, `/etc/boot-deploy/hooks/10-initramfs-depmod.sh` (per-initramfs `depmod -b`), `.ko.zst`-only
  module installs, the Xorg `card0` pin, `bananarchy-cover-diagnose.sh`, and the
  `scripts/test-cover-dt.py` / `scripts/test-cover-spidev.py` guards.
- The shipping cover backend is `backend = kernel`: keep `bananarchy-cover-dpms.sh reinit`, the gpio13 mux claim,
  the centered 240x240 X11/`/dev/fb0` cover frame, the 1 s repaint against Xorg, `kernel_backlight_invert = 0`,
  `kernel_internal_sleep = 0`, `kernel_backlight_level = 14`, shared **Config -> Screen blank** timeout reload (`wake_blank_timeout = 8` for passive wakes),
  closed-flip `CALL` cover UI (`cover_hold_awake`, `BUTTON VOLUP`/`VOLDOWN` -> `mute-ring`, `BUTTON POWER` -> `hangup-call`,
  delayed `CALL muted` guard), clean `SIGTERM` cover blanking, live timezone refresh (`ba_refresh_tz` / `REFRESH`),
  `scripts/test-cover-kernel.py`, `scripts/test-time-timezone-sync.py`, and the `spidev`/`fb`/`none` rollback backends.
  The daemon must restore the internal panel on `LID OPEN` even after a stale high gpio13 survives a restart.
- Keep the 2720 Flip lid handling event-driven and instant: sticky hall state, immediate hall re-read on `EV_SW`
  edges, 20 ms debounce, `SW_LID` mirroring (`sync_sw_lid`, with `dwm` deferring flip `SW_LID` transitions) so `dwm` tracks the hall sensor, synchronous
  lid-state/lock/backlight/DPMS-before-`powersave` and `lid-waking`/`lid-open-ms` anti-flicker guards in `bananarchy-lid.c` (`locker.so`/`sxmo_hook_screenoff.sh`),
  and `/run/bananarchy/cover-mux-dirty` skipping idle internal panel re-init on dark close/open. Closing locks
  the desktop; opening must keep the lock flag and wake to the passcode lockscreen (never auto-unlock) while sending
  `RAISE` to `callscreen` and keeping `sxmo_hook_lock.sh` / `locker.so` from hanging up incoming/active calls (`UNGRAB`).
  Every main-panel wake path must call `bananarchy-lid-gate.sh`; a closed flip may only light the cover.
  `sxmo_state.sh set unlock` is gated too because `dwm` calls it directly. `apply-bananarchy-overlay.sh` writes
  `/usr/share/bananarchy/lid-profile` per target (`slider` on `nokia-argon`, `flip` on `nokia-beatles`, `none`
  elsewhere) and disables `bananarchy-{lid,cover-display,volume-keys}`, cover udev/config, and mux modprobes on
  non-flip builds so `nokia-argon` keeps pure sliding-lid behaviour. Guard `scripts/test-lid-gate.py`.
- Build the lk2nd display image from pinned `bootloader/lk2nd/nokia-beatles.patch`. Exact stock IDs, 512 MiB memory
  fallback, appended DTB, `quiet splash`, and the low-bit reboot cookie matter; keep `lk2nd/device/menu/menu.c` free of
  `LK2ND_VERSION` boot/Fastboot screen text and keep `LK2ND_VERSION` OS-version-neutral across
  `scripts/build-lk2nd-{beatles,coconut,sparkler}.sh`. `check-lk2nd-{beatles,coconut,sparkler}.py`,
  `test-lk2nd-{beatles,coconut,sparkler}-port.py`, `check-beatles-bootimg.py`, `sync-beatles-bootfs.py --check`, and
  `check-rebuild.sh` guard the boot chain.
- Flash with `flash-edl.py`'s default `--method lk2nd`; stock `system` is wiped by default, so
  recovery-mode 2720 boots need Volume Up. Keep the signed per-device Firehose programmers and do not mix them.
- Keep first-boot access intact: `keys/phone_id_ed25519.pub` for `user`/`root`, PAM/sshd configs, USB-only SSH fallback,
  keypad udev/Xorg rules, BusyBox applet lists, and `scripts/set-bananarchy-hostname.sh`.
- The Power menu label is **Reboot to loader** and still calls `sxmo_power.sh bootloader`; `Logout` is removed from
  `dmenu.c`, `dmenu.so`, `sxmo_appmenu.sh`, and `sxmo_hook_contextmenu.sh`. Keep the compact Power menu layout synchronized, and preserve adaptive frequency/search ranking for `sys` and `applications` menus (`adaptive_menu.h`, `/tmp/duress_home` Duress isolation, `scripts/test-adaptive-menu.py`).
- Keep `quagr` (`quagr.so` / `xquagr`) receiver autostart strictly gated on `autostart_rx=1` plus a valid Rx passphrase or 64-char hex key, closed-flip `QUAGR` cover alerts dismissing on any side button (`scripts/test-quagr.py`), `alarm.so`/`xalarm` (`alarms.tsv`) + `calendar.so`/`xcalendar` (`calendar.ics`, `.ics`/`.vcs` import/export) `0%`-CPU `CLOCK_REALTIME` `timerfd` scheduling with exit-when-empty `--preload`, `isPriorityOverlayVisible()` raising alarms/reminders above `locker.so` without unlocking, closed-flip `ALARM`/`ALARM_CLEAR` cover handling, `qr.so`/`xqr` (`0 MB` idle RAM, `libzbar.so.0` dynamic load via `qr_decode.h`, zero-shell URL dispatch to `webarchy`/`smallweb`, `xcamera.pid`/`xqr.pid` `/dev/video0` handoff), `bauth.so`/`xbauth` (`0 MB` idle RAM, `bauth_totp.h` `PBKDF2-HMAC-SHA256` + `AES-256-GCM` `0600` `vault.enc`, fail-closed `bananarchy-verify-passcode` `master_pin != login_code` check, Duress Mode block, `xqr --for-bauth` scan flow, `scripts/test-qr-bauth.py`), `rpn.so`/`xrpn` (`xrpn_engine.h`, 4-level `X-Y-Z-T` stack with persistent `T`, 20 registers `R00..R19` + isolated 2-var stats, 100-step VM, `.rpn` save/load + sample programs, `0 MB` idle RAM, `scripts/test-xrpn.py`), `yab.so`/`xyab` (`yab_ide.h`, `0 MB` idle RAM, `#`-cycled `#YAB` T9 & segment-initials Yabasic/NeoUI/NeoNet prediction, 2-space auto-indent/dedent, automatic function `()`, live `.xth` keyword highlighting, `st` temporary runner, `xfiles` `.yab` integration, `scripts/test-yabasic-ide.py`), `contacts.so` vCard `.vcf` import/export (`vcard.h` with Duress sandbox clamping, `scripts/test-vcard.py`), `scripts/test-alarm.py`, and `scripts/test-calendar.py`, `msm8905-cam.c` 180-degree rotation enabled for `nokia,beatles`, `nokia,sparkler`, and `nokia,leo` alongside cached `row_buf` RAW10 demosaic; keep `patches/kernel/0013-msm8909-early-scm-smp-cpufreq.patch` (4-core SMP + `cpufreq` up to `1.267 GHz`), `patches/kernel/0014-input-core-keypad-debouncer.patch` (ABI-preserving `input_core` `/sys/module/input_core/parameters/key_debounce_ms` debouncer without editing `include/linux/input.h`, `pm8941-pwrkey` chatter holdoff, `col-scan-delay-us = <0x32>` across all 6 DTS/DTBs, `xset r rate 300 25`, `scripts/test-keypad-debouncer.py`), `patches/kernel/0015-msm8909-wcd-digital-interpolator-cajon-analog.patch` (`REGCACHE_FLAT` 97-register `0x00` `.reg_defaults` without `.volatile_reg` + unconditional `regmap_write_bits` in `probe`/`hw_params`/`enable_interpolator`/`enable_dec` + full stateful `msm8916_wcd_digital_reg_defaults` syncing in `msm8916_wcd_digital_force_sync_ctl()` `.use_pmdown_time = 0` `48 kHz` programming in `msm8916-wcd-digital.c`, ADSP `< 2.7` `AFE_PORT_ID_PRIMARY_MI2S_RX` `INT_DIGITAL_CDC_CLK` retention in `q6afe.c` + `q6core_query_versions_locked()` in `q6core.c`, PM8909 `CDC_A_RX_COM_OCP_CTL = 0x12` + unlocked `SEC_ACCESS` `PERPH_RESET_CTL4` `1 -> 0` reset + non-boost Class-D `0x69`/`0xE9` PA + `s2` wakeup restore without clobbering `SPK DAC Switch` split across `CONGA` (`CDC_D_PERPH_SUBTYPE == 0x02`, `NCP_FBCTRL = 0x28`, omitting `CAJON`-only `RX_HPH_TEST_CAJON_CFG`/`NCP_VCTRL`/`RX_HPH_BIAS_PA`) and `CAJON_2_0` (`CDC_A_PERPH_SUBTYPE == 0x0a`, `NCP_FBCTRL = 0xA8`, `NCP_VCTRL = 0xA4`/`0xA7`, `RX_HPH_BIAS_PA = 0xFA`, `SPKR_ANA_BIAS_SET = 0x41`), HPH DAC/PA sequencing, MBHC `DIG_CLK_CTL_D_MBHC_CLK_EN` + `CDC_A_MASTER_BIAS_CTL = 0x30` idle retention, and `CDC_A_MBHC_RESULT_2` 3/4-pole detection in `msm8916-wcd-analog.c`, plus `patches/kernel/0017-msm8909-wcd-conga-mbhc-irq-restore.patch` restoring CONGA `CDC_A_MBHC_BTN3_CTL = 0x80` and `CDC_D_INT_EN_SET` across `PERPH_RESET_CTL4`), WirePlumber `create-item.lua` + `msm8916-s16le.conf` `item.features.mono = true` (`[ MONO ]` `PortConfig` with `channelmix.normalize = true`) Speaker/Earpiece stereo-to-mono downmix and `/etc/pipewire/{client,pipewire-pulse}.conf.d/10-bananarchy-audio.conf` (`channelmix.normalize = true`, `dither.method = "triangular"`) alongside `/etc/pipewire/pipewire.conf.d/10-bananarchy-power.conf`, `<= 84` (`0 dB`) ALSA digital output ceiling with `card0` PipeWire unity sync + `bananarchy-soundmonitor` initial internal sink sync & `iface=CARD` / `drain_jack_events()` coalescing (`scripts/test-audio-quality.py`), disabled `vibrator@c000` + volume-independent calibrated `157.0 Hz` haptic audio (`sxmo_vibrate.c`, `libpulse` + `SND_PCM_FORMAT_FLOAT_LE`, `HAPTIC_REF_RX3_VOL = 84`), Sparkler/Leo `157 Hz` LRA media filtering (`highpass=f=260` + `bandreject=f=157` on Speaker + non-speaker `RX3` zeroing in `music.so`, `files.so`, `ringtones.so`, `alarm.so`, `sxmo_audio.sh`, and Sparkler-only `/etc/mpv/mpv.conf` via `apply-bananarchy-overlay.sh`), `DEFAULT_USB_TIMEOUT_MS = 30000` (`--usb-timeout`), and `sxmo_timer.sh` / `dmenu.c` keypad cancellation (`scripts/test-timer.py`, `scripts/test-sparkler-port.py`, `scripts/test-edl-firehose-read.py`, `scripts/test-quagr.py`).
- Keep multilingual i18n/RTL (`po/*.po`, `scripts/build-i18n.sh`, `locale.so`/`xlocale`, `kbd.so`/`xkbd`, `#`-key multi-layout cycling, mid-text UTF-8 cursor editing, `xirc`/`xtox` line wrap, `xsms` batch delete, closed-lid `xmusic` `schedutil` playback, `scripts/test-{i18n,rtl,editbox-cursor,irc-wrap,tox-wrap}.py`) and Blackbox Mode (`src/liblapse` v2.1 + Tier-2C NEON, `scripts/build-liblapse.sh`, `patches/kernel/0018-msm8909-qdsp6-voice-pcm.patch` `/dev/q6voice_pcm` per-buffer-bit DMA + 8-slot playback ring, `bananarchy-blackboxd` at `0 B` idle RAM, `blackbox.so`/`xblackbox`, Gear 3 + T2C defaults, Duress isolation, emergency plaintext bypass, `scripts/test-blackbox-{core,transports,ui}.py`).
- Bluetooth HOGP config and plugin load are verified, but full hardware sign-off still needs a wake-up paired keyboard
  and **Connect Device** to confirm real HID key events.

## Coding and documentation rules

- Use 2-space indentation in C, C++, Python, Yabasic, and shell; tabs only in Makefiles and TSV. No emojis in code, UI
  strings, logs, or commit messages; use Nerd Font PUA icons. Use sentence case in all docs.
- Keep `README.md`, `MANUAL.md`, `SDK.md` for API/SDK changes, `CHANGELOG.md`, and this guide synchronized with
  user-facing features, keybindings, build changes, and verified image changes. Do not leave third-party `.md` files in
  `src/` or `edl/`.
- Treat `.bantam.cfg` as local, gitignored credential data: never read, edit, commit, or unignore it. Keep other
  agent scratch files outside the repo.
- Consult `SDK.md`, `MANUAL.md`, `X_KEYPAD_MAPPING.md`, `BATTERY-OPTIMIZATION-ANALYSIS.md`,
  `bootloader/lk2nd/README.md`, and `CHANGELOG.md` for APIs, keymaps, flashing details, power tradeoffs, bootloader
  history, and release rationale.
