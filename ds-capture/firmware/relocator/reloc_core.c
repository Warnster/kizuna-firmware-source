// Kizuna ROM relocator, device-independent part. See reloc_core.h. Written for Kizuna, 14 December 2026; table
// version (option A, ROMs used in place) 22 December 2026.
// Contains no key material: it only checks that a found ROM's Blowfish area is filled in, and compares the DSi ROM
// with a SHA-1 (of a file, not a key).
#include "reloc_core.h"
#include <string.h>

static uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t max32(uint32_t a, uint32_t b) { return a > b ? a : b; }

uint16_t kzr_crc16(const uint8_t* p, uint32_t n)       // CRC-16/MODBUS, as in the DS header (GBATEK)
{
    uint16_t crc = 0xFFFF;
    while (n--)
    {
        crc ^= *p++;
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc;
}

// A DS ROM header: the Nintendo logo's checksum field (0x15C) is 0xCF56 in every bootable ROM, and the header
// checksum (0x15E) covers bytes 0-0x15D.
int kzr_is_rom_header(const uint8_t* h)
{
    return rd16(h + 0x15C) == 0xCF56 && rd16(h + 0x15E) == kzr_crc16(h, 0x15E);
}

// How much of the ROM the firmware may be asked for. The firmware serves everything up to the ROM's size; the header
// says where each part ends. For a DSi-enhanced ROM (unit code bit 1) the DSi area starts at u16 0x92 x 512 KB and
// holds the TWL Blowfish tables and secure area in its first 32 KB (firmware/src/ntrCardRomNorm.c, ntrCardRomSecure.c).
// Copying more than needed does no harm; copying less would.
uint32_t kzr_rom_length(const uint8_t* h)
{
    uint32_t n = 0x8000;                                  // header, key tables, secure area: always there
    n = max32(n, rd32(h + 0x80));                         // total used ROM size
    n = max32(n, rd32(h + 0x20) + rd32(h + 0x2C));        // ARM9 binary
    n = max32(n, rd32(h + 0x30) + rd32(h + 0x3C));        // ARM7 binary
    n = max32(n, rd32(h + 0x40) + rd32(h + 0x44));        // file name table
    n = max32(n, rd32(h + 0x48) + rd32(h + 0x4C));        // file allocation table
    if (rd32(h + 0x68)) n = max32(n, rd32(h + 0x68) + ((h[0x12] & 2) ? 0x23C0 : 0x840));   // banner
    if (h[0x12] & 2)
    {
        uint32_t twl = rd16(h + 0x92) * 0x80000u;
        if (twl) n = max32(n, twl + 0x8000);
        n = max32(n, rd32(h + 0x210));                    // total used size including the DSi area
        n = max32(n, rd32(h + 0x1C0) + rd32(h + 0x1CC));  // ARM9i binary
        n = max32(n, rd32(h + 0x1D0) + rd32(h + 0x1DC));  // ARM7i binary
    }
    if (n > KZR_MAX_ROM) n = KZR_MAX_ROM;
    return (n + 511) & ~511u;                             // the firmware rounds the same way
}

// The NTR Blowfish tables the firmware uses: P array at 0x1600 (72 bytes), S boxes at 0x1C00 (4 KB). Real tables are
// random-looking; an empty one is zeros or 0xFF. This checks only that, and keeps nothing.
static int keys_present(const kzr_flash_t* f, uint32_t rom, uint8_t* buf)
{
    f->read(f->ctx, rom + 0x1600, buf, 72);
    uint32_t z = 0, ff = 0;
    for (int i = 0; i < 72; i++) { z += buf[i] == 0; ff += buf[i] == 0xFF; }
    if (z > 8 || ff > 8) return 0;
    f->read(f->ctx, rom + 0x1C00, buf, KZR_SECTOR);
    z = ff = 0;
    for (uint32_t i = 0; i < KZR_SECTOR; i++) { z += buf[i] == 0; ff += buf[i] == 0xFF; }
    return z <= 64 && ff <= 64;
}

uint32_t kzr_find_rom(const kzr_flash_t* f, uint32_t from, uint32_t to, uint32_t* count)
{
    uint8_t hdr[0x160];
    uint8_t chunk[256 + 2];
    uint32_t found = ~0u, n = 0;
    from = (from + 3) & ~3u;
    for (uint32_t base = from; base + 0x300 <= to; base += 256)
    {
        uint32_t len = to - base - 0x160 < 256 ? to - base - 0x160 : 256;   // candidates whose header fits below `to`
        f->read(f->ctx, base + 0x15C, chunk, len + 2);
        for (uint32_t i = 0; i < len; i += 4)
        {
            if (chunk[i] != 0x56 || chunk[i + 1] != 0xCF) continue;
            f->read(f->ctx, base + i, hdr, sizeof hdr);
            if (!kzr_is_rom_header(hdr)) continue;
            if (found == ~0u) found = base + i;
            n++;
        }
    }
    if (count) *count = n;
    return found;
}

// ---- SHA-1 (FIPS 180-4), over flash, a sector at a time ----

uint8_t kzr_dsi_sha1[20] = { 0x2d, 0x65, 0xfb, 0x7a, 0x0c, 0x62, 0xa4, 0xf0, 0x89, 0x54,
                                   0xb9, 0x8c, 0x95, 0xf4, 0x2b, 0x80, 0x4f, 0xcc, 0xfd, 0x26 };

static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void sha1_block(uint32_t h[5], const uint8_t* p)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++)
    {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void kzr_sha1(const kzr_flash_t* f, uint32_t off, uint32_t len, uint8_t* buf, uint8_t out[20])
{
    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    uint32_t done = 0;
    while (len - done >= 64)
    {
        uint32_t n = len - done < KZR_SECTOR ? (len - done) & ~63u : KZR_SECTOR;
        f->read(f->ctx, off + done, buf, n);
        for (uint32_t i = 0; i < n; i += 64) sha1_block(h, buf + i);
        done += n;
    }
    uint8_t last[128];
    uint32_t rest = len - done;
    memset(last, 0, sizeof last);
    if (rest) f->read(f->ctx, off + done, last, rest);
    last[rest] = 0x80;
    uint32_t total = rest + 9 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) last[total - 1 - i] = (uint8_t)(bits >> (8 * i));
    sha1_block(h, last);
    if (total == 128) sha1_block(h, last + 64);
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

// ---- The table ----

static void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void table_page(uint8_t* t, const kzr_report_t* rep, const uint16_t crc[2])
{
    memset(t, 0xFF, KZT_TABLE_LEN);
    memcpy(t, "KZROM2\0\0", 8);
    uint32_t n = 0;
    const kzr_rom_t* roms[2] = { &rep->dsi, &rep->ds };
    const uint32_t kinds[2] = { KZT_KIND_DSI, KZT_KIND_DS };
    for (int i = 0; i < 2; i++)
    {
        if (!roms[i]->size) continue;
        uint8_t* e = t + 0x10 + n * 16;
        wr32(e, kinds[i]); wr32(e + 4, roms[i]->off); wr32(e + 8, roms[i]->size); wr32(e + 12, crc[i]);
        n++;
    }
    wr32(t + 8, n); wr32(t + 12, 0);
    wr32(t + KZT_TABLE_LEN - 4, kz_crc32(t, KZT_TABLE_LEN - 4));
}

static int is_wrfu_tester(const uint8_t* h) { return !memcmp(h + 0x0C, "NTRJ", 4) && h[0x12] == 3; }

kzr_result_t kzr_write_table(const kzr_flash_t* f, uint32_t flash_size, uint8_t* buf, kzr_report_t* rep)
{
    memset(rep, 0, sizeof *rep);
    rep->flash_size = flash_size;
    if (flash_size < KZT_FLASH_MIN) return KZR_ERR_TOO_SMALL;

    // 1. Every ROM header in flash, from just after boot2 to the end of the first 2 MB. Headers inside a ROM already
    //    accepted are part of that ROM. The firmware area and the table may hold none at all.
    uint32_t at[KZR_MAX_FOUND], len[KZR_MAX_FOUND], n = 0;
    uint16_t hcrc[KZR_MAX_FOUND];
    uint8_t* h = buf;
    for (uint32_t a = kzr_find_rom(f, 0x100, KZT_FLASH_MIN, 0); a != ~0u; a = kzr_find_rom(f, a + 4, KZT_FLASH_MIN, 0))
    {
        if (n && a < at[n - 1] + len[n - 1]) continue;
        rep->roms_found++;
        if (n == KZR_MAX_FOUND) { rep->bad_at = a; return KZR_ERR_AMBIGUOUS; }
        f->read(f->ctx, a, h, 0x300);
        at[n] = a;
        len[n] = is_wrfu_tester(h) ? KZR_DSI_SIZE : kzr_rom_length(h);
        hcrc[n] = (uint16_t)(h[0x15E] | h[0x15F] << 8);
        n++;
    }

    // 2. Sort them out: the DSi ROM is WRFU Tester v0.60, byte for byte; any other ROM is the DS ROM.
    int dsi = -1, ds = -1;
    for (uint32_t i = 0; i < n; i++)
    {
        // No ROM may lie in the boot stub's sector, reach the firmware, or run past the ROM area.
        if (at[i] < KZT_ROM_AREA_START || at[i] + len[i] > KZT_ROM_AREA_END || at[i] & 3)
        { rep->bad_at = at[i]; return KZR_ERR_OVERLAP; }
        f->read(f->ctx, at[i], h, 0x160);
        if (is_wrfu_tester(h))
        {
            if (dsi >= 0) { rep->bad_at = at[i]; return KZR_ERR_AMBIGUOUS; }
            uint8_t sum[20];
            kzr_sha1(f, at[i], KZR_DSI_SIZE, buf, sum);
            if (memcmp(sum, kzr_dsi_sha1, 20)) { rep->bad_at = at[i]; return KZR_ERR_WRONG_DSI; }
            dsi = (int)i;
        }
        else
        {
            if (ds >= 0) { rep->bad_at = at[i]; return KZR_ERR_AMBIGUOUS; }
            ds = (int)i;
        }
    }
    if (dsi < 0) { if (ds >= 0) rep->bad_at = at[ds]; return KZR_ERR_NO_DSI; }
    rep->dsi.off = at[dsi]; rep->dsi.size = len[dsi];
    f->read(f->ctx, at[dsi] + 0x0C, (uint8_t*)rep->dsi.game_code, 4);
    if (!keys_present(f, at[dsi], buf)) { rep->bad_at = at[dsi]; return KZR_ERR_NO_KEYS; }
    uint16_t crc[2] = { hcrc[dsi], 0 };
    if (ds >= 0)
    {
        rep->ds.off = at[ds]; rep->ds.size = len[ds];
        f->read(f->ctx, at[ds] + 0x0C, (uint8_t*)rep->ds.game_code, 4);
        if (!keys_present(f, at[ds], buf)) { rep->bad_at = at[ds]; return KZR_ERR_NO_KEYS; }
        crc[1] = hcrc[ds];
    }

    // 3. The table. Unchanged: leave the flash alone. Otherwise its sector may hold only erased flash or a table.
    uint8_t* page = buf;
    uint8_t* old = buf + KZT_TABLE_LEN;
    table_page(page, rep, crc);
    f->read(f->ctx, KZT_TABLE_OFF, old, KZT_TABLE_LEN);
    if (!memcmp(page, old, KZT_TABLE_LEN))
    {
        int rest = 1;   // and the rest of the sector erased, as we leave it
        for (uint32_t o = KZT_TABLE_LEN; o < KZR_SECTOR && rest; o += KZT_TABLE_LEN)
        {
            f->read(f->ctx, KZT_TABLE_OFF + o, old, KZT_TABLE_LEN);
            for (uint32_t i = 0; i < KZT_TABLE_LEN; i++) if (old[i] != 0xFF) { rest = 0; break; }
        }
        if (rest) return KZR_ALREADY;
    }
    for (uint32_t o = 0; o < KZR_SECTOR; o += KZT_TABLE_LEN)
    {
        f->read(f->ctx, KZT_TABLE_OFF + o, old, KZT_TABLE_LEN);
        int erased = 1;
        for (uint32_t i = 0; i < KZT_TABLE_LEN; i++) if (old[i] != 0xFF) { erased = 0; break; }
        if (!erased && !(o == 0 && !memcmp(old, "KZROM2\0\0", 8))) { rep->bad_at = KZT_TABLE_OFF + o; return KZR_ERR_IN_USE; }
    }
    f->erase(f->ctx, KZT_TABLE_OFF, KZR_SECTOR);
    f->program(f->ctx, KZT_TABLE_OFF, page, KZT_TABLE_LEN);
    f->read(f->ctx, KZT_TABLE_OFF, old, KZT_TABLE_LEN);
    if (memcmp(page, old, KZT_TABLE_LEN)) { rep->bad_at = KZT_TABLE_OFF; return KZR_ERR_VERIFY; }
    return KZR_WROTE;
}
