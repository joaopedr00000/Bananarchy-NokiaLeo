#!/usr/bin/env python3
import os
import pathlib
import shutil
import signal
import subprocess
import tempfile
import time


ROOT = pathlib.Path(__file__).resolve().parent.parent
COMMON_H = ROOT / "src" / "bananarchy-daemons" / "common.h"
RUN_ALIGNED_C = ROOT / "src" / "bananarchy-daemons" / "bananarchy-run-aligned.c"
TIME_SYNC_SH = ROOT / "overlay" / "rootfs" / "usr" / "bin" / "bananarchy-time-sync.sh"
TIMEZONE_CHANGE_SH = ROOT / "overlay" / "rootfs" / "usr" / "bin" / "sxmo_timezonechange.sh"


def test_ba_refresh_tz(tmp: pathlib.Path) -> None:
  src = tmp / "tz_probe.c"
  bin_path = tmp / "tz_probe"
  src.write_text(
    '#include "common.h"\n'
    'int main(void) {\n'
    '  char cmd[16];\n'
    '  time_t sample = (time_t)1700000000;\n'
    '  while (fgets(cmd, sizeof(cmd), stdin)) {\n'
    '    struct tm tm_now;\n'
    '    ba_refresh_tz();\n'
    '    localtime_r(&sample, &tm_now);\n'
    '    printf("%02d\\n", tm_now.tm_hour);\n'
    '    fflush(stdout);\n'
    '  }\n'
    '  return 0;\n'
    '}\n',
    encoding="utf-8",
  )
  subprocess.run(
    [
      "gcc",
      "-std=c11",
      "-O2",
      "-Wall",
      "-Wextra",
      "-Werror",
      f"-I{COMMON_H.parent}",
      str(src),
      "-o",
      str(bin_path),
    ],
    check=True,
  )

  lt = tmp / "localtime"
  tzf = tmp / "timezone"
  utc = pathlib.Path("/usr/share/zoneinfo/UTC")
  ny = pathlib.Path("/usr/share/zoneinfo/America/New_York")
  kyiv = pathlib.Path("/usr/share/zoneinfo/Europe/Kyiv")
  assert utc.exists() and ny.exists() and kyiv.exists(), "host zoneinfo missing"

  # 1) Symlink repointing including A -> B -> C -> A cycle
  lt.symlink_to(utc)
  tzf.write_text("UTC\n", encoding="utf-8")
  env = os.environ.copy()
  env["BANANARCHY_TZ_LOCALTIME"] = str(lt)
  env["BANANARCHY_TZ_FILE"] = str(tzf)
  env.pop("TZ", None)

  proc = subprocess.Popen(
    [str(bin_path)],
    stdin=subprocess.PIPE,
    stdout=subprocess.PIPE,
    text=True,
    env=env,
  )
  try:
    def query(step_zone: pathlib.Path, label: str, symlink_mode: bool = True) -> str:
      lt.unlink()
      if symlink_mode:
        lt.symlink_to(step_zone)
      else:
        shutil.copyfile(step_zone, lt)
      tzf.write_text(f"{label}\n", encoding="utf-8")
      assert proc.stdin is not None and proc.stdout is not None
      proc.stdin.write("q\n")
      proc.stdin.flush()
      return proc.stdout.readline().strip()

    assert proc.stdin is not None and proc.stdout is not None
    proc.stdin.write("q\n")
    proc.stdin.flush()
    assert proc.stdout.readline().strip() == "22", "expected initial UTC hour 22"
    assert query(ny, "America/New_York", True) == "17", "expected New York hour 17"
    assert query(kyiv, "Europe/Kyiv", True) == "00", "expected Kyiv hour 00"
    assert query(utc, "UTC", True) == "22", "expected return to UTC hour 22"
    # 2) In-place file overwrite (no symlink change)
    assert query(ny, "America/New_York", False) == "17", "expected copy NY hour 17"
    assert query(kyiv, "Europe/Kyiv", False) == "00", "expected copy Kyiv hour 00"
  finally:
    proc.terminate()
    proc.wait(timeout=5)


