#!/usr/bin/env python3
"""Host regression tests for the 72-hour standby battery optimizations."""

import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

BASE = Path(__file__).resolve().parent.parent
RUN_ALIGNED_SRC = BASE / "src/bananarchy-daemons/bananarchy-run-aligned.c"
POWER_POLICY_SH = BASE / "overlay/rootfs/usr/bin/bananarchy-power-policy.sh"
DISPLAY_SYNC_SH = BASE / "overlay/rootfs/usr/bin/bananarchy-display-power-sync"


def fail(msg):
  sys.stderr.write(f"[fail] {msg}\n")
  return 1


def write_text(path, text):
  path.parent.mkdir(parents=True, exist_ok=True)
  path.write_text(text)


def read_lines(path):
  if not path.exists():
    return []
  return [line.rstrip("\n") for line in path.read_text().splitlines() if line.strip()]


def test_run_aligned(tmp):
  if not shutil.which("gcc"):
    print("[skip] gcc not present; skipping bananarchy-run-aligned host build")
    return 0

  bin_path = tmp / "bananarchy-run-aligned"
  comp = subprocess.run(
    ["gcc", "-O2", "-Wall", "-Wextra", "-Werror",
     str(RUN_ALIGNED_SRC), "-o", str(bin_path)],
    capture_output=True, text=True
  )
  if comp.returncode != 0:
    return fail(f"failed to compile bananarchy-run-aligned.c:\n{comp.stderr}")

  tick_log = tmp / "ticks.log"
  helper = tmp / "tick_helper.sh"
  write_text(helper, f"#!/bin/sh\necho tick >> '{tick_log}'\n")
  helper.chmod(0o755)

  lid_file = tmp / "lid-state"
  bl_power = tmp / "bl_power"
  bl_bright = tmp / "brightness"

  # 1) Initial tick always runs even if dark; subsequent tick while closed skips.
  write_text(lid_file, "closed\n")
  write_text(bl_power, "4\n")
  write_text(bl_bright, "0\n")
  env = os.environ.copy()
  env["BANANARCHY_LID_STATE_PATH"] = str(lid_file)
  env["BANANARCHY_BL_POWER_PATH"] = str(bl_power)
  env["BANANARCHY_BL_BRIGHTNESS_PATH"] = str(bl_bright)
  env.pop("BANANARCHY_RUN_ALIGNED_ALWAYS", None)

  proc = subprocess.Popen([str(bin_path), "1", str(helper)], env=env)
  try:
    deadline = time.monotonic() + 2.5
    while time.monotonic() < deadline and not tick_log.exists():
      time.sleep(0.05)
    # Wait past at least two 1s wall-clock boundaries while closed/dark.
    time.sleep(2.2)
  finally:
    proc.terminate()
    proc.wait(timeout=5)

  closed_ticks = read_lines(tick_log)
  if len(closed_ticks) != 1:
    return fail(f"expected exactly 1 startup tick while closed/dark, got {len(closed_ticks)}: {closed_ticks}")

  # 2) While open and lit, periodic ticks execute normally.
  tick_log.unlink()
  write_text(lid_file, "open\n")
  write_text(bl_power, "0\n")
  write_text(bl_bright, "80\n")
  proc = subprocess.Popen([str(bin_path), "1", str(helper)], env=env)
  try:
    deadline = time.monotonic() + 4.5
    while time.monotonic() < deadline and len(read_lines(tick_log)) < 2:
      time.sleep(0.05)
  finally:
    proc.terminate()
    proc.wait(timeout=5)

  open_ticks = read_lines(tick_log)
  if len(open_ticks) < 2:
    return fail(f"expected >= 2 ticks while open/lit, got {len(open_ticks)}")

  # 3) Even with lid open, bl_power=4 skips periodic ticks after initial run.
  tick_log.unlink()
  write_text(bl_power, "4\n")
  write_text(bl_bright, "0\n")
  proc = subprocess.Popen([str(bin_path), "1", str(helper)], env=env)
  try:
    deadline = time.monotonic() + 2.5
    while time.monotonic() < deadline and not tick_log.exists():
      time.sleep(0.05)
    time.sleep(1.5)
  finally:
    proc.terminate()
    proc.wait(timeout=5)

  dim_ticks = read_lines(tick_log)
  if len(dim_ticks) != 1:
    return fail(f"expected exactly 1 startup tick when bl_power=4/brightness=0, got {len(dim_ticks)}")

  print("[ok] bananarchy-run-aligned skips dark periodic ticks while running startup tick")
  return 0


def make_mock_qmicli(tmp, reg_state_file):
  qmi_log = tmp / "qmi.log"
  pref_file = tmp / "pref.state"
  write_text(pref_file, "gsm|umts|lte\n")
  mock = tmp / "mock_qmicli"
  write_text(mock, f"""#!/bin/sh
echo "$*" >> '{qmi_log}'
case "$1" in
  --nas-get-system-selection-preference)
    pref="$(cat '{pref_file}' 2>/dev/null || echo 'gsm|umts|lte')"
    echo "Mode preference: '$pref'"
    ;;
  --nas-set-system-selection-preference=*)
    val="${{1#--nas-set-system-selection-preference=}}"
    printf '%s\n' "$val" > '{pref_file}'
    ;;
  --nas-get-serving-system)
    st="$(cat '{reg_state_file}' 2>/dev/null || echo 'registered')"
    echo "Registration state: '$st'"
    ;;
esac
exit 0
""")
  mock.chmod(0o755)
  return mock, qmi_log, pref_file


def run_policy(env, arg):
  return subprocess.run(
    [str(POWER_POLICY_SH), arg],
    env=env, capture_output=True, text=True, timeout=15
  )


