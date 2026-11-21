#!/bin/bash
# Translate everything the snapshot replays need, then run every replay case
# (tools/replay_cases.txt: DIR FN ESP ECX EBX ESI EDI EBP REPEAT) and add each
# indirect call target a replay meets, until none is left.
cd /home/claude/slrr-vm
HOOKS=54f560=malloc,54f5b0=free,5d6750=ftol,5d707d=atexit,5d7408=rand,552310=prof,552330=proftime,5d7440=cipow,5d7b12=malloc,5d6bb2=free,5d6c9b=realloc,5d7260=asin,5d7330=acos
for it in $(seq 1 40); do
  ENT="4a5190,$(cat tools/lift_world_vt.txt)$(cat tools/lift_world_extra.txt)"
  python3 -P tools/lift.py tests/gen/world.cpp --split 16 --rt ../../src/x86rt.h --host ../../src/x86host.h --entry "$ENT" --hook $HOOKS --stop 412b10 > /tmp/claude-0/lift.log 2>&1 || { cat /tmp/claude-0/lift.log; exit 1; }
  mkdir -p /tmp/claude-0/genobj
  ls tests/gen/world_*.cpp | xargs -P 2 -I{} sh -c 'o=/tmp/claude-0/genobj/$(basename {} .cpp).o; [ "$o" -nt {} ] || g++ -O2 -std=c++17 -c -o "$o" {}' || exit 1
  g++ -O2 -std=c++17 -o /tmp/claude-0/x86replay2 tests/x86replay.cpp /tmp/claude-0/genobj/world_*.o src/x86host.cpp src/x86files.cpp src/x86threads.cpp -lpthread || exit 1
  added=""
  while read -r dir fn esp ecx ebx esi edi ebp rep; do
    [ -z "$dir" ] && continue; case "$dir" in \#*) continue;; esac
    [ -d "$dir/before" ] || continue
    out=$(cd /tmp && X86_ICALL_FATAL=1 REPLAY_REPEAT=$rep /tmp/claude-0/x86replay2 $dir/before $dir/after $fn $esp $ecx $ebx $esi $edi $ebp 2>&1)
    t=$(echo "$out" | grep -o "ICALL [0-9a-f]*" | awk '{print $2}')
    echo "$out" | grep -E "IMPORT|SEGV|fatal" && exit 5
    if [ -n "$t" ]; then
      case "$t" in 00[0-3]*) echo "bad target $t in $dir"; exit 2;; esac
      echo "iter $it: $dir adds $t"; echo -n ",$t" >> tools/lift_world_extra.txt; added=1; break
    else
      echo "$dir: $(echo "$out" | grep returned)"
    fi
  done < tools/replay_cases.txt
  [ -z "$added" ] && { echo "done after $it"; break; }
done
