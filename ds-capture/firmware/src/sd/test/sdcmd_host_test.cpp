#include "common.h"
#include <stdlib.h>
#include <map>
int gBreakpoints; u32 gLastWord; const u8* gLastDma; SdCard gSdCard;
static std::map<u32, u32> disk;      // sector -> version
static void fill(u8* b, u32 s, u32 v) { for (int i = 0; i < 128; i++) ((u32*)b)[i] = s * 2654435761u + v * 40503u + i; }
static long nWrites, nReads, torn;
void SdCard::Update() {
    if (!state) return;
    if (--stepsLeft > 0) { if (!write) fill(buf, 0xDEAD0000 + stepsLeft, 99); return; }   // a read scribbles on its buffer while running
    if (write) { u8 exp[512]; bool ok = false; for (u32 v = 0; v < 4; v++) { fill(exp, sector, 1000 + v + (disk[sector] & ~3u)); }
                 disk[sector] = ((u32*)buf)[0]; memcpy(exp, buf, 4); nWrites++; (void)ok; extern u8 gWant[512]; if (memcmp(buf, gWant, 512)) torn++; }
    else fill(buf, sector, disk.count(sector) ? disk[sector] : 0), nReads++;
    state = 0;
}
u8 gWant[512];
extern "C" {
void ntrc_gameCmd0Dummy(ntr_rom_emu_t*, u32, pio_hw_t*) {} void ntrc_gameCmd1Unknown(ntr_rom_emu_t*, u32, pio_hw_t*) {}
void ntrc_gameNoScrambleCmd1Unknown(ntr_rom_emu_t*, u32, pio_hw_t*) {} bool ntrc_kzAbortLate(ntr_rom_emu_t*, pio_hw_t*) { return false; }
void ntrc_gameReqSdReadCmd1(ntr_rom_emu_t*, u32, pio_hw_t*); void ntrc_gameGetSdStatCmd0(ntr_rom_emu_t*, u32, pio_hw_t*);
void ntrc_gameGetSdDataCmd0(ntr_rom_emu_t*, u32, pio_hw_t*); void ntrc_gameGetSdDataCmd1(ntr_rom_emu_t*, u32, pio_hw_t*);
void ntrc_gameWriteSdDataCmd0(ntr_rom_emu_t*, u32, pio_hw_t*); void ntrc_gameWriteSdDataCmd1(ntr_rom_emu_t*, u32, pio_hw_t*);
}
static ntr_rom_emu_t emu; static pio_hw_t pio; static int lazy;
static void mainLoop() { int n = lazy < 0 ? 10 : (rand() % 100 < lazy) ? 0 : rand() % 4; while (n--) gSdCard.Update(); }   // the main loop runs sometimes
static long bad, polls;
static bool waitReady() { for (int i = 0; i < 100000; i++) { emu.cmd0 = 0xE4000000; ntrc_gameGetSdStatCmd0(&emu, 0xE4000000, &pio); polls++; gSdCard.Update(); if (gLastWord) return true; } return false; }
static void readSectors(u32 s, u32 n) {       // like dspico_readSdSectorDma: E3 without a poll first, then E4.. E5 per sector
    emu.cmd0 = 0xE3000000; ntrc_gameReqSdReadCmd1(&emu, s, &pio); mainLoop();
    for (u32 i = 0; i < n; i++) {
        if (!waitReady()) { bad++; printf("stuck read %u\n", s + i); return; }
        ntrc_gameGetSdDataCmd0(&emu, 0xE5000000, &pio);
        u8 exp[512]; fill(exp, s + i, disk.count(s + i) ? disk[s + i] : 0);
        if (memcmp(exp, gLastDma, 512)) bad++;
        ntrc_gameGetSdDataCmd1(&emu, 0, &pio); mainLoop();
    }
}
static void writeSector(u32 s) {              // like dspico_writeSdSectors: F6 (first+last), payload, E4 until ready
    static u32 ver = 1; ver++;
    emu.cmd0 = 0xF6E10D9B; ntrc_gameWriteSdDataCmd0(&emu, emu.cmd0, &pio); emu.cmd1 = s; ntrc_gameWriteSdDataCmd1(&emu, s, &pio);
    mainLoop();                                // a read-ahead may finish while the payload arrives
    fill(gWant, s, ver); memcpy(emu.readDataDestination, gWant, 512);
    mainLoop();
    emu.done(&emu); mainLoop();
    if (!waitReady()) { bad++; printf("stuck write\n"); return; }
    disk[s] = ver;
}
int main(int argc, char** argv) {
    lazy = argc > 1 ? atoi(argv[1]) : 50; srand(1);
    u32 last = 100;
    for (long it = 0; it < 2000000 && gBreakpoints == 0 && bad < 5; it++) {
        int r = rand() % 100; u32 s;
        if (r < 35) s = last; else if (r < 50) s = last - 1; else if (r < 60) s = last - 2; else if (r < 70) s = last - 3; else s = 50 + rand() % 200;
        if (rand() % 100 < 12) { writeSector(s); last = s + 1; }
        else { u32 n = 1 + rand() % 5; readSectors(s, n); last = s + n; }
    }
    printf("lazy=%d breakpoints=%d wrong_or_stuck=%ld torn_writes=%ld reads=%ld writes=%ld polls=%ld\n", lazy, gBreakpoints, bad, torn, nReads, nWrites, polls);
    return gBreakpoints || bad || torn;
}
