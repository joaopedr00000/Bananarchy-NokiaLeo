#!/usr/bin/env python3
"""Exercise recovery paths without touching real radios, SIMs or DNS."""
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import xml.etree.ElementTree as ET

root = Path(__file__).resolve().parents[1]
helpers = root / 'overlay/rootfs/usr/bin'
lookup = runpy.run_path(str(helpers/'leo-apn.py'))['lookup']
sim = ET.fromstring('''<gsm><network-id mcc="724" mnc="06"/>
  <apn value="ims"><usage type="ims"/></apn><apn value="mms"><usage type="mms"/></apn>
  <apn value="zap.vivo.com.br"><usage type="internet"/><username>vivo</username></apn></gsm>''')
assert lookup(sim, '72406') == ('zap.vivo.com.br','vivo','')
assert lookup(sim, '72405') is None
assert lookup(sim, '7246') is None

with tempfile.TemporaryDirectory() as d:
    path = Path(d)
    for name, code in {
        'nmcli': '''echo "$*" >> log
case "$*" in
  *"dev status")
    case "$CASE" in
      reconnect|radio-off|no-profile|airplane|hotspot)
        if [ "$CASE" = reconnect ] && [ -f reconnected ]; then echo wlan0:wifi:connected
        else echo wlan0:wifi:disconnected; fi ;;
      *) echo wlan0:wifi:connected ;;
    esac ;;
  *GENERAL.CON-UUID*) echo uuid ;;
  *wireless.mode*) echo infrastructure ;;
  *ipv4.method*) echo auto ;;
  *IP4.DNS*) [ "$CASE" != nodns ] && echo 192.168.1.1 ;;
  *"radio wifi") [ "$CASE" != radio-off ] && echo enabled ;;
  *"connection show") [ "$CASE" != no-profile ] && echo 802-11-wireless:yes ;;
  *"device connect"*) touch reconnected ;;
  *"con up"*) [ "$CASE" != auth ] || exit 4; touch renewed ;;
  *"reload dns-full") touch reloaded ;;
esac''',
        'ip': '''case "$CASE" in
  cellular) echo default dev rmnet_data0 ;;
  noroute|auth) exit 0 ;;
  dhcp) [ ! -f renewed ] || echo default dev wlan0 ;;
  *) echo default dev wlan0 ;;
esac''',
        'getent': '''[ "$CASE" != faildns ] && { [ "$CASE" != cache ] || [ -f reloaded ]; }'''
    }.items():
        script = path/name
        script.write_text('#!/bin/sh\n'+code+'\n')
        script.chmod(0o755)
    airplane_flag = path/'airplane-mode'
    hotspot_flag = path/'hotspot.active'
    for case, status in [('auth',4),('dhcp',0),('noroute',2),('nodns',3),('cache',0),
                         ('faildns',3),('cellular',0),('wrong-interface',2),
                         ('reconnect',0),('radio-off',1),('no-profile',1),
                         ('airplane',1),('hotspot',1)]:
        airplane_flag.unlink(missing_ok=True)
        hotspot_flag.unlink(missing_ok=True)
        if case == 'airplane':
            airplane_flag.touch()
        if case == 'hotspot':
            hotspot_flag.touch()
        args = ['sh',str(helpers/'leo-wifi-check.sh')]
        if case in ('cellular','wrong-interface'):
            args.append('cellular')
        elif case in ('reconnect','radio-off','no-profile','airplane','hotspot'):
            args.append('reconnect')
        result = subprocess.run(args,cwd=d,env=dict(
            os.environ, CASE=case, PATH=d+':'+os.environ['PATH'],
            BANANARCHY_AIRPLANE_FLAG=str(airplane_flag),
            BANANARCHY_HOTSPOT_ACTIVE=str(hotspot_flag)))
        assert result.returncode == status, case
    assert 'connection.autoconnect yes' in (path/'log').read_text()
    assert (path/'reloaded').exists()
    assert 'device connect wlan0' in (path/'log').read_text()
    network_event=(root/'overlay/rootfs/usr/bin/bananarchy-network-event.sh').read_text()
    assert 'leo-wifi-check.sh reconnect' in network_event
print('[ok] SIM home APN, authentication failure, DHCP retry, DNS cache, Wi-Fi and cellular routes')
