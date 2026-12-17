#!/usr/bin/env python3
"""Host regression tests for Bananarchy DNS resolution and NM dispatcher."""

import json
import os
import pathlib
import stat
import subprocess
import sys
import tempfile
import time


ROOT = pathlib.Path(__file__).resolve().parent.parent
OVERLAY = ROOT / "overlay" / "rootfs"
DNS_FILTER = OVERLAY / "usr" / "lib" / "NetworkManager" / "dispatcher.d" / "50-dns-filter.sh"
PRIVACY_CTL = OVERLAY / "usr" / "bin" / "bananarchy-privacy-ctl"
CLOUD_SETUP = OVERLAY / "usr" / "lib" / "NetworkManager" / "dispatcher.d" / "pre-up.d" / "90-nm-cloud-setup.sh"
DNS_CONF = OVERLAY / "etc" / "NetworkManager" / "conf.d" / "20-bananarchy-dns.conf"
BASE_RESOLV = OVERLAY / "etc" / "resolv.conf"
USB_NMCONN = OVERLAY / "usr" / "lib" / "NetworkManager" / "system-connections" / "USB_Networking.nmconnection"
MODEM_UIM_SEL = OVERLAY / "usr" / "libexec" / "msm-modem-uim-selection"
BOOTSTRAP_CONTAINER = ROOT / "scripts" / "bootstrap-rootfs-container.sh"
APPLY_OVERLAY = ROOT / "scripts" / "apply-bananarchy-overlay.sh"
REBUILD_IMAGE = ROOT / "rebuild-image.sh"


def write_exec(path: pathlib.Path, content: str) -> None:
  path.write_text(content, encoding="utf-8")
  path.chmod(0o755)


