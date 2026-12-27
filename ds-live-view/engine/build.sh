#!/bin/sh
# Builds the drawing engine for the browser: ../dsview.js and ../dsview.wasm (melonDS inside, so GPL version 3 or later).
#   web/ds-render/engine/build.sh MELONDS_FOLDER [OUTPUT_FOLDER]
# MELONDS_FOLDER is an unchanged checkout of melonDS at the commit in MELONDS (https://github.com/melonDS-emu/melonDS).
# It is only read: the build copies its src/ and applies melonds-viewer-hooks.patch (the viewer's two hooks,
# g_KzLineHook and g_KzGxNoRun) and melonds-clip-bounds.patch. OUTPUT_FOLDER defaults to this folder's parent.
# Needs Docker with the image named in MELONDS (EMSDK_IMAGE overrides it); the build itself has no network.
set -e
here=$(cd "$(dirname "$0")" && pwd); melon=$(cd "$1" && pwd); plat="$here/Platform.cpp"; out="${2:-$here/..}"; mkdir -p "$out"; out=$(cd "$out" && pwd)
want=$(sed -n 's/^commit //p' "$here/MELONDS")
if [ -d "$melon/.git" ]; then
  have=$(git -C "$melon" rev-parse HEAD)
  case "$have" in "$want"*) ;; *) echo "build.sh: $melon is at $have, not melonDS $want" >&2; exit 1;; esac
  [ -z "$(git -C "$melon" status --porcelain -- src)" ] || { echo "build.sh: $melon/src has changes; use an unchanged checkout" >&2; exit 1; }
fi
EMSDK_IMAGE="${EMSDK_IMAGE:-$(sed -n 's/^emsdk //p' "$here/MELONDS")}"
docker run --rm --network none --cpus 4 -u "$(id -u):$(id -g)" -e EM_CACHE=/tmp/cache -v "$here":/in:ro -v "$melon":/melonDS:ro -v "$out":/out "$EMSDK_IMAGE" sh -ec '
cp -r $EMSDK/upstream/emscripten/cache /tmp/cache 2>/dev/null || true
mkdir -p /tmp/m; cp -r /melonDS/src /tmp/m/; cp /in/Platform.cpp /tmp/m/; cd /tmp/m; patch -p1 < /in/melonds-viewer-hooks.patch; patch -p1 < /in/melonds-clip-bounds.patch
[ -f src/version.h ] || printf "#define MELONDS_URL \"\"\n#define MELONDS_VERSION \"dsview\"\n#define MELONDS_VERSION_BASE \"0\"\n#define MELONDS_VERSION_SUFFIX \"\"\n" > src/version.h
F="-O3 -DNDEBUG -fwrapv -msimd128 -Wno-invalid-offsetof -Isrc -Isrc/teakra/include -w"; X="-include algorithm -include cstring -include cstdlib -include cstdio -include cmath"
core="ARCodeFile ARDatabaseDAT AREngine ARM ARMInterpreter ARMInterpreter_ALU ARMInterpreter_Branch ARMInterpreter_LoadStore CP15 CRC32 DMA DMA_Timings DSi DSi_AES DSi_Camera DSi_DSP DSi_I2C DSi_I2S DSi_NAND DSi_NDMA DSi_NWifi DSi_SD DSi_SPI_TSC FATIO FATStorage GBACart GBACartMotionPak GPU GPU_Soft GPU2D GPU2D_Soft GPU3D GPU3D_Soft GPU3D_Texcache Mic NDS NDSCart ROMList FreeBIOS RTC Savestate SPI SPI_Firmware SPU Utils Wifi WifiAP DSP_HLE/UcodeBase DSP_HLE/AACUcode DSP_HLE/G711Ucode DSP_HLE/GraphicsUcode NDSCart/CartCommon NDSCart/CartRetail NDSCart/CartRetailNAND NDSCart/CartRetailIR NDSCart/CartRetailBT NDSCart/CartSD NDSCart/CartHomebrew NDSCart/CartR4"
{
  for f in $core; do echo "em++ -std=gnu++17 $F $X -c src/$f.cpp -o /tmp/m/$(echo $f | tr / _).o"; done
  for f in ahbm apbp btdmp disassembler dma memory_interface mmio parser processor teakra timer; do echo "em++ -std=c++17 $F -c src/teakra/src/$f.cpp -o /tmp/m/tk_$f.o"; done
  for f in fatfs/ff fatfs/ffsystem fatfs/ffunicode sha1/sha1 tiny-AES-c/aes xxhash/xxhash blip-buf/blip_buf; do echo "emcc $F -c src/$f.c -o /tmp/m/c_$(basename $f).o"; done
  echo "em++ -std=gnu++20 $F -I. -c Platform.cpp -o /tmp/m/Platform.o"
  echo "em++ -std=gnu++20 $F -c /in/dsview.cpp -o /tmp/m/dsview.o"
} | xargs -P 4 -I{} sh -c "{}"
em++ -O3 -msimd128 *.o -o /out/dsview.js --no-entry -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=web,worker,node -sALLOW_MEMORY_GROWTH -sINITIAL_MEMORY=96MB -sSTACK_SIZE=1MB -sFILESYSTEM=0 -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP16,HEAPU32
ls -l /out/dsview.js /out/dsview.wasm; emcc --version | head -1'