def test_run_aligned_sigusr1(tmp: pathlib.Path) -> None:
  bin_path = tmp / "run_aligned"
  out_file = tmp / "aligned_ticks"
  subprocess.run(
    [
      "gcc",
      "-std=c11",
      "-O2",
      "-Wall",
      "-Wextra",
      "-Werror",
      str(RUN_ALIGNED_C),
      "-o",
      str(bin_path),
    ],
    check=True,
  )
  proc = subprocess.Popen(
    [str(bin_path), "300", "sh", "-c", f'echo tick >> "{out_file}"'],
    stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL,
  )
  try:
    deadline = time.monotonic() + 3.0
    while time.monotonic() < deadline:
      if out_file.exists() and len(out_file.read_text().splitlines()) >= 1:
        break
      time.sleep(0.05)
    assert out_file.exists() and len(out_file.read_text().splitlines()) == 1
    time.sleep(0.15)
    proc.send_signal(signal.SIGUSR1)
    deadline = time.monotonic() + 2.0
    while time.monotonic() < deadline:
      if len(out_file.read_text().splitlines()) >= 2:
        break
      time.sleep(0.05)
    lines = out_file.read_text().splitlines()
    assert len(lines) >= 2, f"SIGUSR1 did not wake bananarchy-run-aligned: {lines}"
  finally:
    proc.terminate()
    proc.wait(timeout=5)


def test_timezone_change_selection(tmp: pathlib.Path) -> None:
  fake_bin = tmp / "tz-bin"
  fake_bin.mkdir()
  timezone_file = tmp / "timezone"
  localtime_file = tmp / "localtime"
  source = TIMEZONE_CHANGE_SH.read_text(encoding="utf-8")
  test_script = tmp / "timezone-change-under-test.sh"
  fake_sync = fake_bin / "time-sync"
  fake_sync.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
  fake_sync.chmod(0o755)
  source = source.replace("cat /etc/timezone", f"cat {timezone_file}")
  source = source.replace("readlink /etc/localtime", f"readlink {localtime_file}")
  source = source.replace('"/etc/localtime"', f'"{localtime_file}"')
  source = source.replace("/usr/bin/bananarchy-time-sync.sh", str(fake_sync))
  source = source.replace('trap "read -r" EXIT', ":")
  test_script.write_text(source, encoding="utf-8")
  test_script.chmod(0o755)
  (tmp / "sxmo_common.sh").write_text("", encoding="utf-8")

  fake_doas = fake_bin / "doas"
  fake_doas.write_text(
    "#!/bin/sh\n"
    '[ "${FAIL_APPLY:-0}" = 1 ] && exit 1\n'
    '[ "$1" = -n ] && [ "$2" = /usr/sbin/setup-timezone ] && [ "$3" = -z ] || exit 2\n'
    'printf "%s\\n" "$4" > "$TIMEZONE_FILE"\n'
    'ln -sf "/etc/zoneinfo/$4" "$LOCALTIME_FILE"\n',
    encoding="utf-8",
  )
  fake_doas.chmod(0o755)
  env = os.environ.copy()
  env.update({
    "PATH": f"{tmp}:{fake_bin}:{env['PATH']}",
    "TIMEZONE_FILE": str(timezone_file),
    "LOCALTIME_FILE": str(localtime_file),
  })

  applied = subprocess.run(
    [str(test_script), "Asia/Tokyo"], cwd=tmp, env=env,
    stdin=subprocess.DEVNULL, capture_output=True, text=True,
  )
  assert applied.returncode == 0, applied.stderr
  assert timezone_file.read_text(encoding="utf-8").strip() == "Asia/Tokyo"
  assert localtime_file.is_symlink()
  assert os.readlink(localtime_file) == "/etc/zoneinfo/Asia/Tokyo"

  invalid = subprocess.run(
    [str(test_script), "../etc/passwd"], cwd=tmp, env=env,
    stdin=subprocess.DEVNULL, capture_output=True, text=True,
  )
  assert invalid.returncode != 0
  failed_env = dict(env, FAIL_APPLY="1")
  failed = subprocess.run(
    [str(test_script), "Europe/Kyiv"], cwd=tmp, env=failed_env,
    stdin=subprocess.DEVNULL, capture_output=True, text=True,
  )
  assert failed.returncode != 0


