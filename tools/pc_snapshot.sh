#!/bin/bash
# a commit of the working tree as it is (staged rewrites and all), on refs/heads/pcwip, without
# touching the index or the branch: what tools/pc_build.sh builds on the PC mid-batch.
#   pc_snapshot.sh BASE OUT.bundle    (BASE: a commit the PC already has)
set -e
cd "$(dirname "$0")/.."
IDX=$(mktemp); cp .git/index "$IDX"
GIT_INDEX_FILE="$IDX" git add -A src tools docs CMakeLists.txt
TREE=$(GIT_INDEX_FILE="$IDX" git write-tree); rm -f "$IDX"
C=$(git commit-tree "$TREE" -p HEAD -m "work in progress (for the PC's build)")
git update-ref refs/heads/pcwip "$C"
git bundle create "$2" "$1..pcwip" 2>&1 | tail -1
echo "pcwip $C"
