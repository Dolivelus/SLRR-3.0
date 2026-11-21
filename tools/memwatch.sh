#!/bin/bash
# Log SLRR's RSS over time. memwatch.sh <seconds> <display> <outfile>
set -u
SECS="${1:-600}"; DISP="${2:-:94}"; OUT="${3:-/tmp/memwatch.csv}"
export WINEPREFIX=/home/claude/wine/slrr WINEARCH=win32 WINEDEBUG=-all
export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
cd /home/claude/slrr-work || exit 1
Xvfb "$DISP" -screen 0 1024x768x24 >/dev/null 2>&1 & XVFB=$!
sleep 3
DISPLAY="$DISP" wine Slrr_GI.exe >/dev/null 2>&1 & WPID=$!
echo "t_sec,rss_kb" > "$OUT"
t=0
while [ "$t" -lt "$SECS" ]; do
    sleep 15; t=$((t+15))
    rss=$(ps -o rss= -C Slrr_GI.exe 2>/dev/null | tr -d ' ' | head -1)
    [ -z "$rss" ] && break
    echo "$t,$rss" >> "$OUT"
done
kill "$WPID" 2>/dev/null; sleep 1
pkill -x Slrr_GI.exe 2>/dev/null; pkill -x wineserver 2>/dev/null
kill "$XVFB" 2>/dev/null