def test_power_policy_rat(tmp):
  reg_file = tmp / "reg.state"
  mock_qmi, qmi_log, pref_file = make_mock_qmicli(tmp, reg_file)
  conf = tmp / "power-policy.conf"
  rundir = tmp / "rundir"
  calls_dir = tmp / "sxmo_calls"
  calls_dir.mkdir(parents=True, exist_ok=True)
  oper = tmp / "wlan0.operstate"
  offload = tmp / "screen_off_offload"
  listen_sysfs = tmp / "listen_interval"
  fake_dsds = tmp / "fake-dsds"
  dsds_log = tmp / "dsds.log"
  write_text(fake_dsds, f"#!/bin/sh\necho \"$*\" >> '{dsds_log}'\n")
  fake_dsds.chmod(0o755)

  write_text(conf, "WIFI_STANDBY_RAT=gsm\nWIFI_LISTEN_INTERVAL=8\nCPU_RPM_SLEEP=0\nCPU_L2_SLEEP=0\n")
  write_text(oper, "up\n")
  write_text(offload, "Y\n")
  write_text(listen_sysfs, "1\n")

  env = os.environ.copy()
  env.update({
    "BANANARCHY_POWER_NO_ROOT": "1",
    "BANANARCHY_POWER_CONF": str(conf),
    "BANANARCHY_POWER_RUNDIR": str(rundir),
    "BANANARCHY_QMICLI_BIN": str(mock_qmi),
    "BANANARCHY_CALLS_DIR": str(calls_dir),
    "BANANARCHY_WLAN_OPERSTATE_PATH": str(oper),
    "BANANARCHY_WIFI_OFFLOAD_PATH": str(offload),
    "BANANARCHY_WIFI_LISTEN_SYSFS": str(listen_sysfs),
    "BANANARCHY_RAT_REG_POLL_SEC": "0",
    "BANANARCHY_RAT_SETTLE_SEC": "0",
    "BANANARCHY_DSDS_BIN": str(fake_dsds),
    "BANANARCHY_ACCEPT_RA_PATH": str(tmp / "nonexistent_ra"),
    "BANANARCHY_SPM_PARAM_DIR": str(tmp / "nonexistent_spm"),
    "BANANARCHY_MODPROBE_CONF": str(tmp / "modprobe.conf"),
  })

  # 1) GSM registered -> parks to gsm and unpark-rat restores gsm|umts|lte.
  write_text(reg_file, "registered\n")
  res = run_policy(env, "_park_rat")
  if res.returncode != 0:
    return fail(f"_park_rat failed: {res.stderr}")
  if not (rundir / "rat_parked").exists():
    return fail("expected rat_parked marker when GSM registered")
  if pref_file.read_text().strip() != "gsm":
    return fail(f"expected pref gsm while parked, got {pref_file.read_text().strip()}")

  res = run_policy(env, "unpark-rat")
  if res.returncode != 0:
    return fail(f"unpark-rat failed: {res.stderr}")
  if (rundir / "rat_parked").exists():
    return fail("expected rat_parked cleared after unpark-rat")
  if pref_file.read_text().strip() != "gsm|umts|lte":
    return fail(f"expected pref restored to gsm|umts|lte, got {pref_file.read_text().strip()}")

  # 2) Active call guard blocks parking; incoming_ended does not.
  active_call = calls_dir / "voice_1.active"
  write_text(active_call, "")
  res = run_policy(env, "_park_rat")
  if res.returncode != 0 or (rundir / "rat_parked").exists():
    return fail("active call must block GSM RAT parking")
  active_call.unlink()
  write_text(calls_dir / "voice_1.incoming_ended", "")
  res = run_policy(env, "_park_rat")
  if res.returncode != 0 or not (rundir / "rat_parked").exists():
    return fail("incoming_ended post-call marker must not block GSM RAT parking")
  run_policy(env, "unpark-rat")

  # 3) 2G-sunset carrier (not-registered-searching) auto-restores & sets gsm_unsupported.
  write_text(reg_file, "not-registered-searching\n")
  res = run_policy(env, "_park_rat")
  if res.returncode != 0:
    return fail(f"_park_rat fallback failed: {res.stderr}")
  if (rundir / "rat_parked").exists():
    return fail("rat_parked must not remain when GSM registration fails")
  if not (rundir / "gsm_unsupported").exists():
    return fail("gsm_unsupported must be touched when GSM registration fails")
  if pref_file.read_text().strip() != "gsm|umts|lte":
    return fail(f"expected fallback restore to gsm|umts|lte, got {pref_file.read_text().strip()}")

  # Subsequent _park_rat must skip QMI immediately because gsm_unsupported exists.
  qmi_log.unlink()
  write_text(reg_file, "registered\n")
  res = run_policy(env, "_park_rat")
  if res.returncode != 0 or qmi_log.exists():
    return fail("expected no QMI calls once gsm_unsupported exists")
  if read_lines(dsds_log) != ["--sig-hysteresis dark", "--sig-hysteresis dark"]:
    return fail(f"unexpected DSDS calls during GSM parking: {read_lines(dsds_log)}")
  dsds_log.unlink()

  # 4) screenoff / screenon invoke bananarchy-dsds --sig-hysteresis dark / wake.
  res = run_policy(env, "screenoff")
  if res.returncode != 0:
    return fail(f"screenoff failed: {res.stderr}")
  res = run_policy(env, "screenon")
  if res.returncode != 0:
    return fail(f"screenon failed: {res.stderr}")
  dsds_calls = read_lines(dsds_log)
  if dsds_calls != ["--sig-hysteresis dark", "--sig-hysteresis wake"]:
    return fail(f"unexpected DSDS hysteresis calls: {dsds_calls}")

  # boot clears gsm_unsupported so reboot/policy reset can re-test 2G and syncs listen_interval sysfs.
  write_text(offload, "N\n")
  res = run_policy(env, "boot")
  if res.returncode != 0 or (rundir / "gsm_unsupported").exists():
    return fail("boot must clear gsm_unsupported")
  if listen_sysfs.read_text().strip() != "8":
    return fail(f"expected listen_interval sysfs=8 after boot, got {listen_sysfs.read_text().strip()}")

  # 5) wifi-up while lit does nothing; while dark it arms and parks RAT.
  res = run_policy(env, "wifi-up")
  if res.returncode != 0 or (rundir / "rat.token").exists() or (rundir / "rat_parked").exists():
    return fail("wifi-up must not arm RAT parking while screen is lit")
  write_text(offload, "Y\n")
  write_text(reg_file, "registered\n")
  res = run_policy(env, "wifi-up")
  if res.returncode != 0:
    return fail(f"wifi-up dark failed: {res.stderr}")
  deadline = time.monotonic() + 2.0
  while time.monotonic() < deadline and not (rundir / "rat_parked").exists():
    time.sleep(0.05)
  time.sleep(0.05)
  if not (rundir / "rat_parked").exists():
    return fail("wifi-up dark did not park RAT")
  res = run_policy(env, "unpark-rat")
  if res.returncode != 0 or (rundir / "rat_parked").exists():
    return fail("unpark-rat failed after wifi-up")

  # 6) IMS coexistence guards:
  # 6a) Active VoLTE (without VoWiFi) skips GSM RAT parking when keep_lte_on_screen_off=1.
  ims_state = tmp / "ims_state.env"
  ims_conf = tmp / "ims.conf"
  accept_ra = tmp / "accept_ra"
  disable_ipv6 = tmp / "disable_ipv6"
  write_text(ims_conf, "keep_lte_on_screen_off=1\n")
  write_text(ims_state, "VOLTE_ACTIVE=1\nVOWIFI_ACTIVE=0\nVOWIFI_IPV6_EPDG=0\n")
  write_text(accept_ra, "1\n")
  write_text(disable_ipv6, "0\n")
  env["BANANARCHY_IMS_STATE_PATH"] = str(ims_state)
  env["BANANARCHY_IMS_CONF_PATH"] = str(ims_conf)
  env["BANANARCHY_ACCEPT_RA_PATH"] = str(accept_ra)
  env["BANANARCHY_DISABLE_IPV6_PATH"] = str(disable_ipv6)
  res = run_policy(env, "_park_rat")
  if res.returncode != 0 or (rundir / "rat_parked").exists():
    return fail("active VoLTE (without VoWiFi) must skip GSM RAT parking")

  # 6b) Active VoWiFi allows GSM RAT parking; VOWIFI_IPV6_EPDG=0 mutes accept_ra
  # and sets disable_ipv6=1, while VOWIFI_IPV6_EPDG=1 preserves both across
  # screenoff/screenon.
  mock_bin = tmp / "bin"
  mock_ip = mock_bin / "ip"
  write_text(mock_ip, """#!/bin/sh
if [ "$1" = "-4" ] && [ "$2" = "addr" ]; then
  echo "2: wlan0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500"
  echo "    inet 192.168.1.10/24 brd 192.168.1.255 scope global wlan0"
fi
exit 0
""")
  mock_ip.chmod(0o755)
  env["PATH"] = f"{mock_bin}:{env.get('PATH', '')}"

  write_text(ims_state, "VOLTE_ACTIVE=1\nVOWIFI_ACTIVE=1\nVOWIFI_REGISTERED=1\nVOWIFI_IPV6_EPDG=0\n")
  write_text(accept_ra, "1\n")
  write_text(disable_ipv6, "0\n")
  res = run_policy(env, "screenoff")
  if res.returncode != 0 or accept_ra.read_text().strip() != "0" or disable_ipv6.read_text().strip() != "1":
    return fail("VOWIFI_IPV6_EPDG=0 must mute wlan0 accept_ra and set disable_ipv6=1 on screenoff")
  deadline = time.monotonic() + 3.0
  while time.monotonic() < deadline and not (rundir / "rat_parked").exists():
    time.sleep(0.05)
  time.sleep(0.1)
  if not (rundir / "rat_parked").exists():
    return fail("active registered VoWiFi screenoff should allow cellular GSM standby parking")
  res = run_policy(env, "screenon")
  if res.returncode != 0 or accept_ra.read_text().strip() != "1" or disable_ipv6.read_text().strip() != "0":
    return fail("screenon must restore wlan0 accept_ra=1 and disable_ipv6=0")

  write_text(ims_state, "VOLTE_ACTIVE=1\nVOWIFI_ACTIVE=1\nVOWIFI_REGISTERED=1\nVOWIFI_IPV6_EPDG=1\n")
  res = run_policy(env, "screenoff")
  if res.returncode != 0 or accept_ra.read_text().strip() != "1" or disable_ipv6.read_text().strip() != "0":
    return fail("VOWIFI_IPV6_EPDG=1 must keep wlan0 accept_ra unmuted and disable_ipv6=0")
  deadline = time.monotonic() + 3.0
  while time.monotonic() < deadline and not (rundir / "rat_parked").exists():
    time.sleep(0.05)
  time.sleep(0.1)
  if not (rundir / "rat_parked").exists():
    return fail("active VoWiFi (IPv6 ePDG) should allow cellular GSM standby parking")
  res = run_policy(env, "screenon")
  if res.returncode != 0:
    return fail(f"screenon after VoWiFi failed: {res.stderr}")

  # 6c) Active Wi-Fi hotspot must keep wlan0 disable_ipv6=0 and skip GSM RAT parking
  hotspot_active = tmp / "hotspot.active"
  write_text(hotspot_active, "SSID=Bananarchy\nCHANNEL=6\nCOUNTRY=CN\nIPV6_ACTIVE=1\n")
  env["BANANARCHY_HOTSPOT_ACTIVE"] = str(hotspot_active)
  write_text(ims_state, "VOLTE_ACTIVE=0\nVOWIFI_ACTIVE=0\nVOWIFI_IPV6_EPDG=0\n")
  write_text(accept_ra, "0\n")
  write_text(disable_ipv6, "0\n")
  res = run_policy(env, "screenoff")
  if res.returncode != 0 or disable_ipv6.read_text().strip() != "0":
    return fail("active hotspot must keep wlan0 disable_ipv6=0 across screenoff")
  res = run_policy(env, "_park_rat")
  if res.returncode != 0 or (rundir / "rat_parked").exists():
    return fail("active hotspot must skip cellular GSM standby parking")
  res = run_policy(env, "screenon")
  if res.returncode != 0:
    return fail(f"screenon with active hotspot failed: {res.stderr}")
  hotspot_active.unlink()

  # 6d) Unregistered VoWiFi (VOWIFI_ACTIVE=1, VOWIFI_REGISTERED=0) or 4G-only /
  # volte_auto_plmns network (e.g. 208-15 Free) must not park to GSM.
  write_text(ims_state, "VOLTE_ACTIVE=1\nVOWIFI_ACTIVE=1\nVOWIFI_REGISTERED=0\n")
  res = run_policy(env, "_park_rat")
  if res.returncode != 0 or (rundir / "rat_parked").exists():
    return fail("unregistered VoWiFi must not park cellular RAT to GSM")
  write_text(ims_conf, "keep_lte_on_screen_off=1\nvolte_auto_plmns=208-15,208-16\n")
  write_text(ims_state, "VOLTE_ACTIVE=0\nVOWIFI_ACTIVE=0\nVOWIFI_REGISTERED=0\nNETWORK_4G_ONLY=0\nMCC=208\nMNC=15\n")
  res = run_policy(env, "_park_rat")
  if res.returncode != 0 or (rundir / "rat_parked").exists():
    return fail("volte_auto_plmns (208-15) must skip GSM standby parking while keep_lte_on_screen_off=1")
  write_text(ims_state, "VOLTE_ACTIVE=0\nVOWIFI_ACTIVE=0\nVOWIFI_REGISTERED=0\nNETWORK_4G_ONLY=1\n")
  res = run_policy(env, "_park_rat")
  if res.returncode != 0 or (rundir / "rat_parked").exists():
    return fail("NETWORK_4G_ONLY=1 must skip GSM standby parking")

  print("[ok] bananarchy-power-policy.sh GSM verification, fallback, call guard, IMS VoLTE/VoWiFi coexistence, hotspot guard, wifi-up, unpark-rat, and DSDS hysteresis")
  return 0


