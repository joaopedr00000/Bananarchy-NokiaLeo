#!/usr/bin/env python3
"""Host integration test for the charger plug/unplug status bar refresh."""
import os
import pathlib
import subprocess
import sys
import tempfile
import time

BASE = pathlib.Path(__file__).resolve().parent.parent
HELPER = BASE / "overlay/rootfs/usr/bin/bananarchy-battery-charge-event.sh"
RULES = BASE / "overlay/rootfs/etc/udev/rules.d/85-bananarchy-battery.rules"
HOOK = BASE / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_battery.sh"
STATUS_HOOK = BASE / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_statusbar.sh"
PATCH_0016 = BASE / "patches/kernel/0016-msm8909-bms-lbc-reconnect-status-fix.patch"
BUILD_KERNEL = BASE / "scripts/build-kernel-audio.sh"

HOOK_STUB = '''#!/bin/sh
if [ -e /proc/self/fd/9 ]; then
  printf 'fd9-leaked\\n' >> "$FAKE_ROOT/hook.log"
  exit 9
fi
printf '%s\\n' "$*" >> "$FAKE_ROOT/hook.log"
exit 0
'''

STATUS_STUB = '''#!/bin/sh
if [ "$1" = "battery" ]; then
  name="$2"
  state="$3"
  pct="$4"
  sdir="$XDG_RUNTIME_DIR/sxmo_status/$SXMO_STATUS_NAME"
  mkdir -p "$sdir"
  printf '%s:%s\\n' "$state" "$pct" > "$sdir/040-battery-icon-$name"
  printf '%s %s %s\\n' "$name" "$state" "$pct" >> "$FAKE_ROOT/status.log"
fi
exit 0
'''


