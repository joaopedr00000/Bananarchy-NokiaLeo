#!/bin/sh
# Reproducible source revision, including upstream licensing and modified sources.
set -eu
base=$(cd "$(dirname "$0")/.." && pwd)
umask 022
stage=$(mktemp -d)
out=$base/prebuilt/games/usr/share/freej2me
mkdir -p "$out"
rev=eb4ac87e9a0b212ba701691eb67ee4892b2b1173
git -C "$stage" init -q
git -C "$stage" fetch -q --depth=1 https://github.com/hex007/freej2me.git "$rev"
git -C "$stage" checkout -q --detach "$rev"
test "$(git -C "$stage" rev-parse HEAD)" = "$rev"
cd "$stage"
f=src/org/recompile/freej2me/FreeJ2ME.java
sed -i '
 s/main.setSize(350,450);/main.setUndecorated(true); main.setLocation(0,0); main.setSize(240,320);/
 s/main.setSize(lcdWidth.*);/main.setSize(240,320);/
 s/lcd.updateScale((int)nw, (int)nh);/lcd.updateScale((int)vw, (int)vh);/
 /public void keyPressed(KeyEvent e)/,+2s/int keycode = e.getKeyCode();/int keycode = e.getKeyCode(); if (keycode == KeyEvent.VK_F11) System.exit(0);/
 s/case KeyEvent.VK_Q:/case KeyEvent.VK_F1: case KeyEvent.VK_CONTEXT_MENU: case KeyEvent.VK_Q:/
 s/case KeyEvent.VK_W:/case KeyEvent.VK_F2: case KeyEvent.VK_BACK_SPACE: case KeyEvent.VK_W:/
 s/jarfile = args\[0\];/jarfile = new File(args[0]).toURI().toString();/
' "$f"
cp LICENSE "$out/"
printf 'FreeJ2ME %s - Nokia LEO screen and keyboard adaptations\n' "$rev" > "$out/NOTICE"
tar czf "$out/source.tar.gz" src resources META-INF LICENSE build.xml
mkdir classes
find src -name '*.java' > sources
javac -encoding UTF-8 -source 8 -target 8 -d classes @sources
cp -R resources/. classes/
jar cfe "$out/freej2me.jar" org.recompile.freej2me.FreeJ2ME -C classes .
