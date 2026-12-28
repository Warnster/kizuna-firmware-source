.section .flashdata,"a"

#if defined(KZ_ROM_TABLE)
@ Kizuna key-free build (CMake option KZ_ROM_TABLE): the image holds no ROM, and so none of the console keys that come
@ with one. The owner's own dsimode.nds and default.nds stay in flash where the relocator found them or web/merge.js
@ put them; src/kzRomTable.c reads where from the ROM table at boot (gDefaultRom etc. are variables, see romData.h).
@ Such an image can be published; an image with a ROM built in cannot.
#else
.global gDefaultRom
gDefaultRom:
#if defined(KZ_DEFAULT_ROM_FILE)
    .incbin KZ_DEFAULT_ROM_FILE  @ a copy with its DLDI E4 test made strict (CMake option KZ_STRICT_DLDI, #74)
#else
    .incbin "../roms/default.nds"
#endif

gDefaultRomDataEnd:
.global gDefaultRomSize
.equ gDefaultRomSize, gDefaultRomDataEnd - gDefaultRom
#endif

#if defined(DETECT_CONSOLE_TYPE) && !defined(KZ_ROM_TABLE)
.global gDsiRom
gDsiRom:
    .incbin "../roms/dsimode.nds"

gDsiRomDataEnd:
.global gDsiRomSize
.equ gDsiRomSize, gDsiRomDataEnd - gDsiRom
#endif 
.end
