#!/bin/bash
# Translate the engine (tools/lift_engine_ents.txt + tools/lift_engine_extra.txt),
# build the boot test and the snapshot replays against it, run them, and add
# each indirect call target they meet, until none is left.
cd /home/claude/slrr-vm
HOOKS=54f560=malloc,54f5b0=free,5d6750=ftol,5d707d=atexit,5d7408=rand,5d7440=cipow,5d7b12=malloc,5d6bb2=free,5d6c9b=realloc,5d7260=asin,5d7330=acos,5d98e8=longjmp,5d9964=setjmp3
CXX="g++ -O2 -DX86_TRACE_PC -std=c++17"
HOST="src/x86host.cpp src/x86files.cpp src/x86threads.cpp src/x86win.cpp src/x86com.cpp -lpthread"
add() { case "$1" in 00[0-3]*) echo "bad target $1 ($2)"; exit 2;; esac; echo "iter $it: $2 adds $1"; echo -n ",$1" >> tools/lift_engine_extra.txt; }
for it in $(seq 1 ${ITERS:-40}); do
  ENT="$(cat tools/lift_engine_ents.txt)$(cat tools/lift_engine_extra.txt)"
  python3 -P tools/lift.py src/gen/engine.cpp --split 64 --rt ../x86rt.h --host ../x86host.h --entry "$ENT" --hook $HOOKS --native "$(grep -v '^#' tools/natives.txt | paste -sd, -)" --trace "${TRACE:-}" --nop "$(grep -v '^#' tools/lift_nops.txt | awk 'NF{print $1}' | paste -sd, -)" > /tmp/claude-0/lifteng.log 2>&1 || { cat /tmp/claude-0/lifteng.log; exit 1; }
  mkdir -p /tmp/claude-0/engobj
  ls src/gen/engine_*.cpp | xargs -P 2 -I{} sh -c 'o=/tmp/claude-0/engobj/$(basename {} .cpp).o; [ "$o" -nt {} ] || '"$CXX"' -c -o "$o" {}' || exit 1
  $CXX -Isrc -o /tmp/claude-0/x86boot tests/x86boot.cpp /tmp/claude-0/engobj/engine_*.o $HOST || exit 1
  $CXX -Isrc -o /tmp/claude-0/x86replay2 tests/x86replay.cpp /tmp/claude-0/engobj/engine_*.o $HOST || exit 1
  out=$(cd /tmp && X86_ICALL_FATAL=1 /tmp/claude-0/x86boot 2>&1)
  if [ -z "$(echo "$out" | grep -o 'ICALL [0-9a-f]*')" ] && [ -n "$GAME" ]; then out=$(cd /tmp && X86_ICALL_FATAL=1 timeout 200 /tmp/claude-0/x86boot /home/claude/slrr-work game ${GAME} 2>&1); echo "$out" | grep -E "frame|MessageBox|returned" | tail -3; fi
  t=$(echo "$out" | grep -o "ICALL [0-9a-f]*" | awk '{print $2}')
  if [ -n "$t" ]; then add $t boot; continue; fi
  echo "$out" | grep -E "IMPORT|SEGV|TIMEOUT|fatal" && { echo "$out" | tail -20; exit 5; }
  echo "boot: $(echo "$out" | tail -1)"
  added=""
  while read -r dir fn esp ecx ebx esi edi ebp rep; do
    [ -z "$dir" ] && continue; case "$dir" in \#*) continue;; esac
    [ -d "$dir/before" ] || continue
    out=$(cd /tmp && X86_ICALL_FATAL=1 REPLAY_REPEAT=$rep /tmp/claude-0/x86replay2 $dir/before $dir/after $fn $esp $ecx $ebx $esi $edi $ebp 2>&1)
    t=$(echo "$out" | grep -o "ICALL [0-9a-f]*" | awk '{print $2}')
    if [ -n "$t" ]; then add $t $dir; added=1; break; fi
    echo "$out" | grep -E "IMPORT|SEGV|fatal" && exit 5
    echo "$dir: $(echo "$out" | grep returned)"
  done < tools/replay_cases.txt
  [ -z "$added" ] && { echo "done after $it"; break; }
done
