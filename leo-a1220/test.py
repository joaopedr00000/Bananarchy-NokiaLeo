"""Validate the installed overlay in the WSL build directory. No real radio access."""
import gettext
import io
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from image import dump, BIN, FORK

if not __debug__:
    raise RuntimeError("Run without -O")

for name in ["sxmo_wifitoggle.sh", "bananarchy-network-event.sh", "bananarchy-power-policy.sh"]:
    path = "usr/bin/" + name
    source = Path("official/overlay/rootfs", path)
    if source.exists():
        assert dump("root", "/" + path) == source.read_bytes(), name
for name in ["lib/libneoui.so", "lib/dwm/plugins/locker.so"]:
    path = "usr/" + name
    assert dump("root", "/" + path) == Path("official/prebuilt/sxmo-x11", path).read_bytes()
for f in Path("out").iterdir():
    if f.suffix == ".mo":
        continue
    assert b"Tag_CPU_arch: v7" in subprocess.check_output(["readelf", "-A", f])
    path = "/usr/bin/dwm" if f.name == "dwm" else "/usr/lib/dwm/plugins/" + f.name
    assert dump("root", path) == f.read_bytes()
for f, markers in {
    "dwm": ["leo-tasks.py", "leo-torch-toggle.sh", "home-%d", "LID OPEN", "LID CLOSED"],
    "dmenu.so": ["leo_cfg_system", "leo-home-keys.sh", "leo-cpu-governor-menu.sh", "@toggle:leo_wifi"],
    "networks.so": ["leo-apn.py", "leo-cell-route.sh", "gsm.auto-config", "ipv6.method auto"],
}.items():
    data = Path("out", f).read_bytes()
    for marker in markers:
        assert marker.encode() in data, marker
    assert b"leo-wifi-check" not in data
print("ARMv7, shortcuts, official Wi-Fi scripts and NeoUI: OK")

def catalog(lang):
    raw = dump("root", "/usr/share/locale/" + lang + "/LC_MESSAGES/bananarchy.mo")
    return gettext.GNUTranslations(io.BytesIO(raw))._catalog

pt, br = catalog("pt"), catalog("pt_BR")
assert pt.keys() == br.keys() and br["Files"] == "Arquivos"
print("pt_BR:", len(br), "entries;", sum(pt[k] != br[k] for k in pt), "adapted")

lookup = runpy.run_path(str(BIN / "leo-apn.py"))["lookup"]
providers = ET.fromstring(dump("root", "/usr/share/mobile-broadband-provider-info/serviceproviders.xml"))
for mccmnc, apn in {"72406": "zap.vivo.com.br", "72405": "claro.com.br", "72402": "tim.br"}.items():
    assert lookup(providers, mccmnc)[0] == apn
assert lookup(providers, "7246") is None
with tempfile.TemporaryDirectory() as td:
    ip = Path(td, "ip")
    ip.write_text('#!/bin/sh\nif [ "$1" = "$family" ]; then echo "default dev $dev"; fi\n')
    ip.chmod(0o755)
    for family, dev, rc in [("-4", "wlan0", 2), ("-4", "rmnet_data0", 0), ("-6", "wwan0", 0)]:
        env = dict(os.environ, PATH=td + ":" + os.environ["PATH"], family=family, dev=dev)
        result = subprocess.run(["sh", FORK / "leo-a1220/leo-cell-route.sh"], env=env)
        assert result.returncode == rc
print("SIM APNs, cellular IPv4/IPv6, rejection of Wi-Fi-only route: OK")
