// Host test of the ROM relocator core (reloc_core.c) and the firmware's table reader (../src/kzRomTable.c), against
// a simulated NOR flash.
//
//   cc -O2 -I.. -I../../src -o /tmp/kzr_test host_test.c ../reloc_core.c ../../src/kzRomTable.c && /tmp/kzr_test
//   ... /tmp/kzr_test --real DSI_IMAGE.bin DS_IMAGE.bin default.nds dsimode.nds KEYFREE.bin
//
// Without arguments it uses made-up ROMs (no real key data). With --real it also runs on real firmware images (a
// DSpico.bin with both ROMs built in, e.g. build-s10-dsi, and one with only default.nds, e.g. build-s9, each placed at
// flash offset 0), checks the table against the owner's ROM files, then lays the key-free firmware (KEYFREE.bin, the
// KZ_ROM_TABLE build linked at 0x101C0000) over it as the bootloader would, and reads the table as the firmware does.
// Those files stay on this Mac: never commit or share them.
//
// The simulated flash enforces what real NOR flash does: erase sets a 4 KB sector to 0xFF, programming can only clear
// bits and here must hit an erased page. It counts any write outside the table's sector (must stay 0) and can be cut
// off after a given number of operations to model a power loss.
#include "reloc_core.h"
#include "kzRomTable.h"
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t* gFlash;
static uint32_t gSize;
static long gOps, gCutAt = -1, gOtherWrites, gBadProgram;
static jmp_buf gCut;

static void op(void) { long n = gOps++; if (gCutAt >= 0 && n == gCutAt) longjmp(gCut, 1); }
static int in_table(uint32_t off, uint32_t len) { return off >= KZT_TABLE_OFF && off + len <= KZT_TABLE_OFF + KZR_SECTOR; }
static void f_read(void* c, uint32_t off, uint8_t* dst, uint32_t len)
{
    (void)c;
    if (off + len > gSize) { fprintf(stderr, "read past the end %x+%x\n", off, len); exit(2); }
    memcpy(dst, gFlash + off, len);
}
static void f_erase(void* c, uint32_t off, uint32_t len)
{
    (void)c;
    if (off % KZR_SECTOR || len % KZR_SECTOR || off + len > gSize) { fprintf(stderr, "bad erase %x+%x\n", off, len); exit(2); }
    if (!in_table(off, len)) gOtherWrites++;
    for (uint32_t s = off; s < off + len; s += KZR_SECTOR) { op(); memset(gFlash + s, 0xFF, KZR_SECTOR); }
}
static void f_program(void* c, uint32_t off, const uint8_t* src, uint32_t len)
{
    (void)c;
    if (off % KZR_PAGE || len % KZR_PAGE || off + len > gSize) { fprintf(stderr, "bad program %x+%x\n", off, len); exit(2); }
    if (!in_table(off, len)) gOtherWrites++;
    for (uint32_t p = off; p < off + len; p += KZR_PAGE)
    {
        op();
        for (uint32_t i = 0; i < KZR_PAGE; i++)
        {
            if (gFlash[p + i] != 0xFF) gBadProgram++;
            gFlash[p + i] &= src[p - off + i];
        }
    }
}
static const kzr_flash_t gF = { 0, f_read, f_erase, f_program };