def test_time_sync_waits_and_refreshes(tmp: pathlib.Path) -> None:
  fake_bin = tmp / "bin"
  fake_bin.mkdir()
  run_dir = tmp / "run"
  run_dir.mkdir()
  trace = tmp / "trace.log"
  chronyc_calls = tmp / "chronyc_calls"
  locker_fifo = tmp / "locker.fifo"
  os.mkfifo(locker_fifo)

  chronyc = fake_bin / "chronyc"
  chronyc.write_text(
    "#!/bin/sh\n"
    f'trace="{trace}"\n'
    f'calls="{chronyc_calls}"\n'
    'sock="$2"; shift 2\n'
    'cmd="${1:-}"\n'
    'n=0; [ -r "$calls" ] && read -r n < "$calls" || true\n'
    'n=$((n + 1))\n'
    'if [ "$cmd" = "tracking" ] || [ "$cmd" = "activity" ]; then\n'
    '  printf "%s\\n" "$n" > "$calls"\n'
    'fi\n'
    'echo "chronyc $cmd $n" >> "$trace"\n'
    'if [ "$cmd" = "activity" ]; then\n'
    '  echo "1 sources online"\n'
    '  echo "0 sources offline"\n'
    '  if [ "$n" -le 5 ]; then\n'
    '    echo "1 sources doing burst"\n'
    '  else\n'
    '    echo "0 sources doing burst"\n'
    '  fi\n'
    '  echo "0 sources with unknown address"\n'
    'elif [ "$cmd" = "tracking" ]; then\n'
    '  if [ "$n" -le 4 ]; then\n'
    '    echo "Reference ID    : 00000000 ()"\n'
    '  else\n'
    '    echo "Reference ID    : C0A80101 (ntp)"\n'
    '  fi\n'
    'fi\n',
    encoding="utf-8",
  )
  chronyc.chmod(0o755)

  for name in ("su", "bananarchy-coverctl", "killall", "sxmo_hook_statusbar.sh", "hwclock", "ip", "logger"):
    tool = fake_bin / name
    tool.write_text(
      f'#!/bin/sh\necho "{name} $*" >> "{trace}"\nexit 0\n',
      encoding="utf-8",
    )
    tool.chmod(0o755)
  date_cmd = fake_bin / "date"
  date_cmd.write_text(
    "#!/bin/sh\n"
    f'echo "date $*" >> "{trace}"\n'
    'case "$1" in\n'
    '  -d) printf "%s\\n" "$2" ;;\n'
    '  -s) [ "${FAIL_DATE:-0}" != 1 ] ;;\n'
    '  *) exit 2 ;;\n'
    'esac\n',
    encoding="utf-8",
  )
  date_cmd.chmod(0o755)
  hwclock_cmd = fake_bin / "hwclock"
  hwclock_cmd.write_text(
    "#!/bin/sh\n"
    f'echo "hwclock $*" >> "{trace}"\n'
    '[ "${FAIL_HWCLOCK:-0}" != 1 ]\n',
    encoding="utf-8",
  )
  hwclock_cmd.chmod(0o755)

  test_script = tmp / "time-sync-under-test.sh"
  content = TIME_SYNC_SH.read_text(encoding="utf-8")
  sock_file = tmp / "chronyd.sock"
  sock_file.touch()
  content = (
    content
    .replace("SOCKET=/run/chrony/chronyd.sock", f"SOCKET={sock_file}")
    .replace("CHRONYC=/usr/bin/chronyc", f"CHRONYC={chronyc}")
    .replace("RUNDIR=/run/bananarchy-time-sync", f"RUNDIR={run_dir}")
    .replace("[ -S \"$SOCKET\" ]", "[ -e \"$SOCKET\" ]")
  )
  test_script.write_text(content, encoding="utf-8")
  test_script.chmod(0o755)

  fifo_reader = subprocess.Popen(
    ["sh", "-c", f'cat "{locker_fifo}" > "{tmp / "locker.out"}"'],
  )
  try:
    env = os.environ.copy()
    env["PATH"] = f"{fake_bin}:{env['PATH']}"
    env["BANANARCHY_TIME_SYNC_NO_ESCALATION"] = "1"
    env["BANANARCHY_TIME_SOURCE_FILE"] = str(tmp / "missing_source")
    env["BANANARCHY_STATUS_REFRESH_CMD"] = str(fake_bin / "su")
    env["BANANARCHY_LOCKER_FIFO"] = str(locker_fifo)
    env["BANANARCHY_COVERCTL"] = str(fake_bin / "bananarchy-coverctl")
    env["BANANARCHY_HWCLOCK"] = str(fake_bin / "hwclock")
    env["BANANARCHY_IP_CMD"] = str(fake_bin / "ip")
    env["BANANARCHY_AIRPLANE_FLAG"] = str(tmp / "airplane-mode")
    env["BANANARCHY_NTP_SERVERS_FILE"] = str(tmp / "ntp-servers")
    env["BANANARCHY_CHRONY_SOURCES_FILE"] = str(tmp / "10-bananarchy-ntp.sources")
    env["BANANARCHY_SYNC_WAIT"] = "6"
    env["BANANARCHY_TIME_SYNC_SLEEP"] = "0.02"

    res = subprocess.run([str(test_script), "network-up"], env=env, capture_output=True, text=True)
    assert res.returncode == 0, res.stderr
  finally:
    fifo_reader.wait(timeout=5)

  events = trace.read_text(encoding="utf-8").splitlines()
  burst_idx = max(i for i, l in enumerate(events) if l.startswith("chronyc burst"))
  refresh_idx = next(i for i, l in enumerate(events) if "sxmo_hook_statusbar.sh" in l)
  tracking_after_burst = [i for i, l in enumerate(events) if i > burst_idx and l.startswith("chronyc tracking")]
  assert tracking_after_burst, f"missing post-burst tracking check: {events}"
  assert refresh_idx > tracking_after_burst[-1], (
    f"UI refresh happened before sync confirmed: {events}"
  )
  assert any("chronyc makestep" in l for l in events), events
  assert any("hwclock -w -u" in l for l in events), events
  assert any("bananarchy-coverctl REFRESH" in l for l in events), events
  assert any("killall -q -USR1 bananarchy-run-aligned" in l for l in events), events
  assert "REFRESH_TIME" in (tmp / "locker.out").read_text(encoding="utf-8")

  manual_value = "2025-02-03 04:05"
  manual = subprocess.run(
    [str(test_script), "set-manual", manual_value],
    env=env, capture_output=True, text=True,
  )
  assert manual.returncode == 0, manual.stderr
  events = trace.read_text(encoding="utf-8").splitlines()
  assert f"date -s {manual_value}" in events
  assert "hwclock -w -u" in events
  failed_rtc = subprocess.run(
    [str(test_script), "set-manual", manual_value],
    env=dict(env, FAIL_HWCLOCK="1"), capture_output=True, text=True,
  )
  assert failed_rtc.returncode != 0
  assert "hardware clock could not be saved" in failed_rtc.stderr

  # Custom NTP server + validation + reset + Airplane mode gating + network-down
  r_set = subprocess.run([str(test_script), "set-server", "time.cloudflare.com"], env=env, capture_output=True, text=True)
  assert r_set.returncode == 0, r_set.stderr
  assert (tmp / "ntp-servers").read_text(encoding="utf-8").strip() == "time.cloudflare.com"
  src_txt = (tmp / "10-bananarchy-ntp.sources").read_text(encoding="utf-8")
  assert "server time.cloudflare.com iburst offline minpoll 12 maxpoll 16" in src_txt
  assert any("chronyc reload " in l for l in trace.read_text(encoding="utf-8").splitlines())

  r_bad = subprocess.run([str(test_script), "set-server", "bad;rm"], env=env, capture_output=True, text=True)
  assert r_bad.returncode != 0, "invalid NTP server must be rejected"

  r_def = subprocess.run([str(test_script), "set-server", "default"], env=env, capture_output=True, text=True)
  assert r_def.returncode == 0, r_def.stderr
  assert not (tmp / "ntp-servers").exists()
  def_txt = (tmp / "10-bananarchy-ntp.sources").read_text(encoding="utf-8")
  assert "pool pool.ntp.org" in def_txt and "pool time.cloudflare.com" in def_txt

  pathlib.Path(env["BANANARCHY_AIRPLANE_FLAG"]).write_text("1\n", encoding="utf-8")
  r_air = subprocess.run([str(test_script), "sync"], env=env, capture_output=True, text=True)
  assert r_air.returncode != 0 and "Airplane" in r_air.stdout
  pathlib.Path(env["BANANARCHY_AIRPLANE_FLAG"]).unlink()

  r_dn = subprocess.run([str(test_script), "network-down"], env=env, capture_output=True, text=True)
  assert r_dn.returncode == 0
  assert any("chronyc offline" in l for l in trace.read_text(encoding="utf-8").splitlines())


