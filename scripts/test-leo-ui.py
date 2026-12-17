#!/usr/bin/env python3
"""LEO UI wiring checks; physical key/LED behaviour still requires the phone."""
from pathlib import Path
import subprocess
root=Path(__file__).resolve().parents[1]
wm=(root/"src/sxmo-dwm/dwm.c").read_text()
menu=(root/"src/sxmo-dmenu/dmenu.c").read_text()
assert "leo_up_deadline = dwm_now_ms() + 2000" in wm
assert 'host_spawn_plugin("dmenu", "quick")' in wm
assert "leo_up_fired = 1" in wm
assert "next.xkey.time == ev->time" in wm
assert 'sh /usr/bin/leo-torch-toggle.sh' in wm
assert 'keysym == XK_Up' in wm
for name in ["quick","leo_phone","leo_media","leo_cfg_network","leo_cfg_audio","leo_cfg_time","leo_cfg_input","leo_cfg_system"]:
    assert f'strcmp(menu_name, "{name}")' in menu, name
for action in ["@toggle:leo_wifi","@toggle:leo_vol_up","@toggle:leo_vol_down","@toggle:bluetooth","@plugin:gps","@toggle:flashlight","sxmo_terminal.sh htop","leo-manual-time.sh"]:
    assert action in menu, action
assert "htop" in (root/"scripts/rootfs-packages.txt").read_text().splitlines()
for name in ["leo-torch-toggle.sh","leo-manual-time.sh","bananarchy-time-sync.sh"]:
    subprocess.run(["sh","-n",str(root/"overlay/rootfs/usr/bin"/name)],check=True)
print("[ok] LEO quick settings, gesture, grouped menus, monitor and offline clock wiring")
