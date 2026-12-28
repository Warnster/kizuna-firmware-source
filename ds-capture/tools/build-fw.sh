#!/bin/bash
# Builds the capture firmware in the kz-pico-build container (docker build -t kz-pico-build tools/docker).
# usage: tools/build-fw.sh <build dir name under firmware/> [extra cmake args]
# Use a new build dir name for each build: a mounted folder has shown stale files in the container.
# firmware/roms/default.nds (your own; never committed) is needed unless -DKZ_ROM_TABLE=ON is given (the key-free,
# publishable build: it also needs firmware/data/uartBufv060.bin from tools/build-wrfuxxed.sh).
set -e
repo="$(cd "$(dirname "$0")/.." && pwd)"
b="$1"; shift
# The capture build needs two changes inside TinyUSB (firmware/tinyusb-capture.patch): without them TinyUSB masks all
# interrupts in its queue lock and the DSpico answers the DS too late. Applied to the submodule's working tree here.
tu="$repo/firmware/pico-sdk/lib/tinyusb"
if git -C "$tu" apply --check "$repo/firmware/tinyusb-capture.patch" 2>/dev/null; then
  git -C "$tu" apply "$repo/firmware/tinyusb-capture.patch"; echo "applied tinyusb-capture.patch"
elif ! git -C "$tu" apply --reverse --check "$repo/firmware/tinyusb-capture.patch" 2>/dev/null; then
  echo "tinyusb-capture.patch neither applies nor is applied: wrong TinyUSB version?" >&2; exit 1
fi
if [[ "$*" == *KZ_ROM_TABLE=ON* ]]; then
  # The ROM table reader (src/kzRomTable.c) and the relocator on the Mac, against made-up flash.
  tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
  cc -O2 -Wall -Wextra -I"$repo/firmware/relocator" -I"$repo/firmware/src" -o "$tmp/kzr_test" \
    "$repo/firmware/relocator/test/host_test.c" "$repo/firmware/relocator/reloc_core.c" "$repo/firmware/src/kzRomTable.c"
  "$tmp/kzr_test" | tail -1
  [ "${PIPESTATUS[0]}" -eq 0 ] || exit 1
fi
docker run --rm ${SOURCE_DATE_EPOCH:+-e SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH} -v "$repo/firmware:/w/fw" -w /w/fw kz-pico-build bash -c "export PICO_SDK_PATH=/w/fw/pico-sdk CMAKE_POLICY_VERSION_MINIMUM=3.5; cmake -S . -B $b -DCMAKE_BUILD_TYPE=RelWithDebInfo -DKZ_CAPTURE=ON $* >/dev/null && make -C $b -j4 2>&1 | grep -E 'error|warning|Error|overflow|will not fit|Built target DSpico$' ; arm-none-eabi-size $b/DSpico.elf"
# A key-free build must fit between 0x101C0000 and the table (0x101FF000); then the published UF2 gets the boot stub.
if [[ "$*" == *KZ_ROM_TABLE=ON* ]]; then
  bin="$repo/firmware/$b/DSpico.bin"
  size=$(stat -f %z "$bin" 2>/dev/null || stat -c %s "$bin")
  [ "$size" -le $((0x3F000)) ] || { echo "key-free build is $size bytes: larger than the 252 KB below the ROM table" >&2; exit 1; }
  # The heap is cut to 1 KB for this build (CMakeLists.txt): nothing may allocate.
  alloc=$(docker run --rm -v "$repo/firmware:/w/fw" -w /w/fw kz-pico-build arm-none-eabi-nm "$b/DSpico.elf" |
    grep -E ' (malloc|_malloc_r|calloc|_calloc_r|realloc|_realloc_r|_sbrk|_Znwj|_Znaj)$' || true)
  [ -z "$alloc" ] || { echo "key-free build links an allocator, but its heap is cut to 1 KB:" >&2; echo "$alloc" >&2; exit 1; }
  node "$repo/tools/keyfree-uf2.mjs" "$bin" "$repo/firmware/$b/DSpico.uf2"
  # A key-free image must hold no piece of any ROM we have (default.nds, and dsimode.nds, which the console detection
  # of a normal build would build in). Looks in this checkout's firmware/roms and the main checkout's. The image
  # includes the WRFUxxed payload, so this checks it too.
  roms=()
  for d in "$repo/firmware/roms" "$(git -C "$repo" rev-parse --path-format=absolute --git-common-dir)/../firmware/roms"; do
    for f in "$d/default.nds" "$d/dsimode.nds"; do [ -f "$f" ] && roms+=("$f"); done
  done
  [[ " ${roms[*]} " == *default.nds* && " ${roms[*]} " == *dsimode.nds* ]] ||
    { echo "need both default.nds and dsimode.nds to check the image against: not checked" >&2; exit 0; }
  python3 - "$bin" "$repo/firmware/data/uartBufv060.bin" "${roms[@]}" <<'PY'