def test_shell_syntax_and_no_pkill() -> None:
  scripts = [
    ROOT / "overlay/rootfs/usr/bin/bananarchy-time-sync.sh",
    ROOT / "overlay/rootfs/usr/bin/bananarchy-gps-time-sync.sh",
    ROOT / "overlay/rootfs/usr/bin/sxmo_timezonechange.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_statusbar.sh",
    ROOT / "overlay/rootfs/usr/sbin/setup-timezone",
    ROOT / "overlay/rootfs/usr/bin/bananarchy-cover-event.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_lock.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_ring.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_mute_ring.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_discard.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_pickup.sh",
    ROOT / "overlay/rootfs/usr/bin/sxmo_modem.sh",
    ROOT / "overlay/rootfs/usr/bin/sxmo_modemcall.sh",
    ROOT / "overlay/rootfs/usr/bin/sxmo_appmenu.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_contextmenu.sh",
    ROOT / "overlay/rootfs/usr/bin/sxmo_power.sh",
    ROOT / "scripts/build-dwm-plugins.sh",
  ]
  for path in scripts:
    res = subprocess.run(["sh", "-n", str(path)], capture_output=True, text=True)
    assert res.returncode == 0, f"syntax error in {path}: {res.stderr}"

  timezone_change = TIMEZONE_CHANGE_SH.read_text(encoding="utf-8")
  dmenu = (ROOT / "src/sxmo-dmenu/dmenu.c").read_text(encoding="utf-8")
  bootstrap = (ROOT / "scripts/bootstrap-rootfs-container.sh").read_text(encoding="utf-8")
  assert "doas -n /usr/sbin/setup-timezone -z" in timezone_change
  assert 'configured" != "$zone"' in timezone_change
  assert 'localtime" != "/etc/zoneinfo/$zone"' in timezone_change
  assert "/usr/bin/sxmo_timezonechange.sh" in dmenu
  assert "tz_list[i]" in dmenu
  assert "swclock-offset-boot sysctl tmpfs hwclock" in bootstrap
  assert 'rm -f "$ROOTFS/etc/runlevels/boot/hwclock"' not in bootstrap

  no_pkill = [
    ROOT / "src/dwm-plugins/callscreen_plugin.cpp",
    ROOT / "overlay/rootfs/usr/bin/bananarchy-cover-event.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_ring.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_mute_ring.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_discard.sh",
    ROOT / "overlay/rootfs/usr/share/sxmo/default_hooks/sxmo_hook_pickup.sh",
    ROOT / "overlay/rootfs/usr/bin/sxmo_modem.sh",
    ROOT / "overlay/rootfs/usr/bin/sxmo_modemcall.sh",
    ROOT / "overlay/rootfs/usr/bin/sxmo_power.sh",
  ]
  for path in no_pkill:
    txt = path.read_text(encoding="utf-8")
    assert "pkill" not in txt, f"unexpected pkill in {path}"


def main() -> int:
  with tempfile.TemporaryDirectory() as td:
    tmp = pathlib.Path(td)
    test_ba_refresh_tz(tmp)
    test_run_aligned_sigusr1(tmp)
    test_timezone_change_selection(tmp)
    test_time_sync_waits_and_refreshes(tmp)
  test_shell_syntax_and_no_pkill()
  print("test-time-timezone-sync: PASS")
  return 0


if __name__ == "__main__":
  raise SystemExit(main())
