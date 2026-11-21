#!/bin/bash
# SLRR harness with scripted input.
#   play_slrr.sh <total_seconds> <display> <outdir> [action_file]
#
# action_file lines (one per line, '#' comments ignored):
#   at <sec> click <x> <y>
#   at <sec> key <keyname>
#   at <sec> shot <label>
# Screenshots are also taken every SHOT_EVERY seconds.
set -u

SECS="${1:-240}"
DISP="${2:-:98}"
OUT="${3:-/home/claude/work/play}"
ACTIONS="${4:-}"
GAME_DIR="${GAME_DIR:-/home/claude/slrr-work}"
EXE="${EXE:-Slrr_GI.exe}"
SHOT_EVERY="${SHOT_EVERY:-20}"

export WINEPREFIX="${WINEPREFIX:-/home/claude/wine/slrr}"
export WINEARCH=win32
export WINEDEBUG="${WINEDEBUG:--all}"
export LIBGL_ALWAYS_SOFTWARE=1
export GALLIUM_DRIVER=llvmpipe

mkdir -p "$OUT"
rm -f "$OUT"/shot_*.png "$OUT"/wine.log "$OUT"/trace.txt
cd "$GAME_DIR" || exit 1
rm -f diag.log error.log

cleanup() {
    [ -n "${WINE_PID:-}" ] && kill "$WINE_PID" 2>/dev/null
    sleep 1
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

shot() {  # shot <label>
    DISPLAY="$DISP" import -window root "$OUT/shot_$1.png" 2>/dev/null
}

log() { echo "$*" | tee -a "$OUT/trace.txt"; }

t=0
while [ "$t" -lt "$SECS" ]; do
    sleep 1
    t=$((t + 1))

    if [ -n "$ACTIONS" ] && [ -f "$ACTIONS" ]; then
        while read -r kw sec verb a b; do
            [ "${kw:-}" = "at" ] || continue
            [ "$sec" = "$t" ] || continue
            case "$verb" in
              click)
                DISPLAY="$DISP" xdotool mousemove "$a" "$b" 2>/dev/null
                sleep 0.4
                DISPLAY="$DISP" xdotool click 1 2>/dev/null
                log "t=${t}s  click $a,$b"
                ;;
              press)
                DISPLAY="$DISP" xdotool mousemove "$a" "$b" 2>/dev/null
                sleep 0.5
                DISPLAY="$DISP" xdotool mousedown 1 2>/dev/null
                sleep 0.25
                DISPLAY="$DISP" xdotool mouseup 1 2>/dev/null
                log "t=${t}s  press $a,$b"
                ;;
              dblclick)
                DISPLAY="$DISP" xdotool mousemove "$a" "$b" 2>/dev/null
                sleep 0.4
                DISPLAY="$DISP" xdotool click --repeat 2 --delay 120 1 2>/dev/null
                log "t=${t}s  dblclick $a,$b"
                ;;
              key)
                DISPLAY="$DISP" xdotool key "$a" 2>/dev/null
                log "t=${t}s  key $a"
                ;;
              move)
                DISPLAY="$DISP" xdotool mousemove "$a" "$b" 2>/dev/null
                log "t=${t}s  move $a,$b"
                ;;
              shot)
                shot "$a"; log "t=${t}s  shot $a"
                ;;
            esac
        done < <(grep -v '^[[:space:]]*#' "$ACTIONS")
    fi

    if [ $((t % SHOT_EVERY)) -eq 0 ]; then
        n=$(pgrep -c -x "$EXE" 2>/dev/null); n=${n:-0}
        cpu=$(ps -o %cpu= -C "$EXE" 2>/dev/null | tr -d ' ' | head -1)
        rss=$(ps -o rss= -C "$EXE" 2>/dev/null | tr -d ' ' | head -1)
        log "$(printf 't=%4ds  procs=%s cpu=%-6s rss=%sKB' "$t" "${n:-0}" "${cpu:-0}" "${rss:-0}")"
        shot "$(printf '%04d' "$t")"
        [ "${n:-0}" = "0" ] && log "  process gone at t=${t}s" && break
    fi
done

echo
echo "=== diag.log ==="; cat diag.log 2>/dev/null || echo "(none)"
echo "=== error.log ==="; cat error.log 2>/dev/null || echo "(none)"
echo "=== wine stderr ==="
grep -vE '^$' "$OUT/wine.log" 2>/dev/null | grep -viE 'fixme:(font|imm|win32u)' | head -15