def setup_mocks(tmp: pathlib.Path) -> dict:
  mock_bin = tmp / "mock_bin"
  mock_bin.mkdir()
  state_file = tmp / "state.json"
  calls_log = tmp / "dbus_calls.log"
  logger_calls = tmp / "logger_calls.log"

  write_exec(
    mock_bin / "logger",
    "#!/bin/sh\n"
    "orig=\"$*\"\n"
    "while [ $# -gt 0 ]; do\n"
    "  case \"$1\" in\n"
    "    -s) shift ;;\n"
    "    -t|-p) [ $# -ge 2 ] || exit 1; shift 2 ;;\n"
    "    -*) echo \"logger: unrecognized option: $1\" >&2; exit 1 ;;\n"
    "    *) break ;;\n"
    "  esac\n"
    "done\n"
    "printf '%s\\n' \"$orig\" >> \"$MOCK_LOGGER_LOG\"\n",
  )

  write_exec(
    mock_bin / "jq",
    "#!/usr/bin/env python3\n"
    "import json, sys\n"
    "expr = sys.argv[-1]\n"
    "raw = sys.stdin.read().strip()\n"
    "if not raw:\n"
    "  sys.exit(0)\n"
    "obj = json.loads(raw)\n"
    "if expr == '.data // empty':\n"
    "  v = obj.get('data')\n"
    "  if v is not None and v != '':\n"
    "    if isinstance(v, bool):\n"
    "      print('true' if v else 'false')\n"
    "    else:\n"
    "      print(v)\n"
    "elif expr == '.data[0] // empty':\n"
    "  arr = obj.get('data') or []\n"
    "  if arr:\n"
    "    v = arr[0]\n"
    "    if isinstance(v, bool):\n"
    "      print('true' if v else 'false')\n"
    "    else:\n"
    "      print(v)\n"
    "else:\n"
    "  raise ValueError(f'unsupported jq expr: {expr}')\n",
  )

  write_exec(
    mock_bin / "busctl",
    "#!/usr/bin/env python3\n"
    "import json, os, pathlib, sys\n"
    "state = json.loads(pathlib.Path(os.environ['MOCK_STATE_JSON']).read_text(encoding='utf-8'))\n"
    "args = [a for a in sys.argv[1:] if not a.startswith('--')]\n"
    "calls_path = pathlib.Path(os.environ['MOCK_DBUS_LOG'])\n"
    "if args[0] == 'get-property':\n"
    "  _, dest, path, iface, prop = args[:5]\n"
    "  val = state.get('props', {}).get(f'{path}:{iface}:{prop}', '')\n"
    "  if prop in ('Ip4Config', 'Ip6Config') and not val:\n"
    "    val = '/'\n"
    "  print(json.dumps({'type': 's', 'data': val}))\n"
    "elif args[0] == 'call':\n"
    "  _, dest, path, iface, member = args[:5]\n"
    "  rest = args[5:]\n"
    "  if dest == 'org.freedesktop.DBus' and member == 'NameHasOwner':\n"
    "    name = rest[1] if len(rest) > 1 else ''\n"
    "    owned = bool(state.get('dnsmasq_running', False)) if name == 'org.freedesktop.NetworkManager.dnsmasq' else False\n"
    "    print(json.dumps({'type': 'b', 'data': [owned]}))\n"
    "  elif dest == 'org.freedesktop.NetworkManager.dnsmasq':\n"
    "    if not state.get('dnsmasq_running', False):\n"
    "      sys.stderr.write('NameHasNoOwner\\n')\n"
    "      sys.exit(1)\n"
    "    with calls_path.open('a', encoding='utf-8') as f:\n"
    "      line = (member + ' ' + ' '.join(rest)).strip()\n"
    "      f.write(line + '\\n')\n"
    "    print(json.dumps({'type': '', 'data': []}))\n"
    "else:\n"
    "  sys.exit(1)\n",
  )

  write_exec(
    mock_bin / "ip",
    "#!/usr/bin/env python3\n"
    "import json, os, pathlib, sys\n"
    "state = json.loads(pathlib.Path(os.environ['MOCK_STATE_JSON']).read_text(encoding='utf-8'))\n"
    "args = sys.argv[1:]\n"
    "if args == ['-4', 'route', 'show', 'default']:\n"
    "  for line in state.get('v4_routes', []):\n"
    "    print(line)\n"
    "elif args == ['-6', 'route', 'show', 'default']:\n"
    "  for line in state.get('v6_routes', []):\n"
    "    print(line)\n"
    "elif args == ['-4', '-o', 'addr', 'show', 'scope', 'global']:\n"
    "  for line in state.get('v4_addrs', []):\n"
    "    print(line)\n"
    "elif args == ['-6', '-o', 'addr', 'show', 'scope', 'global']:\n"
    "  for line in state.get('v6_addrs', []):\n"
    "    print(line)\n"
    "elif len(args) >= 4 and args[:3] == ['link', 'show', 'dev']:\n"
    "  dev = args[3]\n"
    "  if dev in state.get('up_links', []):\n"
    "    print(f'10: {dev}: <POINTOPOINT,NOARP,UP,LOWER_UP> state UNKNOWN')\n"
    "  else:\n"
    "    sys.exit(1)\n"
    "elif len(args) >= 6 and args[:4] == ['-4', '-o', 'addr', 'show'] and args[4] == 'dev':\n"
    "  dev = args[5]\n"
    "  for line in state.get('v4_addrs', []):\n"
    "    if dev in line.split():\n"
    "      print(line)\n"
    "elif len(args) >= 5 and args[:3] == ['-4', 'addr', 'show'] and args[3] == 'dev':\n"
    "  dev = args[4]\n"
    "  for line in state.get('v4_addrs', []):\n"
    "    if dev in line.split():\n"
    "      print(line)\n"
    "else:\n"
    "  sys.exit(0)\n",
  )

  write_exec(
    mock_bin / "ip6tables",
    "#!/bin/sh\nfor a in \"$@\"; do [ \"$a\" = \"-D\" ] && exit 1; done\nexit 0\n",
  )
  write_exec(
    mock_bin / "iptables",
    "#!/bin/sh\nfor a in \"$@\"; do [ \"$a\" = \"-D\" ] && exit 1; done\nexit 0\n",
  )
  write_exec(mock_bin / "pidof", "#!/bin/sh\nexit 1\n")

  privacy_state = tmp / "privacy_state"
  privacy_conf_dir = tmp / "privacy_conf"
  privacy_state.mkdir()
  privacy_conf_dir.mkdir()
  (privacy_conf_dir / "privacy.conf").write_text(
    "WG_NATIVE=0\nWG_DNS=1.1.1.1\n",
    encoding="utf-8",
  )

  resolv_conf = tmp / "resolv.conf"
  nm_resolv = tmp / "nm_resolv.conf"
  nm_nostub = tmp / "nm_nostub_resolv.conf"
  accept_ra_dir = tmp / "ipv6_conf"
  (accept_ra_dir / "wlan0").mkdir(parents=True)
  (accept_ra_dir / "wlan0" / "accept_ra").write_text("1\n", encoding="utf-8")

  duress_file = tmp / "duress"
  locked_file = tmp / "screen_locked"

  return {
    "tmp": tmp,
    "mock_bin": mock_bin,
    "state_file": state_file,
    "calls_log": calls_log,
    "logger_calls": logger_calls,
    "privacy_state": privacy_state,
    "privacy_conf_dir": privacy_conf_dir,
    "resolv_conf": resolv_conf,
    "nm_resolv": nm_resolv,
    "nm_nostub": nm_nostub,
    "accept_ra_dir": accept_ra_dir,
    "duress_file": duress_file,
    "locked_file": locked_file,
  }


