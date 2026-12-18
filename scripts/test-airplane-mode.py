#!/usr/bin/env python3
"""Host regression tests for Bananarchy Airplane Mode and Cell-Off Mode."""

import os
import pathlib
import subprocess
import sys
import tempfile


ROOT = pathlib.Path(__file__).resolve().parent.parent
AIRPLANE_CTL = ROOT / "overlay" / "rootfs" / "usr" / "bin" / "bananarchy-airplane-ctl"
WIFI_TOGGLE = ROOT / "overlay" / "rootfs" / "usr" / "bin" / "sxmo_wifitoggle.sh"
BT_TOGGLE = ROOT / "overlay" / "rootfs" / "usr" / "bin" / "sxmo_bluetoothtoggle.sh"
IMSD_C = ROOT / "src" / "bananarchy-daemons" / "bananarchy-imsd.c"
UIM_SEL = ROOT / "overlay" / "rootfs" / "usr" / "libexec" / "msm-modem-uim-selection"


def write_exec(path: pathlib.Path, body: str) -> None:
  path.write_text(body, encoding="utf-8")
  path.chmod(0o755)


def setup_env(tmp: pathlib.Path) -> tuple[dict, pathlib.Path]:
  fake = tmp / "bin"
  fake.mkdir()
  rundir = tmp / "run"
  rundir.mkdir()
  state_file = tmp / "radio-state"
  bt_file = tmp / "bt_enabled"
  bt_file.write_text("1\n", encoding="utf-8")
  wifi_state = tmp / "wifi_state"
  wifi_state.write_text("enabled\n", encoding="utf-8")
  trace = tmp / "trace.log"

  write_exec(
    fake / "nmcli",
    f'#!/bin/sh\n'
    f'echo "nmcli $*" >> "{trace}"\n'
    f'if [ "$1" = "radio" ] && [ "$2" = "wifi" ]; then\n'
    f'  if [ "$3" = "off" ]; then echo "disabled" > "{wifi_state}"; exit 0; fi\n'
    f'  if [ "$3" = "on" ]; then echo "enabled" > "{wifi_state}"; exit 0; fi\n'
    f'  cat "{wifi_state}"; exit 0\n'
    f'fi\n'
    f'exit 0\n',
  )
  for name in ("rfkill", "qmicli", "mmcli", "msm-modem-uim-selection",
               "bananarchy-imsctl", "bananarchy-cover-status.sh",
               "sxmo_hook_statusbar.sh", "killall"):
    write_exec(
      fake / name,
      f'#!/bin/sh\necho "{name} $*" >> "{trace}"\nexit 0\n',
    )
  write_exec(
    fake / "wifitoggle",
    f'#!/bin/sh\n'
    f'echo "wifitoggle $* persist=${{BANANARCHY_WIFI_PERSIST:-1}}" >> "{trace}"\n'
    f'if [ "$1" = "off" ]; then echo "disabled" > "{wifi_state}"; fi\n'
    f'if [ "$1" = "on" ]; then echo "enabled" > "{wifi_state}"; fi\n'
    f'exit 0\n',
  )
  write_exec(
    fake / "bttoggle",
    f'#!/bin/sh\n'
    f'echo "bttoggle $*" >> "{trace}"\n'
    f'if [ "$1" = "status" ]; then echo "on"; fi\n'
    f'exit 0\n',
  )

  env = os.environ.copy()
  env["PATH"] = f"{fake}:{env['PATH']}"
  env["BANANARCHY_NO_ESCALATION"] = "1"
  env["BANANARCHY_SYNC_UI"] = "1"
  env["BANANARCHY_RADIO_STATE_FILE"] = str(state_file)
  env["BANANARCHY_RUNDIR"] = str(rundir)
  env["BANANARCHY_BT_ENABLED_FILE"] = str(bt_file)
  env["BANANARCHY_WIFITOGGLE"] = str(fake / "wifitoggle")
  env["BANANARCHY_BTTOGGLE"] = str(fake / "bttoggle")
  env["BANANARCHY_MSM_UIM"] = str(fake / "msm-modem-uim-selection")
  env["BANANARCHY_IMSCTL"] = str(fake / "bananarchy-imsctl")
  env["BANANARCHY_COVER_STATUS"] = str(fake / "bananarchy-cover-status.sh")
  env["BANANARCHY_STATUSBAR"] = str(fake / "sxmo_hook_statusbar.sh")
  env["BANANARCHY_AIRPLANE_FLAG"] = str(rundir / "airplane-mode")
  return env, trace


