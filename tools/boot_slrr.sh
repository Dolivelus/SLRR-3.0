#!/bin/bash
# SLRR headless boot harness.
mkdir -p /run/user/0 && chmod 700 /run/user/0
#   boot_slrr.sh [seconds] [display] [outdir]
# Starts Xvfb, launches the game under Wine with software GL, samples
# screenshots and process state, then tears down by PID.
set -u

SECS="${1:-90}"
DISP="${2:-:91}"
OUT="${3:-/tmp/slrr-boot}"
GAME_DIR="${GAME_DIR:-/home/claude/slrr-work}"
EXE="${EXE:-Slrr_GI.exe}"

export WINEPREFIX="${WINEPREFIX:-/home/claude/wine/slrr}"
export WINEARCH=win32
export WINEDEBUG="${WINEDEBUG:--all}"
export LIBGL_ALWAYS_SOFTWARE=1
export GALLIUM_DRIVER=llvmpipe

mkdir -p "$OUT"
rm -f "$OUT"/shot_*.png "$OUT"/wine.log
cd "$GAME_DIR" || exit 1
rm -f diag.log error.log

cleanup() {
    [ -n "${WINE_PID:-}" ] && kill "$WINE_PID" 2>/dev/null
    sleep 1
    # exact-name match only: never -f, which would match this script
    pkill -x "$EXE" 2>/dev/null
    pkill -x wineserver 2>/dev/null
    sleep 1
    [ -n "${XVFB_PID:-}" ] && kill "$XVFB_PID" 2>/dev/null
    return 0
}
trap cleanup EXIT

Xvfb "$DISP" -screen 0 1024x768x24 >/dev/null 2>&1 &
XVFB_PID=$!
sleep 3

DISPLAY="$DISP" wine "$EXE" > "$OUT/wine.log" 2>&1 &
WINE_PID=$!

elapsed=0
step=15
while [ "$elapsed" -lt "$SECS" ]; do
    sleep "$step"
    elapsed=$((elapsed + step))
    n=$(pgrep -c -x "$EXE" 2>/dev/null); n=${n:-0}
    cpu=$(ps -o %cpu= -C "$EXE" 2>/dev/null | tr -d ' ' | head -1)
    rss=$(ps -o rss= -C "$EXE" 2>/dev/null | tr -d ' ' | head -1)
    printf 't=%3ds  procs=%s  cpu=%-6s  rss=%sKB\n' \
        "$elapsed" "${n:-0}" "${cpu:-0}" "${rss:-0}"
    DISPLAY="$DISP" import -window root "$OUT/shot_${elapsed}.png" 2>/dev/null
    [ "${n:-0}" = "0" ] && echo "  process gone at t=${elapsed}s" && break
done

echo
echo "=== diag.log ==="
cat diag.log 2>/dev/null || echo "(none)"
echo "=== error.log ==="
cat error.log 2>/dev/null || echo "(none)"
echo "=== wine stderr (filtered) ==="
grep -vE '^$' "$OUT/wine.log" 2>/dev/null | grep -viE 'fixme:(font|imm|win32u)' | head -20
echo "=== screenshots ==="
ls -la "$OUT"/shot_*.png 2>/dev/null | awk '{print $5, $9}'
