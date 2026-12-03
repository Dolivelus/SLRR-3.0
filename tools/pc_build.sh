#!/bin/bash
# SLRR 3.0: build the Windows exes on the PC, in WSL (run by the PC's test runner as root:
# a job "NAME wsl" runs checks/NAME.sh, which calls this). With all the PC's cores a build takes a
# minute or two, against a quarter of an hour on the cloud machine.
#
#   pc_build.sh PROJECT_DIR BUNDLE REF KIND...
#     PROJECT_DIR  the game's project folder as WSL sees it (/mnt/c/Hry/SLRR 3 project)
#     BUNDLE       a git bundle (in the project folder) holding REF
#     KIND         check   bin/slrr_vm_check.exe (-DSLRR_VERIFY_BUILD=ON)
#                  release bin/slrr_vm.exe
#                  trace   bin/slrr_vm_trace.exe (a source lifted with --trace: a coverage build)
# The source lives in /root/slrr-src (the WSL disk, fast); the builds in /root/slrr-build-KIND.
set -e
PROJ="$1"; BUNDLE="$2"; REF="$3"; shift 3
SRC=/root/slrr-src
command -v git > /dev/null || apt-get install -y git
command -v x86_64-w64-mingw32-g++ > /dev/null || apt-get install -y mingw-w64
if [ ! -d "$SRC/.git" ]; then git init -q "$SRC"; fi
cd "$SRC"
git fetch -q "$PROJ/$BUNDLE" "+$REF:refs/remotes/pc/$REF"
git checkout -q -f "refs/remotes/pc/$REF"
git clean -q -fd -e '/build*'
echo "source at $(git log --oneline -1)"
for KIND in "$@"; do
    B=/root/slrr-build-$KIND
    EXTRA=""; OUT=slrr_vm.exe
    if [ "$KIND" = check ]; then EXTRA="-DSLRR_VERIFY_BUILD=ON"; OUT=slrr_vm_check.exe; fi
    if [ "$KIND" = trace ]; then OUT=slrr_vm_trace.exe; fi   # a coverage build (lifted with --trace): [cover] lines
    # checks/release_flags.txt: cmake options for the release build only (trying build settings)
    if [ "$KIND" = release ] && [ -f "$PROJ/checks/release_flags.txt" ]; then EXTRA="$(cat "$PROJ/checks/release_flags.txt")"; fi
    cmake -S "$SRC" -B "$B" -DCMAKE_TOOLCHAIN_FILE="$SRC/tools/mingw-w64.cmake" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_EXE_LINKER_FLAGS="-static -static-libgcc -static-libstdc++" -DSLRR_GL_DESKTOP=ON -DSLRR_ENGINE=ON $EXTRA > /dev/null
    t0=$(date +%s)
    rm -f "$B/slrr_vm.exe"   # (a failed build must not hand over the last one)
    cmake --build "$B" -j"$(nproc)" > "$B.log" 2>&1 || true
    grep -E " error|Error [0-9]|undefined reference|No space" "$B.log" | head -20 || true
    [ -f "$B/slrr_vm.exe" ] || { echo "build $KIND failed"; exit 1; }
    x86_64-w64-mingw32-strip -o "$PROJ/bin/$OUT" "$B/slrr_vm.exe"
    echo "built $KIND in $(( $(date +%s) - t0 )) s -> bin/$OUT ($(stat -c %s "$PROJ/bin/$OUT") bytes)"
done