def run_filter(ctx: dict, state: dict, iface: str, action: str) -> tuple:
  ctx["state_file"].write_text(json.dumps(state), encoding="utf-8")
  ctx["calls_log"].write_text("", encoding="utf-8")
  env = os.environ.copy()
  env.update({
    "MOCK_STATE_JSON": str(ctx["state_file"]),
    "MOCK_DBUS_LOG": str(ctx["calls_log"]),
    "MOCK_LOGGER_LOG": str(ctx["logger_calls"]),
    "BANANARCHY_BUSCTL": str(ctx["mock_bin"] / "busctl"),
    "BANANARCHY_JQ": str(ctx["mock_bin"] / "jq"),
    "BANANARCHY_IP_CMD": str(ctx["mock_bin"] / "ip"),
    "BANANARCHY_LOGGER_CMD": str(ctx["mock_bin"] / "logger"),
    "BANANARCHY_PRIVACY_CTL": str(PRIVACY_CTL),
    "BANANARCHY_RESOLV_CONF": str(ctx["resolv_conf"]),
    "BANANARCHY_NM_RESOLV_CONF": str(ctx["nm_resolv"]),
    "BANANARCHY_NM_NOSTUB_RESOLV_CONF": str(ctx["nm_nostub"]),
    "BANANARCHY_IPV6_CONF_DIR": str(ctx["accept_ra_dir"]),
    "BANANARCHY_PRIVACY_STATE_DIR": str(ctx["privacy_state"]),
    "BANANARCHY_PRIVACY_CONF_DIR": str(ctx["privacy_conf_dir"]),
    "BANANARCHY_DURESS_FILE": str(ctx["duress_file"]),
    "BANANARCHY_SCREEN_LOCKED_FILE": str(ctx["locked_file"]),
    "BANANARCHY_PRIVACY_NO_ROOT": "1",
    "BANANARCHY_TEST_PATH_PREFIX": str(ctx["mock_bin"]),
  })
  t0 = time.monotonic()
  res = subprocess.run(
    ["/bin/sh", str(DNS_FILTER), iface, action],
    env=env,
    capture_output=True,
    text=True,
    timeout=5,
  )
  elapsed = time.monotonic() - t0
  calls = [l for l in ctx["calls_log"].read_text(encoding="utf-8").splitlines() if l]
  return res, calls, elapsed, env


