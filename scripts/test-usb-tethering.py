#!/usr/bin/env python3
"""Host regression tests for USB network tethering (dnsmasq + nftables + unudhcpd)."""

import os
import pathlib
import subprocess
import sys
import tempfile
import time


ROOT = pathlib.Path(__file__).resolve().parent.parent
UIM_SEL = ROOT / "overlay" / "rootfs" / "usr" / "libexec" / "msm-modem-uim-selection"
TETHER_HOOK = ROOT / "overlay" / "rootfs" / "usr" / "lib" / "NetworkManager" / "dispatcher.d" / "50-tethering.sh"


def write_exec(path: pathlib.Path, body: str) -> None:
  path.write_text(body, encoding="utf-8")
  path.chmod(0o755)


def setup_mocks(tmp: pathlib.Path) -> tuple[dict, pathlib.Path]:
  fake = tmp / "bin"
  fake.mkdir()
  rundir = tmp / "run"
  rundir.mkdir()
  log = tmp / "tether.log"
  nft_table = tmp / "nft_tether_present"
  ipfwd = tmp / "ip_forward"
  ipfwd.write_text("0\n", encoding="utf-8")

  write_exec(
    fake / "ip",
    f'#!/bin/sh\n'
    f'echo "ip $*" >> "{log}"\n'
    f'if [ "$1" = "link" ] && [ "$2" = "show" ] && [ "$4" = "wg0" -o "$4" = "tun0" ]; then exit 1; fi\n'
    f'if [ "$1" = "-4" ] && [ "$2" = "addr" ]; then echo "inet 172.16.42.1/16 dev usb0"; fi\n'
    f'exit 0\n',
  )
  write_exec(
    fake / "sysctl",
    f'#!/bin/sh\n'
    f'echo "sysctl $*" >> "{log}"\n'
    f'if [ "$1" = "-n" ] && [ "$2" = "net.ipv4.ip_forward" ]; then cat "{ipfwd}"; exit 0; fi\n'
    f'case "$*" in *net.ipv4.ip_forward=1*) echo "1" > "{ipfwd}" ;; *net.ipv4.ip_forward=0*) echo "0" > "{ipfwd}" ;; esac\n'
    f'exit 0\n',
  )
  write_exec(
    fake / "nft",
    f'#!/bin/sh\n'
    f'if [ "$1" = "delete" ] && [ "$2" = "table" ] && [ "$3" = "inet" ] && [ "$4" = "bananarchy_tether" ]; then\n'
    f'  rm -f "{nft_table}"; echo "nft $*" >> "{log}"; exit 0\n'
    f'fi\n'
    f'if [ "$1" = "list" ] && [ "$2" = "table" ] && [ "$3" = "inet" ] && [ "$4" = "bananarchy_tether" ]; then\n'
    f'  echo "nft $*" >> "{log}"; [ -e "{nft_table}" ]; exit $?\n'
    f'fi\n'
    f'if [ "$1" = "-f" ]; then\n'
    f'  cat > "{tmp / "nft_rules.txt"}"; touch "{nft_table}"; echo "nft -f -" >> "{log}"; exit 0\n'
    f'fi\n'
    f'echo "nft $*" >> "{log}"\n'
    f'exit 0\n',
  )
  write_exec(
    fake / "dnsmasq",
    f'#!/bin/sh\n'
    f'echo "dnsmasq $*" >> "{log}"\n'
    f'printf "%s\\n" "$$" > "{rundir / "usb-tether-dnsmasq.pid"}"\n'
    f'exit 0\n',
  )
  for name in ("unudhcpd", "killall", "nmcli", "logger"):
    write_exec(
      fake / name,
      f'#!/bin/sh\necho "{name} $*" >> "{log}"\nexit 0\n',
    )
  write_exec(
    fake / "pidof",
    '#!/bin/sh\nexit 1\n',
  )

  resolv_main = tmp / "resolv.conf"
  resolv_nm = tmp / "no-stub-resolv.conf"
  resolv_main.write_text("# NM\nnameserver 127.0.0.1\n", encoding="utf-8")
  resolv_nm.write_text("# NM\nnameserver 192.168.1.1\nnameserver 1.1.1.1\n", encoding="utf-8")

  env = os.environ.copy()
  env["PATH"] = f"{fake}:{env['PATH']}"
  env["BANANARCHY_RUNDIR"] = str(rundir)
  env["BANANARCHY_USB_TETHER_ACTIVE"] = str(tmp / "usb_tether.active")
  env["BANANARCHY_RESOLV_CONF"] = str(resolv_main)
  env["BANANARCHY_NM_NOSTUB_RESOLV_CONF"] = str(resolv_nm)
  env["BANANARCHY_DNSMASQ_BIN"] = str(fake / "dnsmasq")
  env["BANANARCHY_USB_TETHER_NO_BOUNCE"] = "1"
  return env, log


