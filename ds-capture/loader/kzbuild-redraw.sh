#!/bin/sh
# Pico Loader for the DSpico with the DSi redraw sender's installer (KZ_REDRAW, issue #25), without the DS Lite capture hooks.
# Built in the BlocksDS container; output: out/redraw/picoLoader9.bin and picoLoader7.bin. KZ_LOG=1 is not needed: the
# loader logs through no$gba messages, which the emulator prints.
set -e
cd "$(dirname "$0")"
mkdir -p out/redraw
COPYFILE_DISABLE=1 tar --no-mac-metadata --no-xattrs --exclude ./build --exclude ./out --exclude ./.git -cf - . |
  docker run --rm -i skylyrac/blocksds:slim-v1.20.0 sh -c 'mkdir -p /w && cd /w && tar xmf - 2>/dev/null && make checklibtwl loader9 loader7 KZ_REDRAW=1 -j4 >/tmp/b.log 2>&1 || { grep -E "error|Error" /tmp/b.log >&2; tail -20 /tmp/b.log >&2; exit 1; }; grep -E "warning: .*[kK]z" /tmp/b.log >&2 || true; mkdir o; cp picoLoader9_DSPICO.bin o/picoLoader9.bin; cp picoLoader7.bin o/; tar cf - -C o .' |
  tar xf - -C out/redraw
ls -l out/redraw
