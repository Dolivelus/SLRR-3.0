#!/bin/bash
# The original game under Wine on Xvfb :95, kept running for live inspection
# (tools/procmem.py reads its memory). Stops after $1 seconds.
mkdir -p /run/user/0 && chmod 700 /run/user/0   # without it this Wine build crashes at startup
SECS="${1:-3600}"
export WINEPREFIX=/home/claude/wine/slrr WINEARCH=win32 WINEDEBUG=-all LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
cd /home/claude/slrr-work || exit 1
Xvfb :95 -screen 0 1024x768x24 >/dev/null 2>&1 &
XP=$!
sleep 2
DISPLAY=:95 wine Slrr_GI.exe > /tmp/claude-0/oracle_wine.log 2>&1 &
WP=$!
echo "xvfb $XP wine $WP"
sleep "$SECS"
kill $WP 2>/dev/null; sleep 1; pkill -x Slrr_GI.exe; wineserver -k 2>/dev/null; kill $XP 2>/dev/null
