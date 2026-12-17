#!/bin/sh
# Collect everything needed to diagnose an unresponsive 2720 Flip keypad.
# Writes a compact report to stdout (redirect it to a file to keep it).
set -u
echo "=== bananarchy keypad diagnostics $(date) ==="
echo
echo "--- kernel ---"
uname -a
echo
echo "--- input devices ---"
cat /proc/bus/input/devices 2>/dev/null || echo "(no /proc/bus/input/devices)"
echo
echo "--- input event nodes ---"
ls -l /dev/input/event* 2>/dev/null || echo "(no event nodes)"
echo
echo "--- udev tags ---"
for dev in /dev/input/event*; do
  [ -e "$dev" ] || continue
  name=$(udevadm info --query=property --name="$dev" 2>/dev/null | grep '^NAME=' | head -1)
  tags=$(udevadm info --query=property --name="$dev" 2>/dev/null | grep -E '^ID_INPUT(_KEY|_KEYBOARD|_SWITCH)?=' | tr '\n' ' ')
  echo "$dev ${name:-NAME=} $tags"
done
echo
echo "--- switch state (SW_LID / SW_KEYPAD_SLIDE) ---"
for dev in /dev/input/event*; do
  [ -e "$dev" ] || continue
  sw=$(udevadm info --query=property --name="$dev" 2>/dev/null | grep -c 'ID_INPUT_SWITCH=1')
  [ "$sw" = "0" ] && continue
  printf '%s: ' "$dev"
  evtest --query "$dev" EV_SW SW_LID 2>/dev/null || echo "(evtest unavailable)"
done
echo
echo "--- kernel messages ---"
dmesg 2>/dev/null | grep -iE 'keypad|matrix|gpio-keys|input:|libinput' | tail -40 || echo "(dmesg unavailable)"
echo
echo "--- X input devices ---"
if command -v libinput >/dev/null 2>&1; then
  DISPLAY=${DISPLAY:-:0} libinput list-devices 2>&1 | head -60
else
  echo "(libinput CLI unavailable)"
fi
echo
echo "--- Xorg log ---"
grep -iE 'keypad|input|libinput|Ignoring|no devices' /var/log/Xorg.0.log 2>/dev/null | tail -40 || echo "(no Xorg log)"
echo
echo "--- raw event probe (5 s, press keys now) ---"
keypad_dev=""
for dev in /dev/input/event*; do
  [ -e "$dev" ] || continue
  name=$(udevadm info --query=property --name="$dev" 2>/dev/null | grep '^NAME=' | head -1)
  case "$name" in *keypad*) keypad_dev="$dev" ;; esac
done
if [ -n "$keypad_dev" ] && command -v evtest >/dev/null 2>&1; then
  timeout 5 evtest "$keypad_dev" 2>&1 | head -30
else
  echo "keypad device: ${keypad_dev:-not found}; evtest: $(command -v evtest || echo missing)"
fi
echo
echo "--- volume keys ---"
echo "XKB: $(DISPLAY=${DISPLAY:-:0} xkbcomp :0 - 2>/dev/null | grep -c XF86AudioRaiseVolume) XF86AudioRaiseVolume bindings"
for dev in /dev/input/event*; do
  [ -e "$dev" ] || continue
  name=$(udevadm info --query=property --name="$dev" 2>/dev/null | grep '^NAME=' | head -1)
  case "$name" in *gpio-keys*|*resin*) echo "$dev $name (KEY_VOLUMEUP / KEY_VOLUMEDOWN)" ;; esac
done
echo "logical volume: $(sxmo_audio.sh vol get 2>/dev/null)"
if command -v wpctl >/dev/null 2>&1; then
  sink=$(wpctl status 2>/dev/null | sed -n '/Sinks:/,/Sources:/p' | sed -n 's/^[^0-9]*\([0-9][0-9]*\)\..*/\1/p' | head -n 1)
  [ -n "$sink" ] && echo "pipewire sink $sink: $(wpctl get-volume "$sink" 2>/dev/null)"
fi
echo "=== end ==="
