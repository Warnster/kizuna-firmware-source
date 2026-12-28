// Kizuna ROM relocator: the part that does not depend on the RP2040 (also built on the Mac by test/host_test.c).
//
// A DSpico set up for the DSi already holds the owner's own dsimode.nds (WRFU Tester v0.60), and usually default.nds,
// in its flash, built into its current firmware. The key-free capture firmware (CMake option KZ_ROM_TABLE) uses them
// where they are: this finds them and writes the ROM table (firmware/src/kzRomTable.h) that says where. It copies and
// moves nothing, so the keys stay in the ROMs they came in. Layout: docs/keyfree-dsi-layout.md, option A.
//
// Safety: the only flash it ever erases or writes is the table's own sector (0x1FF000), and only after checking that
// the sector holds nothing but erased flash or an earlier table, and that no ROM reaches it. A power cut leaves at worst
// no table (the firmware then goes to the RPI-RP2 drive), and running the relocator again redoes it. Anything
// unexpected (no DSi ROM, the wrong version, two candidates, a ROM where the stub, the firmware or the table go) is
// refused with nothing written.
#pragma once
#include <stdint.h>
#include "kzRomTable.h"

#define KZR_SECTOR      0x1000u         // erase unit
#define KZR_PAGE        0x100u          // program unit
#define KZR_MAX_ROM     0x00800000u     // 8 MB: larger is not a ROM we use
#define KZR_MAX_FOUND   8u
#define KZR_DSI_SIZE    0xFC400u        // WRFU Tester v0.60, the only DSi ROM WRFUxxed works with

// Access to the flash, by offset from its start. read may be called with any offset and length.
typedef struct
{
    void* ctx;
    void (*read)(void* ctx, uint32_t off, uint8_t* dst, uint32_t len);
    void (*erase)(void* ctx, uint32_t off, uint32_t len);                       // off, len: multiples of KZR_SECTOR
    void (*program)(void* ctx, uint32_t off, const uint8_t* src, uint32_t len); // off, len: multiples of KZR_PAGE
} kzr_flash_t;

typedef enum
{
    KZR_WROTE = 0,          // ROMs found where they are, table written
    KZR_ALREADY = 1,        // the same table was already there: nothing written
    KZR_ERR_NO_DSI = 10,    // no WRFU Tester ROM in flash (a DS-only DSpico): use the upload route instead
    KZR_ERR_NO_KEYS = 11,   // a ROM was found but its Blowfish area is empty: it cannot boot a console
    KZR_ERR_TOO_SMALL = 12, // the flash is smaller than 2 MB (or its size could not be read)
    KZR_ERR_VERIFY = 13,    // the table read back different (flash fault)
    KZR_ERR_OVERLAP = 14,   // a ROM lies where the boot stub, the firmware or the table go
    KZR_ERR_WRONG_DSI = 15, // a WRFU Tester ROM, but not v0.60 byte for byte (SHA-1 differs)
    KZR_ERR_AMBIGUOUS = 16, // more than one DS ROM (or DSi ROM): which one to use is not clear
    KZR_ERR_IN_USE = 17,    // the table's sector holds other data: not erased
} kzr_result_t;

typedef struct
{
    uint32_t off, size;     // flash offset, bytes; size 0: none
    char game_code[5];
} kzr_rom_t;

typedef struct
{
    uint32_t flash_size;    // as given
    uint32_t roms_found;    // ROM headers found (not counting ones inside another ROM)
    kzr_rom_t dsi, ds;
    uint32_t bad_at;        // the ROM concerned (OVERLAP, AMBIGUOUS, WRONG_DSI, NO_KEYS, NO_DSI), or flash offset
} kzr_report_t;

// Exposed for the tests.
uint16_t kzr_crc16(const uint8_t* p, uint32_t n);
int kzr_is_rom_header(const uint8_t* h);                    // h: 0x160 bytes; 1 if a plausible DS ROM header
uint32_t kzr_rom_length(const uint8_t* h);                  // h: 0x220 bytes or more; bytes the firmware needs from the ROM
uint32_t kzr_find_rom(const kzr_flash_t* f, uint32_t from, uint32_t to, uint32_t* count);   // offset or ~0u
void kzr_sha1(const kzr_flash_t* f, uint32_t off, uint32_t len, uint8_t* buf, uint8_t out[20]);   // buf: KZR_SECTOR
extern uint8_t kzr_dsi_sha1[20];     // not const: the host test swaps in a made-up ROM's SHA-1

// Does everything. flash_size: from the chip's JEDEC id. buf: KZR_SECTOR bytes of scratch.
kzr_result_t kzr_write_table(const kzr_flash_t* f, uint32_t flash_size, uint8_t* buf, kzr_report_t* rep);
