#!/bin/bash
# Translate the engine and compile the parts (no test runs): what
# lift_engine.sh does once. TRACE=addr,addr adds execution counters.
cd /home/claude/slrr-vm
HOOKS=$(grep '^HOOKS=' tools/lift_engine.sh | cut -d= -f2-)
CXX="g++ -O2 -DX86_TRACE_PC -std=c++17"
ENT="$(cat tools/lift_engine_ents.txt)$(cat tools/lift_engine_extra.txt)"
python3 -P tools/lift.py src/gen/engine.cpp --split 64 --rt ../x86rt.h --host ../x86host.h --entry "$ENT" --hook $HOOKS --native "$(grep -v "^#" tools/natives.txt | paste -sd, -)" --trace "${TRACE:-}" --nop "$(grep -v '^#' tools/lift_nops.txt | awk 'NF{print $1}' | paste -sd, -)" > /tmp/claude-0/lifteng.log 2>&1 || { cat /tmp/claude-0/lifteng.log; exit 1; }
mkdir -p /tmp/claude-0/engobj
ls src/gen/engine_*.cpp | xargs -P 2 -I{} sh -c 'o=/tmp/claude-0/engobj/$(basename {} .cpp).o; [ "$o" -nt {} ] || '"$CXX"' -c -o "$o" {}' || exit 1
echo built
