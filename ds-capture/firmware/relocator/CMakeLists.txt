# Kizuna ROM relocator for the DSpico (see main.c). Builds relocator.uf2, a RAM-only program (no_flash): copying it
# to the RPI-RP2 drive runs it without writing it to flash. Build: tools/build-relocator.sh.
# The result holds no key material and no ROM; tools/build-relocator.sh checks that against firmware/roms/default.nds
# and dsimode.nds when present. ../src/kzRomTable.c: only its table format and CRC (KZ_ROM_TABLE is not defined here).
cmake_minimum_required(VERSION 3.13)
include(pico_sdk_import.cmake)
project(kzreloc C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

add_executable(relocator main.c reloc_core.c ../src/kzRomTable.c)
target_include_directories(relocator PRIVATE ../src)
pico_set_binary_type(relocator no_flash)
target_link_libraries(relocator pico_stdlib hardware_flash)
pico_enable_stdio_usb(relocator 1)
pico_enable_stdio_uart(relocator 0)
target_compile_definitions(relocator PRIVATE
  USBD_MANUFACTURER="Kizuna"
  USBD_PRODUCT="Kizuna ROM relocator"
  PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=0
)
pico_add_extra_outputs(relocator)
