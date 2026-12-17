#!/usr/bin/env python3
"""Host regression tests for Bananarchy Wi-Fi Hotspot (hostapd + dnsmasq + nftables)."""

import os
import pathlib
import subprocess
import sys


ROOT = pathlib.Path(__file__).resolve().parent.parent
HOTSPOT_CTL = ROOT / "overlay" / "rootfs" / "usr" / "bin" / "bananarchy-hotspot"
HOTSPOT_CONF = ROOT / "overlay" / "rootfs" / "etc" / "bananarchy" / "hotspot.conf"
UIM_SEL = ROOT / "overlay" / "rootfs" / "usr" / "libexec" / "msm-modem-uim-selection"
DNS_FILTER = ROOT / "overlay" / "rootfs" / "usr" / "lib" / "NetworkManager" / "dispatcher.d" / "50-dns-filter.sh"
TETHER_HOOK = ROOT / "overlay" / "rootfs" / "usr" / "lib" / "NetworkManager" / "dispatcher.d" / "50-tethering.sh"
AIRPLANE_CTL = ROOT / "overlay" / "rootfs" / "usr" / "bin" / "bananarchy-airplane-ctl"

import tempfile


def write_exec(path: pathlib.Path, body: str) -> None:
  path.write_text(body, encoding="utf-8")
  path.chmod(0o755)


