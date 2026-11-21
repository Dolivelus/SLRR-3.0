#!/bin/bash
# Snapshot the running original around one call of FN: before and after.
#   snappair.sh FN OUTDIR    -> OUTDIR/before, OUTDIR/after, OUTDIR/regs.txt
FN=${1:-0x4a5190}; OUT=${2:-/tmp/claude-0/pair}
rm -rf "$OUT"; mkdir -p "$OUT"
P=$(pgrep -x Slrr_GI.exe) || exit 1
cat > "$OUT/g.gdb" <<G
set pagination off
handle SIGSTOP nostop noprint pass
break *$FN
continue
printf "REGS esp=%x ecx=%x ebx=%x esi=%x edi=%x ebp=%x eax=%x edx=%x\n", \$esp, \$ecx, \$ebx, \$esi, \$edi, \$ebp, \$eax, \$edx
printf "ARGS %x %x %x %x\n", *(unsigned*)(\$esp+4), *(unsigned*)(\$esp+8), *(unsigned*)(\$esp+12), *(unsigned*)(\$esp+16)
shell cd /home/claude/slrr-vm/tools && python3 -P procmem.py snap $OUT/before
delete
tbreak *(*(unsigned*)\$esp)
continue
printf "AFTER eax=%x esp=%x\n", \$eax, \$esp
shell cd /home/claude/slrr-vm/tools && python3 -P procmem.py snap $OUT/after
detach
G
timeout 900 gdb -p $P -batch -x "$OUT/g.gdb" > "$OUT/gdb.out" 2>&1
grep -E "REGS|ARGS|AFTER" "$OUT/gdb.out" | tee "$OUT/regs.txt"
