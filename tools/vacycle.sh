#!/bin/bash
# Repeatedly enter and leave the demo, logging address-space and cache use.
#   vacycle.sh <total_secs> <display> <outdir> <ncycles>
# Tests whether leaked VirtualAlloc regions exhaust the 4 GiB LAA ceiling.
set -u
SECS="${1:-900}"; DISP="${2:-:97}"; OUT="${3:-/home/claude/work/va}"; N="${4:-5}"
export WINEPREFIX=/home/claude/wine/slrr WINEARCH=win32 WINEDEBUG=-all
export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
mkdir -p "$OUT"; cd /home/claude/slrr-work || exit 1
rm -f diag.log error.log
cleanup(){ [ -n "${WPID:-}" ] && kill "$WPID" 2>/dev/null; sleep 1
           pkill -x Slrr_GI.exe 2>/dev/null; pkill -x wineserver 2>/dev/null
           sleep 1; [ -n "${XVFB:-}" ] && kill "$XVFB" 2>/dev/null; return 0; }
trap cleanup EXIT
Xvfb "$DISP" -screen 0 1024x768x24 >/dev/null 2>&1 & XVFB=$!
sleep 3
DISPLAY="$DISP" wine Slrr_GI.exe > "$OUT/wine.log" 2>&1 & WPID=$!

FIRST=115; PERIOD=175
echo "t_sec,cycle,rss_mb,vsz_mb,regions,tex_kib,vtx_kib" > "$OUT/va.csv"
t=0
while [ "$t" -lt "$SECS" ]; do
    sleep 5; t=$((t+5))
    GP=$(pgrep -x Slrr_GI.exe | head -1)
    if [ -z "$GP" ]; then echo "PROCESS GONE at t=${t}s" | tee -a "$OUT/va.csv"; break; fi
    # fire a DEMO press at the start of each cycle
    for c in $(seq 0 $((N-1))); do
        if [ "$t" -eq $((FIRST + c*PERIOD)) ]; then
            DISPLAY="$DISP" xdotool mousemove 460 221 2>/dev/null; sleep 0.5
            DISPLAY="$DISP" xdotool mousedown 1 2>/dev/null; sleep 0.25
            DISPLAY="$DISP" xdotool mouseup 1 2>/dev/null
            echo "# t=${t}s  DEMO press (cycle $((c+1)))" >> "$OUT/va.csv"
            echo "t=${t}s DEMO press cycle $((c+1))"
            DISPLAY="$DISP" import -window root "$OUT/c$((c+1))_press.png" 2>/dev/null
        fi
    done
    if [ $((t % 15)) -eq 0 ]; then
        read -r rss vsz regions tex vtx <<<"$(python3 -I - "$GP" <<'PY'
import os,struct,sys
pid=sys.argv[1]
rss=int(open('/proc/%s/statm'%pid).read().split()[1])*4//1024
vsz=0; n=0
for line in open('/proc/%s/maps'%pid):
    a,b=line.split()[0].split('-'); vsz+=int(b,16)-int(a,16); n+=1
fd=os.open('/proc/%s/mem'%pid,os.O_RDONLY)
def r(a):
    try: return struct.unpack('<I',os.pread(fd,4,a))[0]
    except OSError: return 0
print(rss, vsz//1048576, n, r(0x65C234)//1024, r(0x65BD44)//1024)
PY
)"
        cyc=0; for c in $(seq 0 $((N-1))); do [ "$t" -ge $((FIRST+c*PERIOD)) ] && cyc=$((c+1)); done
        echo "$t,$cyc,$rss,$vsz,$regions,$tex,$vtx" >> "$OUT/va.csv"
        printf 't=%4ds cyc=%d rss=%5s MiB vsz=%5s MiB regions=%5s tex=%6s vtx=%6s\n' \
               "$t" "$cyc" "$rss" "$vsz" "$regions" "$tex" "$vtx"
    fi
done
echo "=== diag.log tail ==="; tail -5 diag.log 2>/dev/null
echo "=== error.log ==="; cat error.log 2>/dev/null || echo "(none)"
echo "=== wine stderr (notable) ==="
grep -viE 'fixme:(font|imm|win32u|d3d)' "$OUT/wine.log" 2>/dev/null | grep -iE 'err:|alloc|memory|fail' | head -15