def main():
  for path in (HELPER, RULES, HOOK, STATUS_HOOK, PATCH_0016, BUILD_KERNEL):
    if not path.is_file():
      sys.stderr.write("FAIL: missing %s\n" % path)
      return 1
  if subprocess.run(["sh", "-n", str(HELPER)]).returncode or \
     subprocess.run(["sh", "-n", str(HOOK)]).returncode or \
     subprocess.run(["sh", "-n", str(STATUS_HOOK)]).returncode:
    sys.stderr.write("FAIL: shell syntax\n")
    return 1
  rules = RULES.read_text(encoding="utf-8")
  if "bananarchy-battery-charge-event.sh" not in rules or \
     'KERNEL=="pm8916-lbc-chgr"' not in rules or \
     'KERNEL!="pm8916-lbc-chgr"' not in rules or \
     "ENV{POWER_SUPPLY_ONLINE}" not in rules:
    sys.stderr.write("FAIL: charger uevent rules are missing or double-trigger on pm8916-lbc-chgr\n")
    return 1
  hook = HOOK.read_text(encoding="utf-8")
  if '"force"' not in hook or 'FORCE_UPDATE=1' not in hook or \
     'rm -f "$ICON_FILE"' not in hook or 'flock' not in hook:
    sys.stderr.write("FAIL: battery hook cannot serialize and force an icon republish\n")
    return 1
  p16 = PATCH_0016.read_text(encoding="utf-8")
  for sym in ("pm8916_bms_vm_clear_fifo_irq", "pm8916_lbc_sync_online", "last_supplied"):
    if sym not in p16:
      sys.stderr.write("FAIL: 0016 patch missing %s\n" % sym)
      return 1
  bk = BUILD_KERNEL.read_text(encoding="utf-8")
  if bk.count("0016-msm8909-bms-lbc-reconnect-status-fix.patch") != 2:
    sys.stderr.write("FAIL: build-kernel-audio.sh must apply 0016 in both kcache and tarball paths\n")
    return 1
  print("[ok] udev rules, kernel patch 0016, and serialized battery hook")
  with tempfile.TemporaryDirectory(prefix="bananarchy-battery-") as tmp:
    root = pathlib.Path(tmp)
    stub = root / "hook.sh"
    stub.write_text(HOOK_STUB, encoding="utf-8")
    stub.chmod(0o755)
    log = root / "hook.log"
    env = dict(os.environ)
    env.update({
      "FAKE_ROOT": str(root),
      "BANANARCHY_BATTERY_HOOK": str(stub),
      "BANANARCHY_BATTERY_LOCK": str(root / "charge.lock"),
      "BANANARCHY_BATTERY_SEQ": str(root / "charge.lock.seq"),
      "BANANARCHY_BATTERY_RECHECK_DELAY": "0",
      "DISPLAY": ":0",
      "XDG_RUNTIME_DIR": str(root / "runtime"),
      "HOME": str(root / "home"),
    })
    res = subprocess.run(["sh", str(HELPER)], env=env,
                         capture_output=True, text=True)
    if res.returncode:
      sys.stderr.write("FAIL: helper exited %d: %s\n" % (res.returncode, res.stderr))
      return 1
    deadline = time.time() + 3
    calls = []
    while time.time() < deadline:
      calls = log.read_text().splitlines() if log.exists() else []
      if len(calls) >= 2:
        break
      time.sleep(0.1)
    if calls != ["force", "force"]:
      sys.stderr.write("FAIL: expected an immediate and one delayed forced "
                       "refresh (without fd9 leak), got %r\n" % calls)
      return 1
    print("[ok] immediate + delayed forced charge icon refresh (fd9 closed)")

    # 2. Rapid unplug -> reconnect arriving while first worker holds charge.lock
    log.unlink()
    env_rapid = dict(env)
    env_rapid["BANANARCHY_BATTERY_LOCK"] = str(root / "charge2.lock")
    env_rapid["BANANARCHY_BATTERY_SEQ"] = str(root / "charge2.lock.seq")
    env_rapid["BANANARCHY_BATTERY_RECHECK_DELAY"] = "0.5"
    r1 = subprocess.run(["sh", str(HELPER)], env=env_rapid, capture_output=True, text=True)
    assert r1.returncode == 0, r1.stderr
    time.sleep(0.15)
    r2 = subprocess.run(["sh", str(HELPER)], env=env_rapid, capture_output=True, text=True)
    assert r2.returncode == 0, r2.stderr
    deadline = time.time() + 4
    rapid_calls = []
    while time.time() < deadline:
      rapid_calls = log.read_text().splitlines() if log.exists() else []
      if len(rapid_calls) >= 4:
        break
      time.sleep(0.1)
    if len(rapid_calls) < 3 or any(c != "force" for c in rapid_calls):
      sys.stderr.write("FAIL: expected trailing refresh after reconnect under lock, got %r\n" % rapid_calls)
      return 1
    print("[ok] rapid unplug/reconnect coalescing schedules trailing refresh")

    # 3. End-to-end sxmo_hook_battery.sh state transitions and empty/missing icon recovery
    ps_dir = root / "sys_ps"
    bms_dir = ps_dir / "pm8916-bms-vm"
    chg_dir = ps_dir / "pm8916-lbc-chgr"
    bms_dir.mkdir(parents=True)
    chg_dir.mkdir(parents=True)
    (bms_dir / "type").write_text("Battery\n", encoding="utf-8")
    (bms_dir / "capacity").write_text("65\n", encoding="utf-8")
    (bms_dir / "status").write_text("Discharging\n", encoding="utf-8")
    (chg_dir / "type").write_text("USB\n", encoding="utf-8")
    (chg_dir / "online").write_text("0\n", encoding="utf-8")

    fake_bin = root / "bin"
    fake_bin.mkdir()
    sb_stub = fake_bin / "sxmo_hook_statusbar.sh"
    sb_stub.write_text(STATUS_STUB, encoding="utf-8")
    sb_stub.chmod(0o755)

    rt_dir = root / "rt_e2e"
    rt_dir.mkdir()
    env_e2e = dict(env)
    env_e2e.update({
      "PATH": f"{fake_bin}:{env.get('PATH', '')}",
      "XDG_RUNTIME_DIR": str(rt_dir),
      "SXMO_STATUS_NAME": "default",
      "SXMO_DISABLE_LEDS": "1",
      "BANANARCHY_POWER_SUPPLY_DIR": str(ps_dir),
      "BANANARCHY_BATTERY_HOOK": str(HOOK),
      "BANANARCHY_BATTERY_LOCK": str(root / "charge_e2e.lock"),
      "BANANARCHY_BATTERY_SEQ": str(root / "charge_e2e.lock.seq"),
      "BANANARCHY_BATTERY_RECHECK_DELAY": "0",
    })
    icon_file = rt_dir / "sxmo_status" / "default" / "040-battery-icon-pm8916-bms-vm"
    cache_file = rt_dir / "sxmo_bat_state_pm8916-bms-vm"

    def run_hook(*args):
      r = subprocess.run([str(HOOK), *args], env=env_e2e, capture_output=True, text=True)
      assert r.returncode == 0, f"{args}: rc={r.returncode} err={r.stderr!r}"

    def run_helper_and_wait():
      r = subprocess.run(["sh", str(HELPER)], env=env_e2e, capture_output=True, text=True)
      assert r.returncode == 0, r.stderr
      time.sleep(0.25)

    run_hook("udev")
    assert icon_file.read_text().strip() == "discharging:65", icon_file.read_text()
    assert cache_file.read_text().strip() == "discharging:65", cache_file.read_text()

    (chg_dir / "online").write_text("1\n", encoding="utf-8")
    run_helper_and_wait()
    assert icon_file.read_text().strip() == "charging:65", icon_file.read_text()
    assert cache_file.read_text().strip() == "charging:65", cache_file.read_text()

    (chg_dir / "online").write_text("0\n", encoding="utf-8")
    (bms_dir / "status").write_text("Charging\n", encoding="utf-8")
    run_helper_and_wait()
    assert icon_file.read_text().strip() == "discharging:65", icon_file.read_text()
    assert cache_file.read_text().strip() == "discharging:65", cache_file.read_text()

    (chg_dir / "online").write_text("1\n", encoding="utf-8")
    (bms_dir / "status").write_text("Discharging\n", encoding="utf-8")
    (bms_dir / "capacity").write_text("66\n", encoding="utf-8")
    run_helper_and_wait()
    assert icon_file.read_text().strip() == "charging:66", icon_file.read_text()
    assert cache_file.read_text().strip() == "charging:66", cache_file.read_text()

    # Truncated or missing icon must be republished even when state:pct cache matches
    icon_file.write_text("", encoding="utf-8")
    run_hook("udev")
    assert icon_file.read_text().strip() == "charging:66", icon_file.read_text()
    icon_file.unlink()
    run_hook("udev")
    assert icon_file.read_text().strip() == "charging:66", icon_file.read_text()
    print("[ok] end-to-end disconnect/reconnect battery hook & icon recovery")
  print("battery charger event: all checks passed")
  return 0


if __name__ == "__main__":
  sys.exit(main())