def test_wifi_preference_persistence(tmp: pathlib.Path) -> None:
  fake = tmp / "wifi-bin"
  fake.mkdir()
  radio = tmp / "nm-radio"
  radio.write_text("enabled\n", encoding="utf-8")
  state_file = tmp / "config/wifi_enabled"
  airplane_flag = tmp / "run/airplane-mode"
  airplane_flag.parent.mkdir()
  trace = tmp / "wifi.log"

  write_exec(
    fake / "nmcli",
    f'#!/bin/sh\n'
    f'echo "nmcli $*" >> "{trace}"\n'
    f'[ "$1" = --wait ] && shift 2\n'
    f'[ "$1" = radio ] && [ "$2" = wifi ] || exit 2\n'
    f'case "${{3:-}}" in\n'
    f'  on) echo enabled > "{radio}" ;;\n'
    f'  off) echo disabled > "{radio}" ;;\n'
    f'  *) cat "{radio}" ;;\n'
    f'esac\n',
  )
  write_exec(fake / "rfkill", f'#!/bin/sh\necho "rfkill $*" >> "{trace}"\n')
  env = os.environ.copy()
  env.update({
    "PATH": f"{fake}:{env['PATH']}",
    "BANANARCHY_WIFI_STATE_FILE": str(state_file),
    "BANANARCHY_AIRPLANE_FLAG": str(airplane_flag),
    "BANANARCHY_NMCLI": str(fake / "nmcli"),
    "BANANARCHY_RFKILL": str(fake / "rfkill"),
  })

  def run(*args: str, extra_env: dict | None = None) -> subprocess.CompletedProcess:
    return subprocess.run(
      [str(WIFI_TOGGLE), *args], env=dict(env, **(extra_env or {})),
      capture_output=True, text=True,
    )

  assert run("on").returncode == 0
  assert state_file.read_text(encoding="utf-8").strip() == "1"
  assert run("off").returncode == 0
  assert state_file.read_text(encoding="utf-8").strip() == "0"
  assert run("restore").returncode == 0
  assert radio.read_text(encoding="utf-8").strip() == "disabled"

  state_file.write_text("1\n", encoding="utf-8")
  assert run("restore").returncode == 0
  assert radio.read_text(encoding="utf-8").strip() == "enabled"
  assert state_file.read_text(encoding="utf-8").strip() == "1"

  assert run("off", extra_env={"BANANARCHY_WIFI_PERSIST": "0"}).returncode == 0
  assert state_file.read_text(encoding="utf-8").strip() == "1"
  airplane_flag.touch()
  assert run("restore").returncode != 0
  assert state_file.read_text(encoding="utf-8").strip() == "1"


def test_static_invariants() -> None:
  for s in (AIRPLANE_CTL, WIFI_TOGGLE, BT_TOGGLE, UIM_SEL):
    r = subprocess.run(["sh", "-n", str(s)], capture_output=True, text=True)
    assert r.returncode == 0, f"syntax error in {s}: {r.stderr}"
    assert "pkill" not in s.read_text(encoding="utf-8"), f"pkill found in {s}"

  imsd = IMSD_C.read_text(encoding="utf-8")
  assert "is_airplane_mode()" in imsd
  assert "is_cell_off_mode()" in imsd
  assert "bananarchy-airplane-ctl" in (ROOT / "overlay/rootfs/etc/doas.d/50-sxmo.conf").read_text(encoding="utf-8")


def main() -> int:
  test_static_invariants()
  with tempfile.TemporaryDirectory(prefix="bananarchy-airplane-test-") as td:
    tmp = pathlib.Path(td)
    env, trace = setup_env(tmp)
    rundir = pathlib.Path(env["BANANARCHY_RUNDIR"])

    # 1. Cell-Off blocks cellular only
    r = subprocess.run([str(AIRPLANE_CTL), "cell-off", "on"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert (rundir / "cell-off").exists()
    assert not (rundir / "airplane-mode").exists()
    log1 = trace.read_text(encoding="utf-8")
    assert "qmicli" in log1 and "low-power" in log1
    assert "wifitoggle off" not in log1
    assert "bttoggle off" not in log1

    # 2. Cell-Off off restores cellular
    trace.write_text("", encoding="utf-8")
    r = subprocess.run([str(AIRPLANE_CTL), "cell-off", "off"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert not (rundir / "cell-off").exists()
    log2 = trace.read_text(encoding="utf-8")
    assert "msm-modem-uim-selection online" in log2

    # 3. Airplane mode blocks cellular + wifi + bt and saves previous state
    trace.write_text("", encoding="utf-8")
    r = subprocess.run([str(AIRPLANE_CTL), "airplane", "on"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert (rundir / "airplane-mode").exists()
    st_text = pathlib.Path(env["BANANARCHY_RADIO_STATE_FILE"]).read_text(encoding="utf-8")
    assert "airplane=1" in st_text and "prev_wifi=1" in st_text and "prev_bt=1" in st_text, st_text
    log3 = trace.read_text(encoding="utf-8")
    assert "low-power" in log3
    assert "wifitoggle off persist=0" in log3
    assert "bttoggle off" in log3

    # 4. Wi-Fi toggle blocked while Airplane mode active
    w = subprocess.run([str(WIFI_TOGGLE), "on"], env=env, capture_output=True, text=True)
    assert w.returncode != 0, "Wi-Fi on must be blocked during Airplane mode"

    # 5. Airplane mode off restores previous Wi-Fi + BT + Cellular
    trace.write_text("", encoding="utf-8")
    r = subprocess.run([str(AIRPLANE_CTL), "airplane", "off"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert not (rundir / "airplane-mode").exists()
    log5 = trace.read_text(encoding="utf-8")
    assert "wifitoggle on" in log5
    assert "bttoggle on" in log5
    assert "msm-modem-uim-selection online" in log5

  print("OK: all Airplane Mode and Cell-Off Mode regression checks passed.")
  with tempfile.TemporaryDirectory(prefix="bananarchy-wifi-state-test-") as td:
    test_wifi_preference_persistence(pathlib.Path(td))
  print("OK: Wi-Fi radio preference survives toggles and does not change in Airplane Mode.")
  return 0


if __name__ == "__main__":
  sys.exit(main())
