// Kizuna ROM table: where the key-free capture firmware finds the owner's own ROMs in the DSpico's flash.
// Layout "use in place" (docs/keyfree-dsi-layout.md, option A), for a flash chip of 2 MB or more:
//
//   0x000000-0x000FFF  boot stub: boot2 and the firmware's vector table (first 0x200 bytes of the firmware image),
//                      written by the key-free UF2 (tools/keyfree-uf2.mjs)
//   0x001000-0x1BFFFF  ROM area. Relocator route: the old firmware's bytes stay, the ROMs where they already are.
//                      Merge route (web/merge.js): dsimode.nds at 0x001000, default.nds at 0x0FE000.
//   0x1C0000-0x1FEFFF  key-free firmware (linked at 0x101C0000), at most 252 KB
//   0x1FF000-0x1FFFFF  this table (one 256-byte page used), written last
//
// Table page: "KZROM2\0\0", u32 count (1-4), u32 0, then 4 entries of 16 bytes (u32 kind, u32 flash offset,
// u32 size in bytes, u32 header CRC16 of the ROM at that offset), 0xFF up to 0xFC, then u32 CRC-32 (IEEE) of bytes
// 0x00-0xFB. All little-endian. Unused entries are 0xFF. Same format in firmware/relocator and web/merge.js.
// Holds no key material: only where the ROMs are.
#pragma once
#include <stdint.h>

#define KZT_FLASH_MIN       0x200000u
#define KZT_STUB_OFF        0x000000u
#define KZT_STUB_LEN        0x1000u
#define KZT_ROM_AREA_START  0x001000u
#define KZT_ROM_AREA_END    0x1C0000u
#define KZT_FW_OFF          0x1C0000u
#define KZT_TABLE_OFF       0x1FF000u
#define KZT_FW_MAX          (KZT_TABLE_OFF - KZT_FW_OFF)
#define KZT_TABLE_LEN       0x100u
#define KZT_MAX_ENTRIES     4u
#define KZT_MIN_ROM         0x8000u

#define KZT_KIND_DS         1u      // default.nds: served when the console is a DS or DS Lite
#define KZT_KIND_DSI        2u      // dsimode.nds (WRFU Tester v0.60): served to a DSi, which WRFUxxed takes over

typedef struct
{
    const uint8_t* dsRom;       // the DS ROM, or the DSi ROM when the table has none (DSi-only release)
    uint32_t dsSize;
    const uint8_t* dsiRom;
    uint32_t dsiSize;
    int hasDs;
} kz_roms_t;

#ifdef __cplusplus
extern "C" {
#endif
uint32_t kz_crc32(const uint8_t* p, uint32_t n);
uint16_t kz_crc16(const uint8_t* p, uint32_t n);
// flash: the first 2 MB of flash, as mapped. Returns 0 and fills out if the table is valid and every ROM it names
// passes its checks (and a DSi ROM is among them); otherwise a reason code above 0 (see kzRomTable.c).
int kz_romTableParse(const uint8_t* flash, kz_roms_t* out);
#ifdef __cplusplus
}
#endif
