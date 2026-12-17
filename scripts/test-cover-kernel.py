#!/usr/bin/env python3
"""Host test for the kernel-owned 2720 Flip cover panel path.

The daemon runs in simulation mode against a fake /dev/fb0, fake DPMS/backlight
and the panel-mipi-dbi-spi debugfs command hook. It verifies the stock vendor
init, active-high shared backlight, active-black internal GRAM isolation,
shared-backlight marker, 240x240 frame, periodic repaint against Xorg,
blanking, handover on open and the initial DPMS-off gate.
"""
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import time

BASE = pathlib.Path(__file__).resolve().parent.parent
SRC = BASE / "src/bananarchy-daemons/bananarchy-cover-idle.c"
CONF = BASE / "overlay/rootfs/etc/bananarchy/cover-display.conf"
HELPER = BASE / "overlay/rootfs/usr/bin/bananarchy-cover-dpms.sh"
FIRMWARE = BASE / "devices/nokia-beatles/nokia,beatles-gc9305-ext-panel.bin"


class Daemon:
  def __init__(self, root, exe, log, fb, bl, bl_power, cmd, marker, config):
    self.log = log
    self.fb = fb
    self.bl = bl
    self.bl_power = bl_power
    self.cmd = cmd
    self.marker = marker
    self.sock = root / "cover.sock"
    self.client_path = root / "client.sock"
    env = dict(os.environ)
    env.update({
      "BANANARCHY_COVER_LOCK": str(root / "daemon.lock"),
      "BANANARCHY_COVER_MAIN_BLANK_CFG": str(root / "idle_blank"),
      "BANANARCHY_COVER_SPI_SIM": str(log),
      "BANANARCHY_COVER_MAIN_FB": str(fb),
      "BANANARCHY_COVER_DPMS_HELPER": "/bin/true",
      "BANANARCHY_COVER_KERNEL_POWER_SYNC": "/bin/true",
      "BANANARCHY_COVER_DPMS_PATH": str(root / "dpms"),
      "BANANARCHY_COVER_KERNEL_CMD": str(cmd),
      "BANANARCHY_COVER_KERNEL_BL": str(bl),
      "BANANARCHY_COVER_KERNEL_BL_POWER": str(bl_power),
      "BANANARCHY_COVER_KERNEL_MARKER": str(marker),
      "BANANARCHY_COVER_KERNEL_BL_INVERT": "0",
    })
    (root / "dpms").write_text("Off\n")
    self.proc = subprocess.Popen([str(exe), "--config", str(config)],
                                 env=env, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL)
    self.client = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    self.client.bind(str(self.client_path))
    self.client.settimeout(3)
    end = time.time() + 3
    while time.time() < end and not self.sock.exists():
      time.sleep(0.05)

  def send(self, command):
    self.client.sendto(command.encode(), str(self.sock))
    try:
      return self.client.recv(512).decode().strip()
    except socket.timeout:
      return ""

  def events(self):
    return self.log.read_text(encoding="utf-8", errors="replace").splitlines() \
      if self.log.is_file() else []

  def wait(self, text, timeout=3.0):
    end = time.time() + timeout
    while time.time() < end:
      if any(text in line for line in self.events()):
        return True
      time.sleep(0.05)
    return False

  def count(self, prefix):
    return sum(1 for line in self.events() if line.startswith(prefix))

  def close(self):
    try:
      self.send("QUIT")
    except OSError:
      pass
    self.client.close()
    try:
      self.proc.wait(timeout=3)
    except subprocess.TimeoutExpired:
      self.proc.kill()
      self.proc.wait()


def fail(message):
  sys.stderr.write("FAIL: %s\n" % message)
  return 1


