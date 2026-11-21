#!/bin/bash
# Keyboard-only navigation to OPTIONS, using the decoded menu bindings.
# Two requirements, both learned the hard way:
#   1. click into the window once - that is what hands the keyboard to the game
#   2. HOLD each key ~200ms - the engine polls input per frame, so an
#      instantaneous synthetic press is usually missed (same reason the mouse
#      needs a held press)
set -u
DISP=:93; OUT=/home/claude/work/hd
export WINEPREFIX=/home/claude/wine/slrr WINEARCH=win32 WINEDEBUG=-all
export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
cd /home/claude/slrr-work || exit 1
rm -f "$OUT"/opt_*.png
Xvfb $DISP -screen 0 1024x768x24 >/dev/null 2>&1 & XV=$!
sleep 3
DISPLAY=$DISP openbox >/dev/null 2>&1 & OB=$!
sleep 2
DISPLAY=$DISP wine Slrr_GI.exe >/dev/null 2>&1 & WP=$!
sleep 105
HOLD() { DISPLAY=$DISP xdotool keydown "$1"; sleep 0.2
         DISPLAY=$DISP xdotool keyup "$1"; sleep 0.8; }
S() { DISPLAY=$DISP import -window root "$OUT/opt_$1.png" 2>/dev/null; }

DISPLAY=$DISP xdotool mousemove 700 560; sleep 0.3
DISPLAY=$DISP xdotool mousedown 1; sleep 0.25; DISPLAY=$DISP xdotool mouseup 1; sleep 1.5
HOLD Down;  S 1_down
HOLD Right; S 2_right
HOLD Down;  S 3
HOLD Down;  S 4
HOLD Down;  S 5_should_be_options
HOLD Return; sleep 3; S 6_after_select
sleep 3; S 7_settled
kill $WP 2>/dev/null; sleep 1; pkill -x Slrr_GI.exe 2>/dev/null
pkill -x wineserver 2>/dev/null; kill $OB 2>/dev/null; sleep 1; kill $XV 2>/dev/null