import sys
img, payload = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
# The WRFUxxed payload is built from public sources (tools/build-wrfuxxed.sh) and must be the exact build that booted
# on the owner's DSi. It shares public library code with default.nds (the DSpico DLDI driver, ARM library routines,
# FatFs's Unicode tables, a counting test pattern), so ROM pieces inside it are counted, not refused. Outside it, and
# for the key tables anywhere, nothing is allowed.
import hashlib
PAYLOAD_SHA1 = '3b9509aef202c634f7660108e0fca7539cb53260'   # build of 2026-12-18 (build-dsi1), rebuilt identical 2026-12-22
if hashlib.sha1(payload).hexdigest() != PAYLOAD_SHA1:
    sys.exit(f'data/uartBufv060.bin is not the verified WRFUxxed build (SHA-1 {hashlib.sha1(payload).hexdigest()}): '
             'upstream changed? check it, then update PAYLOAD_SHA1')
pay = img.find(payload)
if pay < 0: sys.exit('the WRFUxxed payload is not in DSpico.bin')
def allowed(at, piece):
    return 'payload' if pay <= at and at + len(piece) <= pay + len(payload) else None
bad = False
for path in sys.argv[3:]:
    rom, name = open(path, 'rb').read(), path.split('/')[-1]
    # 1. Every 64-byte piece of the ROM with 16 or more different byte values (as web/merge.test.mjs). Shorter or
    #    plainer pieces match by chance: newlib's table of powers of ten is in both the firmware and dsimode.nds.
    hits, ok = [], {}
    for o in range(0, len(rom) - 64, 64):
        piece = rom[o:o+64]
        if len(set(piece)) < 16: continue
        at = img.find(piece)
        while at >= 0:
            why = allowed(at, piece)
            if why: ok[why] = ok.get(why, 0) + 1
            else: hits.append(o); break
            at = img.find(piece, at + 1)
    # 2. The Blowfish key areas themselves (NTR at 0x1600, TWL at the DSi area + 0x600; 0x1048 bytes each), in 16-byte
    #    pieces: none may appear anywhere in the image, payload included.
    areas = [0x1600]
    if rom[0x12] & 2: areas.append(int.from_bytes(rom[0x92:0x94], 'little') * 0x80000 + 0x600)
    keys = [o for a in areas for o in range(a, min(a + 0x1048, len(rom)) - 16, 16)
            if len(set(rom[o:o+16])) > 8 and rom[o:o+16] in img]
    note = f' (outside the public WRFUxxed payload; {ok.get("payload", 0)} piece(s) of shared public library code inside it)'
    print(f'no part of {name} (and no 16-byte piece of its key tables) in DSpico.bin{note}' if not hits and not keys
          else f'ROM DATA FROM {name}: pieces at {hits[:5]}, key-table pieces at {keys[:5]}: do not use')
    bad |= bool(hits or keys)
sys.exit(1 if bad else 0)
PY
fi
