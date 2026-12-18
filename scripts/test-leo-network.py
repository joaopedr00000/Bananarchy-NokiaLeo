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
  *"dev status") echo wlan0:wifi:connected ;;
  *GENERAL.CON-UUID*) echo uuid ;;
  *wireless.mode*) echo infrastructure ;;
  *ipv4.method*) echo auto ;;
  *IP4.DNS*) [ "$CASE" != nodns ] && echo 192.168.1.1 ;;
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
    for case, status in [('auth',4),('dhcp',0),('noroute',2),('nodns',3),('cache',0),
                         ('faildns',3),('cellular',0),('wrong-interface',2)]:
        args = ['sh',str(helpers/'leo-wifi-check.sh')]
        if case in ('cellular','wrong-interface'):
            args.append('cellular')
        result = subprocess.run(args,cwd=d,env=dict(os.environ,CASE=case,PATH=d+':'+os.environ['PATH']))
        assert result.returncode == status, case
    assert 'connection.autoconnect yes' in (path/'log').read_text()
    assert (path/'reloaded').exists()
print('[ok] SIM home APN, authentication failure, DHCP retry, DNS cache, Wi-Fi and cellular routes')