def main():
  for path in (SRC, CONF, HELPER, FIRMWARE):
    if not path.is_file():
      return fail("missing %s" % path.relative_to(BASE))
  conf = CONF.read_text(encoding="utf-8")
  for token in ("backend = kernel", "main_fb_device = /dev/fb0",
                "kernel_dpms_helper = /usr/bin/bananarchy-cover-dpms.sh",
                "kernel_power_sync_helper = /usr/bin/bananarchy-display-power-sync",
                "kernel_command_path = /sys/kernel/debug/dri/0/command",
                "kernel_backlight_path = /sys/class/backlight/backlight/brightness",
                "kernel_backlight_power_path = /sys/class/backlight/backlight/bl_power",
                "kernel_backlight_marker = /run/bananarchy/cover-backlight",
                "kernel_backlight_level = 14",
                "kernel_backlight_invert = 0",
                "kernel_internal_sleep = 0",
                "gpiochip_device = auto"):
    if token not in conf:
      return fail("shipping config lost %s" % token)
  helper = HELPER.read_text(encoding="utf-8")
  if "dpms force off" not in helper or "dpms force on" not in helper:
    return fail("the DPMS helper no longer performs an off/on cycle")
  source = SRC.read_text(encoding="utf-8")
  for token in ("cover_kernel_draw", "cover_kernel_frame",
                "cover_kernel_command", "cover_kernel_replay_firmware",
                "cover_kernel_reset", "cover_kernel_backlight",
                "cover_kernel_open_backlight", "cover_kernel_marker",
                "cover_kernel_power_sync", "cover_kernel_restore_internal",
                "cover_bus_release",
                "cover_main_panel_is_off", "KERNEL_REDRAW_MS 1000",
                "kernel_bl_invert", "reinit",
                "BA_GPIO_GET_CHIPINFO", "hw_ensure_gpiochip"):
    if token not in source:
      return fail("cover daemon lost the kernel backend: %s" % token)
  firmware = FIRMWARE.read_bytes()
  if not firmware.startswith(b"MIPI DBI") or b"\xfe\x00\xef\x00" not in firmware:
    return fail("the stock external panel init stream is missing")
  print("[ok] kernel backend, vendor init and config wiring are present")
  with tempfile.TemporaryDirectory(prefix="bananarchy-cover-kernel-") as tmp:
    root = pathlib.Path(tmp)
    exe = root / "cover-idle"
    build = subprocess.run(
      ["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
       "-I" + str(SRC.parent), str(SRC), "-o", str(exe)],
      capture_output=True, text=True)
    if build.returncode:
      sys.stderr.write(build.stderr)
      return 1
    print("[ok] host build of the compiled cover daemon")
    fb = root / "fb0"
    fb.write_bytes(b"\x00" * (240 * 320 * 4))
    bl = root / "brightness"
    bl.write_text("0\n")
    bl_power = root / "bl_power"
    bl_power.write_text("4\n")
    cmd = root / "command"
    cmd.write_text("")
    marker = root / "marker"
    log = root / "spi.log"
    (root / "idle_blank").write_text("300\n")
    config = root / "cover.conf"
    config.write_text(
      "socket_path = %s\nfb_device = %s\nbacklight_path = %s\n"
      "blank_timeout = 0\nbackend = kernel\nmain_fb_device = %s\n"
      "panel_firmware = %s\nkernel_dpms_helper = /bin/true\n"
      "kernel_backlight_path = %s\nkernel_backlight_power_path = %s\n"
      "kernel_backlight_marker = %s\nkernel_backlight_level = 14\n"
      "kernel_backlight_invert = 0\nkernel_internal_sleep = 0\n"
      "mux_closed_level = 1\n"
      "mux_open_level = 0\nreset_assert_level = 0\nreset_idle_level = 1\n" %
      (root / "cover.sock", root / "no-fb1", root / "legacy-backlight",
       fb, FIRMWARE, bl, bl_power, marker))
    daemon = Daemon(root, exe, log, fb, bl, bl_power, cmd, marker, config)
    try:
      time.sleep(0.3)
      startup = daemon.events()
      allowed = ("claim", "gpio 0", "kernel restore internal",
                 "kernel power sync", "dpms reinit", "dpms on")
      if any(not line.startswith(allowed) for line in startup):
        return fail("an open flip claimed the cover bus or drew a frame: %s" %
                    startup[:8])
      if not daemon.wait("kernel restore internal"):
        return fail("startup did not restore the internal mux")
      if bl.read_text().strip() != "14" or bl_power.read_text().strip() != "0":
        return fail("startup did not restore the internal backlight")
      print("[ok] open flip: internal mux and backlight restored, no cover frame")

      daemon.send("LID CLOSED")
      if not daemon.wait("kernel marker absent") or not daemon.wait("dpms off"):
        return fail("closing the flip did not power down the displays")
      if any(e == "gpio 1 1" for e in daemon.events()):
        return fail("closing the flip selected the cover without a button press")
      if marker.exists() or bl.read_text().strip() != "0" \
         or bl_power.read_text().strip() != "4":
        return fail("closing the flip did not hold both backlights dark")
      print("[ok] closed flip: mux parked low, both panels dark")

      # Opening after a dark close (cover never woken) must skip full reinit & power-sync force
      tail = len(daemon.events())
      daemon.send("LID OPEN")
      time.sleep(0.2)
      dark_open_events = daemon.events()[tail:]
      if any(e in ("dpms reinit", "kernel restore internal", "gpio 1 1")
             for e in dark_open_events):
        return fail("dark LID OPEN unnecessarily triggered dpms reinit / mux restore: %r" %
                    dark_open_events)
      daemon.send("LID CLOSED")
      if not daemon.wait("kernel marker absent"):
        return fail("second dark close did not mark dark")
      print("[ok] dark LID CLOSE -> OPEN skips slow reinit cleanly")

      tail = len(daemon.events())
      daemon.send("BUTTON")
      expected = ("kernel marker 0", "dpms on", "kernel clear fb",
                  "gpio 1 1", "kernel reset", "kernel cmd fe",
                  "kernel cmd 29", "kernel frame lit=1",
                  "kernel marker 1", "kernel backlight 14 power=0")
      for text in expected:
        if not daemon.wait(text):
          return fail("BUTTON did not produce %s" % text)
      wake_events = daemon.events()[tail:]
      if "dpms reinit" in wake_events:
        return fail("BUTTON ran dpms reinit and reset internal gpio25")
      clear_idx = next(i for i, e in enumerate(wake_events)
                       if e == "kernel clear fb")
      mux_idx = next(i for i, e in enumerate(wake_events) if e == "gpio 1 1")
      if clear_idx > mux_idx:
        return fail("internal fb clear did not precede cover mux switch")
      if any(e == "kernel cmd 28" for e in wake_events[:mux_idx]):
        return fail("BUTTON put the normally-white internal panel to sleep before cover mux switch")
      if not marker.exists() or marker.read_text().strip() != "1" \
         or bl.read_text().strip() != "14" \
         or bl_power.read_text().strip() != "0":
        return fail("the active-high cover backlight was not enabled")
      if "kernel" not in daemon.send("STATUS"):
        return fail("STATUS does not report the kernel backend")
      print("[ok] BUTTON: internal panel active-black, vendor init and cover UI")

      frames = daemon.count("kernel frame lit=1")
      time.sleep(1.2)
      if daemon.count("kernel frame lit=1") <= frames:
        return fail("the kernel cover UI is not repainted against Xorg")
      print("[ok] kernel UI is repainted every second")

      tail = len(daemon.events())
      daemon.send("BLANK")
      time.sleep(0.15)
      blank_events = daemon.events()[tail:]
      for text in ("kernel cmd 28", "kernel cmd 10", "gpio 0 1",
                   "kernel marker absent", "kernel backlight 0 power=4",
                   "dpms off"):
        if not any(text in e for e in blank_events):
          return fail("blanking did not produce %s: %r" % (text, blank_events))
      if marker.exists() or bl.read_text().strip() != "0" \
         or bl_power.read_text().strip() != "4":
        return fail("blanking did not power down the backlight: marker=%r bl=%r blp=%r" %
                    (marker.exists(), bl.read_text(), bl_power.read_text()))
      print("[ok] BLANK: display-off, mux parked low and backlight powered down")

      daemon.send("LID OPEN")
      if not daemon.wait("release") or not daemon.wait("kernel restore internal"):
        return fail("opening the flip did not restore the internal panel")
      if not any(e == "gpio 0 1" for e in daemon.events()):
        return fail("the mux was not restored to the internal panel")
      if marker.exists():
        return fail("opening the flip left the cover backlight marker")
      if bl.read_text().strip() != "14" or bl_power.read_text().strip() != "0":
        return fail("opening the flip did not restore normal backlight")
      print("[ok] LID OPEN: internal panel backlight and mux restored")

      # A live main panel must still block the initial shared-bus takeover.
      (root / "dpms").write_text("On\n")
      tail = len(daemon.events())
      daemon.send("LID CLOSED")
      time.sleep(0.2)
      if "pending" not in daemon.send("STATUS"):
        return fail("a live main panel did not block the kernel backend")
      if any(e.startswith("kernel frame") or e == "dpms reinit"
             for e in daemon.events()[tail:]):
        return fail("the kernel backend drew while the main panel was live")
      (root / "dpms").write_text("Off\n")
      daemon.send("BUTTON")
      if not daemon.wait("kernel frame lit=1"):
        return fail("BUTTON did not recover after DPMS went off")
      print("[ok] DPMS-Off gate blocks the initial bus takeover")
    finally:
      daemon.close()
  print("kernel-owned cover panel: all checks passed")
  return 0


if __name__ == "__main__":
  sys.exit(main())
