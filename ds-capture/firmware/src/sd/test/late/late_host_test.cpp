// Card bus simulation: late card interrupts against the real SD command handlers (fixes C and D, build-s11).
//
// Models, cycle by cycle at 200 MHz: the DS's card bus (CEB, WREB, data; 8 command bytes then the data phase with no
// gap, as ROMCTRL latency1 = 0; 150 ns a byte), the ntr_card PIO program (firmware/src/ntrCard.pio, all 24 steps,
// autopush/autopull, 4-word fifos, the TXSTALL flag), DMA channel 0 feeding the transmit fifo, and core 0 taking the
// card interrupt (ntrCardIrq.S's dispatch and payload path, rewritten in C) with a latency that is sometimes long.
// The handlers themselves are the real ones: ntrCardRomGameSd.cpp and ntrCardRomGameNoScramble.c (see README.txt).
//
// Arguments: late interrupts per mille, player rules (1 = E4 ready only if == 1 and FF sectors read again, 2 = FF
// sectors read again only (restarting the read there), 3 = E4 == 1 only, 4 = E4 == 1 and kizuna-gbavm #51's rule as
// built (after the read, a sector starting FFFFFFFF is read again on its own until two reads agree; PR #57's player
// has both), 0 = neither),
// seed, operations, writes (1/0), unknown commands per mille of operations, gap before the data in PIO cycles
// (ROMCTRL latency1; kizuna-gbavm PR #57's player uses 0x20 clocks = 960).
//
// The DS side reads and writes SD sectors as the Kizuna player does (E3, E4 polls, E5; F6 + payload, E4 polls), with
// or without the player-side rules (E4 ready only if == 1; an all-FF sector read again). Checks: every sector the DS
// accepts holds the right data, no read or write hangs, no write reaches the SD card damaged, the card interrupt stays
// on. Not modelled: a handler that starts in time but runs long (its answer is written the moment it starts).
#include "common.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/structs/nvic.h"
#include "hardware/structs/sio.h"
#include "ntrCardRom.h"
#include "ntrCardRomGameNoScramble.h"

int gBreakpoints;
SdCard gSdCard;
ntr_rom_emu_t gNtrRomEmu;
static nvic_hw_t sNvic;
nvic_hw_t* const nvic_hw = &sNvic;
extern "C" { __attribute__((weak)) volatile u32 gKzRxStalls; __attribute__((weak)) void ntrc_kzPayloadDmaInit(void) {}
             __attribute__((weak)) volatile u32 gKzAbortCmds; extern volatile u32 gKzLateCmds, gKzUnknownCmds; extern u32 gKzPioAnswerAddr; }

// ---------------------------------------------------------------- the simulated machine
static u64 now;                                 // PIO cycles (5 ns)
static int ceb = 1, wreb = 1, dsDrive = 0, dsClocking = 0; static u8 dsVal = 0xFF;
static long collisions;
static std::deque<u32> rxf, txf, dmaQ;
static bool txStall, rxStall;
// state machine 0
static int pc = 0, delay = 0; static u32 x, y, osr, isr; static int osrCount = 32, isrCount = 0; static bool outEn; static u8 outVal = 0xFF;
static bool irqOn = true;

