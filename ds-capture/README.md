# Kizuna capture for the DSpico: firmware, relocator and Pico Loader (`ds-capture-1`)

Complete corresponding source of the DSpico files of **Kizuna capture 1.0**: the capture firmware, the ROM relocator
and the capture build of Pico Loader. Kizuna's setup page installs them on the user's own
[DSpico](https://github.com/LNH-team/dspico). The capture firmware contains a GPL-3.0 SD card driver, so the firmware
as a whole is licensed under the **GNU General Public License, version 3** (`LICENSE`); every part keeps its own
licence (`NOTICE`).

| Released file | SHA-256 | Built from |
|---|---|---|
| `kizuna-capture.uf2` (capture firmware) | `fa00f669f1c6d8aa94dc5bb639d9cf00f2badb7c7f348a438208338f6c0812c9` | `firmware/`, `tools/build-fw.sh` |
| `relocator.uf2` (ROM relocator, runs from RAM) | `bff2abb8e9f8b5f6c5bd3f8bb1d12f365a2e775976a9306d91046836bf6455d4` | `firmware/relocator/`, `tools/build-relocator.sh` |
| `picoLoader9.bin` (Pico Loader, ARM9) | `c8e77b283d1384db80fed3fbb858b90ea8f5e9170d56acbc515941c95e6d8fb4` | `loader/`, `loader/kzbuild-redraw.sh` |
| `picoLoader7.bin` (Pico Loader, ARM7) | `6052542553ac2187602825b412105a2b6cf51c868523a84415e69e3029bd7c66` | `loader/`, `loader/kzbuild-redraw.sh` |

Built as below, this folder gives those exact files.

| Folder | What it is |
|---|---|
| `firmware/` | the LNH team's [DSpico firmware](https://github.com/LNH-team/dspico-firmware) with Kizuna's capture mode (`src/kzcap/`), the key-free ROM table (`src/kzRomTable.*`) and the relocator (`relocator/`) |
| `firmware/tinyusb-capture.patch` | two changes to TinyUSB's RP2040 port; `tools/build-fw.sh` applies it to the Pico SDK's TinyUSB |
| `loader/` | the LNH team's [Pico Loader](https://github.com/LNH-team/pico-loader) v1.7.1 with Kizuna's changes (redraw installer, sound, save files) |
| `tools/` | the build scripts and the Docker file of the firmware's build container |
| `web/merge.js` | used by `tools/keyfree-uf2.mjs` to write the firmware's UF2 (boot stub + firmware); on the setup page it also adds the user's own ROMs on the user's computer |

## No ROM, no keys

The published firmware is the key-free build (`-DKZ_ROM_TABLE=ON`): it holds no game ROM and so none of the console
keys that come with one. It uses the ROMs already in the user's DSpico, where the relocator finds them and writes a
table (`firmware/src/kzRomTable.h`). No ROM, key or firmware image is part of this folder. Its build includes the
WRFUxxed payload (`firmware/data/uartBufv060.bin`), which `tools/build-wrfuxxed.sh` builds from the LNH team's public
sources.

## Building

Needs git, Docker (images below), Node.js 18 or later and a host C compiler (for the host tests the scripts run first).
The firmware scripts mount `firmware/` into the container, so the folder must be one Docker can see.

```bash
cd ds-capture
git clone https://github.com/raspberrypi/pico-sdk firmware/pico-sdk
git -C firmware/pico-sdk checkout 6a7db34ff63345a7badec79ebea3aaef1712f374      # 1.5.1
git -C firmware/pico-sdk submodule update --init lib/tinyusb                    # TinyUSB 0.15.0, 86c416d4
git -C firmware/pico-sdk/lib/tinyusb submodule update --init hw/mcu/raspberry_pi/Pico-PIO-USB   # 52805e6d
git clone https://github.com/Gericom/libtwl loader/libs/libtwl
git -C loader/libs/libtwl checkout 55ffbc9e45b27d44cfee4404caac5fda19d4b8cc
docker build -t kz-pico-build tools/docker
docker pull skylyrac/blocksds:slim-v1.20.0

export SOURCE_DATE_EPOCH=1798380960                  # 27 December 2026, the release's build date
tools/build-wrfuxxed.sh                              # firmware/data/uartBufv060.bin (SHA-1 3b9509ae...)
tools/build-fw.sh build-rel1-fw -DKZ_ROM_TABLE=ON    # firmware/build-rel1-fw/DSpico.uf2   = kizuna-capture.uf2
tools/build-relocator.sh build-rel1-reloc            # firmware/relocator/build-rel1-reloc/relocator.uf2
sh loader/kzbuild-redraw.sh                          # loader/out/redraw/picoLoader9.bin, picoLoader7.bin
```

The Pico SDK writes the build date into the firmware and the relocator (`SOURCE_DATE_EPOCH` sets it); without it the
files differ from the released ones only in that date. Pico-PIO-USB is not used, but TinyUSB's build adds one file
when it is there, and that moves some code in the firmware: fetch it as above to get the released file.
`tools/build-fw.sh` applies `firmware/tinyusb-capture.patch` to `firmware/pico-sdk/lib/tinyusb` (once; on later builds
it checks the patch is there). Give each build a new folder name: a folder Docker has mounted can show stale files.

The scripts end with a check that the image holds no piece of the DSpico's two ROMs (`default.nds`, `dsimode.nds`) and
none of their key tables; it needs your own copies in `firmware/roms/` and is skipped without them.

The release was built with: `kz-pico-build` from `tools/docker/Dockerfile` (Debian bookworm, arm-none-eabi-gcc
12.2.rel1-1, newlib 3.3.0-1.3+deb12u1, CMake 3.25.1), `skylyrac/blocksds:slim-v1.20.0`
(`sha256:67f6bf754734018e2f6e97b35f6a83f818a4690aa1c2abe86a07042ce9c36ce8`).

## Installing

Kizuna's setup page does this. By hand: hold BOOTSEL on the DSpico and copy `relocator.uf2` to the `RPI-RP2` drive
(it finds the ROMs in flash and writes the table), then `kizuna-capture.uf2`; copy `picoLoader9.bin` and
`picoLoader7.bin` to `/_pico/` on the DSpico's SD card.

Comments in the code mention Kizuna's own design notes and issues; those are not public and not needed to build or
change it.

DSpico and Pico Loader are projects of the LNH team; this firmware is not made or endorsed by them. Nintendo DS and
Nintendo DSi are trademarks of Nintendo.
