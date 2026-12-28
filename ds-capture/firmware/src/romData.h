#pragma once

#ifdef KZ_ROM_TABLE
// Key-free build (see romData.S): the ROMs are where the ROM table says (src/kzRomTable.c, filled in before anything
// else runs). Same use as the linker symbols of the normal build: (u32)gDefaultRomSize is the size in bytes.
#ifdef __cplusplus
extern "C" {
#endif
extern const uint8_t* gKzDefaultRom;
extern uint32_t gKzDefaultRomSize;
extern const uint8_t* gKzDsiRom;
extern uint32_t gKzDsiRomSize;
// Runs before main (a constructor, src/kzRomTable.c): returns if the table and its ROMs are good, otherwise reboots
// to the RPI-RP2 drive.
void kz_romTableCheck(void);
#ifdef __cplusplus
}
#endif
#define gDefaultRom ((uint8_t*)gKzDefaultRom)
#define gDefaultRomSize ((uint8_t*)(uintptr_t)gKzDefaultRomSize)
#ifdef DETECT_CONSOLE_TYPE
#define gDsiRom ((uint8_t*)gKzDsiRom)
#define gDsiRomSize ((uint8_t*)(uintptr_t)gKzDsiRomSize)
#endif
#else
extern uint8_t gDefaultRom[];
extern uint8_t gDefaultRomSize[];
#ifdef DETECT_CONSOLE_TYPE
extern uint8_t gDsiRom[];
extern uint8_t gDsiRomSize[];
#endif
#endif
