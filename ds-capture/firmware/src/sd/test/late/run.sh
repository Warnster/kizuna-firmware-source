#!/bin/bash
# Builds and runs the card bus simulation (late_host_test.cpp) against this tree's handlers, or a commit's.
# usage: run.sh [commit]   e.g. run.sh 060a096 (build-s10's handlers, for comparison)
set -e
here="$(cd "$(dirname "$0")" && pwd)"; src="$here/../../.."
out="${TMPDIR:-/tmp}/kz-late-sim-${1:-tree}"; rm -rf "$out"; mkdir -p "$out/src"
files="ntrCardRomGameSd.cpp ntrCardRomGameNoScramble.c ntrCardRom.h ntrCardRomGameNoScramble.h blowfish.h powerSaving.h"
for f in $files; do
  if [ -n "$1" ]; then git -C "$src" show "$1:firmware/src/$f" > "$out/src/$f"; else cp "$src/$f" "$out/src/"; fi
done
cp -R "$here/stub/." "$out/src/"
printf '#include "ntrCardRomGameSd.cpp"\n' > "$out/src/sd_wrap.cpp"
printf '#include <deque>\n#include <map>\n#include <vector>\nextern "C" {\n#include "ntrCardRomGameNoScramble.c"\n}\n' > "$out/src/ns_wrap.cpp"
c++ -std=c++17 -O1 -w -DKZ_CAPTURE -DENABLE_R4_MODE -I"$out/src" -o "$out/sim" "$here/late_host_test.cpp" "$out/src/sd_wrap.cpp" "$out/src/ns_wrap.cpp"
echo "$out/sim"