def setup_env(tmp: pathlib.Path) -> tuple[dict, pathlib.Path]:
  fake = tmp / "bin"
  fake.mkdir()
  rundir = tmp / "run"
  rundir.mkdir()
  sys_net = tmp / "sys_net"
  (sys_net / "wlan0").mkdir(parents=True)
  (sys_net / "usb0").mkdir(parents=True)
  ims_dir = rundir / "ims"
  ims_dir.mkdir()
  (ims_dir / "state.env").write_text("MCC=460\nMNC=01\n", encoding="utf-8")

  log = tmp / "hotspot.log"
  nft_table = tmp / "nft_hotspot_present"
  ipfwd = tmp / "ip_forward"
  ipfwd.write_text("0\n", encoding="utf-8")
  usb0_has_ip = tmp / "usb0_has_ip"
  usb0_has_ip.write_text("1\n", encoding="utf-8")
  unudhcpd_flag = tmp / "unudhcpd_running"
  upstream_v6 = tmp / "upstream_v6"
  ims_v6_only = tmp / "ims_v6_only"
  wlan0_has_v6 = tmp / "wlan0_has_v6"
  proc_sys_net = tmp / "proc_sys_net"
  for iface, vals in (
    ("all", {"forwarding": "0"}),
    ("wwan0", {"accept_ra": "1"}),
    ("wwan1", {"accept_ra": "0"}),
    ("wlan0", {"accept_dad": "1", "accept_ra": "1", "disable_ipv6": "1", "forwarding": "0"}),
  ):
    d = proc_sys_net / "ipv6" / "conf" / iface
    d.mkdir(parents=True)
    for k, v in vals.items():
      (d / k).write_text(f"{v}\n", encoding="utf-8")

  write_exec(
    fake / "ip",
    f'#!/bin/sh\n'
    f'echo "ip $*" >> "{log}"\n'
    f'if [ "$1" = "link" ] && [ "$2" = "show" ] && [ "$4" = "wg0" -o "$4" = "tun0" ]; then exit 1; fi\n'
    f'if [ "$1" = "addr" ] && [ "$2" = "add" ] && [ "$4" = "dev" ] && [ "$5" = "usb0" ]; then : > "{usb0_has_ip}"; fi\n'
    f'if [ "$1" = "-4" ] && [ "$2" = "addr" ] && [ "$3" = "show" ] && [ "$4" = "dev" ]; then\n'
    f'  if [ "$5" = "usb0" ]; then\n'
    f'    [ -f "{usb0_has_ip}" ] && echo "    inet 172.16.42.1/16 scope global usb0"\n'
    f'  else\n'
    f'    echo "    inet 192.168.50.1/24 dev wlan0"\n'
    f'  fi\n'
    f'fi\n'
    f'if [ "$1" = "-6" ] && [ "$2" = "route" ] && [ "$3" = "show" ] && [ "$4" = "default" ]; then\n'
    f'  [ -f "{ims_v6_only}" ] && echo "default via fe80::2 dev wwan1 proto static metric 204"\n'
    f'  [ -f "{upstream_v6}" ] && echo "default via fe80::1 dev wwan0 proto ra metric 100"\n'
    f'fi\n'
    f'if [ "$1" = "-6" ] && [ "$2" = "-o" ] && [ "$3" = "addr" ] && [ "$4" = "show" ] && [ "$5" = "dev" ]; then\n'
    f'  case "$6" in\n'
    f'    wlan0) [ -f "{wlan0_has_v6}" ] && echo "3: wlan0    inet6 fd00:ba9a:50::1/64 scope global nodad" ;;\n'
    f'    wwan0) [ -f "{upstream_v6}" ] && echo "4: wwan0    inet6 2408:8140::1/64 scope global" ;;\n'
    f'    wwan1) [ -f "{ims_v6_only}" ] && echo "5: wwan1    inet6 2408:8000::1/64 scope global" ;;\n'
    f'  esac\n'
    f'elif [ "$1" = "-6" ] && [ "$2" = "addr" ] && [ "$3" = "show" ] && [ "$4" = "dev" ] && [ "$5" = "wlan0" ]; then\n'
    f'  [ -f "{wlan0_has_v6}" ] && echo "    inet6 fd00:ba9a:50::1/64 scope global nodad"\n'
    f'elif [ "$1" = "-6" ] && [ "$2" = "addr" ] && [ "$3" = "replace" -o "$3" = "add" ]; then\n'
    f'  case "$*" in *"dev wlan0"*) : > "{wlan0_has_v6}" ;; esac\n'
    f'elif [ "$1" = "-6" ] && [ "$2" = "addr" ] && [ "$3" = "flush" ] && [ "$4" = "dev" ] && [ "$5" = "wlan0" ]; then\n'
    f'  rm -f "{wlan0_has_v6}"\n'
    f'fi\n'
    f'exit 0\n',
  )
  write_exec(
    fake / "sysctl",
    f'#!/bin/sh\n'
    f'echo "sysctl $*" >> "{log}"\n'
    f'if [ "$1" = "-n" ] && [ "$2" = "net.ipv4.ip_forward" ]; then cat "{ipfwd}"; exit 0; fi\n'
    f'for arg in "$@"; do\n'
    f'  case "$arg" in\n'
    f'    net.ipv4.ip_forward=1) echo "1" > "{ipfwd}" ;;\n'
    f'    net.ipv4.ip_forward=0) echo "0" > "{ipfwd}" ;;\n'
    f'    net.ipv6.conf.*.*=*)\n'
    f'      rest="${{arg#net.ipv6.conf.}}"\n'
    f'      iface="${{rest%%.*}}"\n'
    f'      kv="${{rest#*.}}"\n'
    f'      key="${{kv%%=*}}"\n'
    f'      val="${{kv#*=}}"\n'
    f'      mkdir -p "{proc_sys_net}/ipv6/conf/$iface"\n'
    f'      printf "%s\\n" "$val" > "{proc_sys_net}/ipv6/conf/$iface/$key"\n'
    f'      ;;\n'
    f'  esac\n'
    f'done\n'
    f'exit 0\n',
  )
  write_exec(
    fake / "nft",
    f'#!/bin/sh\n'
    f'if [ "$1" = "delete" ] && [ "$2" = "table" ] && [ "$3" = "inet" ] && [ "$4" = "bananarchy_hotspot" ]; then\n'
    f'  rm -f "{nft_table}"; echo "nft $*" >> "{log}"; exit 0\n'
    f'fi\n'
    f'if [ "$1" = "list" ] && [ "$2" = "table" ] && [ "$3" = "inet" ] && [ "$4" = "bananarchy_hotspot" ]; then\n'
    f'  echo "nft $*" >> "{log}"; [ -e "{nft_table}" ]; exit $?\n'
    f'fi\n'
    f'if [ "$1" = "-f" ]; then\n'
    f'  cat > "{tmp / "nft_rules.txt"}"; touch "{nft_table}"; echo "nft -f -" >> "{log}"; exit 0\n'
    f'fi\n'
    f'echo "nft $*" >> "{log}"\n'
    f'exit 0\n',
  )
  write_exec(
    fake / "hostapd",
    f'#!/bin/sh\n'
    f'echo "hostapd $*" >> "{log}"\n'
    f'pidf=""\n'
    f'while [ $# -gt 0 ]; do\n'
    f'  if [ "$1" = "-P" ] && [ $# -ge 2 ]; then pidf="$2"; shift 2; continue; fi\n'
    f'  shift\n'
    f'done\n'
    f'sleep 15 </dev/null >/dev/null 2>&1 &\n'
    f'hpid=$!\n'
    f'[ -n "$pidf" ] && printf "%s\\n" "$hpid" > "$pidf"\n'
    f'exit 0\n',
  )
  write_exec(
    fake / "dnsmasq",
    f'#!/bin/sh\n'
    f'echo "dnsmasq $*" >> "{log}"\n'
    f'for arg in "$@"; do\n'
    f'  case "$arg" in\n'
    f'    --conf-file=*)\n'
    f'      cfile="${{arg#--conf-file=}}"\n'
    f'      if grep -q "^listen-address=172\\.16\\.42\\.1$" "$cfile" 2>/dev/null && [ ! -f "{usb0_has_ip}" ]; then\n'
    f'        echo "dnsmasq: failed to create listening socket for 172.16.42.1: Address not available" >&2\n'
    f'        exit 2\n'
    f'      fi\n'
    f'      if grep -q "^listen-address=.*:.*$" "$cfile" 2>/dev/null && [ ! -f "{wlan0_has_v6}" ]; then\n'
    f'        echo "dnsmasq: failed to create listening socket for IPv6: Address not available" >&2\n'
    f'        exit 2\n'
    f'      fi\n'
    f'      ;;\n'
    f'  esac\n'
    f'done\n'
    f'sleep 15 </dev/null >/dev/null 2>&1 &\n'
    f'printf "%s\\n" "$!" > "{rundir / "hotspot-dnsmasq.pid"}"\n'
    f'exit 0\n',
  )
  write_exec(
    fake / "iw",
    f'#!/bin/sh\n'
    f'echo "iw $*" >> "{log}"\n'
    f'if [ "$1" = "reg" ] && [ "$2" = "get" ]; then echo "country 00: DFS-UNSET"; fi\n'
    f'exit 0\n',
  )
  for name in ("rfkill", "nmcli", "rc-service", "logger"):
    write_exec(
      fake / name,
      f'#!/bin/sh\necho "{name} $*" >> "{log}"\nexit 0\n',
    )
  write_exec(
    fake / "unudhcpd",
    f'#!/bin/sh\necho "unudhcpd $*" >> "{log}"\n: > "{unudhcpd_flag}"\nexit 0\n',
  )
  write_exec(
    fake / "killall",
    f'#!/bin/sh\necho "killall $*" >> "{log}"\ncase "$*" in *unudhcpd*) rm -f "{unudhcpd_flag}" ;; esac\nexit 0\n',
  )
  write_exec(
    fake / "pidof",
    f'#!/bin/sh\nif [ "$1" = "unudhcpd" ] && [ -f "{unudhcpd_flag}" ]; then echo "4242"; exit 0; fi\nexit 1\n',
  )

  resolv_main = tmp / "resolv.conf"
  resolv_nm = tmp / "no-stub-resolv.conf"
  resolv_main.write_text("nameserver 127.0.0.1\n", encoding="utf-8")
  resolv_nm.write_text(
    "nameserver 223.5.5.5\nnameserver 1.1.1.1\nnameserver 2606:4700:4700::1111\n",
    encoding="utf-8",
  )

  conf = tmp / "hotspot.conf"
  conf.write_text(HOTSPOT_CONF.read_text(encoding="utf-8"), encoding="utf-8")

  env = os.environ.copy()
  env["PATH"] = f"{fake}:{env['PATH']}"
  env["BANANARCHY_RUNDIR"] = str(rundir)
  env["BANANARCHY_IMS_STATE_DIR"] = str(ims_dir)
  env["BANANARCHY_SYS_CLASS_NET"] = str(sys_net)
  env["BANANARCHY_PROC_SYS_NET"] = str(proc_sys_net)
  env["BANANARCHY_HOTSPOT_CONF"] = str(conf)
  env["BANANARCHY_HOTSPOT_ACTIVE"] = str(rundir / "hotspot.active")
  env["BANANARCHY_USB_TETHER_ACTIVE"] = str(tmp / "usb_tether.active")
  env["BANANARCHY_AIRPLANE_FLAG"] = str(rundir / "airplane-mode")
  env["BANANARCHY_RESOLV_CONF"] = str(resolv_main)
  env["BANANARCHY_NM_NOSTUB_RESOLV_CONF"] = str(resolv_nm)
  env["BANANARCHY_HOSTAPD_BIN"] = str(fake / "hostapd")
  env["BANANARCHY_DNSMASQ_BIN"] = str(fake / "dnsmasq")
  env["BANANARCHY_HOTSPOT_BIN"] = str(HOTSPOT_CTL)
  env["BANANARCHY_HOTSPOT_NO_SLEEP"] = "1"
  return env, log


