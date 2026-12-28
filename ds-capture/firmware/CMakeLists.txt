cmake_minimum_required(VERSION 3.13)
#set(PICO_SDK_PATH "../FIRMWARE/pico-sdk") # enable this if vscode or cmake complains about PICO_SDK_PATH not being set
include(pico_sdk_import.cmake)
project(DSpico_project C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
pico_sdk_init()
option(KZ_CAPTURE "Kizuna capture mode: the RP2040 encodes the DS screen and streams it over USB" OFF)
add_compile_definitions(DSpico
  PICO_STACK_SIZE=0x600
  $<IF:$<BOOL:${KZ_CAPTURE}>,PICO_CORE1_STACK_SIZE=0xD00,PICO_CORE1_STACK_SIZE=0x400>
  ENABLE_R4_MODE
  # DSPICO_ENABLE_WRFUXXED is set further down, when roms/dsimode.nds is present.
  # ENABLE_PREVENT_DSI_AUTOBOOT # meant to be used with WRFU, doesn't work properly on the 3ds
)

add_executable(DSpico
  src/main.cpp
  src/common.h
  src/romData.S
  src/romData.h
  src/blowfish.c
  src/blowfish.h
  src/powerSaving.c
  src/powerSaving.h
  src/scrambler.c
  src/scrambler.h
  src/scramblerRing.c
  src/scramblerRing.h
  src/ntrCardRom.c
  src/ntrCardRom.h
  src/ntrCardRomNorm.c
  src/ntrCardRomSecure.c
  src/ntrCardRomGame.c
  src/ntrCardRomGame.h
  src/ntrCardRomGameNoScramble.c
  src/ntrCardRomGameNoScramble.h
  src/ntrCardRomGameSd.cpp
  src/ntrCardRomGameR4.cpp
  src/ntrCardRomGameUsb.cpp
  src/ntrCardRomGameUsb.h
  src/usbEventQueue.c
  src/usbEventQueue.h
  src/tinyusb/dcd_rp2040.c
  src/tinyusb/rp2040_usb.c
  src/tinyusb/rp2040_usb.h
  src/tinyusb/dcd.h
  src/tinyusb/tusb_option.h
  src/tinyusb/tusb_compiler.h
  src/tinyusb/tusb_common.h
  src/tinyusb/tusb_config.h
  src/tinyusb/tusb_mcu.h
  src/tinyusb/tusb_verify.h
  src/tinyusb/tusb_types.h
  src/tinyusb/tusb_debug.h
  src/tinyusb/osal.h
  src/tinyusb/osal_none.h
  src/ntrCardSpiUart.c
  src/ntrCardSpiUart.h
  src/wrfuxxed.h
  src/wrfuxxed.S
  src/xor.S
  src/xor.h
  src/ntrCardIrq.S
  src/r4.h
  src/sd/rp2040_sdio.cpp
  src/sd/rp2040_sdio.h
  src/sd/SdCardInfo.h
  src/sd/SdCardInfo.h
  src/sd/SdCard.cpp
  src/sd/fatfs/diskio.cpp
  src/sd/fatfs/diskio.h
  src/sd/fatfs/ff.c
  src/sd/fatfs/ff.h
  src/sd/fatfs/ffconf.h
  src/sd/fatfs/ffunicode.c
  src/sd/fatfs/ffsystem.c
)

option(KZ_ROM_TABLE "Key-free build: no ROM in the image; the owner's own ROMs stay in flash, found through a table" OFF)
if(KZ_ROM_TABLE)
  # Layout "use in place" (src/kzRomTable.h, docs/keyfree-dsi-layout.md): the firmware is linked at 0x101C0000, above
  # the ROM area, and boots through a stub in flash sector 0 (tools/keyfree-uf2.mjs builds the UF2 with both). The
  # image is DSi-capable: console detection and WRFUxxed are on, and the DSi ROM comes from flash, not from roms/.
  # The WRFUxxed payload (data/uartBufv060.bin, tools/build-wrfuxxed.sh) is built from public Zlib sources and holds no
  # keys, so it is in the published image.
  if(NOT EXISTS "${CMAKE_SOURCE_DIR}/data/uartBufv060.bin")
    message(FATAL_ERROR "KZ_ROM_TABLE needs data/uartBufv060.bin: run tools/build-wrfuxxed.sh first")
  endif()
  target_compile_definitions(DSpico PRIVATE KZ_ROM_TABLE DETECT_CONSOLE_TYPE DSPICO_ENABLE_WRFUXXED)
  target_sources(DSpico PRIVATE src/kzRomTable.c src/kzRomTable.h)
  file(READ "${PICO_SDK_PATH}/src/rp2_common/pico_standard_link/memmap_default.ld" KZ_LD)
  string(REPLACE "FLASH(rx) : ORIGIN = 0x10000000, LENGTH = 2048k" "FLASH(rx) : ORIGIN = 0x101C0000, LENGTH = 252k" KZ_LD_HIGH "${KZ_LD}")
  if(KZ_LD_HIGH STREQUAL KZ_LD)
    message(FATAL_ERROR "pico-sdk memmap_default.ld has changed: cannot link the firmware at 0x101C0000")
  endif()
  file(WRITE "${CMAKE_BINARY_DIR}/memmap_kz_high.ld" "${KZ_LD_HIGH}")
  pico_set_linker_script(DSpico "${CMAKE_BINARY_DIR}/memmap_kz_high.ld")
endif()

# DSi image: with roms/dsimode.nds present (your own WRFU Tester v0.60, never committed) the image also boots on a stock
# DSi. The firmware then serves the DS ROM or the DSi ROM by console, and answers the tester with the WRFUxxed payload
# (data/uartBufv060.bin, built by tools/build-wrfuxxed.sh). Without dsimode.nds the image is DS / DS Lite only.
# ENABLE_PREVENT_DSI_AUTOBOOT stays off: upstream says it does not work properly on the 3DS.
# Never in a key-free build: there the ROMs come from flash, and roms/dsimode.nds (a ROM with keys) must not be built in.
if(NOT KZ_ROM_TABLE AND EXISTS "${CMAKE_SOURCE_DIR}/roms/default.nds" AND EXISTS "${CMAKE_SOURCE_DIR}/roms/dsimode.nds")
  if(NOT EXISTS "${CMAKE_SOURCE_DIR}/data/uartBufv060.bin")
    message(FATAL_ERROR "roms/dsimode.nds is present but data/uartBufv060.bin is not: run tools/build-wrfuxxed.sh first")
  endif()
  file(SHA1 "${CMAKE_SOURCE_DIR}/roms/dsimode.nds" KZ_DSIROM_SHA1)
  if(NOT KZ_DSIROM_SHA1 STREQUAL "2d65fb7a0c62a4f08954b98c95f42b804fccfd26")
    message(FATAL_ERROR "roms/dsimode.nds is not WRFU Tester v0.60 (SHA-1 ${KZ_DSIROM_SHA1}): the exploit only works with v0.60")
  endif()
  message(STATUS "DSi image: console detection and WRFUxxed are on")
  target_compile_definitions(DSpico PRIVATE
    DETECT_CONSOLE_TYPE # This macro enables the firmware to switch the rom based on which console is detected. You shouldn't change this.
    DSPICO_ENABLE_WRFUXXED # This macro enables the WRFUXXED exploit to work.
  )
  set(KZ_DSI_IMAGE ON)
endif()

# #74: the DSpico DLDI driver treats any nonzero E4 answer as ready, so an E4 the card did not answer in time (FFFFFFFF)
# makes it take a stale buffer as the sector. The image carries that driver twice: in default.nds (the DS / DS Lite
# boot) and in the WRFUxxed payload (the DSi boot, which reads /_pico/picoLoader*.bin with it). With this option both
# are built in from copies in the build folder with the E4 test made strict (== 1), by tools/kz-strict-dldi.py, which
# refuses anything but that driver. roms/ and data/ are not changed. Pico Loader makes its own copy strict and patches
# that into whatever it boots (#75), the launcher on a DSi included.
option(KZ_STRICT_DLDI "Build in default.nds and the WRFUxxed payload with the DSpico DLDI's E4 test made strict (#74)" OFF)
if(KZ_STRICT_DLDI)
  if(KZ_ROM_TABLE)
    # A key-free build has no built-in default.nds (the owner's stays in flash) and pins the payload's SHA-1 (#81).
    message(FATAL_ERROR "KZ_STRICT_DLDI patches the built-in default.nds: a key-free (KZ_ROM_TABLE) build has none")
  endif()
  find_program(KZ_PYTHON3 python3 REQUIRED)
  set(KZ_STRICT_TOOL ${CMAKE_SOURCE_DIR}/../tools/kz-strict-dldi.py)
  set(KZ_STRICT_ROM ${CMAKE_BINARY_DIR}/kz-strict/default.nds)
  add_custom_command(OUTPUT ${KZ_STRICT_ROM}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/kz-strict
    COMMAND ${KZ_PYTHON3} ${KZ_STRICT_TOOL} ${CMAKE_SOURCE_DIR}/roms/default.nds ${KZ_STRICT_ROM} --nds
    DEPENDS ${CMAKE_SOURCE_DIR}/roms/default.nds ${KZ_STRICT_TOOL} VERBATIM)
  set(KZ_STRICT_OUT ${KZ_STRICT_ROM})
  target_compile_definitions(DSpico PRIVATE KZ_DEFAULT_ROM_FILE="${KZ_STRICT_ROM}")
  if(KZ_DSI_IMAGE)
    set(KZ_STRICT_PAYLOAD ${CMAKE_BINARY_DIR}/kz-strict/uartBufv060.bin)
    add_custom_command(OUTPUT ${KZ_STRICT_PAYLOAD}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/kz-strict
      COMMAND ${KZ_PYTHON3} ${KZ_STRICT_TOOL} ${CMAKE_SOURCE_DIR}/data/uartBufv060.bin ${KZ_STRICT_PAYLOAD}
      DEPENDS ${CMAKE_SOURCE_DIR}/data/uartBufv060.bin ${KZ_STRICT_TOOL} VERBATIM)
    list(APPEND KZ_STRICT_OUT ${KZ_STRICT_PAYLOAD})
    target_compile_definitions(DSpico PRIVATE KZ_WRFUXXED_PAYLOAD_FILE="${KZ_STRICT_PAYLOAD}")
    set_source_files_properties(src/wrfuxxed.S PROPERTIES OBJECT_DEPENDS ${KZ_STRICT_PAYLOAD})
  endif()
  set_source_files_properties(src/romData.S PROPERTIES OBJECT_DEPENDS ${KZ_STRICT_ROM})
  add_custom_target(kz_strict_dldi DEPENDS ${KZ_STRICT_OUT})
  add_dependencies(DSpico kz_strict_dldi)
endif()

if(KZ_CAPTURE)
  # Kizuna capture build: R4 mode stays (the loader relies on its commands) but shares its buffers with the picture;
  # no DS-driven USB (its 32 KB of buffers are needed); TinyUSB CDC instead.
  target_compile_definitions(DSpico PRIVATE KZ_CAPTURE)
  # Main RAM is full in the capture build (main and the card handlers run from RAM; s13's payload DMA (#66) needs ~150 B
  # more). Nothing in the firmware allocates (no malloc, free, _sbrk or operator new is linked: checked with nm on
  # build-s12-dsi and build-s13-dsi), so half the SDK's 2 KB heap goes, as in the key-free build (#69).
  target_compile_definitions(DSpico PRIVATE PICO_HEAP_SIZE=0x400)
  get_target_property(KZ_SRCS DSpico SOURCES)
  list(FILTER KZ_SRCS EXCLUDE REGEX "src/tinyusb/|src/ntrCardRomGameUsb|src/usbEventQueue")
  set_property(TARGET DSpico PROPERTY SOURCES ${KZ_SRCS})
  target_sources(DSpico PRIVATE src/kzcap/kzcap.c src/kzcap/usb_descriptors.c)
  target_include_directories(DSpico PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/kzcap ${CMAKE_CURRENT_LIST_DIR}/src)
  target_compile_options(DSpico PRIVATE -fno-strict-aliasing)
  target_link_libraries(DSpico tinyusb_device hardware_watchdog)
endif()

pico_generate_pio_header(DSpico ${CMAKE_CURRENT_LIST_DIR}/src/ntrCard.pio)
pico_generate_pio_header(DSpico ${CMAKE_CURRENT_LIST_DIR}/src/sd/rp2040_sdio.pio)

pico_enable_stdio_uart(DSpico 1)
pico_add_extra_outputs(DSpico)
target_link_libraries(DSpico pico_stdlib hardware_pio hardware_dma pico_multicore)
