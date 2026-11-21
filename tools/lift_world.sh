#!/bin/bash
# Translate the physics world step and everything it reaches, then replay
# it on a snapshot of the running original (tools/snap_worldstep.gdb) and add
# every indirect call target the replay meets, until there are none left.
# relift until the replay hits no unknown indirect call
cd /home/claude/slrr-vm
EXTRA=$(cat tools/lift_world_extra.txt 2>/dev/null)
for it in $(seq 1 30); do
  python3 -P tools/lift.py tests/gen_world.cpp --entry 4a5190,$(cat tools/lift_world_vt.txt)$EXTRA --hook 54f560=malloc,54f5b0=free,5d6750=ftol,5d707d=atexit,5d7408=rand,552310=prof,552330=proftime,5d7440=cipow,5d7b12=malloc,5d6bb2=free,5d6c9b=realloc,5d7260=asin,5d7330=acos --stop 412b10 > /tmp/claude-0/lift.log 2>&1 || { cat /tmp/claude-0/lift.log; exit 1; }
  sed -i 's#"../x86rt.h"#"../src/x86rt.h"#; s#"../x86host.h"#"../src/x86host.h"#' tests/gen_world.cpp
  g++ -O2 -std=c++17 -c -o /tmp/claude-0/gen_world_o2.o tests/gen_world.cpp || exit 1
  g++ -O1 -std=c++17 -O2 -o /tmp/claude-0/x86replay2 tests/x86replay.cpp /tmp/claude-0/gen_world_o2.o src/x86host.cpp || exit 1
  out=$(cd /tmp && X86_ICALL_FATAL=1 REPLAY_REPEAT=${REPEAT:-500} /tmp/claude-0/x86replay2 ${SNAP:-/tmp/claude-0/pair2}/before ${SNAP:-/tmp/claude-0/pair2}/after 4a5190 17cfd98 6409c4 636338 0 0 17cfdbc 2>&1)
  t=$(echo "$out" | grep -o "ICALL [0-9a-f]*" | awk "{print \$2}"); echo "$out" | grep ICALL
  echo "$out" | grep IMPORT && exit 5
  case "$t" in 00[0-3]*) echo "bad target $t"; exit 2;; esac
  if [ -z "$t" ]; then echo "$out" | tail -5; echo "done after $it"; break; fi
  echo "iter $it: add $t"; EXTRA="$EXTRA,$t"; echo -n ",$t" >> tools/lift_world_extra.txt
done
