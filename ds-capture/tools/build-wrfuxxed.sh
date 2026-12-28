#!/bin/bash
# Builds firmware/data/uartBufv060.bin: the WRFUxxed payload that lets the capture firmware boot on a stock DSi.
# It is built from the public LNH-team sources (dspico-wrfuxxed, dspico-dldi; both Zlib) in the BlocksDS container and
# then DLDI-patched with DSpico.dldi, as the DSpico guide describes. The result is a build output and is not committed.
# usage: tools/build-wrfuxxed.sh     (needs `colima start`)
set -e
repo="$(cd "$(dirname "$0")/.." && pwd)"
img=skylyrac/blocksds:slim-v1.20.0
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
# The commits the published payload (SHA-1 3b9509aef202c634f7660108e0fca7539cb53260) was built from.
git clone -q https://github.com/LNH-team/dspico-wrfuxxed.git "$tmp/dspico-wrfuxxed"
git clone -q https://github.com/LNH-team/dspico-dldi.git "$tmp/dspico-dldi"
git -C "$tmp/dspico-wrfuxxed" checkout -q 25e7d47f1854f367a902af6a15ed17edb262339f
git -C "$tmp/dspico-dldi" checkout -q 8ba45f65690bc40d9279e663e1d89ca806451cc1
echo "dspico-wrfuxxed $(git -C "$tmp/dspico-wrfuxxed" rev-parse --short HEAD), dspico-dldi $(git -C "$tmp/dspico-dldi" rev-parse --short HEAD)"
# Sources are streamed in with tar (a mounted folder has shown stale files in the container).
(cd "$tmp" && COPYFILE_DISABLE=1 tar --no-mac-metadata --no-xattrs --exclude .git -cf - dspico-wrfuxxed dspico-dldi) |
  docker run --rm -i "$img" sh -c 'mkdir /w && cd /w && tar xf - &&
    make -C dspico-dldi >/tmp/b.log 2>&1 && make -C dspico-wrfuxxed >>/tmp/b.log 2>&1 || { tail -30 /tmp/b.log >&2; exit 1; }
    /opt/wonderful/thirdparty/blocksds/core/tools/dlditool/dlditool dspico-dldi/DSpico.dldi dspico-wrfuxxed/uartBufv060.bin >&2
    cat dspico-wrfuxxed/uartBufv060.bin' > "$tmp/uartBufv060.bin"
[ -s "$tmp/uartBufv060.bin" ] || { echo "no payload was built" >&2; exit 1; }
cp "$tmp/uartBufv060.bin" "$repo/firmware/data/uartBufv060.bin"
ls -l "$repo/firmware/data/uartBufv060.bin"
