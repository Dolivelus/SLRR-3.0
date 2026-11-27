#!/bin/bash
# SLRR 3.0: the Ghidra decompile ghidra2native.py converts from (DECOMP.c), from scratch.
#   tools/ghidra/run_decomp.sh GHIDRA_DIR EXE OUT.c [PROJECT_DIR]
# GHIDRA_DIR: an unpacked Ghidra 11.4.2 (github.com/NationalSecurityAgency/ghidra releases,
# ghidra_11.4.2_PUBLIC_20250826.zip; needs Java 21). EXE: Slrr_GI.exe. About five minutes.
# The functions the translator knows are made BEFORE the auto-analysis (a pre-script): made after
# it, they never get stack analysis and come out with an unknown purge. Then the prototypes, the
# x87 helpers, the indirect call sites, and the dump.
set -e
G="$1"; EXE="$2"; OUT="$3"; PROJ="${4:-/tmp/slrr-ghidra}"
T="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$PROJ"
awk '{print $1}' "$T/protos.txt" > "$PROJ/entries.txt"
"$G/support/analyzeHeadless" "$PROJ" slrr -import "$EXE" -overwrite -scriptPath "$T" \
  -preScript ApplyNames.java "$PROJ/entries.txt" "$T/../ida/names.txt" \
  -postScript SetProtos.java "$T/protos.txt" -postScript SetX87Protos.java \
  -postScript SetCallSites.java "$T/callsites_sig.txt" \
  -postScript DumpAll.java "$OUT"
