#!/bin/bash
# Click inside the window first, then try the keyboard - the click is what
# marks a window active for input in most setups, and it is already proven to
# reach this game.
set -u
DISP=:96; OUT=/home/claude/work/hd
export WINEPREFIX=/home/claude/wine/slrr WINEARCH=win32 WINEDEBUG=-all
export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
cd /home/claude/slrr-work || exit 1
rm -f "$OUT"/cf_*.png
Xvfb $DISP -screen 0 1024x768x24 >/dev/null 2>&1 & XV=$!
sleep 3
DISPLAY=$DISP openbox >/dev/null 2>&1 & OB=$!
sleep 2
DISPLAY=$DISP wine Slrr_GI.exe >/dev/null 2>&1 & WP=$!
sleep 105

say() { echo "[$(date +%H:%M:%S)] $*"; }
WIN=$(DISPLAY=$DISP xdotool search --name 'SLRR' 2>/dev/null | head -1)
say "game window=$WIN  focus before=$(DISPLAY=$DISP xdotool getwindowfocus 2>/dev/null)"
DISPLAY=$DISP import -window root "$OUT/cf_0_menu.png" 2>/dev/null

# A HELD press on an empty part of the menu screen - the form this game
# responds to, on a spot with no button so nothing is navigated away from.
DISPLAY=$DISP xdotool mousemove 700 500; sleep 0.3
DISPLAY=$DISP xdotool mousedown 1; sleep 0.25
DISPLAY=$DISP xdotool mouseup 1; sleep 1.5
say "focus after held click=$(DISPLAY=$DISP xdotool getwindowfocus 2>/dev/null)"
DISPLAY=$DISP import -window root "$OUT/cf_1_clicked.png" 2>/dev/null

# now the keyboard, three ways
for i in 1 2 3; do
  DISPLAY=$DISP xdotool keydown Down; sleep 0.2; DISPLAY=$DISP xdotool keyup Down; sleep 0.6
done
DISPLAY=$DISP import -window root "$OUT/cf_2_down_global.png" 2>/dev/null
for i in 1 2 3; do DISPLAY=$DISP xdotool key --window "$WIN" --clearmodifiers Down; sleep 0.6; done
DISPLAY=$DISP import -window root "$OUT/cf_3_down_window.png" 2>/dev/null
DISPLAY=$DISP xdotool key --clearmodifiers F12; sleep 1.5
DISPLAY=$DISP xdotool key --clearmodifiers Return; sleep 2
DISPLAY=$DISP import -window root "$OUT/cf_4_after_enter.png" 2>/dev/null
say "done"

kill $WP 2>/dev/null; sleep 1; pkill -x Slrr_GI.exe 2>/dev/null
pkill -x wineserver 2>/dev/null; kill $OB 2>/dev/null; sleep 1; kill $XV 2>/dev/null
echo "=== files created in the game dir in the last 3 min ==="
find . -maxdepth 2 -newermt '-3 minutes' -type f 2>/dev/null | grep -viE '\.log$' | head
