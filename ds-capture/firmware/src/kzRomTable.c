// Kizuna ROM table reader (key-free capture firmware, CMake option KZ_ROM_TABLE). See kzRomTable.h.
//
// The key-free image holds no ROM. The relocator (firmware/relocator) or web/merge.js writes a table at the top of the
// first 2 MB saying where the owner's own dsimode.nds and default.nds lie. Before anything else the firmware reads it
// here. A missing, half-written or wrong table, or a ROM that fails its check, sends the DSpico straight to its RPI-RP2
// drive (BOOTSEL) instead of serving erased or wrong flash to the console. Nothing is ever written.
// Runs from flash (RAM is nearly full), once. Also built on the Mac by firmware/test/rom_table_test.c.
#include <string.h>
#include "kzRomTable.h"

static uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint32_t kz_crc32(const uint8_t* p, uint32_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    while (n--)
    {
        crc ^= *p++;
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}

uint16_t kz_crc16(const uint8_t* p, uint32_t n)        // CRC-16/MODBUS, as in the DS header
{
    uint32_t crc = 0xFFFF;
    while (n--)
    {
        crc ^= *p++;
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return (uint16_t)crc;
}

// Reasons, for the tests: 1 no table, 2 table CRC, 3 count, 4 kind, 5 kind twice, 6 offset/size/alignment,
// 7 ROMs overlap, 8 ROM header, 9 header CRC differs from the table's, 10 no DSi ROM.
int kz_romTableParse(const uint8_t* flash, kz_roms_t* out)
{
    const uint8_t* t = flash + KZT_TABLE_OFF;
    memset(out, 0, sizeof *out);
    if (memcmp(t, "KZROM2\0\0", 8)) return 1;
    if (kz_crc32(t, KZT_TABLE_LEN - 4) != rd32(t + KZT_TABLE_LEN - 4)) return 2;
    uint32_t count = rd32(t + 8);
    if (count < 1 || count > KZT_MAX_ENTRIES) return 3;
    uint32_t lo[KZT_MAX_ENTRIES], hi[KZT_MAX_ENTRIES];
    for (uint32_t i = 0; i < count; i++)
    {
        const uint8_t* e = t + 0x10 + i * 16;
        uint32_t kind = rd32(e), off = rd32(e + 4), size = rd32(e + 8), crc = rd32(e + 12);
        if (kind != KZT_KIND_DS && kind != KZT_KIND_DSI) return 4;
        if ((kind == KZT_KIND_DS && out->hasDs) || (kind == KZT_KIND_DSI && out->dsiRom)) return 5;
        // The firmware reads the ROM by words and rounds its size up to 512: all of that must be in the ROM area.
        uint32_t end = off + ((size + 511) & ~511u);
        if (off & 3 || off < KZT_ROM_AREA_START || size < KZT_MIN_ROM || size > KZT_ROM_AREA_END
            || end > KZT_ROM_AREA_END || end < off) return 6;
        for (uint32_t j = 0; j < i; j++) if (off < hi[j] && lo[j] < end) return 7;
        lo[i] = off; hi[i] = end;
        const uint8_t* h = flash + off;
        if ((h[0x15C] | h[0x15D] << 8) != 0xCF56 || kz_crc16(h, 0x15E) != (uint16_t)(h[0x15E] | h[0x15F] << 8)) return 8;
        if ((uint16_t)crc != (uint16_t)(h[0x15E] | h[0x15F] << 8) || crc >> 16) return 9;
        if (kind == KZT_KIND_DS) { out->dsRom = h; out->dsSize = size; out->hasDs = 1; }
        else { out->dsiRom = h; out->dsiSize = size; }
    }
    if (!out->dsiRom) return 10;
    if (!out->hasDs) { out->dsRom = out->dsiRom; out->dsSize = out->dsiSize; }
    return 0;
}

#ifdef KZ_ROM_TABLE
#include "pico/bootrom.h"
#include "hardware/xosc.h"
#include "hardware/regs/addressmap.h"
#include "romData.h"

// In the scratch Y bank, not main RAM: main RAM is full to the last few bytes in the capture build (main itself runs
// from RAM there), and scratch Y has room left after core 0's stack.
#define KZ_SCRATCH_Y __attribute__((section(".scratch_y.kz_rom_table")))
KZ_SCRATCH_Y const uint8_t* gKzDefaultRom;
KZ_SCRATCH_Y uint32_t gKzDefaultRomSize;
KZ_SCRATCH_Y const uint8_t* gKzDsiRom;
KZ_SCRATCH_Y uint32_t gKzDsiRomSize;

// Runs as a constructor: after the SDK's runtime init (clocks, RAM vector table) and before main, from flash. Called
// from main instead, it would cost main (which runs from RAM) a long-branch veneer and the call: RAM there is too short.
__attribute__((constructor)) void kz_romTableCheck(void)
{
    kz_roms_t r;
    if (kz_romTableParse((const uint8_t*)XIP_BASE, &r) == 0)
    {
        gKzDefaultRom = r.dsRom; gKzDefaultRomSize = r.dsSize;
        gKzDsiRom = r.dsiRom; gKzDsiRomSize = r.dsiSize;
        return;
    }
    xosc_init();                // as tryRebootToBootsel in main.cpp
    reset_usb_boot(0, 0);       // RPI-RP2 drive; does not return
}
#endif
