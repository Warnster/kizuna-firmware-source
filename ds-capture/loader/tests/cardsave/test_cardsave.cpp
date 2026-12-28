// Host test for the loader's card save setup (#154): the loader's own FatFs (arm7/source/fat) and CardSaveFile.cpp
// run on an in-memory FAT32 image shaped like a macOS-written card: FSInfo free count and next-free hint unset, free
// space in pieces. Free space is shaped with bad-cluster marks (0x0FFFFFF7), which fsck accepts.
//
// Checks: a first start with no save makes a full 0xFF save the loader's 29-word cluster table can map; a failure
// deletes the file it created and gives every cluster back (no 0-byte save, no orphaned clusters).
//
// make -C loader/tests/cardsave        (runs fsck_msdos -n on each image too when /sbin/fsck_msdos exists)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "fat/ff.h"
#include "fat/diskio.h"
#include "loader/CardSaveFile.h"

// ---- disk -------------------------------------------------------------------------------------------------------

static std::vector<uint8_t> gImg;

extern "C" DSTATUS disk_status(BYTE) { return 0; }
extern "C" DSTATUS disk_initialize(BYTE) { return 0; }
extern "C" DRESULT disk_read(BYTE, BYTE* b, DWORD s, UINT c)
{
    if ((size_t)(s + c) * 512 > gImg.size()) return RES_PARERR;
    memcpy(b, &gImg[(size_t)s * 512], c * 512);
    return RES_OK;
}
extern "C" DRESULT disk_write(BYTE, const BYTE* b, DWORD s, UINT c)
{
    if ((size_t)(s + c) * 512 > gImg.size()) return RES_PARERR;
    memcpy(&gImg[(size_t)s * 512], b, c * 512);
    return RES_OK;
}
extern "C" DRESULT disk_ioctl(BYTE, BYTE, void*) { return RES_OK; }

// ---- FAT32 image ------------------------------------------------------------------------------------------------

struct Geo { uint32_t csize, rsvd, fatsz, nclst, dataStart; };
static Geo gGeo;

static void put16(uint32_t o, uint16_t v) { gImg[o] = v; gImg[o + 1] = v >> 8; }
static void put32(uint32_t o, uint32_t v) { for (int i = 0; i < 4; i++) gImg[o + i] = v >> (8 * i); }
static uint32_t get32(uint32_t o) { return gImg[o] | gImg[o + 1] << 8 | gImg[o + 2] << 16 | (uint32_t)gImg[o + 3] << 24; }

static void setFat(uint32_t clst, uint32_t v)
{
    for (int f = 0; f < 2; f++)
        put32((gGeo.rsvd + f * gGeo.fatsz) * 512 + clst * 4, v);
}
static uint32_t getFat(uint32_t clst) { return get32(gGeo.rsvd * 512 + clst * 4) & 0x0FFFFFFF; }

static void format(uint32_t totalSectors, uint32_t csize)
{
    gImg.assign((size_t)totalSectors * 512, 0);
    Geo g{ csize, 32, 1, 0, 0 };
    for (;;)
    {
        uint32_t ncl = (totalSectors - g.rsvd - 2 * g.fatsz) / csize;
        uint32_t need = ((ncl + 2) * 4 + 511) / 512;
        if (need <= g.fatsz) { g.nclst = ncl; break; }
        g.fatsz = need;
    }
    g.dataStart = g.rsvd + 2 * g.fatsz;
    gGeo = g;
    const uint8_t jmp[3] = { 0xEB, 0x58, 0x90 };
    for (uint32_t base : { 0u, 6u * 512 })
    {
        memcpy(&gImg[base], jmp, 3);
        memcpy(&gImg[base + 3], "MSDOS5.0", 8);
        put16(base + 11, 512); gImg[base + 13] = csize; put16(base + 14, g.rsvd); gImg[base + 16] = 2;
        gImg[base + 21] = 0xF8; put16(base + 24, 32); put16(base + 26, 64); put32(base + 32, totalSectors);
        put32(base + 36, g.fatsz); put32(base + 44, 2); put16(base + 48, 1); put16(base + 50, 6);
        gImg[base + 64] = 0x80; gImg[base + 66] = 0x29; put32(base + 67, 0x4B5A3154);
        memcpy(&gImg[base + 71], "NO NAME    FAT32   ", 19);
        gImg[base + 510] = 0x55; gImg[base + 511] = 0xAA;
    }
    for (uint32_t base : { 1u * 512, 7u * 512 })
    {
        put32(base, 0x41615252); put32(base + 484, 0x61417272);
        put32(base + 488, 0xFFFFFFFF); put32(base + 492, 0xFFFFFFFF); // macOS-like: unset
        put32(base + 508, 0xAA550000);
    }
    setFat(0, 0x0FFFFFF8); setFat(1, 0x0FFFFFFF); setFat(2, 0x0FFFFFFF); // root directory
}