static u8 bus() {
    if (dsDrive && outEn) { collisions++; return dsVal & outVal; }
    if (dsDrive) return dsVal;
    if (outEn) return outVal;
    return 0xFF;
}
static bool autopush(u8 v) {                    // in pins, 8 with autopush at 32: stalls (byte lost) if RX is full
    if (isrCount + 8 >= 32 && rxf.size() >= 4) { rxStall = true; return false; }
    isr = (isr << 8) | v; isrCount += 8;
    if (isrCount >= 32) { rxf.push_back(isr); isr = 0; isrCount = 0; }
    return true;
}
static bool pullOsr() { if (txf.empty()) { txStall = true; return false; } osr = txf.front(); txf.pop_front(); osrCount = 0; return true; }
static void pioStep() {
    if (delay) { delay--; return; }
    switch (pc) {
    case 0: outEn = false; pc = 1; break;
    case 1: if (ceb) pc = 2; break;
    case 2: if (!ceb) pc = 3; break;
    case 3: x = 7; pc = 4; break;
    case 4: case 12: if (!wreb) pc++; break;
    case 5: case 13: if (wreb) pc++; break;
    case 6: case 14: if (autopush(bus())) pc++; break;
    case 7: pc = x-- ? 4 : 8; break;
    case 15: pc = x-- ? 12 : 16; break;
    case 8: if (osrCount >= 32 && !pullOsr()) break; x = osr & 0x7FFFFFFF; osr >>= 31; osrCount += 31; pc = 9; break;
    case 9: y = osr & 1; osr >>= 1; osrCount += 1; pc = 10; break;
    case 10: pc = x ? 11 : 0; break;
    case 11: pc = y ? 12 : 17; break;
    case 16: pc = 0; break;
    case 17: if (osrCount >= 32 && !pullOsr()) break; pc = 18; break;
    case 18: outEn = true; delay = 1; pc = 19; break;
    case 19: if (!wreb) pc = 20; break;
    case 20: delay = 1; pc = 21; break;
    case 21: if (osrCount >= 32 && !pullOsr()) break; outVal = osr & 0xFF; osr >>= 8; osrCount += 8; delay = 1; pc = 22; break;
    case 22: if (wreb) pc = 23; break;
    case 23: pc = x-- ? 19 : 0; break;
    }
}
// PIO0 registers as the firmware sees them
TxReg& TxReg::operator=(u32 v) { txf.push_back(v); return *this; }
RxReg::operator u32() const { if (rxf.empty()) return 0; u32 v = rxf.front(); rxf.pop_front(); return v; }
AddrReg::operator u32() const { return (u32)pc; }
InstrReg& InstrReg::operator=(u32 v) { if ((v >> 13) == 0) { pc = v & 0x1F; delay = 0; } else abort(); return *this; }
FdebugReg& FdebugReg::operator=(u32 v) { if (v & (1u << 24)) txStall = false; if (v & 1u) rxStall = false; return *this; }
FdebugReg::operator u32() const { return (txStall ? 1u << 24 : 0) | (rxStall ? 1u : 0); }
FstatReg::operator u32() const { return (rxf.empty() ? 1u << 8 : 0) | (txf.empty() ? 1u << 24 : 0); }
static int fjoinToggles;
void hw_xor_bits(ShiftCtrlReg*, u32 m) { if (m & PIO_SM0_SHIFTCTRL_FJOIN_RX_BITS) { rxf.clear(); txf.clear(); fjoinToggles++; } }
void hw_set_bits(CtrlReg*, u32 m) { if (m & (1u << PIO_CTRL_SM_RESTART_LSB)) { isr = 0; isrCount = 0; osrCount = 32; delay = 0; } }
void pio_sm_put_blocking(pio_hw_t*, int, u32 v) { txf.push_back(v); }
void irq_set_enabled(int, bool on) { irqOn = on; }
struct RxDma { bool on; u32* dst; u32 count; bool bswap; } static rxDma;  // DMA channel 1: receive fifo -> memory (#66)
static dma_hw_t sDma;
dma_hw_t* const dma_hw = &sDma;
static void (*dmaIrqHandler)(void);
static bool dmaIrqPend;
void dma_channel_abort(unsigned ch) { if (ch == 0) dmaQ.clear(); else if (ch == 1) rxDma.on = false; }
DmaTrigReg& DmaTrigReg::operator=(uint32_t v) {
    if (ch != 1 || !(v & DMA_CH0_CTRL_TRIG_EN_BITS)) abort();
    if (((v >> DMA_CH0_CTRL_TRIG_TREQ_SEL_LSB) & 0x3F) != DREQ_PIO0_RX0 || sDma.ch[1].read_addr != (uintptr_t)&pio0_hw->rxf[0]) abort();
    rxDma = { true, (u32*)sDma.ch[1].write_addr, sDma.ch[1].transfer_count, (v & DMA_CH0_CTRL_TRIG_BSWAP_BITS) != 0 };
    return *this;
}
void dma_channel_claim(unsigned) {}
void irq_set_exclusive_handler(int irq, void (*h)(void)) { if (irq == DMA_IRQ_0) dmaIrqHandler = h; }
void irq_set_priority(int, int) {}
void hw_set_bits(volatile u32* r, u32 m) { *r |= m; }
void hw_clear_bits(volatile u32* r, u32 m) { *r &= ~m; }
static sio_hw_t sSio;
sio_hw_t* const sio_hw = &sSio;
GpioInReg::operator unsigned() const {            // the handler runs in no time here: show WREB moving if the DS clocks
    static unsigned n; n++;
    unsigned w = dsClocking ? (n & 1) : 1;
    return (unsigned)ceb << 10 | w << 11;
}
static pio_hw_t sPio;
pio_hw_t* const pio0_hw = &sPio;

