#!/bin/bash
# Translate the engine's boot path and run tests/x86boot, adding indirect call
# targets until the boot runs through.
cd /home/claude/slrr-vm
HOOKS=54f560=malloc,54f5b0=free,5d6750=ftol,5d707d=atexit,5d7408=rand,552310=prof,552330=proftime,5d7440=cipow,5d7b12=malloc,5d6bb2=free,5d6c9b=realloc,5d7260=asin,5d7330=acos
touch tools/lift_boot_extra.txt
for it in $(seq 1 ${ITERS:-30}); do
  ENT="$(cat tools/lift_boot_ents.txt)$(cat tools/lift_boot_extra.txt)"
  python3 -P tools/lift.py tests/genboot/boot.cpp --split 8 --rt ../../src/x86rt.h --host ../../src/x86host.h --entry "$ENT" --hook $HOOKS --stop 412b10 > /tmp/claude-0/liftboot.log 2>&1 || { cat /tmp/claude-0/liftboot.log; exit 1; }
  tail -1 /tmp/claude-0/liftboot.log | cut -c1-200
  mkdir -p /tmp/claude-0/bootobj
  ls tests/genboot/boot_*.cpp | xargs -P 2 -I{} sh -c 'o=/tmp/claude-0/bootobj/$(basename {} .cpp).o; [ "$o" -nt {} ] || g++ -O1 -DX86_TRACE_PC -std=c++17 -c -o "$o" {}' || exit 1
  g++ -O1 -DX86_TRACE_PC -std=c++17 -Isrc -o /tmp/claude-0/x86boot tests/x86boot.cpp /tmp/claude-0/bootobj/boot_*.o src/x86host.cpp src/x86files.cpp src/x86threads.cpp -lpthread || exit 1
  out=$(cd /tmp && X86_ICALL_FATAL=1 X86_FILE_TRACE=1 /tmp/claude-0/x86boot 2>&1)
  echo "$out" | tail -4
  t=$(echo "$out" | grep -o "ICALL [0-9a-f]*" | awk '{print $2}')
  [ -z "$t" ] && break
  case "$t" in 00[0-3]*) echo "bad target $t"; exit 2;; esac
  echo -n ",$t" >> tools/lift_boot_extra.txt
done