static void setFsInfo(uint32_t freeCount, uint32_t nextFree)
{
    put32(512 + 488, freeCount); put32(512 + 492, nextFree);
}

static uint32_t lastCluster() { return gGeo.nclst + 1; }
static void markBad(uint32_t from, uint32_t to) { for (uint32_t c = from; c <= to; c++) setFat(c, 0x0FFFFFF7); }
// Bad clusters everywhere except free runs of `freeRun` every `freeRun + badRun` clusters, in [from, to]
static void pattern(uint32_t from, uint32_t to, uint32_t freeRun, uint32_t badRun)
{
    for (uint32_t c = from; c <= to; c++)
        if ((c - from) % (freeRun + badRun) >= freeRun)
            setFat(c, 0x0FFFFFF7);
}
static uint32_t countFree()
{
    uint32_t n = 0;
    for (uint32_t c = 2; c <= lastCluster(); c++)
        if (getFat(c) == 0) n++;
    return n;
}

// ---- checks -----------------------------------------------------------------------------------------------------

static int gFails = 0, gChecks = 0, gFscks = 0;
#define CHECK(cond, ...) do { gChecks++; if (!(cond)) { gFails++; printf("  FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const char* kSave = "fat:/kizuna/heartgold-us.sav";
static const FSIZE_t kSaveSize = 512 * 1024;
static const UINT kTableWords = 29; // save_file_info_t::clusterMap

static FATFS gFs;
static void mount() { FRESULT r = f_mount(&gFs, "fat:", 1); if (r != FR_OK) { printf("mount failed %d\n", r); exit(2); } }
static void unmount() { f_unmount("fat:"); }

// The loader's SetupCardSave, file side
static FRESULT setupSave(FSIZE_t size)
{
    FIL file;
    memset(&file, 0, sizeof(file));
    card_save_file_state_t state;
    static DWORD table[kTableWords];
    FRESULT r = OpenAndExpandCardSaveFile(&file, kSave, size, 0xFF, &state);
    if (r == FR_OK)
        r = MakeCardSaveClusterTable(&file, table, kTableWords);
    if (r != FR_OK)
    {
        AbandonCardSaveFile(&file, kSave, &state);
        return r;
    }
    return f_close(&file);
}

struct FileFacts { bool exists; FSIZE_t size; uint32_t fragments; bool allFF; size_t firstNonFF; };
static FileFacts inspect(const char* path)
{
    FileFacts ff{ false, 0, 0, true, (size_t)-1 };
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return ff;
    ff.exists = true;
    ff.size = f_size(&f);
    static std::vector<uint8_t> buf;
    buf.resize(ff.size);
    UINT br = 0;
    if (ff.size) f_read(&f, buf.data(), ff.size, &br);
    for (size_t i = 0; i < br; i++)
        if (buf[i] != 0xFF) { ff.allFF = false; ff.firstNonFF = i; break; }
    static DWORD tbl[4096];
    tbl[0] = 4096; f.cltbl = tbl;
    if (ff.size && f_lseek(&f, CREATE_LINKMAP) == FR_OK) ff.fragments = (tbl[0] - 1) / 2;
    f.cltbl = nullptr;
    f_close(&f);
    return ff;
}

static void fsck(const char* name)
{
    if (access("/sbin/fsck_msdos", X_OK) != 0) return;
    std::string path = std::string("out/") + name + ".img";
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    fwrite(gImg.data(), 1, gImg.size(), f);
    fclose(f);
    std::string cmd = "/sbin/fsck_msdos -n '" + path + "' 2>&1";
    FILE* p = popen(cmd.c_str(), "r");
    char line[512]; std::string out;
    while (fgets(line, sizeof line, p)) out += line;
    int st = pclose(p);
    gFscks++;
    bool orphans = out.find("orphan") != std::string::npos && out.find("Found") != std::string::npos;
    bool bad = out.find("Invalid") != std::string::npos || out.find("Lost") != std::string::npos ||
        out.find("Cluster chain") != std::string::npos;
    CHECK(!orphans && !bad && WIFEXITED(st) && WEXITSTATUS(st) == 0, "fsck_msdos on %s:\n%s", path.c_str(), out.c_str());
    unlink(path.c_str());
}

