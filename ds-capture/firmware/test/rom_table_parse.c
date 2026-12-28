// Reads a flash image (2 MB, from flash offset 0) with the firmware's own table reader (src/kzRomTable.c) and prints
// what the firmware would use. Used by web/merge.test.mjs on the flash a merged UF2 writes.
//   cc -I../src -o /tmp/rom_table_parse rom_table_parse.c ../src/kzRomTable.c && /tmp/rom_table_parse FLASH.bin
// Prints "ok dsi=<offset>,<size> ds=<offset>,<size> hasDs=<0|1>" or "refused <reason>"; exit status 0 only for ok.
#include <stdio.h>
#include <stdlib.h>
#include "kzRomTable.h"

int main(int argc, char** argv)
{
    if (argc != 2) { fprintf(stderr, "usage: %s FLASH.bin\n", argv[0]); return 2; }
    FILE* f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    uint8_t* flash = malloc(KZT_FLASH_MIN);
    for (uint32_t i = 0; i < KZT_FLASH_MIN; i++) flash[i] = 0xFF;
    size_t n = fread(flash, 1, KZT_FLASH_MIN, f);
    fclose(f);
    (void)n;
    kz_roms_t r;
    int why = kz_romTableParse(flash, &r);
    if (why) { printf("refused %d\n", why); return 1; }
    printf("ok dsi=0x%lx,0x%lx ds=0x%lx,0x%lx hasDs=%d\n", (long)(r.dsiRom - flash), (long)r.dsiSize,
           (long)(r.dsRom - flash), (long)r.dsSize, r.hasDs);
    return 0;
}