// ---------------------------------------------------------------- the handlers the ARM assembly would call
extern "C" {
void ntrc_gameReqSdReadCmd1(ntr_rom_emu_t*, u32, pio_hw_t*); void ntrc_gameGetSdStatCmd0(ntr_rom_emu_t*, u32, pio_hw_t*);
void ntrc_gameGetSdDataCmd0(ntr_rom_emu_t*, u32, pio_hw_t*); void ntrc_gameGetSdDataCmd1(ntr_rom_emu_t*, u32, pio_hw_t*);
void ntrc_gameWriteSdDataCmd0(ntr_rom_emu_t*, u32, pio_hw_t*); void ntrc_gameWriteSdDataCmd1(ntr_rom_emu_t*, u32, pio_hw_t*);
void ntrc_gameNoScrambleCmd0Dummy(ntr_rom_emu_t*, u32, pio_hw_t*); void ntrc_gameNoScrambleCmd1Dummy4(ntr_rom_emu_t*, u32, pio_hw_t*);
void ntrc_gameNoScrambleCmd1Unknown(ntr_rom_emu_t*, u32, pio_hw_t*);
void ntrc_gameR4DummyCmd0(ntr_rom_emu_t*, u32, pio_hw_t*);
void pwr_enableAfterBootPowerSaving(void) {}
void ntrc_dmaToBus(const void* data, u32 length) { const u32* p = (const u32*)data; for (u32 i = 0; i < length / 4; i++) dmaQ.push_back(p[i]); }
// scrambled game mode's handlers (stock F6 path calls these)
void ntrc_gameCmd1Unknown(ntr_rom_emu_t* r, u32, pio_hw_t* pio) { ntrc_noPayload(pio); r->wordIdx = 0; irq_set_enabled(PIO0_IRQ_0, false); }
void ntrc_gameCmd0Dummy(ntr_rom_emu_t* r, u32, pio_hw_t*) { r->wordIdx = 1; }
// ntrCardRomGameR4.cpp (not built here)
__attribute__((weak)) void ntrc_gameR4DummyCmd0(ntr_rom_emu_t* r, u32, pio_hw_t* pio) { ntrc_beginWrite(pio, 4); ntrc_writeWord(pio, 0); ntrc_finishGameNoScrambleCmd0(r); }
// ntrCardIrq.S's unscrambled dispatch, for the commands used here (ENABLE_R4_MODE, KZ_CAPTURE)
void ntrc_gameNoScrambleCmd0Handler(ntr_rom_emu_t* r, u32 w, pio_hw_t* pio) {
    r->cmd0 = w; u32 c = w >> 24;
    if (c < 0xB0) { if (w == 0) ntrc_gameR4DummyCmd0(r, w, pio); else ntrc_gameNoScrambleCmd0Dummy(r, w, pio); return; }
    if (c == 0xE4) ntrc_gameGetSdStatCmd0(r, w, pio); else if (c == 0xE5) ntrc_gameGetSdDataCmd0(r, w, pio);
    else if (c == 0xF6) ntrc_gameWriteSdDataCmd0(r, w, pio); else ntrc_gameNoScrambleCmd0Dummy(r, w, pio);
}
void ntrc_gameNoScrambleCmd1Handler(ntr_rom_emu_t* r, u32 w, pio_hw_t* pio) {
    r->cmd1 = w; u32 c = r->cmd0 >> 24;
    if (c < 0xB0) { if (r->cmd0 == 0) ntrc_gameNoScrambleCmd1Dummy4(r, w, pio); else ntrc_gameNoScrambleCmd1Unknown(r, w, pio); return; }
    if (c == 0xE3) ntrc_gameReqSdReadCmd1(r, w, pio); else if (c == 0xE4) ntrc_gameNoScrambleCmd1Dummy4(r, w, pio);
    else if (c == 0xE5) ntrc_gameGetSdDataCmd1(r, w, pio); else if (c == 0xF6) ntrc_gameWriteSdDataCmd1(r, w, pio);
    else ntrc_gameNoScrambleCmd1Unknown(r, w, pio);
}
}
static void pioIrq() {                          // ntrc_pioIrq
    ntr_rom_emu_t* r = &gNtrRomEmu; u32 w = sPio.rxf[0];
    if (r->wordIdx >= 2) {
        *r->readDataDestination++ = __builtin_bswap32(w);
        if ((u32)r->wordIdx >= r->readDataLimit) {
            auto h = r->readDataCompleteHandler;
            r->wordIdx = 0; r->readDataDestination = 0; r->readDataLimit = 0; r->readDataCompleteHandler = 0;
            h(r);
        } else r->wordIdx++;
        return;
    }
    (r->wordIdx == 0 ? r->cmd0Handler : r->cmd1Handler)(r, w, &sPio);
}