static int gFails;
#define CHECK(c, ...) do { if (!(c)) { gFails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng = 12345;
static uint8_t rnd(void) { rng = rng * 1103515245u + 12345u; return (uint8_t)(rng >> 16); }
static void w32(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void w16(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; }

// A made-up DS ROM: random content, a "key area" of random bytes, a valid header. wrfu: looks like WRFU Tester.
static uint8_t* make_rom(uint32_t size, int dsi, int keys, int wrfu)
{
    uint8_t* r = malloc(size);
    for (uint32_t i = 0; i < size; i++) r[i] = rnd();
    memset(r, 0, 0x200);
    memcpy(r, wrfu ? "WRFUTESTER\0\0NTRJ01" : "KIZUNATEST\0\0KZTE01", 18);
    r[0x12] = wrfu ? 3 : dsi ? 2 : 0;
    w32(r + 0x20, 0x4000); w32(r + 0x2C, 0x2000);
    w32(r + 0x30, 0x6000); w32(r + 0x3C, 0x1000);
    w32(r + 0x80, size - 0x3000);
    if (dsi || wrfu) { w16(r + 0x92, 1); w32(r + 0x210, size); }
    if (!keys) memset(r + 0x1600, 0, 0x1600);
    w16(r + 0x15C, 0xCF56);
    w16(r + 0x15E, kzr_crc16(r, 0x15E));
    return r;
}

static void fresh(uint32_t size)
{
    free(gFlash); gSize = size; gFlash = malloc(size);
    for (uint32_t i = 0; i < size; i++) gFlash[i] = rnd();     // old firmware code, and whatever else
    if (size > KZT_TABLE_OFF) memset(gFlash + KZT_TABLE_OFF, 0xFF, size - KZT_TABLE_OFF);  // above the image: erased
    gOps = 0; gCutAt = -1; gOtherWrites = gBadProgram = 0;
}

static uint8_t gRealSha[20];
static void use_sha_of(const uint8_t* rom)     // make the made-up WRFU ROM the "right" one
{
    kzr_flash_t mem = gF;
    uint8_t* save = gFlash; uint32_t saveN = gSize; uint8_t buf[KZR_SECTOR];
    gFlash = (uint8_t*)rom; gSize = KZR_DSI_SIZE;
    kzr_sha1(&mem, 0, KZR_DSI_SIZE, buf, kzr_dsi_sha1);
    gFlash = save; gSize = saveN;
}

static void lay_keyfree(const uint8_t* fw, uint32_t n)
{
    // As the bootloader writes the key-free UF2: sector 0 (stub = first 0x200 bytes of the image, rest erased), and
    // the image at 0x1C0000 (its sectors erased first).
    memset(gFlash, 0xFF, KZT_STUB_LEN);
    memcpy(gFlash, fw, 0x200);
    memset(gFlash + KZT_FW_OFF, 0xFF, (n + KZR_SECTOR - 1) & ~(KZR_SECTOR - 1));
    memcpy(gFlash + KZT_FW_OFF, fw, n);
}

static void test_sha1(void)
{
    uint8_t buf[KZR_SECTOR], out[20];
    static const uint8_t abc[20] = { 0xa9,0x99,0x3e,0x36,0x47,0x06,0x81,0x6a,0xba,0x3e,0x25,0x71,0x78,0x50,0xc2,0x6c,0x9c,0xd0,0xd8,0x9d };
    uint8_t* save = gFlash; uint32_t n = gSize;
    gFlash = (uint8_t*)"abc"; gSize = 3; kzr_sha1(&gF, 0, 3, buf, out);
    gFlash = save; gSize = n;
    CHECK(!memcmp(out, abc, 20), "SHA-1 of \"abc\"");
}

static void test_synthetic(void)
{
    uint8_t buf[KZR_SECTOR];
    kzr_report_t rep;
    kz_roms_t roms;
    uint8_t* ds = make_rom(0x88000, 1, 1, 0);
    uint8_t* dsi = make_rom(KZR_DSI_SIZE, 0, 1, 1);
    use_sha_of(dsi);

    // As build-s10-dsi: default.nds at 0xA0DC, dsimode.nds right after it.
    fresh(2u << 20);
    memcpy(gFlash + 0xA0DC, ds, 0x88000);
    memcpy(gFlash + 0x920DC, dsi, KZR_DSI_SIZE);
    uint8_t* before = malloc(gSize); memcpy(before, gFlash, gSize);
    kzr_result_t r = kzr_write_table(&gF, gSize, buf, &rep);
    CHECK(r == KZR_WROTE, "DSi image: result %d", r);
    CHECK(rep.dsi.off == 0x920DC && rep.dsi.size == KZR_DSI_SIZE && rep.ds.off == 0xA0DC && rep.ds.size == kzr_rom_length(ds), "found");
    CHECK(gOtherWrites == 0 && gBadProgram == 0 && !memcmp(before, gFlash, KZT_TABLE_OFF), "wrote outside the table");
    CHECK(kz_romTableParse(gFlash, &roms) == 0 && roms.dsiRom == gFlash + 0x920DC && roms.dsRom == gFlash + 0xA0DC
          && roms.hasDs && roms.dsiSize == KZR_DSI_SIZE, "firmware reads the table");
    long ops = gOps;
    CHECK(kzr_write_table(&gF, gSize, buf, &rep) == KZR_ALREADY && gOps == ops, "second run writes nothing");

    // A different (older) table is replaced; a damaged one too.
    gFlash[KZT_TABLE_OFF + 0x20] ^= 0x40;
    CHECK(kz_romTableParse(gFlash, &roms) == 2, "damaged table refused by the firmware");
    CHECK(kzr_write_table(&gF, gSize, buf, &rep) == KZR_WROTE && kz_romTableParse(gFlash, &roms) == 0, "damaged table rewritten");

    // Power lost after every possible number of flash operations: either no valid table, or the right one; a rerun
    // always ends with the right one.
    uint8_t good[KZT_TABLE_LEN]; memcpy(good, gFlash + KZT_TABLE_OFF, KZT_TABLE_LEN);
    int cutsOk = 1;
    for (long cut = 0; cut < 3; cut++)
    {
        memset(gFlash + KZT_TABLE_OFF, 0xFF, KZR_SECTOR); memcpy(gFlash + KZT_TABLE_OFF, "KZROM2\0\0", 8);   // stale table
        gOps = 0; gCutAt = cut;
        if (!setjmp(gCut)) kzr_write_table(&gF, gSize, buf, &rep);
        gCutAt = -1;
        int p = kz_romTableParse(gFlash, &roms);
        if (p != 0 && p != 1 && p != 2) { cutsOk = 0; printf("  cut at %ld: parse %d\n", cut, p); }
        if (p == 0 && memcmp(gFlash + KZT_TABLE_OFF, good, KZT_TABLE_LEN)) { cutsOk = 0; printf("  cut at %ld: wrong table\n", cut); }
        gBadProgram = 0;
        r = kzr_write_table(&gF, gSize, buf, &rep);
        if ((r != KZR_WROTE && r != KZR_ALREADY) || memcmp(gFlash + KZT_TABLE_OFF, good, KZT_TABLE_LEN) || gBadProgram)
        { cutsOk = 0; printf("  cut at %ld: rerun gave %d\n", cut, r); }
    }
    CHECK(cutsOk, "power-loss cases");

    // DSi only (no default.nds): valid; the firmware serves the DSi ROM to a DS too.
    fresh(2u << 20);
    memcpy(gFlash + 0x20000, dsi, KZR_DSI_SIZE);
    CHECK(kzr_write_table(&gF, gSize, buf, &rep) == KZR_WROTE && !rep.ds.size, "DSi ROM only");
    CHECK(kz_romTableParse(gFlash, &roms) == 0 && !roms.hasDs && roms.dsRom == roms.dsiRom, "DSi-only table");
    free(before); free(ds); free(dsi);
    printf("synthetic DSi image, DSi-only image, power cuts: %s\n", gFails ? "see failures" : "ok");
}

// Expect a refusal with nothing written and the flash unchanged.
static void refused(kzr_result_t want, const char* what)
{
    uint8_t buf[KZR_SECTOR]; kzr_report_t rep;
    uint8_t* before = malloc(gSize); memcpy(before, gFlash, gSize);
    gOps = 0;
    kzr_result_t r = kzr_write_table(&gF, gSize, buf, &rep);
    CHECK(r == want && gOps == 0 && !memcmp(before, gFlash, gSize), "%s: result %d (want %d), %ld writes", what, r, want, gOps);
    free(before);
}

static void test_refusals(void)
{
    uint8_t* ds = make_rom(0x88000, 1, 1, 0);
    uint8_t* dsi = make_rom(KZR_DSI_SIZE, 0, 1, 1);
    use_sha_of(dsi);
    fresh(2u << 20); refused(KZR_ERR_NO_DSI, "no ROM at all");
    fresh(2u << 20); memcpy(gFlash + 0x9B5C, ds, 0x88000); refused(KZR_ERR_NO_DSI, "DS ROM only (build-s9-like)");
    fresh(1u << 20); refused(KZR_ERR_TOO_SMALL, "1 MB flash");
    fresh(2u << 20); memcpy(gFlash + 0xD0000, dsi, KZR_DSI_SIZE); refused(KZR_ERR_OVERLAP, "DSi ROM running into the firmware area");
    fresh(2u << 20); memcpy(gFlash + 0x200, ds, 0x88000); memcpy(gFlash + 0x92000, dsi, KZR_DSI_SIZE);
    refused(KZR_ERR_OVERLAP, "ROM in the boot stub's sector");
    fresh(2u << 20); memcpy(gFlash + 0x9000, dsi, KZR_DSI_SIZE); memcpy(gFlash + 0x1C8000, ds, 0x30000);
    refused(KZR_ERR_OVERLAP, "ROM in the firmware area");
    fresh(2u << 20); memcpy(gFlash + 0x1000, ds, 0x88000); memcpy(gFlash + 0x89000, ds, 0x88000); memcpy(gFlash + 0x111000, ds, 0x88000);
    refused(KZR_ERR_AMBIGUOUS, "two DS ROMs");      // (and no DSi: AMBIGUOUS is found first)
    fresh(2u << 20); memcpy(gFlash + 0xA0DC, ds, 0x88000); memcpy(gFlash + 0x920DC, dsi, KZR_DSI_SIZE);
    gFlash[0x920DC + 0x9000] ^= 1;
    refused(KZR_ERR_WRONG_DSI, "WRFU Tester, one byte different");
    fresh(2u << 20); memcpy(gFlash + 0xA0DC, ds, 0x88000); memcpy(gFlash + 0x920DC, dsi, KZR_DSI_SIZE);
    gFlash[KZT_TABLE_OFF + 0x800] = 0x12;
    refused(KZR_ERR_IN_USE, "other data in the table's sector");
    uint8_t* nokeys = make_rom(KZR_DSI_SIZE, 0, 0, 1); use_sha_of(nokeys);
    fresh(2u << 20); memcpy(gFlash + 0x20000, nokeys, KZR_DSI_SIZE); refused(KZR_ERR_NO_KEYS, "DSi ROM without Blowfish tables");
    uint8_t* bad = make_rom(0x88000, 1, 1, 0); bad[0x20] ^= 1;          // broken header CRC: not a ROM at all
    use_sha_of(dsi);
    fresh(2u << 20); memcpy(gFlash + 0x1000, bad, 0x88000); refused(KZR_ERR_NO_DSI, "header with a broken CRC");
    free(ds); free(dsi); free(nokeys); free(bad);
    printf("refusals: %s\n", gFails ? "see failures" : "ok");
}

static uint8_t* load(const char* path, uint32_t* n)
{
    FILE* fp = fopen(path, "rb");
    if (!fp) { perror(path); exit(2); }
    fseek(fp, 0, SEEK_END); *n = ftell(fp); fseek(fp, 0, SEEK_SET);
    uint8_t* d = malloc(*n);
    if (fread(d, 1, *n, fp) != *n) exit(2);
    fclose(fp);
    return d;
}

static void put_image(const uint8_t* img, uint32_t n)
{
    // A DSpico that has only ever had this image: the rest of the 2 MB is erased.
    free(gFlash); gSize = 2u << 20; gFlash = malloc(gSize); memset(gFlash, 0xFF, gSize);
    memcpy(gFlash, img, n);
    gOps = 0; gCutAt = -1; gOtherWrites = gBadProgram = 0;
}

static void test_real(char** a)
{
    uint32_t dsiImgN, dsImgN, dsN, dsiN, fwN;
    uint8_t* dsiImg = load(a[0], &dsiImgN); uint8_t* dsImg = load(a[1], &dsImgN);
    uint8_t* ds = load(a[2], &dsN); uint8_t* dsi = load(a[3], &dsiN); uint8_t* fw = load(a[4], &fwN);
    memcpy(kzr_dsi_sha1, gRealSha, 20);
    uint8_t buf[KZR_SECTOR]; kzr_report_t rep; kz_roms_t roms;

    { uint8_t s[20]; uint8_t* save = gFlash; uint32_t n = gSize; gFlash = dsi; gSize = dsiN;
      kzr_sha1(&gF, 0, dsiN, buf, s); gFlash = save; gSize = n;
      CHECK(dsiN == KZR_DSI_SIZE && !memcmp(s, kzr_dsi_sha1, 20), "dsimode.nds is WRFU Tester v0.60 (relocator's SHA-1)"); }
    CHECK(fwN <= KZT_FW_MAX, "key-free firmware is %u bytes: more than the %u below the table", fwN, KZT_FW_MAX);

    // 1. DSi image, relocator first, then the key-free firmware.
    put_image(dsiImg, dsiImgN);
    kzr_result_t r = kzr_write_table(&gF, gSize, buf, &rep);
    CHECK(r == KZR_WROTE && gOtherWrites == 0 && !memcmp(gFlash, dsiImg, dsiImgN), "DSi image: result %d, flash outside the table changed?", r);
    printf("real DSi image: result %d, DSi ROM %.4s at 0x%x (%x bytes), DS ROM %.4s at 0x%x (%x bytes), %u ROM(s) found\n",
           r, rep.dsi.game_code, rep.dsi.off, rep.dsi.size, rep.ds.game_code, rep.ds.off, rep.ds.size, rep.roms_found);
    CHECK(!memcmp(gFlash + rep.dsi.off, dsi, dsiN) && rep.dsi.size == dsiN, "the table's DSi ROM is dsimode.nds, byte for byte");
    uint32_t cmpDs = rep.ds.size < dsN ? rep.ds.size : dsN;
    CHECK(rep.ds.size >= 0x8000 && !memcmp(gFlash + rep.ds.off, ds, cmpDs), "the table's DS ROM is default.nds (%x of %x bytes)", rep.ds.size, dsN);
    uint8_t table[KZT_TABLE_LEN]; memcpy(table, gFlash + KZT_TABLE_OFF, KZT_TABLE_LEN);
    lay_keyfree(fw, fwN);
    CHECK(kz_romTableParse(gFlash, &roms) == 0 && roms.dsiRom == gFlash + rep.dsi.off && roms.dsRom == gFlash + rep.ds.off,
          "firmware reads the table after the key-free firmware went on");
    CHECK(!memcmp(roms.dsiRom, dsi, dsiN) && !memcmp(roms.dsRom, ds, cmpDs), "ROMs intact after the key-free firmware went on");
    long ops = gOps;
    CHECK(kzr_write_table(&gF, gSize, buf, &rep) == KZR_ALREADY && gOps == ops, "relocator again: already, nothing written");
    printf("  then the key-free firmware (%u bytes at 0x%x + stub): firmware finds both ROMs: %s\n", fwN, KZT_FW_OFF, gFails ? "see failures" : "ok");

    // 2. The other order: key-free firmware first (it boots to the RPI-RP2 drive: no table), then the relocator.
    put_image(dsiImg, dsiImgN);
    lay_keyfree(fw, fwN);
    CHECK(kz_romTableParse(gFlash, &roms) == 1, "no table yet: the firmware would go to the RPI-RP2 drive");
    r = kzr_write_table(&gF, gSize, buf, &rep);
    CHECK(r == KZR_WROTE && !memcmp(gFlash + KZT_TABLE_OFF, table, KZT_TABLE_LEN) && kz_romTableParse(gFlash, &roms) == 0,
          "key-free firmware first, then the relocator: result %d, same table", r);
    printf("  key-free firmware first, relocator second: same table: %s\n", gFails ? "see failures" : "ok");

    // 3. DS-only image (build-s9): refused, nothing written.
    put_image(dsImg, dsImgN);
    refused(KZR_ERR_NO_DSI, "real DS-only image");
    printf("real DS-only image: refused with result %d, nothing written: %s\n", KZR_ERR_NO_DSI, gFails ? "see failures" : "ok");
    free(dsiImg); free(dsImg); free(ds); free(dsi); free(fw);
}

int main(int argc, char** argv)
{
    memcpy(gRealSha, kzr_dsi_sha1, 20);
    test_sha1();
    test_synthetic();
    test_refusals();
    if (argc >= 7 && !strcmp(argv[1], "--real")) test_real(argv + 2);
    else if (argc > 1) { fprintf(stderr, "usage: %s [--real DSI_IMAGE.bin DS_IMAGE.bin default.nds dsimode.nds KEYFREE.bin]\n", argv[0]); return 2; }
    printf(gFails ? "%d FAILED\n" : "all passed\n", gFails);
    return gFails != 0;
}
