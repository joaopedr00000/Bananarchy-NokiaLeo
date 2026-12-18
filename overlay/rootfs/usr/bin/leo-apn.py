#!/usr/bin/python3
"""Look up an Internet APN by SIM home network, never the roaming network."""
import json
import re
import subprocess
import xml.etree.ElementTree as ET

def lookup(root, home):
    if not re.fullmatch(r'[0-9]{5,6}', home):
        return None
    for gsm in root.iter('gsm'):
        if not any(n.get('mcc','') + n.get('mnc','') == home for n in gsm.findall('network-id')):
            continue
        for apn in gsm.findall('apn'):
            name = apn.get('value', '')
            if apn.find("usage[@type='internet']") is None or not re.fullmatch(r'[a-zA-Z0-9.-]+', name):
                continue
            if name.lower() in ('ims','sos','mms'):
                continue
            return name, apn.findtext('username',''), apn.findtext('password','')
    return None

def mm(*args):
    return json.loads(subprocess.check_output(['mmcli','-J',*args],timeout=5))

def main():
    for modem in mm('-L')['modem-list']:
        sim = mm('-m',modem)['modem']['generic']['sim']
        if not sim.startswith('/org/'):
            continue
        props = mm('-i',sim)['sim']['properties']
        home = props['operator-code']
        profile = lookup(ET.parse('/usr/share/mobile-broadband-provider-info/serviceproviders.xml'),home)
        if profile:
            name,user,password = profile
            cmd=['nmcli','connection','add','type','gsm','ifname','*','con-name','LEO-Auto',
                 'connection.autoconnect','no','gsm.apn',name,'gsm.sim-operator-id',home]
            if user:
                cmd += ['gsm.username',user]
            if password:
                cmd += ['gsm.password',password]
            subprocess.run(cmd,check=True,timeout=10)
            return 0
    return 1

if __name__ == '__main__':
    try:
        raise SystemExit(main())
    except (OSError,KeyError,ValueError,ET.ParseError,subprocess.SubprocessError):
        raise SystemExit(1)