def main() -> int:
  for s in (HOTSPOT_CTL, UIM_SEL, DNS_FILTER, TETHER_HOOK, AIRPLANE_CTL):
    r = subprocess.run(["sh", "-n", str(s)], capture_output=True, text=True)
    assert r.returncode == 0, f"syntax error in {s}: {r.stderr}"

  txt = HOTSPOT_CTL.read_text(encoding="utf-8")
  assert "pkill" not in txt and "pgrep" not in txt, "bananarchy-hotspot must not call pkill/pgrep"

  with tempfile.TemporaryDirectory(prefix="bananarchy-hotspot-test-") as td:
    tmp = pathlib.Path(td)
    env, log = setup_env(tmp)
    rundir = pathlib.Path(env["BANANARCHY_RUNDIR"])

    # 1. Start hotspot -> hostapd + dnsmasq (with usb0 handoff) + nft table + MCC country CN
    r = subprocess.run([str(HOTSPOT_CTL), "start"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, f"start failed: rc={r.returncode} out={r.stdout!r} err={r.stderr!r}"
    assert (rundir / "hotspot.active").exists()
    hapd = (rundir / "hotspot-hostapd.conf").read_text(encoding="utf-8")
    assert "ssid=Bananarchy\n" in hapd
    assert "country_code=CN\n" in hapd, hapd
    assert "ieee80211n=1\n" in hapd and "wpa=2\n" in hapd
    dconf = (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    assert "interface=wlan0\n" in dconf
    assert "interface=usb0\n" in dconf
    assert "listen-address=192.168.50.1\n" in dconf
    assert "filter-AAAA\n" in dconf, dconf
    assert "enable-ra\n" not in dconf, dconf
    assert (tmp / "proc_sys_net" / "ipv6" / "conf" / "wlan0" / "disable_ipv6").read_text().strip() == "1"
    dres = (rundir / "hotspot-resolv.conf").read_text(encoding="utf-8")
    assert "223.5.5.5" in dres and "127.0.0.1" not in dres and "2606:4700:4700::1111" not in dres
    nft_rules = (tmp / "nft_rules.txt").read_text(encoding="utf-8")
    assert "table inet bananarchy_hotspot" in nft_rules
    assert "masquerade" in nft_rules and "maxseg size set rt mtu" in nft_rules
    logs = log.read_text(encoding="utf-8")
    assert "nmcli dev set wlan0 managed no" in logs
    assert "rc-service wpa_supplicant stop" in logs
    assert "iw reg set CN" in logs

    # 2. If USB tethering activates concurrently, sync-usb drops usb0 from hotspot dnsmasq cleanly
    (tmp / "usb_tether.active").write_text("1\n", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "sync-usb"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    dconf2 = (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    assert "interface=wlan0\n" in dconf2 and "interface=usb0\n" not in dconf2, dconf2

    # 3. Stop while USB tether active must keep ip_forward=1 and restore wpa_supplicant/NM
    log.write_text("", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "stop"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert not (rundir / "hotspot.active").exists()
    stop_logs = log.read_text(encoding="utf-8")
    assert "nft delete table inet bananarchy_hotspot" in stop_logs
    assert "net.ipv4.ip_forward=0" not in stop_logs
    assert "nmcli dev set wlan0 managed yes" in stop_logs
    assert "rc-service wpa_supplicant start" in stop_logs

    # 4. Restart without USB tether, then stop -> ip_forward returns to 0 and unudhcpd resumes
    (tmp / "usb_tether.active").unlink()
    r = subprocess.run([str(HOTSPOT_CTL), "start"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    log.write_text("", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "stop"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    for _ in range(50):
      if (tmp / "unudhcpd_running").exists():
        break
      import time
      time.sleep(0.02)
    stop_logs2 = log.read_text(encoding="utf-8")
    assert "net.ipv4.ip_forward=0" in stop_logs2
    assert "unudhcpd -i usb0" in stop_logs2

    # 5. Airplane mode blocks starting hotspot
    (rundir / "airplane-mode").write_text("1\n", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "start"], env=env, capture_output=True, text=True)
    assert r.returncode != 0
    assert "Airplane Mode" in r.stderr
    (rundir / "airplane-mode").unlink()

    # 6. Edge case 1: usb0 gadget node + stale unudhcpd survive unplug without 172.16.42.1 IP
    (tmp / "usb0_has_ip").unlink()
    (tmp / "unudhcpd_running").write_text("1\n", encoding="utf-8")
    log.write_text("", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "start"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, f"unplugged usb0 start failed: rc={r.returncode} err={r.stderr!r}"
    start_logs6 = log.read_text(encoding="utf-8")
    assert "killall -q unudhcpd" in start_logs6
    assert not (tmp / "unudhcpd_running").exists()
    dconf6 = (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    assert "interface=wlan0\n" in dconf6
    assert "interface=usb0" not in dconf6, dconf6
    log.write_text("", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "stop"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "unudhcpd -i usb0" not in log.read_text(encoding="utf-8")

    # 7. Edge case 2: hotspot started without USB, then USB plugged in -> 50-tethering.sh calls sync-usb
    assert not (tmp / "usb0_has_ip").exists()
    assert not (tmp / "unudhcpd_running").exists()
    r = subprocess.run([str(HOTSPOT_CTL), "start"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    dconf7_before = (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    assert "interface=wlan0\n" in dconf7_before and "interface=usb0" not in dconf7_before, dconf7_before

    log.write_text("", encoding="utf-8")
    hook_env = env.copy()
    hook_env["DEVICE_IFACE"] = "usb0"
    hook_env["NM_DISPATCHER_ACTION"] = "up"
    r = subprocess.run([str(TETHER_HOOK), "usb0", "up"], env=hook_env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    hook_logs = log.read_text(encoding="utf-8")
    assert (tmp / "usb0_has_ip").exists()
    assert "ip addr add 172.16.42.1/16 dev usb0" in hook_logs
    assert "unudhcpd -i usb0" not in hook_logs
    dconf7_after = (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    assert "interface=wlan0\n" in dconf7_after
    assert "interface=usb0\n" in dconf7_after, dconf7_after
    assert "listen-address=172.16.42.1\n" in dconf7_after, dconf7_after

    log.write_text("", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "stop"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    for _ in range(50):
      if (tmp / "unudhcpd_running").exists():
        break
      import time
      time.sleep(0.02)
    assert "unudhcpd -i usb0" in log.read_text(encoding="utf-8")

    # 8. Upstream IPv6 enabled on wwan0 -> ULA + SLAAC RA + RDNSS + NAT66 + accept_ra=2 protection
    (tmp / "upstream_v6").write_text("1\n", encoding="utf-8")
    (tmp / "proc_sys_net" / "ipv6" / "conf" / "wwan0" / "accept_ra").write_text("1\n", encoding="utf-8")
    (tmp / "proc_sys_net" / "ipv6" / "conf" / "wwan1" / "accept_ra").write_text("0\n", encoding="utf-8")
    log.write_text("", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "start"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, f"IPv6 start failed: rc={r.returncode} err={r.stderr!r}"
    logs8 = log.read_text(encoding="utf-8")
    assert logs8.index("hostapd -B") < logs8.index("ip -6 addr replace fd00:ba9a:50::1/64 dev wlan0 nodad"), logs8
    assert "IPV6_ACTIVE=1\n" in (rundir / "hotspot.active").read_text(encoding="utf-8")
    st8 = subprocess.run([str(HOTSPOT_CTL), "status"], env=env, capture_output=True, text=True)
    assert st8.returncode == 0 and "ACTIVE=1\n" in st8.stdout and "IPV6=1\n" in st8.stdout, st8.stdout
    dconf8 = (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    assert "listen-address=fd00:ba9a:50::1\n" in dconf8, dconf8
    assert "enable-ra\n" in dconf8, dconf8
    assert "dhcp-range=tag:wlan0,::,constructor:wlan0,slaac,64,12h\n" in dconf8, dconf8
    assert "dhcp-option=tag:wlan0,option6:dns-server,[fd00:ba9a:50::1]\n" in dconf8, dconf8
    assert "filter-AAAA" not in dconf8, dconf8
    dres8 = (rundir / "hotspot-resolv.conf").read_text(encoding="utf-8")
    assert "2606:4700:4700::1111" in dres8, dres8
    psn = tmp / "proc_sys_net" / "ipv6" / "conf"
    assert (psn / "wlan0" / "accept_dad").read_text().strip() == "0"
    assert (psn / "wlan0" / "accept_ra").read_text().strip() == "0"
    assert (psn / "wlan0" / "disable_ipv6").read_text().strip() == "0"
    assert (psn / "wlan0" / "forwarding").read_text().strip() == "1"
    assert (psn / "all" / "forwarding").read_text().strip() == "1"
    assert (psn / "wwan0" / "accept_ra").read_text().strip() == "2"
    assert (psn / "wwan1" / "accept_ra").read_text().strip() == "0"

    r = subprocess.run([str(HOTSPOT_CTL), "stop"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert not (tmp / "wlan0_has_v6").exists()
    assert (psn / "wlan0" / "disable_ipv6").read_text().strip() == "1"
    assert (psn / "wlan0" / "forwarding").read_text().strip() == "0"
    assert (psn / "wlan0" / "accept_dad").read_text().strip() == "1"
    assert (psn / "all" / "forwarding").read_text().strip() == "0"
    assert (psn / "wwan0" / "accept_ra").read_text().strip() == "1"

    # 9. IMS wwan1 exclusion + live sync-dns IPv6 up/down transitions + IPV6_MODE=off/on overrides
    (tmp / "upstream_v6").unlink()
    (tmp / "ims_v6_only").write_text("1\n", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "start"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    dconf9a = (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    assert "filter-AAAA\n" in dconf9a and "enable-ra" not in dconf9a, dconf9a

    (tmp / "upstream_v6").write_text("1\n", encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "sync-dns"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    dconf9b = (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    assert "enable-ra\n" in dconf9b and "filter-AAAA" not in dconf9b, dconf9b
    assert "IPV6_ACTIVE=1\n" in (rundir / "hotspot.active").read_text(encoding="utf-8")

    (tmp / "upstream_v6").unlink()
    r = subprocess.run([str(HOTSPOT_CTL), "sync-dns"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    dconf9c = (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    assert "filter-AAAA\n" in dconf9c and "enable-ra" not in dconf9c, dconf9c
    assert "IPV6_ACTIVE=0\n" in (rundir / "hotspot.active").read_text(encoding="utf-8")
    assert (psn / "wlan0" / "disable_ipv6").read_text().strip() == "1"
    assert (psn / "all" / "forwarding").read_text().strip() == "0"
    r = subprocess.run([str(HOTSPOT_CTL), "stop"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr

    (tmp / "ims_v6_only").unlink()
    (tmp / "upstream_v6").write_text("1\n", encoding="utf-8")
    env_off = env.copy()
    env_off["IPV6_MODE"] = "off"
    r = subprocess.run([str(HOTSPOT_CTL), "start"], env=env_off, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "filter-AAAA\n" in (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "stop"], env=env_off, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr

    (tmp / "upstream_v6").unlink()
    env_on = env.copy()
    env_on["IPV6_MODE"] = "on"
    r = subprocess.run([str(HOTSPOT_CTL), "start"], env=env_on, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "enable-ra\n" in (rundir / "hotspot-dnsmasq.conf").read_text(encoding="utf-8")
    r = subprocess.run([str(HOTSPOT_CTL), "stop"], env=env_on, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr

    # 10. get-config and set-config validation + live config update
    r = subprocess.run([str(HOTSPOT_CTL), "set-config", "Bad", "short", "auto"],
                       env=env, capture_output=True, text=True)
    assert r.returncode != 0, "short WPA2 password must be rejected"
    r = subprocess.run([str(HOTSPOT_CTL), "set-config", "MyPhoneAP", "secret1234", "on"],
                       env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert (pathlib.Path(env["BANANARCHY_HOTSPOT_CONF"]).stat().st_mode & 0o777) == 0o600
    r = subprocess.run([str(HOTSPOT_CTL), "get-config"], env=env, capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "SSID=MyPhoneAP\n" in r.stdout and "PASS=secret1234\n" in r.stdout and "IPV6_MODE=on\n" in r.stdout, r.stdout

  print("[ok] test-wifi-hotspot: hostapd/dnsmasq/nftables start/stop, IPv6 ULA/RA + filter-AAAA, USB hotplug sync & Airplane guard")
  return 0


if __name__ == "__main__":
  sys.exit(main())