// ---------------------------------------------------------------- core 0: card interrupt with a latency, main loop
static int pLate;                               // per mille of interrupts served late
static int lateMin = 130, lateMax = 1300;       // 0.65 .. 6.5 us
static long irqWait = -1, dmaWait = -1, busy = 0, nLate;
static void tick() {
    pioStep();
    while (!dmaQ.empty() && txf.size() < 4) { txf.push_back(dmaQ.front()); dmaQ.pop_front(); }
    while (rxDma.on && !rxf.empty()) {          // DREQ: a word is taken the moment it is in the fifo
        u32 w = rxf.front(); rxf.pop_front(); *rxDma.dst++ = rxDma.bswap ? __builtin_bswap32(w) : w;
        if (--rxDma.count == 0) { rxDma.on = false; sDma.ints0 |= 2; if (sDma.inte0 & 2) dmaIrqPend = true; }
    }
    if (busy) { busy--; return; }
    if (dmaIrqPend) {                           // DMA_IRQ_0, served by core 0 with the same latencies
        if (dmaWait < 0) { bool late = rand() % 1000 < pLate; dmaWait = late ? lateMin + rand() % (lateMax - lateMin) : 20; nLate += late; }
        if (dmaWait-- == 0) { dmaWait = -1; dmaIrqPend = false; dmaIrqHandler(); busy = 30; }
        return;
    }
    if (!(sPio.inte0 & PIO_INTR_SM0_RXNEMPTY_BITS)) irqWait = -1;   // the fifo's interrupt is off: nothing pending
    else if (irqOn && !rxf.empty()) {
        if (irqWait < 0) { bool late = rand() % 1000 < pLate; irqWait = late ? lateMin + rand() % (lateMax - lateMin) : 20; nLate += late; }
        if (irqWait-- == 0) { irqWait = -1; pioIrq(); busy = 30; }
        return;
    }
    if (now % 400 == 0) gSdCard.Update();        // main loop: SD state machine every 2 us
}
static void run(int n) { while (n--) { tick(); now++; } }

// ---------------------------------------------------------------- the fake SD card
static std::map<u32, u32> disk;
static long torn;                               // writes whose data reached the SD card damaged
static std::map<u32, bool> bad;                 // sectors on the card that hold damaged data now (a torn write not yet
                                                // written over); reads of them return it damaged
static void fill(u8* b, u32 s, u32 v, int n = 128) { for (int i = 0; i < n; i++) ((u32*)b)[i] = s * 2654435761u + v * 40503u + i + 1; }
void SdCard::Update() {
    if (!state || --stepsLeft > 0) return;
    if (write) {                                // the version is the first word; the rest must match it
        u32 v; memcpy(&v, buf, 4); u8 e[512]; memcpy(e, &v, 4); fill(e + 4, sector, v, 127);
        bool damaged = memcmp(e, buf, 512) != 0;
        if (damaged) torn++;
        disk[sector] = v; bad[sector] = damaged;
    }
    else {
        u32 v = disk.count(sector) ? disk[sector] : 0; if (v) { memcpy(buf, &v, 4); fill(buf + 4, sector, v, 127); } else fill(buf, sector, 0);
        if (bad.count(sector) && bad[sector]) buf[100] ^= 0xFF;
    }
    state = 0;
}
static void expect(u8* b, u32 s) { u32 v = disk.count(s) ? disk[s] : 0; if (v) { memcpy(b, &v, 4); fill(b + 4, s, v, 127); } else fill(b, s, 0); }