def test_bms_screen_off_sync(tmp):
  br = tmp / "brightness"
  blp = tmp / "bl_power"
  dpms = tmp / "dpms"
  offload = tmp / "screen_off_offload"
  bms = tmp / "bms_screen_off"
  spm_off = tmp / "spm_screen_off"
  spm_rpm = tmp / "spm_rpm_sleep"
  lid_profile = tmp / "lid-profile"
  lid_state = tmp / "lid-state"
  cover_marker = tmp / "cover-backlight"

  write_text(lid_profile, "flip\n")
  write_text(lid_state, "closed\n")
  write_text(br, "0\n")
  write_text(blp, "4\n")
  write_text(dpms, "Off\n")
  write_text(offload, "N\n")
  write_text(bms, "N\n")
  write_text(spm_off, "N\n")
  write_text(spm_rpm, "N\n")

  env = os.environ.copy()
  env.update({
    "BANANARCHY_LID_PROFILE": str(lid_profile),
    "BANANARCHY_LID_STATE": str(lid_state),
    "BANANARCHY_BR_PATH": str(br),
    "BANANARCHY_BL_POWER_PATH": str(blp),
    "BANANARCHY_DPMS_PATH": str(dpms),
    "BANANARCHY_WIFI_OFFLOAD_PATH": str(offload),
    "BANANARCHY_BMS_SCREEN_OFF_PATH": str(bms),
    "BANANARCHY_SPM_SCREEN_OFF_PATH": str(spm_off),
    "BANANARCHY_SPM_RPM_SLEEP_PATH": str(spm_rpm),
    "BANANARCHY_COVER_MARKER": str(cover_marker),
    "BANANARCHY_FORCE_MARKER": str(tmp / "cover-bl-force"),
    "BANANARCHY_STATE_CACHE": str(tmp / "cover-power-state"),
    "BANANARCHY_KBD_PATH": str(tmp / "kbd"),
    "BANANARCHY_RL_PATH": str(tmp / "rl"),
    "BANANARCHY_GPU_GOV_PATH": str(tmp / "gpu_gov"),
  })

  # Dark closed-flip -> both Wi-Fi offload and pm8916_bms_vm screen_off = Y.
  res = subprocess.run([str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0:
    return fail(f"display-power-sync dark failed: {res.stderr}")
  if offload.read_text().strip() != "Y" or bms.read_text().strip() != "Y":
    return fail(f"expected offload=Y and bms=Y, got offload={offload.read_text().strip()} bms={bms.read_text().strip()}")

  # Open flip with lit panel -> both revert to N.
  write_text(lid_state, "open\n")
  write_text(br, "80\n")
  write_text(blp, "0\n")
  write_text(dpms, "On\n")
  res = subprocess.run([str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0:
    return fail(f"display-power-sync wake failed: {res.stderr}")
  if offload.read_text().strip() != "N" or bms.read_text().strip() != "N":
    return fail(f"expected offload=N and bms=N on wake, got offload={offload.read_text().strip()} bms={bms.read_text().strip()}")

  print("[ok] bananarchy-display-power-sync toggles pm8916_bms_vm screen_off alongside Wi-Fi offload")
  return 0


def test_display_power_sync_standby(tmp):
  work = tmp / "sync_standby"
  work.mkdir()
  prof = work / "lid-profile"
  lid = work / "lid-state"
  br = work / "brightness"
  blp = work / "bl_power"
  kbd = work / "kbd"
  dpms = work / "dpms"
  gpu = work / "gpu"
  cpu_gov = work / "cpu_gov"
  rl = work / "rl"
  offload = work / "offload"
  spm_screen = work / "spm_screen"
  spm_rpm = work / "spm_rpm"
  bms = work / "bms"
  marker = work / "cover-backlight"
  force = work / "cover-bl-force"
  cache = work / "cover-power-state"
  standby_state = work / "display-standby-state"
  policy_log = work / "policy.log"
  mock_policy = work / "mock-policy.sh"
  write_text(mock_policy, f"#!/bin/sh\nprintf '%s\\n' \"$1\" >> \"{policy_log}\"\n")
  mock_policy.chmod(0o755)

  write_text(prof, "flip\n")
  write_text(lid, "closed\n")
  write_text(br, "0\n")
  write_text(blp, "4\n")
  write_text(kbd, "0\n")
  write_text(dpms, "Off\n")
  write_text(gpu, "simple_ondemand\n")
  write_text(cpu_gov, "schedutil\n")
  write_text(rl, "0\n")
  write_text(offload, "N\n")
  write_text(spm_screen, "N\n")
  write_text(spm_rpm, "Y\n")
  write_text(bms, "N\n")

  env = dict(os.environ)
  env.update({
    "BANANARCHY_LID_PROFILE": str(prof),
    "BANANARCHY_LID_STATE": str(lid),
    "BANANARCHY_LID_GATE": "/bin/false",
    "BANANARCHY_BR_PATH": str(br),
    "BANANARCHY_BL_POWER_PATH": str(blp),
    "BANANARCHY_KBD_PATH": str(kbd),
    "BANANARCHY_DPMS_PATH": str(dpms),
    "BANANARCHY_GPU_GOV_PATH": str(gpu),
    "BANANARCHY_CPU_GOV_PATH": str(cpu_gov),
    "BANANARCHY_RL_PATH": str(rl),
    "BANANARCHY_WIFI_OFFLOAD_PATH": str(offload),
    "BANANARCHY_SPM_SCREEN_OFF_PATH": str(spm_screen),
    "BANANARCHY_SPM_RPM_SLEEP_PATH": str(spm_rpm),
    "BANANARCHY_BMS_SCREEN_OFF_PATH": str(bms),
    "BANANARCHY_POWER_POLICY_SH": str(mock_policy),
    "BANANARCHY_STANDBY_STATE_FILE": str(standby_state),
    "BANANARCHY_COVER_MARKER": str(marker),
    "BANANARCHY_FORCE_MARKER": str(force),
    "BANANARCHY_STATE_CACHE": str(cache),
    "BANANARCHY_DPMS_FORCE_BIN": "/bin/true",
  })

  def wait_log_len(n):
    deadline = time.time() + 1.5
    while time.time() < deadline:
      if len(read_lines(policy_log)) >= n:
        return True
      time.sleep(0.02)
    return len(read_lines(policy_log)) >= n

  # 1) Dark closed flip -> powersave + screenoff once.
  res = subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0 or cpu_gov.read_text().strip() != "powersave":
    return fail(f"display-power-sync dark failed: rc={res.returncode} gov={cpu_gov.read_text()!r}")
  if not wait_log_len(1) or read_lines(policy_log) != ["screenoff"]:
    return fail(f"expected single screenoff on dark, got {read_lines(policy_log)}")

  # 2) Cover-lit while closed -> stay powersave & idempotent screenoff (no re-call).
  write_text(marker, "1\n")
  res = subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  time.sleep(0.15)
  if res.returncode != 0 or cpu_gov.read_text().strip() != "powersave" or offload.read_text().strip() != "Y":
    return fail(f"cover-lit regressed cpu_gov={cpu_gov.read_text()!r} offload={offload.read_text()!r}")
  if read_lines(policy_log) != ["screenoff"]:
    return fail(f"cover-lit must keep screenoff idempotent, got {read_lines(policy_log)}")

  # 3) Back to dark while closed -> still no duplicate screenoff.
  marker.unlink()
  subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  time.sleep(0.15)
  if read_lines(policy_log) != ["screenoff"]:
    return fail(f"cover->dark must not re-fire screenoff, got {read_lines(policy_log)}")

  # 4) Open flip -> schedutil + screenon once.
  write_text(lid, "open\n")
  write_text(br, "100\n")
  write_text(blp, "0\n")
  env["BANANARCHY_LID_GATE"] = "/bin/true"
  res = subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0 or cpu_gov.read_text().strip() != "schedutil":
    return fail(f"open wake failed: rc={res.returncode} gov={cpu_gov.read_text()!r}")
  if not wait_log_len(2) or read_lines(policy_log) != ["screenoff", "screenon"]:
    return fail(f"expected ['screenoff', 'screenon'], got {read_lines(policy_log)}")

  # 5) Dark closed flip with live audio PID keeps schedutil + rate_limit_us=40000,
  #    while GPU stays powersave and Wi-Fi offload stays Y.
  audio_pidfile = work / "music_playing.pid"
  asound_dir = work / "asound"
  pcm_status = asound_dir / "card0/pcm0p/sub0/status"
  write_text(pcm_status, "closed\n")
  write_text(audio_pidfile, f"{os.getpid()}\n")
  write_text(lid, "closed\n")
  write_text(br, "0\n")
  write_text(blp, "4\n")
  write_text(dpms, "Off\n")
  write_text(rl, "0\n")
  env["BANANARCHY_LID_GATE"] = "/bin/false"
  env["BANANARCHY_AUDIO_ACTIVE_PIDFILE"] = str(audio_pidfile)
  env["BANANARCHY_ASOUND_DIR"] = str(asound_dir)
  res = subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0 or cpu_gov.read_text().strip() != "schedutil" or \
     rl.read_text().strip() != "40000" or gpu.read_text().strip() != "powersave" or \
     offload.read_text().strip() != "Y":
    return fail(
      f"dark closed flip with live audio pid regressed: rc={res.returncode} "
      f"gov={cpu_gov.read_text()!r} rl={rl.read_text()!r} "
      f"gpu={gpu.read_text()!r} offload={offload.read_text()!r}"
    )

  # 6) Stale/dead PID in audio pidfile drops back to powersave.
  write_text(audio_pidfile, "999999999\n")
  res = subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0 or cpu_gov.read_text().strip() != "powersave":
    return fail(f"dead audio pid must drop to powersave, got {cpu_gov.read_text()!r}")

  # 7) Active ALSA playback PCM status keeps schedutil; closed drops to powersave.
  write_text(pcm_status, "state: RUNNING\n")
  res = subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0 or cpu_gov.read_text().strip() != "schedutil":
    return fail(f"active ALSA playback must keep schedutil, got {cpu_gov.read_text()!r}")
  write_text(pcm_status, "closed\n")
  res = subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0 or cpu_gov.read_text().strip() != "powersave":
    return fail(f"closed ALSA playback must drop to powersave, got {cpu_gov.read_text()!r}")

  # 8) Non-flip dark screen with active audio also keeps schedutil and drops on stop.
  write_text(prof, "none\n")
  write_text(audio_pidfile, f"{os.getpid()}\n")
  write_text(rl, "0\n")
  res = subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0 or cpu_gov.read_text().strip() != "schedutil" or rl.read_text().strip() != "40000":
    return fail(f"non-flip dark audio failed: gov={cpu_gov.read_text()!r} rl={rl.read_text()!r}")
  audio_pidfile.unlink()
  res = subprocess.run(["sh", str(DISPLAY_SYNC_SH)], env=env, capture_output=True, text=True)
  if res.returncode != 0 or cpu_gov.read_text().strip() != "powersave":
    return fail(f"non-flip dark idle did not drop to powersave: gov={cpu_gov.read_text()!r}")

  print("[ok] bananarchy-display-power-sync enforces CPU_GOV_PATH, audio-active schedutil guard, and idempotent screenoff/screenon across dark/cover-lit/open")
  return 0


def test_audio_playback_governor_guard(tmp):
  if not shutil.which("gcc"):
    print("[skip] gcc not present; skipping C audio playback guard host test")
    return 0

  work = tmp / "audio_guard"
  work.mkdir()
  exe = work / "test_audio_guard"
  src = work / "test_audio_guard.c"
  common_dir = BASE / "src/bananarchy-daemons"
  write_text(src, r"""
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include "common.h"

int main(void) {
  /* host_test_mode=1 must ignore host /tmp and /proc/asound when unset */
  unsetenv("BANANARCHY_AUDIO_ACTIVE_PIDFILE");
  unsetenv("BANANARCHY_ASOUND_DIR");
  assert(ba_audio_playback_active(1) == 0);

  const char *pid_file = getenv("TEST_PIDFILE");
  const char *asound_dir = getenv("TEST_ASOUND_DIR");
  assert(pid_file && asound_dir);

  setenv("BANANARCHY_AUDIO_ACTIVE_PIDFILE", pid_file, 1);
  setenv("BANANARCHY_ASOUND_DIR", asound_dir, 1);

  /* Live PID -> active */
  FILE *f = fopen(pid_file, "w");
  assert(f != NULL);
  fprintf(f, "%ld\n", (long)getpid());
  fclose(f);
  assert(ba_audio_playback_active(1) == 1);

  /* Dead PID -> inactive */
  f = fopen(pid_file, "w");
  assert(f != NULL);
  fprintf(f, "999999999\n");
  fclose(f);
  assert(ba_audio_playback_active(1) == 0);

  /* Capture-only ALSA stream -> inactive */
  assert(ba_alsa_playback_running(asound_dir) == 0);

  /* Playback ALSA RUNNING -> active */
  const char *play_status = getenv("TEST_PLAY_STATUS");
  assert(play_status != NULL);
  f = fopen(play_status, "w");
  assert(f != NULL);
  fprintf(f, "state: RUNNING\n");
  fclose(f);
  assert(ba_audio_playback_active(1) == 1);

  f = fopen(play_status, "w");
  assert(f != NULL);
  fprintf(f, "closed\n");
  fclose(f);
  assert(ba_audio_playback_active(1) == 0);
  return 0;
}
""")
  bld = subprocess.run(
    ["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
     "-I", str(common_dir), str(src), "-o", str(exe)],
    capture_output=True, text=True,
  )
  if bld.returncode != 0:
    return fail(f"failed to compile audio guard test:\n{bld.stderr}")

  asound_dir = work / "asound"
  cap_status = asound_dir / "card0/pcm0c/sub0/status"
  play_status = asound_dir / "card0/pcm0p/sub0/status"
  write_text(cap_status, "state: RUNNING\n")
  write_text(play_status, "closed\n")
  pid_file = work / "music.pid"
  env = dict(os.environ,
             TEST_PIDFILE=str(pid_file),
             TEST_ASOUND_DIR=str(asound_dir),
             TEST_PLAY_STATUS=str(play_status))
  run_res = subprocess.run([str(exe)], env=env, capture_output=True, text=True)
  if run_res.returncode != 0:
    return fail(f"C audio guard test failed: {run_res.stderr}")

  # Check shell syntax and source guards across all governor writers.
  for sh_path in (BASE / "overlay/rootfs/usr/bin/sxmo_wm.sh", DISPLAY_SYNC_SH):
    if subprocess.run(["sh", "-n", str(sh_path)], capture_output=True).returncode != 0:
      return fail(f"shell syntax check failed on {sh_path}")

  checks = [
    (BASE / "src/bananarchy-daemons/bananarchy-lid.c", "ba_audio_playback_active"),
    (BASE / "src/dwm-plugins/locker_plugin.cpp", "isAudioPlaybackActive"),
    (BASE / "src/dwm-plugins/music_plugin.cpp", "kMusicPlayingPidPath"),
    (BASE / "src/dwm-plugins/music_plugin.cpp", "--audio-buffer=0.5"),
    (BASE / "src/dwm-plugins/music_plugin.cpp", "unobserve_property"),
    (BASE / "overlay/rootfs/usr/bin/sxmo_wm.sh", "audio_playback_active"),
    (BASE / "src/sxmo-dwm/dwm.c", "is_audio_playback_active"),
  ]
  for path, needle in checks:
    if needle not in path.read_text(encoding="utf-8"):
      return fail(f"{path.name} missing audio-active guard token: {needle}")

  print("[ok] C/shell/plugin audio playback governor guard verified (lid, locker, music, sxmo_wm, dwm)")
  return 0


def test_power_policy_idempotent_screen(tmp):
  work = tmp / "idem"
  work.mkdir()
  conf = work / "power.conf"
  rundir = work / "run"
  sysfs = work / "sys"
  spm = sysfs / "spm"
  lpm = sysfs / "lpm"
  net_ra = work / "accept_ra"
  reg_file = work / "reg"
  write_text(reg_file, "registered\n")
  mock_qmi, qmi_log, pref_file = make_mock_qmicli(work, reg_file)
  write_text(pref_file, "gsm, umts, lte\n")
  write_text(conf, (
    "MODEM_DRX_MODE=0\nDSDS_SECONDARY_MODE=active\nDSDS_PARK_DELAY=30\n"
    "CPU_RPM_SLEEP=0\nCPU_L2_SLEEP=0\nWIFI_LISTEN_INTERVAL=8\n"
    "WIFI_SCREEN_OFF_IPV6_MUTE=1\nWIFI_STANDBY_RAT=gsm\n"
  ))
  mock_dsds = work / "mock_dsds"
  dsds_log = work / "dsds.log"
  write_text(mock_dsds, f"#!/bin/sh\nprintf '%s\\n' \"$*\" >> \"{dsds_log}\"\n")
  mock_dsds.chmod(0o755)
  spm.mkdir(parents=True)
  lpm.mkdir(parents=True)
  write_text(spm / "screen_off", "N\n")
  write_text(spm / "rpm_sleep", "N\n")
  write_text(lpm / "sleep_disabled", "0\n")
  write_text(net_ra, "1\n")
  env = dict(os.environ)
  env.update({
    "BANANARCHY_POWER_NO_ROOT": "1",
    "BANANARCHY_POWER_CONF": str(conf),
    "BANANARCHY_POWER_RUNDIR": str(rundir),
    "BANANARCHY_SPM_PARAM_DIR": str(spm),
    "BANANARCHY_ACCEPT_RA_PATH": str(net_ra),
    "BANANARCHY_WIFI_OFFLOAD_PATH": str(work / "offload"),
    "BANANARCHY_WIFI_LISTEN_SYSFS": str(work / "listen"),
    "BANANARCHY_CALLS_DIR": str(work / "calls"),
    "BANANARCHY_DSDS_BIN": str(mock_dsds),
    "BANANARCHY_QMICLI_BIN": str(mock_qmi),
    "BANANARCHY_RAT_SETTLE_SEC": "10",
    "BANANARCHY_SCREEN_OFF_FILE": str(work / "dark"),
    "BANANARCHY_WLAN_OPERSTATE_PATH": str(work / "wlan_up"),
  })
  write_text(work / "dark", "screenoff\n")
  write_text(work / "wlan_up", "up\n")
  res = run_policy(env, "screenoff")
  if res.returncode != 0 or (rundir / "standby.mode").read_text().strip() != "screenoff":
    return fail(f"screenoff failed: rc={res.returncode} err={res.stderr}")
  pidfile = rundir / "rat_timer.pid"
  if not pidfile.is_file():
    return fail("missing rat_timer.pid after screenoff")
  first_pid = pidfile.read_text().strip()
  dsds_cnt = len(read_lines(dsds_log))
  if dsds_cnt != 1:
    return fail(f"expected 1 dsds call on first screenoff, got {dsds_cnt}")
  res2 = run_policy(env, "screenoff")
  if res2.returncode != 0 or pidfile.read_text().strip() != first_pid or len(read_lines(dsds_log)) != 1:
    return fail("duplicate screenoff respawned rat timer or dsds call")
  res3 = run_policy(env, "screenon")
  if res3.returncode != 0 or (rundir / "standby.mode").read_text().strip() != "screenon" or pidfile.exists():
    return fail("screenon did not clear standby.mode or rat_timer.pid")
  print("[ok] bananarchy-power-policy.sh screenoff/screenon and rat_timer.pid are idempotent")
  return 0


def test_dsds_sig_hysteresis_qmi(tmp):
  import socket
  import struct
  import threading

  work = tmp / "dsds_sig"
  work.mkdir()
  exe = work / "bananarchy-dsds"
  src = BASE / "src/bananarchy-daemons/bananarchy-dsds.c"
  bld = subprocess.run(
    ["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I" + str(src.parent), str(src), "-o", str(exe)],
    capture_output=True, text=True,
  )
  if bld.returncode != 0:
    return fail(f"host gcc build of bananarchy-dsds failed: {bld.stderr}")

  sock_path = work / "sig.sock"
  captured = []
  stop = threading.Event()
  srv = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
  srv.bind(str(sock_path))
  srv.listen(4)
  srv.settimeout(0.1)

  def serve():
    while not stop.is_set():
      try:
        conn, _ = srv.accept()
      except TimeoutError:
        continue
      except OSError:
        break
      with conn:
        while True:
          pkt = conn.recv(4096)
          if not pkt:
            break
          captured.append(pkt)
          txn, msg_id = struct.unpack_from("<HH", pkt, 1)
          rsp_tlv = struct.pack("<BH", 0x02, 4) + struct.pack("<HH", 0, 0)
          conn.send(struct.pack("<BHHH", 0x02, txn, msg_id, len(rsp_tlv)) + rsp_tlv)

  th = threading.Thread(target=serve, daemon=True)
  th.start()
  try:
    env = dict(os.environ, BANANARCHY_DSDS_SIG_MOCK_SOCK=str(sock_path))
    for mode in ("dark", "wake"):
      res = subprocess.run([str(exe), "--sig-hysteresis", mode], env=env, capture_output=True, text=True)
      if res.returncode != 0:
        return fail(f"bananarchy-dsds --sig-hysteresis {mode} failed: {res.stderr}")
  finally:
    stop.set()
    th.join(timeout=2)
    srv.close()

  if len(captured) != 8:
    return fail(f"expected 8 QMI packets (dark+wake x 2 subs), got {len(captured)}")

  def parse_tlvs(buf):
    out = {}
    off = 7
    while off + 3 <= len(buf):
      t, l = struct.unpack_from("<BH", buf, off)
      off += 3
      out[t] = buf[off:off + l]
      off += l
    return out

  for idx, expected_sub in ((0, 0), (2, 1), (4, 0), (6, 1)):
    msg_id = struct.unpack_from("<H", captured[idx], 3)[0]
    tlvs = parse_tlvs(captured[idx])
    if msg_id != 0x0045 or tlvs.get(0x01) != bytes([expected_sub]):
      return fail(f"pkt {idx} expected QMI_NAS_BIND_SUBSCRIPTION(0x0045, sub={expected_sub}), got msg={msg_id:#x} tlv={tlvs}")
    cfg_msg = struct.unpack_from("<H", captured[idx + 1], 3)[0]
    ctlvs = parse_tlvs(captured[idx + 1])
    if cfg_msg != 0x0050 or not all(k in ctlvs for k in (0x10, 0x16, 0x17, 0x18)):
      return fail(f"pkt {idx+1} expected QMI_NAS_CONFIG_SIGNAL_INFO(0x0050) with TLVs 0x10/0x16/0x17/0x18, got msg={cfg_msg:#x} keys={list(ctlvs)}")
    expected_avg = 5 if idx < 4 else 1
    if ctlvs[0x17] != bytes([0, expected_avg]):
      return fail(f"pkt {idx+1} expected lte_report=(0,{expected_avg}), got {ctlvs[0x17].hex()}")

  print("[ok] bananarchy-dsds --sig-hysteresis uses QMI 0x0045 + 0x0050 (RSSI/RSCP/RSRP/LTE report)")
  return 0


def test_dispatcher_dark_gate(tmp):
  work = tmp / "nm_gate"
  work.mkdir()
  bindir = work / "bin"
  bindir.mkdir()
  su_log = work / "su.log"
  mock_su = bindir / "su"
  write_text(mock_su, f"#!/bin/sh\nprintf '%s\\n' \"$*\" >> \"{su_log}\"\n")
  mock_su.chmod(0o755)
  lid = work / "lid-state"
  blp = work / "bl_power"
  br = work / "brightness"
  disp = BASE / "overlay/rootfs/etc/NetworkManager/dispatcher.d/30-bananarchy-network-status.sh"
  env = dict(os.environ)
  env.update({
    "PATH": f"{bindir}:{env.get('PATH', '')}",
    "BANANARCHY_LID_STATE": str(lid),
    "BANANARCHY_BL_POWER_PATH": str(blp),
    "BANANARCHY_BR_PATH": str(br),
  })
  write_text(lid, "open\n")
  write_text(blp, "4\n")
  write_text(br, "0\n")
  subprocess.run(["sh", str(disp), "wlan0", "dhcp4-change"], env=env, check=True)
  time.sleep(0.15)
  if su_log.exists():
    return fail(f"dhcp4-change fired while dark: {su_log.read_text()}")
  subprocess.run(["sh", str(disp), "wlan0", "up"], env=env, check=True)
  deadline = time.time() + 1.0
  while time.time() < deadline and not su_log.exists():
    time.sleep(0.02)
  if not su_log.exists():
    return fail("up event was blocked while dark")
  su_log.unlink()
  write_text(blp, "0\n")
  write_text(br, "100\n")
  subprocess.run(["sh", str(disp), "wlan0", "dhcp4-change"], env=env, check=True)
  deadline = time.time() + 1.0
  while time.time() < deadline and not su_log.exists():
    time.sleep(0.02)
  if not su_log.exists():
    return fail("dhcp4-change was blocked while screen lit")
  print("[ok] 30-bananarchy-network-status.sh skips noisy change events when screen is dark")
  return 0


def main():
  with tempfile.TemporaryDirectory(prefix="bananarchy-standby-test-") as td:
    tmp = Path(td)
    for fn in (test_run_aligned, test_power_policy_rat, test_bms_screen_off_sync,
               test_display_power_sync_standby, test_audio_playback_governor_guard,
               test_power_policy_idempotent_screen, test_dsds_sig_hysteresis_qmi,
               test_dispatcher_dark_gate):
      rc = fn(tmp)
      if rc != 0:
        return rc
  return 0


if __name__ == "__main__":
  sys.exit(main())