static uint32_t clustersFor(FSIZE_t size)
{
    uint32_t cl = gGeo.csize * 512;
    return (uint32_t)((size + cl - 1) / cl);
}

// ---- cases ------------------------------------------------------------------------------------------------------

// The #154 card: free space starts in single-cluster holes (more than the table's 14 fragments' worth), with a big
// free area after it. The old code grew the file through the holes and failed the cluster table.
static void caseHolesThenSpace(uint32_t csize, uint32_t sectors)
{
    printf("holes then space, %u-byte clusters\n", csize * 512);
    format(sectors, csize);
    pattern(3, 3 + 4 * clustersFor(kSaveSize), 1, 1);
    mount(); f_mkdir("fat:/kizuna"); unmount();
    uint32_t freeBefore = countFree();
    mount();
    FRESULT r = setupSave(kSaveSize);
    CHECK(r == FR_OK, "setup %d", r);
    FileFacts ff = inspect(kSave);
    unmount();
    CHECK(ff.exists && ff.size == kSaveSize, "size %llu", (unsigned long long)ff.size);
    CHECK(ff.allFF, "non-FF at %zu", ff.firstNonFF);
    CHECK(ff.fragments == 1, "fragments %u", ff.fragments);
    CHECK(countFree() == freeBefore - clustersFor(kSaveSize), "free %u, before %u", countFree(), freeBefore);
    fsck("holes");
}

// No free run is big enough: the save falls back to growing through runs of 256 KB (two pieces); still fits.
static void caseFallbackFits()
{
    printf("no contiguous block, 2 pieces\n");
    format(80000, 1);
    uint32_t half = clustersFor(kSaveSize) / 2;
    pattern(3, lastCluster(), half, 1);
    mount(); f_mkdir("fat:/kizuna");
    FRESULT r = setupSave(kSaveSize);
    CHECK(r == FR_OK, "setup %d", r);
    FileFacts ff = inspect(kSave);
    unmount();
    CHECK(ff.exists && ff.size == kSaveSize && ff.allFF, "size %llu ff %d", (unsigned long long)ff.size, ff.allFF);
    CHECK(ff.fragments >= 2 && ff.fragments <= 3, "fragments %u", ff.fragments); // the kizuna folder took a cluster
    fsck("fallback");
}

// No free run and too many pieces for the table: setup fails, and the card is left as it was.
static void caseTooFragmentedCleansUp()
{
    printf("too fragmented: fails and cleans up\n");
    format(80000, 1);
    pattern(3, lastCluster(), 32, 32);
    mount(); f_mkdir("fat:/kizuna"); unmount();
    uint32_t freeBefore = countFree();
    mount();
    FRESULT r = setupSave(kSaveSize);
    CHECK(r == FR_NOT_ENOUGH_CORE, "setup %d", r);
    FileFacts ff = inspect(kSave);
    unmount();
    CHECK(!ff.exists, "save left behind, size %llu", (unsigned long long)ff.size);
    CHECK(countFree() == freeBefore, "free %u, before %u (orphaned clusters)", countFree(), freeBefore);
    fsck("toofrag");
}

// Not enough free space at all
static void caseCardFullCleansUp()
{
    printf("card full: fails and cleans up\n");
    format(80000, 1);
    markBad(3 + clustersFor(kSaveSize) / 4, lastCluster());
    mount(); f_mkdir("fat:/kizuna"); unmount();
    uint32_t freeBefore = countFree();
    mount();
    FRESULT r = setupSave(kSaveSize);
    CHECK(r != FR_OK, "setup %d", r);
    FileFacts ff = inspect(kSave);
    unmount();
    CHECK(!ff.exists, "save left behind");
    CHECK(countFree() == freeBefore, "free %u, before %u", countFree(), freeBefore);
    fsck("full");
}

// Free space only at the end and at the start, with the next-free hint near the end: f_expand finds no block (its
// scan wraps to cluster 2, the root folder, which ends the run), and the save is grown in two pieces.
static void caseNoWrapAround()
{
    printf("free space at both ends, hint near the end\n");
    format(80000, 1);
    uint32_t n = clustersFor(kSaveSize);
    uint32_t endRun = n * 3 / 4, startRun = n * 3 / 4;
    markBad(3 + startRun, lastCluster() - endRun);
    setFsInfo(0xFFFFFFFF, lastCluster() - endRun);
    mount(); f_mkdir("fat:/kizuna");
    FRESULT r = setupSave(kSaveSize);
    CHECK(r == FR_OK, "setup %d", r);
    FileFacts ff = inspect(kSave);
    unmount();
    CHECK(ff.exists && ff.size == kSaveSize && ff.allFF, "size %llu", (unsigned long long)ff.size);
    CHECK(ff.fragments == 2, "fragments %u", ff.fragments);
    fsck("wrap");
}