def test_runtime_scenarios(tmp: pathlib.Path) -> None:
  ctx = setup_mocks(tmp)

  # 1. usb0 up + wlan0 down when dnsmasq is NOT running (must succeed cleanly, no -i logger failure)
  state_no_dnsmasq = {"dnsmasq_running": False, "props": {}}
  for ifn, act in [("usb0", "up"), ("wlan0", "down")]:
    res, calls, elapsed, _ = run_filter(ctx, state_no_dnsmasq, ifn, act)
    assert res.returncode == 0, f"{ifn} {act} failed: {res.stderr}"
    assert calls == [], f"unexpected dnsmasq calls when not running: {calls}"
    assert elapsed < 3.0, f"expected fast exit, took {elapsed:.2f}s"

  # 2. Wi-Fi early SLAAC RA before DHCPv4 completes, then dhcp4-change recovery
  ctx["nm_resolv"].write_text("# Generated by NetworkManager\nnameserver 127.0.0.1\n", encoding="utf-8")
  ctx["nm_nostub"].write_text("# Generated by NetworkManager\nnameserver 192.168.1.1\n", encoding="utf-8")
  ctx["resolv_conf"].write_text("# Generated by NetworkManager\nnameserver 127.0.0.1\n", encoding="utf-8")

  state_slaac_race = {
    "dnsmasq_running": True,
    "props": {
      "/org/freedesktop/NetworkManager:org.freedesktop.NetworkManager:PrimaryConnection": "/AC/1",
      "/AC/1:org.freedesktop.NetworkManager.Connection.Active:Ip4Config": "/IP4/1",
      "/AC/1:org.freedesktop.NetworkManager.Connection.Active:Ip6Config": "/IP6/1",
      "/IP4/1:org.freedesktop.NetworkManager.IP4Config:Gateway": "",
      "/IP6/1:org.freedesktop.NetworkManager.IP6Config:Gateway": "fe80::1",
    },
    "v4_routes": [],
    "v6_routes": ["default via fe80::1 dev wlan0 proto ra metric 600"],
    "v4_addrs": [],
    "v6_addrs": ["3: wlan0    inet6 fe80::1234/64 scope link"],
  }
  res, calls, elapsed, _ = run_filter(ctx, state_slaac_race, "wlan0", "up")
  assert res.returncode == 0, res.stderr
  assert elapsed < 3.0, f"blocking sleep detected in 50-dns-filter.sh ({elapsed:.2f}s)"
  assert "SetFilterA b false" in calls, f"early SLAAC RA must not block IPv4 A records: {calls}"

  state_dhcp4_done = {
    "dnsmasq_running": True,
    "props": {
      "/org/freedesktop/NetworkManager:org.freedesktop.NetworkManager:PrimaryConnection": "/AC/1",
      "/AC/1:org.freedesktop.NetworkManager.Connection.Active:Ip4Config": "/IP4/1",
      "/AC/1:org.freedesktop.NetworkManager.Connection.Active:Ip6Config": "/IP6/1",
      "/IP4/1:org.freedesktop.NetworkManager.IP4Config:Gateway": "192.168.1.1",
      "/IP6/1:org.freedesktop.NetworkManager.IP6Config:Gateway": "fe80::1",
    },
    "v4_routes": ["default via 192.168.1.1 dev wlan0 proto dhcp src 192.168.1.50 metric 600"],
    "v6_routes": ["default via fe80::1 dev wlan0 proto ra metric 600"],
    "v4_addrs": ["3: wlan0    inet 192.168.1.50/24 brd 192.168.1.255 scope global wlan0"],
    "v6_addrs": ["3: wlan0    inet6 fe80::1234/64 scope link"],
  }
  res, calls, elapsed, _ = run_filter(ctx, state_dhcp4_done, "wlan0", "dhcp4-change")
  assert res.returncode == 0, res.stderr
  assert elapsed < 3.0, f"dhcp4-change took too long ({elapsed:.2f}s)"
  assert calls == ["SetFilterA b false", "SetFilterAAAA b true", "ClearCache"], f"unexpected dhcp4-change calls: {calls}"

  # 3. True dual-stack (2001:db8::2/64 GUA + IPv4)
  state_dual = dict(state_dhcp4_done)
  state_dual["v6_addrs"] = ["3: wlan0    inet6 2001:db8::2/64 scope global dynamic"]
  res, calls, _, _ = run_filter(ctx, state_dual, "wlan0", "dhcp6-change")
  assert res.returncode == 0, res.stderr
  assert calls == ["SetFilterA b false", "SetFilterAAAA b false", "ClearCache"], calls

  # 4. Screen-off mute_wifi_ipv6_ra (accept_ra=0 on wlan0)
  (ctx["accept_ra_dir"] / "wlan0" / "accept_ra").write_text("0\n", encoding="utf-8")
  res, calls, _, _ = run_filter(ctx, state_dual, "wlan0", "up")
  assert res.returncode == 0, res.stderr
  assert calls == ["SetFilterA b false", "SetFilterAAAA b true", "ClearCache"], calls
  (ctx["accept_ra_dir"] / "wlan0" / "accept_ra").write_text("1\n", encoding="utf-8")

  # 5. Pure IPv6-only (Ip4Config="/", 2001:db8::2/64 GUA + v6 gateway)
  state_v6_only = {
    "dnsmasq_running": True,
    "props": {
      "/org/freedesktop/NetworkManager:org.freedesktop.NetworkManager:PrimaryConnection": "/AC/1",
      "/AC/1:org.freedesktop.NetworkManager.Connection.Active:Ip4Config": "/",
      "/AC/1:org.freedesktop.NetworkManager.Connection.Active:Ip6Config": "/IP6/1",
      "/IP6/1:org.freedesktop.NetworkManager.IP6Config:Gateway": "fe80::1",
    },
    "v4_routes": [],
    "v6_routes": ["default via fe80::1 dev wlan0 proto ra metric 600"],
    "v4_addrs": [],
    "v6_addrs": ["3: wlan0    inet6 2001:db8::2/64 scope global dynamic"],
  }
  res, calls, _, _ = run_filter(ctx, state_v6_only, "wlan0", "up")
  assert res.returncode == 0, res.stderr
  assert calls == ["SetFilterA b true", "SetFilterAAAA b false", "ClearCache"], calls

  # 6. QMI raw-ip point-to-point cellular wwan0 (empty IP4 Gateway)
  state_wwan = {
    "dnsmasq_running": True,
    "props": {
      "/org/freedesktop/NetworkManager:org.freedesktop.NetworkManager:PrimaryConnection": "/AC/2",
      "/AC/2:org.freedesktop.NetworkManager.Connection.Active:Ip4Config": "/IP4/2",
      "/AC/2:org.freedesktop.NetworkManager.Connection.Active:Ip6Config": "/",
      "/IP4/2:org.freedesktop.NetworkManager.IP4Config:Gateway": "",
    },
    "v4_routes": ["default dev wwan0 proto static scope link metric 700"],
    "v6_routes": [],
    "v4_addrs": ["4: wwan0    inet 100.64.0.2/30 scope global wwan0"],
    "v6_addrs": [],
  }
  res, calls, _, _ = run_filter(ctx, state_wwan, "wwan0", "up")
  assert res.returncode == 0, res.stderr
  assert calls == ["SetFilterA b false", "SetFilterAAAA b true", "ClearCache"], calls

  # 7. Zero-DNS DHCP/QMI fallback then recovery on dns-change
  ctx["nm_nostub"].write_text("# Generated by NetworkManager\n", encoding="utf-8")
  ctx["nm_resolv"].write_text("# Generated by NetworkManager\n", encoding="utf-8")
  ctx["resolv_conf"].write_text("# Generated by NetworkManager\n", encoding="utf-8")
  state_zero_dns = dict(state_wwan)
  state_zero_dns["dnsmasq_running"] = False
  res, _, _, _ = run_filter(ctx, state_zero_dns, "wwan0", "up")
  assert res.returncode == 0, res.stderr
  rc_text = ctx["resolv_conf"].read_text(encoding="utf-8")
  assert "nameserver 1.1.1.1" in rc_text and "nameserver 9.9.9.9" in rc_text, rc_text

  ctx["nm_nostub"].write_text("# Generated by NetworkManager\nnameserver 10.0.0.1\n", encoding="utf-8")
  ctx["nm_resolv"].write_text("# Generated by NetworkManager\nnameserver 127.0.0.1\n", encoding="utf-8")
  state_zero_dns["dnsmasq_running"] = True
  res, _, _, _ = run_filter(ctx, state_zero_dns, "wwan0", "dns-change")
  assert res.returncode == 0, res.stderr
  rc_text = ctx["resolv_conf"].read_text(encoding="utf-8")
  assert rc_text.strip() == "# Generated by NetworkManager\nnameserver 127.0.0.1", rc_text

  # 8. bananarchy-privacy-ctl WG DNS leak prevention & screen-lock / crash recovery
  (ctx["privacy_conf_dir"] / "privacy.conf").write_text(
    "WG_NATIVE=1\nWG_DNS=10.64.0.1\n",
    encoding="utf-8",
  )
  ctx["locked_file"].write_text("1\n", encoding="utf-8")
  state_wg = dict(state_dhcp4_done)
  state_wg["up_links"] = ["wg0"]
  state_wg["v4_addrs"].append("8: wg0    inet 10.66.66.2/32 scope global wg0")
  res, _, _, env = run_filter(ctx, state_wg, "wlan0", "dhcp4-change")
  assert res.returncode == 0, res.stderr
  rc_text = ctx["resolv_conf"].read_text(encoding="utf-8")
  assert rc_text.startswith("# Managed by bananarchy-privacy-ctl"), rc_text
  assert "nameserver 10.64.0.1" in rc_text and "nameserver 1.1.1.1" in rc_text, rc_text
  assert "127.0.0.1" not in rc_text, f"musl leak: 127.0.0.1 present in VPN resolv.conf:\n{rc_text}"

  # Simulate crash/reboot where wg0 is gone, locked_file cleared, stale privacy resolv.conf remains
  ctx["locked_file"].unlink(missing_ok=True)
  state_post_crash = dict(state_dhcp4_done)
  state_post_crash["up_links"] = []
  res, _, _, _ = run_filter(ctx, state_post_crash, "wlan0", "up")
  assert res.returncode == 0, res.stderr
  rc_text = ctx["resolv_conf"].read_text(encoding="utf-8")
  assert rc_text.startswith("# Generated by NetworkManager"), f"failed post-crash recovery:\n{rc_text}"
  assert "nameserver 127.0.0.1" in rc_text, rc_text