def main() -> int:
  for s in (UIM_SEL, TETHER_HOOK):
    r = subprocess.run(["sh", "-n", str(s)], capture_output=True, text=True)
    assert r.returncode == 0, f"syntax error in {s}: {r.stderr}"

  with tempfile.TemporaryDirectory(prefix="bananarchy-tether-test-") as td:
    tmp = pathlib.Path(td)
    env, log = setup_mocks(tmp)
    rundir = pathlib.Path(env["BANANARCHY_RUNDIR"])

    # 1. usb-tether on writes dnsmasq config, filters 127.0.0.1 out of resolv, loads nft table inet bananarchy_tether
    r = subprocess.run([str(UIM_SEL), "usb-tether", "on"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert (tmp / "usb_tether.active").exists()
    conf = (rundir / "usb-tether-dnsmasq.conf").read_text(encoding="utf-8")
    assert "dhcp-option=option:router,172.16.42.1" in conf
    assert "dhcp-option=option:dns-server,172.16.42.1" in conf
    assert "listen-address=172.16.42.1" in conf
    res_txt = (rundir / "usb-tether-resolv.conf").read_text(encoding="utf-8")
    assert "192.168.1.1" in res_txt and "1.1.1.1" in res_txt
    assert "127.0.0.1" not in res_txt, res_txt
    nft_rules = (tmp / "nft_rules.txt").read_text(encoding="utf-8")
    assert "table inet bananarchy_tether" in nft_rules
    assert "masquerade" in nft_rules
    assert "maxseg size set rt mtu" in nft_rules
    assert "nft delete table ip nat" not in log.read_text(encoding="utf-8")

    # 2. 50-tethering.sh while active does NOT spawn unudhcpd
    log.write_text("", encoding="utf-8")
    env_nm = dict(env)
    env_nm["DEVICE_IFACE"] = "usb0"
    env_nm["NM_DISPATCHER_ACTION"] = "up"
    env_nm["BANANARCHY_MSM_UIM"] = str(UIM_SEL)
    r = subprocess.run([str(TETHER_HOOK), "usb0", "up"], env=env_nm, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "unudhcpd" not in log.read_text(encoding="utf-8")

    # 3. VPN DNS switch + usb-tether sync-dns updates resolv cleanly
    pathlib.Path(env["BANANARCHY_RESOLV_CONF"]).write_text("nameserver 10.64.0.1\n", encoding="utf-8")
    r = subprocess.run([str(UIM_SEL), "usb-tether", "sync-dns"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "nameserver 10.64.0.1" in (rundir / "usb-tether-resolv.conf").read_text(encoding="utf-8")

    # 4. usb-tether off tears down bananarchy_tether only, stops tether dnsmasq, restarts unudhcpd
    log.write_text("", encoding="utf-8")
    r = subprocess.run([str(UIM_SEL), "usb-tether", "off"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    time.sleep(0.2)
    assert not (tmp / "usb_tether.active").exists()
    assert not (rundir / "usb-tether-dnsmasq.conf").exists()
    off_log = log.read_text(encoding="utf-8")
    assert "nft delete table inet bananarchy_tether" in off_log
    assert "killall -q dnsmasq" not in off_log
    assert "killall dnsmasq" not in off_log
    assert "unudhcpd -i usb0" in off_log

  print("OK: all USB network tethering regression checks passed.")
  return 0


if __name__ == "__main__":
  sys.exit(main())
