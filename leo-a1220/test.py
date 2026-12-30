"""Run against the two extracted root partitions in the WSL build directory."""
from pathlib import Path
from unittest.mock import patch
import gettext
import io
import subprocess as sp
import xml.etree.ElementTree as ET
import apn
from image import debug, dump

if not __debug__:
    raise RuntimeError("Run without -O")

for name in (
    "/usr/bin/bananarchy-display-power-sync", "/usr/bin/sxmo_wm.sh",
    "/lib/modules/6.12.1-msm8916/kernel/drivers/net/wireless/ath/wcn36xx/wcn36xx.ko.zst",
    "/usr/lib/dwm/plugins/networks.so", "/usr/lib/dwm/plugins/modem.so",
    "/usr/bin/sxmo_wifitoggle.sh", "/usr/bin/bananarchy-power-policy.sh",
    "/usr/libexec/msm-modem-uim-selection", "/etc/local.d/10-power-save.start",
    "/etc/NetworkManager/conf.d/10-power.conf", "/etc/sysctl.d/99-bananarchy-power.conf",
    "/etc/bananarchy/locale.conf", "/etc/bananarchy/locale.env",
    "/usr/bin/bananarchy-time-sync.sh", "/etc/doas.d/50-sxmo.conf",
    "/usr/share/sxmo/default_hooks/sxmo_hook_battery.sh",
):
    assert dump("original-root", name) == dump("root", name), name
    print("original:", name)

for f in Path("out").iterdir():
    if f.suffix != ".mo":
        assert b"Tag_CPU_arch: v7" in sp.check_output(["readelf", "-A", f])
        path = "/usr/bin/dwm" if f.name == "dwm" else "/usr/lib/dwm/plugins/" + f.name
        assert dump("root", path) == f.read_bytes(), path

menu = dump("root", "/usr/lib/dwm/plugins/dmenu.so")
for marker in [b"leo-apn-menu.py", b"leo-tasks.py", b"leo-cpu-governor-menu.sh",
               b"@plugin:networks", b"leo_cfg_network", b"leo-home-keys.sh", b"@toggle:leo_vol_up",
               b"@toggle:leo_vol_down", b"@toggle:bright_up", b"@toggle:bright_down", b"leo_player"]:
    assert marker in menu, marker
for marker in [b"leo-app-install", b"leo-wifi-check", b"wifitoggle", b"leo_debounce"]:
    assert marker not in menu, marker
wm = dump("root", "/usr/bin/dwm")
assert b"/etc/bananarchy/cpu-governor" not in wm and b"/run/leo-saver" not in wm
assert "File not found" in debug("root", "stat /etc/local.d/11-leo-cpu-governor.start")
ctl = dump("root", "/usr/bin/leo-cpu-governor.sh")
assert b"/etc/" not in ctl and b"/run/" not in ctl
sp.run(["sh", "-n"], input=ctl, check=True)
sp.run(["sh", "-n"], input=dump("root", "/usr/bin/leo-cpu-governor-menu.sh"), check=True)
assert b"\xef\x86\xb2 Menu" not in wm and b"XftDrawRect" in wm
for marker in [b"leo-tasks.py", b"leo-torch-toggle.sh", b"home-%d", b"LID OPEN", b"LID CLOSED"]:
    assert marker in wm, marker
br = gettext.GNUTranslations(io.BytesIO(dump("root", "/usr/share/locale/pt_BR/LC_MESSAGES/bananarchy.mo")))
assert br.gettext("Files") == "Arquivos"

db = ET.fromstring(dump("root", str(apn.DB)))
for code, expected in {"72406": "zap.vivo.com.br", "72405": "claro.com.br", "72402": "tim.br"}.items():
    assert apn.lookup(db, code)[0] == expected
assert apn.lookup(db, "7246") is None
with patch.object(apn, "command") as cmd, patch.object(apn, "active_sim") as sim, \
     patch.object(apn.ET, "parse", return_value=db), patch.object(apn.sp, "run") as run:
    cmd.return_value = "gsm\n"
    assert "preservado" in apn.setup()
    sim.assert_not_called()
    cmd.return_value = "802-11-wireless\n"
    sim.return_value = ("/org/test", "72406")
    run.return_value = sp.CompletedProcess([], 0, "Cancelar\n")
    assert apn.setup() is None
    run.return_value = sp.CompletedProcess([], 0, "Criar perfil\n")
    sim.side_effect = [("/org/test", "72406"), ("/org/test", "72402")]
    assert "mudou" in apn.setup()
    sim.side_effect = None
    assert "criado" in apn.setup()
    writes = [call.args for call in cmd.call_args_list if "show" not in call.args]
    assert len(writes) == 1 and writes[0][:3] == ("nmcli", "connection", "add")
    assert writes[0][writes[0].index("connection.autoconnect") + 1] == "no"
    assert "ipv6.method" not in writes[0]
    sim.return_value = ("/org/test", "72402")
    assert "criado" in apn.setup()
    args = cmd.call_args.args
    for key, value in {"gsm.apn": "tim.br", "gsm.sim-operator-id": "72402",
                       "ipv4.method": "auto", "ipv6.method": "ignore",
                       "connection.autoconnect": "no"}.items():
        assert args[args.index(key) + 1] == value
    assert "gsm.username" in args and "gsm.password" in args
print("ARM, menus, pt_BR and optional SIM profile checks passed")