def test_static_invariants() -> None:
  dns_filter = DNS_FILTER.read_text(encoding="utf-8")
  assert "sleep " not in dns_filter, "50-dns-filter.sh must stay non-blocking"

  dns_conf = DNS_CONF.read_text(encoding="utf-8")
  assert "dns=dnsmasq" in dns_conf and "rc-manager=file" in dns_conf, dns_conf

  base_rc = BASE_RESOLV.read_text(encoding="utf-8")
  assert "nameserver 127.0.0.1" in base_rc, base_rc

  usb_conn = USB_NMCONN.read_text(encoding="utf-8")
  assert "never-default=true" in usb_conn and "ignore-auto-dns=true" in usb_conn, usb_conn
  assert "\nmethod=ignore\n" in usb_conn, usb_conn
  usb_mode = stat.S_IMODE(USB_NMCONN.stat().st_mode)
  assert (usb_mode & 0o113) == 0, f"USB_Networking.nmconnection must not be executable or world-writable ({oct(usb_mode)})"
  apply_ovl = APPLY_OVERLAY.read_text(encoding="utf-8")
  assert 'chmod 0600 "$TARGET_ROOTFS/usr/lib/NetworkManager/system-connections/USB_Networking.nmconnection"' in apply_ovl, (
      "apply-bananarchy-overlay.sh must enforce 0600 on USB_Networking.nmconnection"
  )
  rebuild_sh = REBUILD_IMAGE.read_text(encoding="utf-8")
  assert 'chmod 0600 "$nmconn"' in rebuild_sh, "rebuild-image.sh must enforce 0600 on .nmconnection files"

  cloud = CLOUD_SETUP.read_text(encoding="utf-8")
  assert "command -v systemctl" in cloud, cloud

  uim = MODEM_UIM_SEL.read_text(encoding="utf-8")
  assert "bananarchy_tether" in uim
  assert "usb-tether-dnsmasq" in uim
  assert "usb-tether-resolv.conf" in uim
  assert "nft delete table ip nat" not in uim

  priv = PRIVACY_CTL.read_text(encoding="utf-8")
  assert "pkill" not in priv, "bananarchy-privacy-ctl still uses pkill"
  assert "pgrep" not in priv, "bananarchy-privacy-ctl still uses pgrep"
  assert "sync-dns)" in priv

  assert " loopback " in BOOTSTRAP_CONTAINER.read_text(encoding="utf-8")
  assert "etc/init.d/loopback" in APPLY_OVERLAY.read_text(encoding="utf-8")
  assert "etc/init.d/loopback" in REBUILD_IMAGE.read_text(encoding="utf-8")


def main() -> int:
  test_static_invariants()
  with tempfile.TemporaryDirectory(prefix="bananarchy-dns-test-") as td:
    test_runtime_scenarios(pathlib.Path(td))
  print("OK: all Bananarchy DNS resolution regression checks passed.")
  return 0


if __name__ == "__main__":
  sys.exit(main())