// The 0-byte save the old loader left (issue #154) is filled in on the next start
static void caseZeroByteLeftover()
{
    printf("0-byte save left by the old loader\n");
    format(80000, 1);
    mount(); f_mkdir("fat:/kizuna");
    FIL f; f_open(&f, kSave, FA_CREATE_ALWAYS | FA_WRITE); f_close(&f);
    FRESULT r = setupSave(kSaveSize);
    CHECK(r == FR_OK, "setup %d", r);
    FileFacts ff = inspect(kSave);
    unmount();
    CHECK(ff.exists && ff.size == kSaveSize && ff.allFF && ff.fragments == 1, "size %llu frag %u",
        (unsigned long long)ff.size, ff.fragments);
    fsck("zero");
}

// A shorter save is kept and padded with FF; a failure puts it back to its old size
static void caseExistingPartialSave()
{
    printf("existing shorter save\n");
    format(80000, 1);
    mount(); f_mkdir("fat:/kizuna");
    std::vector<uint8_t> data(1000);
    for (size_t i = 0; i < data.size(); i++) data[i] = (uint8_t)i;
    FIL f; UINT bw; f_open(&f, kSave, FA_CREATE_ALWAYS | FA_WRITE); f_write(&f, data.data(), data.size(), &bw); f_close(&f);
    FRESULT r = setupSave(kSaveSize);
    CHECK(r == FR_OK, "setup %d", r);
    std::vector<uint8_t> back(kSaveSize);
    UINT br = 0;
    f_open(&f, kSave, FA_READ); f_read(&f, back.data(), kSaveSize, &br); f_close(&f);
    unmount();
    CHECK(br == kSaveSize, "size %u", br);
    CHECK(memcmp(back.data(), data.data(), data.size()) == 0, "old data changed");
    bool ff = true;
    for (size_t i = data.size(); i < br; i++) if (back[i] != 0xFF) { ff = false; break; }
    CHECK(ff, "padding not FF");
    fsck("partial");

    printf("existing shorter save, card full\n");
    format(80000, 1);
    mount(); f_mkdir("fat:/kizuna");
    f_open(&f, kSave, FA_CREATE_ALWAYS | FA_WRITE); f_write(&f, data.data(), data.size(), &bw); f_close(&f);
    unmount();
    // everything after the file's cluster is bad except a little
    uint32_t used = 0;
    for (uint32_t c = 3; c <= lastCluster(); c++) if (getFat(c) != 0) used = c;
    markBad(used + 20, lastCluster());
    uint32_t freeBefore = countFree();
    mount();
    r = setupSave(kSaveSize);
    CHECK(r != FR_OK, "setup %d", r);
    FileFacts facts = inspect(kSave);
    unmount();
    CHECK(facts.exists && facts.size == data.size(), "size %llu", (unsigned long long)facts.size);
    CHECK(countFree() == freeBefore, "free %u, before %u", countFree(), freeBefore);
    fsck("partialfull");
}

// A full-size save is opened as it is
static void caseExistingFullSave()
{
    printf("existing full save\n");
    format(80000, 1);
    mount(); f_mkdir("fat:/kizuna");
    std::vector<uint8_t> data(kSaveSize, 0x5A);
    FIL f; UINT bw; f_open(&f, kSave, FA_CREATE_ALWAYS | FA_WRITE); f_write(&f, data.data(), data.size(), &bw); f_close(&f);
    FRESULT r = setupSave(kSaveSize);
    CHECK(r == FR_OK, "setup %d", r);
    std::vector<uint8_t> back(kSaveSize);
    UINT br = 0;
    f_open(&f, kSave, FA_READ); f_read(&f, back.data(), kSaveSize, &br); f_close(&f);
    unmount();
    CHECK(br == kSaveSize && back == data, "save changed");
}

int main()
{
    mkdir("out", 0755);
    caseHolesThenSpace(1, 80000);
    caseHolesThenSpace(8, 600000);
    caseFallbackFits();
    caseTooFragmentedCleansUp();
    caseCardFullCleansUp();
    caseNoWrapAround();
    caseZeroByteLeftover();
    caseExistingPartialSave();
    caseExistingFullSave();
    printf("%d checks (%d fsck_msdos runs), %d failed\n", gChecks, gFscks, gFails);
    return gFails ? 1 : 0;
}
