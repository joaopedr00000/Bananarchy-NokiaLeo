#!/bin/sh
export SXMO_WM=dwm
export SXMO_MENU=dmenu
export SXMO_TERMINAL=st
export SXMO_ROTATION=normal

# Native 1:1 240x320 QVGA resolution
export GSK_RENDERER=cairo
export NO_AT_BRIDGE=1
export GTK_A11Y=none
export GTK_USE_PORTAL=0

# Physical button mappings
export SXMO_POWER_BUTTON="0:0:pm8916_pon"
export SXMO_VOLUME_UP_BUTTON="0:103:KEY_UP"
export SXMO_VOLUME_DOWN_BUTTON="0:108:KEY_DOWN"
export SXMO_MENU_LEFT_BUTTON="0:139:KEY_MENU"
export SXMO_MENU_RIGHT_BUTTON="0:158:KEY_BACK"
export SXMO_ENTER_BUTTON="0:352:KEY_OK"

# Physical keypad and no touchscreen or RGB status LED
export SXMO_NO_VIRTUAL_KEYBOARD=1
export SXMO_DISABLE_LEDS=1
export KEYBOARD_ARGS="-H 1 -L 1"
export DMENU_WRAP_AROUND=1
export SXMO_DMENU_PORTRAIT_LINES=10
export SXMO_DMENU_LANDSCAPE_LINES=8
