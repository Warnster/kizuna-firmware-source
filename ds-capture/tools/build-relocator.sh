#!/bin/bash
# Builds firmware/relocator/<build dir>/relocator.uf2 (the Kizuna ROM relocator, a RAM-only RP2040 program) in the
# kz-pico-build container, runs its host test, and checks the result holds no piece of default.nds or dsimode.nds.
# usage: tools/build-relocator.sh [build dir name, default build]
# KZ_PICO_SDK: a pico-sdk checkout to use instead of firmware/pico-sdk (the relocator does not need the TinyUSB patch;
# it is harmless when applied, as it only acts in KZ_CAPTURE builds).
set -e
repo="$(cd "$(dirname "$0")/.." && pwd)"
b="${1:-build}"
sdk="${KZ_PICO_SDK:-$repo/firmware/pico-sdk}"
[ -f "$sdk/pico_sdk_init.cmake" ] || { echo "no pico-sdk at $sdk (set KZ_PICO_SDK)" >&2; exit 1; }

tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
cc -O2 -Wall -Wextra -I"$repo/firmware/relocator" -I"$repo/firmware/src" -o "$tmp/host_test" "$repo/firmware/relocator/test/host_test.c" \
  "$repo/firmware/relocator/reloc_core.c" "$repo/firmware/src/kzRomTable.c"
"$tmp/host_test" | tail -1

docker run --rm ${SOURCE_DATE_EPOCH:+-e SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH} -v "$repo/firmware:/w/fw" -v "$sdk:/w/sdk:ro" -w /w/fw/relocator kz-pico-build bash -c \
  "export PICO_SDK_PATH=/w/sdk CMAKE_POLICY_VERSION_MINIMUM=3.5; cmake -S . -B $b -DCMAKE_BUILD_TYPE=Release >/dev/null && make -C $b -j4 2>&1 | grep -E 'error|warning|overflow|Built target relocator' ; arm-none-eabi-size $b/relocator.elf"

for name in default.nds dsimode.nds; do
  rom="$repo/firmware/roms/$name"
  [ -f "$rom" ] || rom="$(git -C "$repo" rev-parse --git-common-dir)/../firmware/roms/$name"
  [ -f "$rom" ] || { echo "no $name to check relocator.bin against: not checked" >&2; continue; }
  python3 - "$repo/firmware/relocator/$b/relocator.bin" "$rom" <<'EOF'
import sys
img, rom, name = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read(), sys.argv[2].split('/')[-1]
# Same rules as tools/build-fw.sh: every 64-byte piece with 16 or more different byte values (shorter or plainer pieces
# match by chance: newlib's table of powers of ten is in both the relocator and dsimode.nds), and every 16-byte piece
# of the Blowfish key areas.
hits = [o for o in range(0, len(rom) - 64, 64) if len(set(rom[o:o+64])) >= 16 and rom[o:o+64] in img]
areas = [0x1600]
if rom[0x12] & 2: areas.append(int.from_bytes(rom[0x92:0x94], 'little') * 0x80000 + 0x600)
keys = [o for a in areas for o in range(a, min(a + 0x1048, len(rom)) - 16, 16) if len(set(rom[o:o+16])) > 8 and rom[o:o+16] in img]
print(f'no part of {name} (and no piece of its key tables) in relocator.bin' if not hits and not keys
      else f'ROM DATA FROM {name}: pieces at {hits[:5]}, key-table pieces at {keys[:5]}: do not use')
sys.exit(1 if hits or keys else 0)
EOF
done
ls -l "$repo/firmware/relocator/$b/relocator.uf2"