// ---------------------------------------------------------------- the DS
static int gapCycles;                           // ROMCTRL latency1 in PIO cycles (0x20 clocks = 960)
static void dsCommand(u32 c0, u32 c1, int len, const u8* out, u8* in) {
    ceb = 0; run(10);
    u8 cmd[8] = { (u8)(c0 >> 24), (u8)(c0 >> 16), (u8)(c0 >> 8), (u8)c0, (u8)(c1 >> 24), (u8)(c1 >> 16), (u8)(c1 >> 8), (u8)c1 };
    dsDrive = 1; dsClocking = 1;
    for (int i = 0; i < 8; i++) { dsVal = cmd[i]; wreb = 0; run(15); wreb = 1; run(15); }
    dsDrive = out ? 1 : 0;
    dsClocking = 0;
    if (len) run(gapCycles);                    // ROMCTRL latency1: no clocks between the command and its data
    dsClocking = len > 0;
    for (int i = 0; i < len; i++) {
        if (out) dsVal = out[i];
        wreb = 0; run(15); wreb = 1;
        if (in) in[i] = bus();
        run(15);
    }
    dsDrive = 0; dsClocking = 0; ceb = 1; run(300 + rand() % 900);   // 1.5 .. 6 us to the next command
}
static bool strictE4, ffReread;                 // the player-side rules
static long wrong, stuck, ffSectors, sectorsOk, writes;
static u32 lastE4[8]; static int lastE4n;
static bool pollReady() {
    for (int i = 0; i < 4000; i++) {
        u8 b[4]; dsCommand(0xE4000000, 0, 4, nullptr, b);
        u32 v = b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24;
        lastE4[lastE4n++ & 7] = v;
        if (strictE4 ? v == 1 : v != 0) return true;
    }
    return false;
}
static bool loaderFix;                          // rule 5, the fixed loader (#74): strict E4, every sector read on its own
                                                // until two reads agree, every write read back the same way and
                                                // written again until it matches
static bool reread51;                           // kizuna-gbavm #51 as built: after the read, each sector starting
                                                // FFFFFFFF is read again on its own until two reads agree
static bool readOne(u32 s, u8* b) {
    dsCommand(0xE3000000, s, 0, nullptr, nullptr);
    if (!pollReady()) return false;
    dsCommand(0xE5000000, 0, 512, nullptr, b);
    return true;
}
static void readSectors51(u32 s, u32 n) {
    static u8 bufs[8][512];
    dsCommand(0xE3000000, s, 0, nullptr, nullptr);
    for (u32 i = 0; i < n; i++) {
        if (!pollReady()) { stuck++; return; }
        dsCommand(0xE5000000, 0, 512, nullptr, bufs[i]);
    }
    for (u32 i = 0; i < n; i++) {
        u8* b = bufs[i];
        if (*(u32*)b == 0xFFFFFFFF) {
            ffSectors++;
            u8 prev[512], cur[512]; bool have = false;
            for (int t = 0; t < 8; t++) {
                if (!readOne(s + i, cur)) { stuck++; return; }
                if (have && !memcmp(prev, cur, 512)) break;
                memcpy(prev, cur, 512); have = true;
            }
            memcpy(b, cur, 512);
        }
        u8 e[512]; expect(e, s + i);
        if (memcmp(b, e, 512)) wrong++; else sectorsOk++;
    }
}
static bool readAgreed(u32 s, u8* out) {        // the fixed loader's single-sector read (loader/arm7/source/fat/
    u8 prev[512]; int agree = 0;                // diskio.cpp): until two reads in a row agree, four if all FF
    for (int t = 0; t < 32; t++) {
        if (!readOne(s, out)) return false;
        bool ff = true; for (int i = 0; i < 512; i++) ff &= out[i] == 0xFF;
        if (t > 0 && !memcmp(prev, out, 512)) { if (++agree >= (ff ? 3 : 1)) return true; }
        else agree = 0;
        memcpy(prev, out, 512);
    }
    return true;                                // none agreed: the loader reports an error; counted as read
}
static void readSectors(u32 s, u32 n) {
    if (reread51) { readSectors51(s, n); return; }
    if (loaderFix) {
        for (; n; s++, n--) {
            u8 b[512], e[512];
            if (!readAgreed(s, b)) { stuck++; return; }
            if (*(u32*)b == 0xFFFFFFFF) ffSectors++;
            expect(e, s);
            if (memcmp(b, e, 512)) wrong++; else sectorsOk++;
        }
        return;
    }
    int tries = 0;
restart:
    dsCommand(0xE3000000, s, 0, nullptr, nullptr);
    for (; n; s++, n--) {
        if (!pollReady()) { stuck++; return; }
        u8 b[512], e[512]; dsCommand(0xE5000000, 0, 512, nullptr, b);
        bool ff = true; for (int i = 0; i < 512; i++) ff &= b[i] == 0xFF;
        if (ff) { ffSectors++; if (ffReread && ++tries < 8) goto restart; }
        expect(e, s);
        if (memcmp(b, e, 512)) wrong++; else sectorsOk++;
    }
}
static void writeSector(u32 s) {
    static u32 ver = 1; ver++;
    u8 b[512]; memcpy(b, &ver, 4); fill(b + 4, s, ver, 127);
    for (int t = 0; t < (loaderFix ? 8 : 1); t++) {
        dsCommand(0xF6E10D9B, s, 512, b, nullptr);
        if (!pollReady()) { stuck++; return; }
        writes++;
        if (!loaderFix) return;
        u8 r[512];                              // the fixed loader reads every write back
        if (!readAgreed(s, r)) { stuck++; return; }
        if (!memcmp(r, b, 512)) return;
    }
}

