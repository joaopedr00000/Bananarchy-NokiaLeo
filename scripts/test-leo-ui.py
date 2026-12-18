#!/usr/bin/env python3
"""LEO UI wiring checks; physical key/LED behaviour still requires the phone."""
from pathlib import Path
import subprocess
root=Path(__file__).resolve().parents[1]
wm=(root/"src/sxmo-dwm/dwm.c").read_text()
menu=(root/"src/sxmo-dmenu/dmenu.c").read_text()
neoui=(root/"src/neoui/neoui.cpp").read_text()
web=(root/"src/dwm-plugins/webarchy_plugin.cpp").read_text()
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

# Exercise the actual governor logic against a disposable sysfs/config fixture.
# No real sysfs or package manager writes are made by these tests.
import tempfile
for name in ["leo-cpu-governor.sh","leo-cpu-governor-menu.sh","leo-app-install.sh","leo-app-store.sh"]:
    subprocess.run(["sh","-n",str(root/"overlay/rootfs/usr/bin"/name)],check=True)
subprocess.run(["sh","-n",str(root/"overlay/rootfs/etc/local.d/11-leo-cpu-governor.start")],check=True)
assert "leo-cpu-governor-menu.sh" in menu and "leo-app-store.sh" in menu
with tempfile.TemporaryDirectory() as td:
    t=Path(td)
    cpu=t/"cpufreq"
    cfg=t/"etc/bananarchy"
    cfg.mkdir(parents=True)
    for name,governors in [("policy0","schedutil performance powersave\n"),("policy4","schedutil performance\n")]:
        pol=cpu/name
        pol.mkdir(parents=True)
        (pol/"scaling_available_governors").write_text(governors)
        (pol/"scaling_governor").write_text("schedutil\n")
    source=(root/"overlay/rootfs/usr/bin/leo-cpu-governor.sh").read_text()
    script=t/"ctl.sh"
    script.write_text(source.replace("/etc/bananarchy",str(cfg)).replace("/sys/devices/system/cpu/cpufreq",str(cpu)).replace("$(id -u)","0"))
    def ctl(*args,check=True):
        return subprocess.run(["sh",str(script),*args],capture_output=True,text=True,check=check)
    assert set(ctl("list").stdout.split()) == {"auto","schedutil","performance"}
    assert ctl("set","powersave",check=False).returncode != 0
    assert not (cfg/"cpu-governor").exists()
    ctl("set","performance")
    assert ctl("get").stdout.strip()=="performance"
    assert all((p/"scaling_governor").read_text().strip()=="performance" for p in cpu.glob("policy*"))
    ctl("set","auto")
    assert ctl("get").stdout.strip()=="auto"
    assert all((p/"scaling_governor").read_text().strip()=="schedutil" for p in cpu.glob("policy*"))
print("[ok] LEO governor fixture and store wiring")

# Dedicated hardware positions and marquee wiring. Actual keypad requires LEO.
dts=(root/"devices/nokia-sparkler/qcom-msm8909-nokia-leo.dts").read_text()
for key in ["0x1000043", "0x3010044", "0x1050057", "0x303001c"]:
    assert key in dts, key
for token in ["KEY_F9", "KEY_F10", "KEY_F11", "KEY_POWER", "leo_menu_deadline = now + 2000",
              "leo_power_deadline = now + 2000", "leo_idle_close_at = dwm_now_ms() + 120000",
              "leo_lock_screen()", "leo_hide_native_app()"]:
    assert token in wm, token
assert "marquee_offset" in menu and "drw_text_scroll" in menu
assert "case XK_F10:" in menu
softbar=neoui.split("void neoDrawSoftbar(",1)[1].split("\nvoid neoDrawScrollbar(",1)[0]
assert "if (!leftLabel.empty())" in softbar
assert "!sameLabel(leftLabel, centerLabel)" in softbar
assert "!sameLabel(rightLabel, leftLabel)" in softbar
assert "__webarchy_cursor__" in web
assert 'br.mouseMode = !br.mouseMode' in web
assert "Mouse Cursor Emulation Mode controls" in web
assert '"Mouse Cursor (*#)"' in web
for name in ["sxmo_wifitoggle.sh","sxmo_sdcard.sh","sxmo_audio.sh"]:
    subprocess.run(["sh","-n",str(root/"overlay/rootfs/usr/bin"/name)],check=True)
wifi=(root/"overlay/rootfs/usr/bin/sxmo_wifitoggle.sh").read_text()
assert '"$RFKILL" unblock wlan' in wifi
assert '"$NMCLI" --wait 10 radio wifi on' in wifi
assert '"$NMCLI" --wait 10 radio wifi off' in wifi
print("[ok] LEO dedicated hardware controls, scrolling and radio wiring")

# The grid must follow the actual item order after a toggle refresh.
quick = menu.split('if (strcmp(menu_name, "quick") == 0) {', 1)[1].split('} else if (strcmp(menu_name, "sys")', 1)[0]
actions = ["@toggle:leo_wifi", "@toggle:bluetooth", "@plugin:gps", "@toggle:flashlight",
           "@toggle:airplane", "@menu:config", "@toggle:bright_up", "@toggle:bright_down",
           "@toggle:leo_vol_up", "@toggle:leo_vol_down", "@close"]
positions = [quick.index(action) for action in actions]
assert positions == sorted(positions)
assert 'leo_quick_order[] = {0, 1, 2, 3, 4, 5, 7, 6, 9, 8, 10}' in menu
assert 'leo_quick_icon(i,' in menu
print("[ok] LEO tile order, native X11 icons and +/- action order")

# The dedicated hardware key must route to editing before hiding the app.
back_handler = wm.split("leo_back(void)\n{", 1)[1].split("\n}", 1)[0]
assert back_handler.index("leo_backspace_if_editing()") < back_handler.index("leo_hide_native_app()")
assert 'leo_send_key(w, XK_BackSpace, 0)' in wm
assert "leo_back_deadline = now + 2000" in wm
assert "leo_clear_text_if_editing(leo_back_window)" in wm
assert "leo_send_key(w, XK_a, ControlMask)" in wm
assert "(ctx->lastEventState & ControlMask) && (ks == XK_a || ks == XK_A)" in neoui
assert 'ksym == XK_F10 && !leo_quick_panel() && (use_text_input || text[0])' in menu
print("[ok] LEO editing takes priority over backgrounding")