int main(int argc, char** argv) {
    pLate = argc > 1 ? atoi(argv[1]) : 20;
    int rules = argc > 2 ? atoi(argv[2]) : 1;
    strictE4 = rules == 1 || rules == 3 || rules == 4 || rules == 5; ffReread = rules == 1 || rules == 2; reread51 = rules == 4;
    loaderFix = rules == 5;
    gapCycles = argc > 7 ? atoi(argv[7]) : 0;
    int seed = argc > 3 ? atoi(argv[3]) : 1; srand(seed);
    long ops = argc > 4 ? atol(argv[4]) : 3000;
    bool doWrites = argc > 5 ? atoi(argv[5]) : 1;
    int pUnknown = argc > 6 ? atoi(argv[6]) : 0;   // per mille of operations preceded by a command the firmware does not know
    gKzPioAnswerAddr = 8;
    sPio.inte0 = PIO_INTR_SM0_RXNEMPTY_BITS;
    for (int i = 0; i < 4; i++) sDma.ch[i].ctrl_trig.ch = i;
    ntrc_kzPayloadDmaInit();                    // the payload DMA's interrupt (builds that have it)
    ntrc_setGameNoScrambleMode();
    run(100);
    for (long it = 0; it < ops && stuck == 0 && irqOn; it++) {
        u32 s = 100 + rand() % 400;
        if (rand() % 1000 < pUnknown) dsCommand(rand() % 2 ? 0xC1000000 | (rand() & 0xFFFFFF) : 0x00000100 + rand() % 0xAF000000, rand(), 4, nullptr, nullptr);
        if (doWrites && rand() % 100 < 15) writeSector(s); else readSectors(s, 1 + rand() % 8);
    }
    if (stuck && getenv("KZDBG")) { fprintf(stderr, "stuck: last E4 answers"); for (int i = 0; i < 8; i++) fprintf(stderr, " %08X", lastE4[(lastE4n + i) & 7]); fprintf(stderr, " sdState=%d write=%d\n", gSdCard.state, gSdCard.write); }
    long badLeft = 0; for (auto& kv : bad) badLeft += kv.second;
    bool ok = !wrong && !stuck && !badLeft && irqOn && !gBreakpoints;
    printf("gap=%d late=%d/1000 unknown=%d/1000 player=%s seed=%d: sectors ok=%ld WRONG=%ld STUCK=%ld bus_on=%d ff_sectors=%ld writes=%ld "
           "TORN=%ld BAD=%ld collisions=%ld | fw late=%u abort=%u unk=%u rxst=%u | irqs late=%ld  %s\n",
        gapCycles, pLate, pUnknown, loaderFix ? "loader-fix" : reread51 ? "B+#51" : strictE4 ? (ffReread ? "B+reread" : "B") : ffReread ? "reread" : "old", seed, sectorsOk, wrong, stuck, irqOn, ffSectors, writes, torn, badLeft, collisions,
        gKzLateCmds + gKzAbortCmds, gKzAbortCmds, gKzUnknownCmds, gKzRxStalls, nLate, ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
