// Kizuna capture mode for the DSpico firmware (build option KZ_CAPTURE). Written for Kizuna, 7 December 2026.
//
// The DS sends its top screen to the cartridge one 512-byte pixel row per command, and the RP2040 encodes it (encoder
// version 3, kzenc3.h) and sends the result to a PC over its own USB port as a CDC serial stream.
//
// Card commands (unscrambled game mode only, i.e. homebrew and games started by Pico Loader):
//   EC RR FF FF xx xx xx xx + 512-byte payload: row RR (0..191) of frame FFFF (big-endian). Row 191 ends the frame.
//   (flags also: bits 2-3 second-screen generation, bits 4-7 second-screen blocks the ring has room for)
//   ED xx xx xx xx xx xx xx -> 4 bytes: 0x4B | version | frames encoded (low byte) | flags: bit 0 ready for a frame,
//                               bit 1 a PC has the serial port open.
//   B7 (page read) at any address returns an info page starting "KZCAP1": a safe way for the DS to detect this
//   firmware (a stock DSpico switches its command handling off when it sees an unknown command such as EC or ED).
//   E8-EB (the stock DS-driven USB) are answered like an idle USB port: no events, data accepted and dropped. They must
//   never be treated as unknown: software such as the bootloader may send them, and an unknown command stops the card.
//   USB starts at the first ED command, so everything before the capture app runs exactly as on the stock firmware.
//   EF ss ss pp LL LL xx xx + 512-byte payload: KS1 pass-through (build-s10, docs/dspico-ks1-passthrough.md). The first
//   EF switches the firmware into pass-through mode until it restarts: the DS's GBA state-stream packets are forwarded
//   unchanged to the PC (A5 5A, u16 length, packet), EC rows and EE blocks are thrown away, the encoder stops, and its
//   ring holds the packets instead. B7 word 5 bit 0 tells the DS this firmware knows EF.
//
// Cores: core 0 runs the card bus (interrupts), the SD card and USB. Core 1 computes the KEY2 keystream while a real
// cartridge boot needs it and otherwise runs the encoder. The KEY2 ring lives in the USB controller's memory, so USB
// only starts once the card is in unscrambled mode (in fact at the first ED); when the DS resets the card (RST falls) the RP2040 reboots, which
// gives the next boot a clean start (only matters while the DSpico is powered from USB).
//
// PC stream: 'K' 'Z' u16 length, then one encoder packet (codec3.py format), repeated.

#include "common.h"
#include <string.h>
#include "pico/multicore.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/systick.h"
#include "hardware/structs/clocks.h"
#include "hardware/watchdog.h"
#include "hardware/structs/watchdog.h"
#include "hardware/sync.h"
#include "hardware/structs/usb.h"
#include "hardware/structs/rosc.h"
#include "hardware/structs/psm.h"
#include "hardware/structs/pio.h"
#include "hardware/irq.h"
#include "tusb.h"
#include "pico/time.h"
#include "ntrCardRom.h"
#include "ntrCardRomGameNoScramble.h"
#include "powerSaving.h"
#include "kzcap.h"

// ---- the encoder, configured for this build ----
#define KZ_VERSION 2                  // 2: build-s10, KS1 pass-through (EF)
#define RING_BYTES (16 * 1024)
static u32 sKzRing[RING_BYTES / 4];
static u32 sKzStats[0x40 + 16 * 16];
#define KZ_HAVE_TYPES 1
#define PAYLOAD 1                     // time is the frame number the DS stamped on the rows
#define CPU7 1                        // (only selects CYC = 1 in the statistics)
#define REC_N 16
#define RING_ADDR ((u32)sKzRing)
#define RING_MAX RING_BYTES
#define STATS_ADDR ((u32)sKzStats)
#define RATE_BYTES_PER_S 900000       // USB full speed, with room to spare
#define UPDATE_MAX_BYTES 12000        // stays well below the ring size (see kzcap_core1_step)
#define PAR_K 0                       // USB does not lose packets: no parity
#define MIN_GAP_FRAMES 1              // the DS decides the frame rate
#define CALM_GAP_FRAMES 1
// The encoder runs from RAM: from flash, core 1 would fight core 0 (SD card, USB) for the 16 KB flash cache.
#define KZ_HOT __attribute__((section(".time_critical.kzenc")))
#include "kzenc3.h"
#include "ks1pass.h"

// ---- shared state ----
u32 gKzFrame[192 * 128];              // the picture being received / encoded (96 KB); R4 mode borrows it (ntrCardRomGameR4.cpp)
#define sFrame gKzFrame
static u32 sScratchRow[128];          // rows that arrive while we are busy go here
static volatile u32 sAccept;          // core 1 is idle and a PC is connected: rows go into sFrame
static volatile u32 sFrameReady;      // a whole frame is in sFrame
static volatile u32 sFrameNo, sFramesDone, sRowsSeen, sEncReset, sLastEncCycles, sMaxEncCycles, sLastEncBytes;
static volatile u32 sRingRead;        // core 0's read offset in the encoder ring
static volatile u32 sRowToFrame;      // the row being received goes into sFrame
static volatile u32 sEdCount, sRowsToFrame, sLastStatus;   // for the once-a-second report (KZINFO)
// The in-game code's heartbeat EDs carry its state in the spare command bytes. Kept per kind (second command byte):
// [0] the heartbeat itself (flags), [1] ED 80 (sent | same, skipped), [2] ED 81 (lock waits | DMA failures, idle calls).
// Plain status polls (all spare bytes zero) are not kept.
static volatile u32 sEd0[3], sEd1[3];
volatile u32 gKzCore1Loops;           // core 1 loop count (main.cpp): shows core 1 is alive
// Experiment level, set by the PC over the serial port ("M1".."M3"): 1 = rows only (no encoding, nothing sent),
// 2 = rows + encoding (output dropped), 3 = normal. Lets one firmware find which stage hangs under a game's SD reads.
static volatile u32 sLevel = 3, sCore0Loops;
// KS1 pass-through: sKsMode is set by the first EF (card interrupt, core 0); core 1 answers with sKsOwner once it is out
// of the encoder for good, and only from then on do packets go into the ring (until then they are dropped).
static volatile u32 sKsMode, sKsOwner;
static ks1_t sKs;
// s14 (#92, always ready): the host generation, ED status bits 3-2 in pass-through mode. It steps when a host opens the
// port and when packets were thrown away because a host held the port open but read nothing (KZ_STUCK_US): either way
// the viewer lacks the earlier stream, and the DS sender then sends its full state again. The DS is never made to wait
// for a host: with none, every EF is taken and dropped; with one that stopped reading, the queue is emptied.
#define KZ_STUCK_US 200000u
static volatile u32 sHostGen, sStuckDrops;
static u32 sKsProgressAt;             // timer_hw->timerawl when the USB last took KS1 bytes, or the queue was empty

// ---- fault recorder (diagnostics) ----
// The RP2040 watchdog scratch registers survive a watchdog reboot. scratch[0] = "KZFT" when a fault was recorded,
// scratch[1] = cause (0x10 HardFault on core 0, 0x11 on core 1, 0x30 card reset), scratch[2] = faulting PC, scratch[3] =
// LR of the fault, or else the main loop's last step (breadcrumb, written continuously). A breakpoint (__breakpoint() in
// the SD code) without a debugger is a HardFault too. A HardFault records itself and reboots the RP2040 at once; after
// the reboot USB starts by itself (the DS side is dead anyway) and the report prints the record every second.
// The watchdog's own clock is switched off by the power saving (pwr_initPowerSaving), so the fault handler switches it
// back on before it asks for the reboot. There is no "main loop stuck" watchdog: the main loop legitimately sleeps for
// as long as no interrupt arrives.
#define KZ_FAULT_MAGIC 0x54465A4Bu
#define KZ_STACK_PAINT 0xA5A5A5A5u
static u32 sBootF[4], sBootWd;
static void kzcap_installIrqHandlers(void);
extern u32 __scratch_y_end__;           // core 0's stack grows down towards this (the card command tables end here)
static volatile bool sUsbWanted, sUsbStarted, sPcConnected;
void kzcap_bootInfo(void)
{
    hw_set_bits(&clocks_hw->wake_en1, CLOCKS_WAKE_EN1_CLK_SYS_WATCHDOG_BITS);
    sBootWd = watchdog_caused_reboot();
    for (int i = 0; i < 4; i++) sBootF[i] = watchdog_hw->scratch[i];
    watchdog_hw->scratch[0] = 0;
    // paint the unused part of core 0's stack: the report shows how close the stack ever came to the tables below it
    u32* sp = (u32*)__builtin_frame_address(0);
    for (u32* p = &__scratch_y_end__; p < sp - 16; p++) *p = KZ_STACK_PAINT;
    if (kzcap_bootHadFault())
        sUsbWanted = true;
    kzcap_installIrqHandlers();
}
bool kzcap_bootHadFault(void)
{
    return sBootF[0] == KZ_FAULT_MAGIC && (sBootF[1] == 0x10 || sBootF[1] == 0x11);
}
static u32 kzcap_stackFree(void)        // bytes of core 0's stack never used since boot
{
    u32* p = &__scratch_y_end__;
    u32 n = 0;
    while (n < 0xC00 && *p++ == KZ_STACK_PAINT) n += 4;
    return n;
}
void __not_in_flash_func(kzcap_crumb)(u32 step) { watchdog_hw->scratch[3] = step; }
// Restart the RP2040 through the watchdog. The power saving (stopUnusedClocks) switches the ring oscillator off, and a
// watchdog restart resets neither oscillator (pico-sdk: wdsel = everything except ROSC and XOSC), yet after the reset
// the chip runs from the ring oscillator until the firmware has started the crystal. With it still off the RP2040 never
// came back until it lost power (USB unplugged). So: switch it back on, wait until it runs, and have the watchdog reset
// it as well.
static void __not_in_flash_func(kzcap_reboot)(void)
{
    hw_set_bits(&clocks_hw->wake_en0, CLOCKS_WAKE_EN0_CLK_SYS_ROSC_BITS);
    hw_set_bits(&clocks_hw->wake_en1, CLOCKS_WAKE_EN1_CLK_SYS_WATCHDOG_BITS);
    hw_write_masked(&rosc_hw->ctrl, ROSC_CTRL_ENABLE_VALUE_ENABLE << ROSC_CTRL_ENABLE_LSB, ROSC_CTRL_ENABLE_BITS);
    for (u32 n = 0; n < 2000000 && !(rosc_hw->status & ROSC_STATUS_STABLE_BITS); n++) { }
    hw_set_bits(&psm_hw->wdsel, PSM_WDSEL_ROSC_BITS);
    watchdog_reboot(0, 0, 0);
    while (1) { }
}
void __not_in_flash_func(kzcap_hardfaultC)(const u32* frame)
{
    hw_set_bits(&clocks_hw->wake_en1, CLOCKS_WAKE_EN1_CLK_SYS_WATCHDOG_BITS);    // the scratch registers and the reboot need it
    watchdog_hw->scratch[1] = 0x10 + get_core_num();
    watchdog_hw->scratch[2] = frame[6];     // stacked PC
    watchdog_hw->scratch[3] = frame[5];     // stacked LR
    watchdog_hw->scratch[0] = KZ_FAULT_MAGIC;
    kzcap_reboot();
}
__attribute__((naked)) void isr_hardfault(void)
{
    __asm volatile(
        "movs r0, #4\n"
        "mov r1, lr\n"
        "tst r0, r1\n"
        "beq 1f\n"
        "mrs r0, psp\n"
        "b 2f\n"
        "1: mrs r0, msp\n"
        "2: ldr r1, =kzcap_hardfaultC\n"
        "bx r1\n");
}
static u32 sInfoPage[128];

// ---- card bus handlers (core 0, from the card interrupt) ----
static void __time_critical_func(kzcap_rowDone)(ntr_rom_emu_t* romEmu)
{
    u32 row = (romEmu->cmd0 >> 16) & 0xFF;
    sRowsSeen++;
    if (row == 191 && sRowToFrame && sAccept)
    {
        sAccept = 0;
        sFrameNo = romEmu->cmd0 & 0xFFFF;
        sFrameReady = 1;
        __sev();                        // wakes core 1
    }
}

void __time_critical_func(kzcap_rowCmd0)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word;
    ntrc_beginRead(pio, 512);
    ntrc_finishGameNoScrambleCmd0(romEmu);
}

void __time_critical_func(kzcap_rowCmd1)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word; (void)pio;
    u32 row = (romEmu->cmd0 >> 16) & 0xFF;
    sRowToFrame = sAccept && row < 192 && !romEmu->r4Mode && !sKsMode;
    if (sRowToFrame) sRowsToFrame++;
    u32* dest = sRowToFrame ? &sFrame[row * 128] : sScratchRow;
    ntrc_finishGameNoScrambleCmd1WithReadPayload(romEmu, dest, 512, kzcap_rowDone);
}

// ---- second screen: blocks of the DS's second-engine graphics data (EE gg ii ii + 512 bytes), passed on to the PC ----
// gg = generation, ii ii = block index (kzgame.c). The generation is ours: it steps when a viewer connects and when a
// block had to be refused (ring full), and is reported in the status. The DS then sends everything again under the new
// generation; blocks of an older one are dropped here. To the PC: 'S', generation, index (u16), 512 bytes.
#define SUB_RING 4                     // RAM is nearly full; the DS asks how many are free before it sends (status bits 4-7)
#define SUB_BLOCKS 517
static u32 sSubRing[SUB_RING][129];   // word 0 = index | generation << 16
static volatile u32 sSubW, sSubR, sSubGen, sSubTaken, sSubRefused, sSubOld, sSubAccepting;
static void __time_critical_func(kzcap_subDone)(ntr_rom_emu_t* romEmu)
{
    (void)romEmu;
    if (sSubAccepting)
    {
        sSubAccepting = 0; sSubW++; sSubTaken++;
        // Wake core 0 (USB), which sleeps until an interrupt: without this a block waited for the next captured picture
        // (hardware, 10 Dec: the second screen stood still while the captured screen did).
        if (sio_hw->fifo_st & SIO_FIFO_ST_RDY_BITS) sio_hw->fifo_wr = 1;
        __sev();
    }
}
void __time_critical_func(kzcap_subCmd0)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word;
    ntrc_beginRead(pio, 512);
    ntrc_finishGameNoScrambleCmd0(romEmu);
}
void __time_critical_func(kzcap_subCmd1)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word; (void)pio;
    u32 gen = (romEmu->cmd0 >> 16) & 3, index = romEmu->cmd0 & 0x3FF;
    u32* dest = sScratchRow;
    sSubAccepting = 0;
    if (!sPcConnected || sKsMode || gen != sSubGen || index >= SUB_BLOCKS) sSubOld++;
    else if (sSubW - sSubR >= SUB_RING) { sSubRefused++; sSubGen = (sSubGen + 1) & 3; }    // lost: have it all sent again
    else
    {
        u32* slot = sSubRing[sSubW % SUB_RING];
        slot[0] = index | (gen << 16);
        dest = slot + 1;
        sSubAccepting = 1;
    }
    ntrc_finishGameNoScrambleCmd1WithReadPayload(romEmu, dest, 512, kzcap_subDone);
}

// ---- KS1 pass-through: EF ss ss pp LL LL xx xx + 512 bytes (ks1pass.h) ----
static void __time_critical_func(kzcap_ksDone)(ntr_rom_emu_t* romEmu)
{
    (void)romEmu;
    if (ks1_pieceDone(&sKs))
    {
        if (sio_hw->fifo_st & SIO_FIFO_ST_RDY_BITS) sio_hw->fifo_wr = 1;     // wake core 0 (USB) from its sleep
        __sev();
    }
}
void __time_critical_func(kzcap_ksCmd0)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word;
    ntrc_beginRead(pio, 512);
    ntrc_finishGameNoScrambleCmd0(romEmu);
}
void __time_critical_func(kzcap_ksCmd1)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)pio;
    if (!sKsMode) { sKsMode = 1; sUsbWanted = true; __sev(); }    // core 1 leaves the encoder and hands over the ring
    u32* dest = ks1_piece(&sKs, sKzRing, romEmu->cmd0, word, sKsOwner && sPcConnected);
    ntrc_finishGameNoScrambleCmd1WithReadPayload(romEmu, dest ? dest : sScratchRow, 512, kzcap_ksDone);
}

#define KZ_BUSY_READS 1600u   // hardware 11 Dec: walking peaks at about 1240 reads per window, real loads start at about 1980
static u32 sSdEver, sSdPeak, sSdBusyHits;      // peak = most game reads seen in one 131 ms window since the last report
void __time_critical_func(kzcap_statusCmd0)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word;
    sUsbWanted = true;              // USB starts only when a capture app asks: the loader and launcher run exactly as on stock
    ntrc_beginWrite(pio, 4);
    // Bit 23: the game itself is loading from the card (many SD commands in a short time), as seen at an ED. The DS-side
    // sender then keeps off the card: on hardware (11 Dec) Diamond hung, black, when rows were sent during its load.
    // "Any read in the last half second" was too wide: Diamond reads a little all the time in the overworld, and the
    // capture then ran at 0-3 pictures a second (hardware, 11 Dec). Now: KZ_BUSY_READS or more per 131 ms, held 200 ms.
    // The answer goes out first, from what the last ED worked out: the bookkeeping below made the answer late when it
    // came before the write (hardware, 11 Dec: the DS side then sent nothing at all).
    extern volatile u32 gKzSdCmds;
    static u32 sWinCount, sWinStart, sBusyTime;
    u32 now = timer_hw->timerawl;
    u32 gameBusy = sSdEver && (now - sBusyTime) < 200000u;
    u32 st;
    if (sKsMode)
    {
        u32 room = ks1_free(&sKs);
        st = (gameBusy ? 0x00800000u : 0u) | 0x4B000000u | (KZ_VERSION << 16) | ((sKs.taken & 0xFF) << 8) | ((room > 15 ? 15 : room) << 4)
            | ((sHostGen & 3) << 2) | (sPcConnected ? 2u : 0u) | ((sKsOwner && sPcConnected && room) ? 1u : 0u);
    }
    else
        st = (gameBusy ? 0x00800000u : 0u) | 0x4B000000u | (KZ_VERSION << 16) | ((sFramesDone & 0xFF) << 8) | (sPcConnected ? 2u : 0u) | ((sAccept && sPcConnected) ? 1u : 0u) | (sSubGen << 2) | ((SUB_RING - (sSubW - sSubR)) << 4);
    ntrc_writeWord(pio, st);
    u32 cnt = gKzSdCmds, delta = cnt - sWinCount, units = (now - sWinStart) >> 17;
    if (delta > sSdPeak && units <= 1) sSdPeak = delta;
    if (delta >= KZ_BUSY_READS * (units ? units : 1)) { sBusyTime = now; sSdEver = 1; sSdBusyHits++; }
    if (units) { sWinCount = cnt; sWinStart = now; }
    sEdCount++; sLastStatus = st;
    u32 kind = (romEmu->cmd0 >> 16) & 0xFF;
    if (kind & 0x80) sEd0[1 + (kind & 1)] = romEmu->cmd0;
    else if (romEmu->cmd0 & 0x00FFFFFF) sEd0[0] = romEmu->cmd0;
    ntrc_finishGameNoScrambleCmd0(romEmu);
}

void __time_critical_func(kzcap_statusCmd1)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)pio;
    u32 kind = (romEmu->cmd0 >> 16) & 0xFF;
    if (kind & 0x80) sEd1[1 + (kind & 1)] = word;
    else if (romEmu->cmd0 & 0x00FFFFFF) sEd1[0] = word;
    ntrc_finishGameNoScrambleCmd1(romEmu);
}

const u32* kzcap_infoPage(void)
{
    sInfoPage[0] = 0x41435A4B;      // "KZCA"
    sInfoPage[1] = 0x00003150;      // "P1"
    sInfoPage[2] = KZ_VERSION;
    sInfoPage[3] = 192;             // rows per frame
    sInfoPage[4] = 512;             // bytes per row
    sInfoPage[5] = 3;               // capabilities: bit 0 = KS1 pass-through on EF (build-s10); bit 1 = always ready (s14,
                                    // #92): host generation in ED bits 3-2, the DS never waits for a host
    sInfoPage[8] = sFramesDone;     // statistics for the DS app (B7 is safe to read at any time)
    sInfoPage[9] = sLastEncCycles;  // RP2040 cycles (200 MHz) the last frame took to encode
    sInfoPage[10] = sMaxEncCycles;
    sInfoPage[11] = sRowsSeen;
    sInfoPage[12] = sLastEncBytes;
    sInfoPage[13] = sPcConnected;
    return sInfoPage;
}

// ---- called by the firmware ----
void kzcap_onUnscrambledMode(void) { }

void kzcap_onCardResetFalling(void)
{
    if (!sUsbStarted)
        return;
    // the KEY2 ring needs the USB memory back for the next boot: start over from a clean reboot
    hw_set_bits(&clocks_hw->wake_en1, CLOCKS_WAKE_EN1_CLK_SYS_WATCHDOG_BITS);
    watchdog_hw->scratch[1] = 0x30; watchdog_hw->scratch[2] = 0; watchdog_hw->scratch[0] = KZ_FAULT_MAGIC;   // a normal reset, not a fault
    kzcap_reboot();
}

void ntrc_resetUsb(void) { }        // the stock DS-driven USB is not part of this build

// ---- core 1 ----
static void kzcap_wakeCore0(void)
{
    if (sio_hw->fifo_st & SIO_FIFO_ST_RDY_BITS)
        sio_hw->fifo_wr = 1;        // raises SIO_IRQ_PROC0 on core 0 (wakes it from WFI)
    __sev();
}

// Returns true when it encoded a frame. Called by core 1 whenever the card is in unscrambled mode.
bool __not_in_flash_func(kzcap_core1_step)(void)
{
    if (sKsMode)                                    // KS1 pass-through: the encoder never runs again, the ring is core 0's
    {
        sAccept = 0; sFrameReady = 0; sEncReset = 0;
        if (!sKsOwner) { __dmb(); sKsOwner = 1; }
        return false;
    }
    if (sEncReset)
    {
        fake_now = 0;
        enc_init();
        sRingRead = 0;                              // core 0 restarts with us (it does not drain while sEncReset is set)
        sAccept = !sKsMode;
        __dmb();
        sEncReset = 0;
        return false;
    }
    if (!sFrameReady)
        return false;
    if (sLevel == 1)                                 // experiment: take the rows, skip the encoder
    {
        sFrameReady = 0;
        sFramesDone++;
        if (sPcConnected) sAccept = 1;
        return true;
    }
    // never overwrite what core 0 has not sent yet: start an update only with an empty ring
    while (sRingRead != STATS[2] && sPcConnected && !sEncReset && !sKsMode)
        __wfe();
    if (sKsMode)                                     // pass-through switched on while we waited: the frame is not wanted
        return false;
    sFrameReady = 0;
    static u32 frameHi, lastLo;
    u32 lo = sFrameNo;
    if (lo < lastLo) frameHi += 0x10000;
    lastLo = lo;
    u32 f = frameHi | lo;
    fake_now = f * FRAME_CYC;
    systick_hw->rvr = 0xFFFFFF; systick_hw->cvr = 0; systick_hw->csr = 5;     // core clock, no interrupt
    enc_frame((const u16*)sFrame, 0, f, 0, 0);
    sLastEncCycles = (0xFFFFFF - systick_hw->cvr) & 0xFFFFFF;
    if (sLastEncCycles > sMaxEncCycles) sMaxEncCycles = sLastEncCycles;
    sLastEncBytes = upd_bytes;
    sFramesDone++;
    kzcap_wakeCore0();
    if (sPcConnected && !sKsMode)
        sAccept = 1;
    return true;
}

// ---- core 0: USB ----
static void __not_in_flash_func(kzcap_fifoIrq)(void)
{
    while (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS)
        (void)sio_hw->fifo_rd;
    sio_hw->fifo_st = 0xFF;          // clear error flags
}

// Installed at power-on, long before the DS talks to the card: the SDK's handler set-up masks all interrupts for a
// moment, which must not happen while a game is reading (kzcap_startUsb runs in the middle of Diamond's load).
void dcd_int_handler(uint8_t rhport);
static void __not_in_flash_func(kzcap_usbIrq)(void) { dcd_int_handler(0); }
static void kzcap_installIrqHandlers(void)
{
    irq_set_exclusive_handler(USBCTRL_IRQ, kzcap_usbIrq);      // stays disabled until TinyUSB enables it
    irq_set_exclusive_handler(SIO_IRQ_PROC0, kzcap_fifoIrq);
    irq_set_priority(SIO_IRQ_PROC0, 0xC0);
}

static void kzcap_startUsb(void)
{
    pwr_disableAfterBootPowerSaving();
    pwr_disableUsbPowerSaving();
    irq_set_enabled(SIO_IRQ_PROC0, true);
    tusb_init();
    sUsbStarted = true;
}

static u32 sSendOffset;              // bytes of the current packet (incl. the 4-byte header) already sent

// Once a second, between packets: a text packet "KZINFO ..." with the card mode and the capture counters. The viewer shows
// it on its status line. m = card mode (3 = unscrambled game), r4 = R4 mode, acc = accepting rows, rst = encoder reset
// pending, ed = status requests, st = last status word, rows = rows seen, tof = rows taken into the frame, fr = frames encoded.
static void kzcap_putHex(char** p, const char* name, u32 v)
{
    char* q = *p;
    while (*name) *q++ = *name++;
    *q++ = '=';
    for (int i = 28; i >= 0; i -= 4) { u32 d = (v >> i) & 15; if (d || i == 0 || q[-1] != '=') *q++ = (char)(d < 10 ? '0' + d : 'A' + d - 10); }
    *q++ = ' ';
    *p = q;
}
// Counters kept by the SD card command handlers and the unknown-command handler (see there).
extern volatile u32 gKzSdDeferredReads, gKzSdAdoptedReads, gKzSdDeferredWrites;
extern volatile u32 gKzUnknownCmds, gKzUnknownCmd0, gKzUnknownCmd1;
volatile uint32_t gKzUsbIrqWasOn;     // see _osal_q_lock in TinyUSB's osal_pico.h (capture build)
extern volatile u32 gKzLateCmds, gKzSdCmds;      // SD commands answered late / in all (ntrCardRomGameSd.cpp)
extern volatile u32 gKzAbortCmds;               // of the late ones, not answered at all (fix C, ntrCardRomGameNoScramble.c)
extern volatile u32 gKzRxStalls;     // times the card bus state machine stalled on a full receive fifo (#66, ntrCardRomGameNoScramble.c)
static void kzcap_sampleRxStall(void)
{
    // also between payloads (those are checked at their end): RXSTALL of state machine 0, card bus data was lost
    u32 save = save_and_disable_interrupts();
    if (pio0_hw->fdebug & 1u) { pio0_hw->fdebug = 1u; gKzRxStalls++; }
    restore_interrupts(save);
}

static char sReportMsg[640];          // the once-a-second record (KZINFO, or the KS1 text line)
static void kzcap_report(void)
{
    // Time base: the USB frame number (1 kHz, counted by the USB controller from the host's start-of-frame packets).
    // The RP2040 timer cannot be used: the SD code switches the timer's clock off except for one second after each read
    // (SdCard::StopSequentialReadAlarm), so time_us_32() stands still most of the time and a report timed by it stops.
    static u32 last;
    u32 now = usb_hw->sof_rd & 0x7FF;
    if (((now - last) & 0x7FF) < 1000) return;
    kzcap_sampleRxStall();
    char* msg = sReportMsg;
    char* p = msg;
    const char* head = "KZINFO ";
    while (*head) *p++ = *head++;
    if (sBootF[0] == KZ_FAULT_MAGIC || sBootWd)
    {
        kzcap_putHex(&p, "WD", sBootWd);
        kzcap_putHex(&p, "cause", sBootF[0] == KZ_FAULT_MAGIC ? sBootF[1] : 0);
        kzcap_putHex(&p, "pc", sBootF[2]);
        kzcap_putHex(&p, "lr_or_step", sBootF[3]);
    }
    kzcap_putHex(&p, "L", sLevel);
    kzcap_putHex(&p, "c0", sCore0Loops);
    kzcap_putHex(&p, "m", ((volatile ntr_rom_emu_t*)&gNtrRomEmu)->mode);
    kzcap_putHex(&p, "r4", ((volatile ntr_rom_emu_t*)&gNtrRomEmu)->r4Mode);
    kzcap_putHex(&p, "acc", sAccept);
    kzcap_putHex(&p, "rst", sEncReset);
    kzcap_putHex(&p, "ed", sEdCount);
    kzcap_putHex(&p, "st", sLastStatus);
    kzcap_putHex(&p, "rows", sRowsSeen);
    kzcap_putHex(&p, "tof", sRowsToFrame);
    kzcap_putHex(&p, "fr", sFramesDone);
    kzcap_putHex(&p, "e0", sEd0[0]);                  // DS heartbeat: ED, flags, permissions granted, used
    kzcap_putHex(&p, "e1", sEd1[0]);                  // pictures handed over, finished
    kzcap_putHex(&p, "sent", sEd0[1] & 0xFFFF);       // DS: pictures sent
    kzcap_putHex(&p, "same", sEd1[1] >> 16);          // DS: pictures not sent because unchanged
    kzcap_putHex(&p, "skip", sEd1[1] & 0xFFFF);       // DS: pictures given up (no PC, encoder never free)
    kzcap_putHex(&p, "lw", sEd0[2] & 0xFFFF);         // DS: steps that found the card lock, the slot or DMA 2 busy
    kzcap_putHex(&p, "df", sEd1[2] >> 16);            // DS: rows whose DMA did not run
    kzcap_putHex(&p, "calls", sEd1[2] & 0xFFFF);      // DS: times the ARM7 went idle (16 bits, wraps)
    kzcap_putHex(&p, "sb", sSubTaken);                // second screen: blocks passed on,
    kzcap_putHex(&p, "sbr", sSubRefused);             // refused because the ring was full (each one forces a resend of all),
    kzcap_putHex(&p, "sbo", sSubOld);                 // dropped: older generation or no viewer
    kzcap_putHex(&p, "c1", gKzCore1Loops);
    kzcap_putHex(&p, "rdy", sFrameReady);
    kzcap_putHex(&p, "sdd", gKzSdDeferredReads);      // reads the stock firmware would have crashed on
    kzcap_putHex(&p, "sda", gKzSdAdoptedReads);       // read-aheads reused by the next read
    kzcap_putHex(&p, "sdw", gKzSdDeferredWrites);     // writes the stock firmware would have crashed on
    kzcap_putHex(&p, "rxs", gKzRxStalls);             // card bus receive overruns (should stay 0): each one is a payload (SD write) that lost bytes (#66)
    kzcap_putHex(&p, "late", gKzLateCmds + gKzAbortCmds);            // E4/E5 handled after the whole command had arrived (> 0.6 us late), or whose answer word was handed over only once the bus already waited for it
    kzcap_putHex(&p, "abort", gKzAbortCmds);          // of those, not answered (handler started too late): the DS read FF once, nothing moved on
    kzcap_putHex(&p, "sdc", gKzSdCmds + gKzAbortCmds);               // E4/E5 commands in all
    kzcap_putHex(&p, "sdp", sSdPeak); sSdPeak = 0;    // most of them in one 131 ms window since the last report
    kzcap_putHex(&p, "gb", sSdBusyHits);              // times "the game is loading" was raised
    kzcap_putHex(&p, "unk", gKzUnknownCmds);          // unknown card commands (since s11 the card bus stays on: fix D)
    if (gKzUnknownCmds) { kzcap_putHex(&p, "u0", gKzUnknownCmd0); kzcap_putHex(&p, "u1", gKzUnknownCmd1); }
    kzcap_putHex(&p, "pirq", irq_is_enabled(PIO0_IRQ_0));
    kzcap_putHex(&p, "stk", kzcap_stackFree());       // bytes of core 0's stack never used
    u32 len = (u32)(p - msg);
    if (tud_cdc_write_available() < len + 4) return;
    u8 hdr[4] = { 'K', 'Z', (u8)len, (u8)(len >> 8) };
    tud_cdc_write(hdr, 4);
    tud_cdc_write(msg, len);
    tud_cdc_write_flush();
    last = now;
}

// KS1 pass-through, once a second instead of KZINFO:
// "kzpico fw=s14 mode=ks1 slots=N drop=N sdc=N late=N abort=N rxst=N gen=N stuck=N unk=N stk=N\n".
static void kzcap_putDec(char** p, const char* name, u32 v)
{
    char* q = *p;
    *q++ = ' ';
    while (*name) *q++ = *name++;
    *q++ = '=';
    char d[10]; int n = 0;
    do { d[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *q++ = d[--n];
    *p = q;
}
static void kzcap_reportKs(void)
{
    static u32 last;
    u32 now = usb_hw->sof_rd & 0x7FF;
    if (((now - last) & 0x7FF) < 1000) return;
    char* msg = sReportMsg;
    char* p = msg;
    kzcap_sampleRxStall();
    const char* head = "kzpico fw=s14 mode=ks1";
    while (*head) *p++ = *head++;
    kzcap_putDec(&p, "slots", ks1_free(&sKs));
    kzcap_putDec(&p, "drop", sKs.drops);
    kzcap_putDec(&p, "sdc", gKzSdCmds + gKzAbortCmds);
    kzcap_putDec(&p, "late", gKzLateCmds + gKzAbortCmds);
    kzcap_putDec(&p, "abort", gKzAbortCmds);
    kzcap_putDec(&p, "rxst", gKzRxStalls);            // card bus receive overruns: SD writes that lost bytes (#66), should stay 0
    kzcap_putDec(&p, "gen", sHostGen & 3);           // s14: host generation (ED bits 3-2): steps on a new viewer and on a stuck-host drop
    kzcap_putDec(&p, "stuck", sStuckDrops);          // s14: times the queue was emptied because the host read nothing for 200 ms
    kzcap_putDec(&p, "unk", gKzUnknownCmds);          // since s11 the card bus stays on after one (fix D)
    kzcap_putDec(&p, "stk", kzcap_stackFree());
    *p++ = '\n';
    u32 len = (u32)(p - msg);
    if (tud_cdc_write_available() < len) return;
    tud_cdc_write(msg, len);
    tud_cdc_write_flush();
    last = now;
}

// KS1 packets: A5 5A, u16 LE length, the packet. A packet may go out in parts (sSendOffset), as the encoder's do.
static void kzcap_drainKs(void)
{
    bool wrote = false;
    const u8* data;
    u32 len;
    while ((len = ks1_next(&sKs, sKzRing, &data)) != 0)
    {
        u8 hdr[4] = { 0xA5, 0x5A, (u8)len, (u8)(len >> 8) };
        while (sSendOffset < 4 + len)
        {
            u32 avail = tud_cdc_write_available();
            if (!avail) break;
            u32 n;
            if (sSendOffset < 4) n = tud_cdc_write(hdr + sSendOffset, 4 - sSendOffset > avail ? avail : 4 - sSendOffset);
            else { u32 left = 4 + len - sSendOffset; n = tud_cdc_write(data + (sSendOffset - 4), left > avail ? avail : left); }
            sSendOffset += n; wrote = true;
            if (n) sKsProgressAt = timer_hw->timerawl;
            if (!n) break;
        }
        if (sSendOffset < 4 + len) break;
        sSendOffset = 0;
        ks1_sent(&sKs);
    }
    if (sKs.r == sKs.w) sKsProgressAt = timer_hw->timerawl;
    if (wrote) tud_cdc_write_flush();
}

// s14 (#92): a host holds the port open (DTR) but has read nothing for KZ_STUCK_US while packets wait. Throw away the
// queue and what TinyUSB still holds, so the DS gets room again at once, and step the host generation, so the sender
// sends its full state when the host reads again. (The page finds the next whole A5 5A packet after a cut one.)
static bool kzcap_ksStuck(void)
{
    return sPcConnected && sKs.r != sKs.w && (timer_hw->timerawl - sKsProgressAt) > KZ_STUCK_US;
}
static void kzcap_dropStuck(void)
{
    ks1_flush(&sKs);
    tud_cdc_write_clear();
    sSendOffset = 0;
    sHostGen++;
    sStuckDrops++;
    sKsProgressAt = timer_hw->timerawl;
}

// Second-screen blocks go out between the encoder's packets, never inside one, and only whole.
static void kzcap_drainSub(void)
{
    bool wrote = false;
    while (sSubR != sSubW && sSendOffset == 0 && tud_cdc_write_available() >= 4 + 4 + 512)
    {
        const u32* slot = sSubRing[sSubR % SUB_RING];
        u8 hdr[8] = { 'K', 'Z', (u8)516, (u8)(516 >> 8), 'S', (u8)(slot[0] >> 16), (u8)slot[0], (u8)(slot[0] >> 8) };
        tud_cdc_write(hdr, 8);
        tud_cdc_write(slot + 1, 512);
        sSubR++;
        wrote = true;
    }
    if (wrote) tud_cdc_write_flush();
}

static void kzcap_drain(void)
{
    const u8* ring = (const u8*)sKzRing;
    u32 rd = sRingRead;
    bool wrote = false;
    while (rd != STATS[2])
    {
        u32 len = *(const u16*)(ring + rd);
        if (len == 0xFFFF) { rd = 0; sSendOffset = 0; continue; }
        if (len == 0) break;
        u8 hdr[4] = { 'K', 'Z', (u8)len, (u8)(len >> 8) };
        while (sSendOffset < 4 + len)
        {
            u32 avail = tud_cdc_write_available();
            if (!avail) break;
            u32 n;
            if (sSendOffset < 4) n = tud_cdc_write(hdr + sSendOffset, 4 - sSendOffset > avail ? avail : 4 - sSendOffset);
            else { u32 left = 4 + len - sSendOffset; n = tud_cdc_write(ring + rd + 4 + (sSendOffset - 4), left > avail ? avail : left); }
            sSendOffset += n; wrote = true;
            if (!n) break;
        }
        if (sSendOffset < 4 + len) break;
        sSendOffset = 0;
        rd += 4 + ((len + 3) & ~3u);
    }
    sRingRead = rd;
    if (wrote) tud_cdc_write_flush();
    __sev();                          // core 1 may be waiting for an empty ring
}

// Called by the main loop right before it sleeps (interrupts still on: this runs from flash and must not hold them off):
// true when kzcap_core0_poll() has something to do that arrived while the loop was busy.
bool kzcap_core0_hasWork(void)
{
    if (sUsbWanted && !sUsbStarted)
        return true;
    if (!sUsbStarted)
        return false;
    if (tud_task_event_ready())
        return true;
    if (sKsOwner)
        return sPcConnected && sKs.r != sKs.w && (tud_cdc_write_available() != 0 || kzcap_ksStuck());
    if (sPcConnected && sSubR != sSubW && tud_cdc_write_available() >= 520)
        return true;
    return sPcConnected && !sEncReset && sLevel == 3 && sRingRead != STATS[2] && *(const u16*)((const u8*)sKzRing + sRingRead) != 0
        && tud_cdc_write_available() != 0;
}

void kzcap_core0_poll(void)
{
    if (sUsbWanted && !sUsbStarted)
        kzcap_startUsb();
    if (!sUsbStarted)
        return;
    kzcap_crumb(6);
    if (tud_task_event_ready())     // nothing queued: stay out of the USB stack (and its locks) altogether
        tud_task();
    kzcap_crumb(7);
    bool conn = tud_cdc_connected();
    if (conn && !sPcConnected)
    {
        sSendOffset = 0;
        ks1_flush(&sKs);
        sKsProgressAt = timer_hw->timerawl;
        sHostGen++;                   // s14: a new viewer has none of the stream: the DS sender sends its full state
        sPcConnected = true;
        sEncReset = 1;                // a new viewer: start the stream from a full picture
        sSubR = sSubW;                // and the second screen from nothing
        sSubGen = (sSubGen + 1) & 3;
        __sev();
    }
    else if (!conn && sPcConnected)
    {
        sPcConnected = false;
        sAccept = 0;
        sRingRead = STATS[2];         // drop whatever was waiting
        ks1_flush(&sKs);
        sSendOffset = 0;
        __sev();
    }
    sCore0Loops++;
    if (sKsOwner)                     // KS1 pass-through: nothing of the capture path runs any more
    {
        static bool sKsStarted;
        if (!sKsStarted) { sKsStarted = true; sSendOffset = 0; sKsProgressAt = timer_hw->timerawl; }   // an encoder packet cut short: the KS1 page skips it
        while (tud_cdc_available()) (void)tud_cdc_read_char();
        if (sPcConnected)
        {
            kzcap_drainKs();
            if (kzcap_ksStuck()) kzcap_dropStuck();
            if (sSendOffset == 0) kzcap_reportKs();
        }
        return;
    }
    while (tud_cdc_available())                      // experiment level from the PC: "M1".."M3"
    {
        int c = tud_cdc_read_char();
        if (c >= '1' && c <= '3') sLevel = (u32)(c - '0');
    }
    if (sPcConnected && !sEncReset)
    {
        if (sLevel == 3) kzcap_drain();
        else { sRingRead = STATS[2]; __sev(); }       // experiment: drop the encoder's output instead of sending it
    }
    if (sPcConnected)
        kzcap_drainSub();
    if (sPcConnected && sSendOffset == 0)
        kzcap_report();
}


// ---- E8-EB: the stock DS-driven USB commands, answered as an idle port (same bus behaviour as the stock handlers) ----
// The 512 bytes these commands write are thrown away, and reads return zeros: they share the row scratch buffer, which
// holds nothing worth keeping between card commands (build-s10 needed the RAM for KS1 pass-through).
#define sUsbStubBuf sScratchRow
static void __time_critical_func(kzcap_usbWriteDone)(ntr_rom_emu_t* romEmu) { (void)romEmu; }   // the IRQ code always calls the callback
void __time_critical_func(kzcap_usbCommandCmd1)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word;
    ntrc_noPayload(pio);
    ntrc_finishGameNoScrambleCmd1(romEmu);
}
void __time_critical_func(kzcap_usbWriteCmd0)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word; (void)pio;
    ntrc_finishGameNoScrambleCmd0(romEmu);
}
void __time_critical_func(kzcap_usbWriteCmd1)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    if ((romEmu->cmd0 & 1) && word == 0)
    {
        ntrc_noPayload(pio);
        ntrc_finishGameNoScrambleCmd1(romEmu);
    }
    else
    {
        ntrc_beginRead(pio, 512);
        ntrc_finishGameNoScrambleCmd1WithReadPayload(romEmu, sUsbStubBuf, 512, kzcap_usbWriteDone);
    }
}
void __time_critical_func(kzcap_usbReadCmd0)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word;
    ntrc_beginWrite(pio, 512);
    for (int i = 0; i < 128; i++) sUsbStubBuf[i] = 0;
    ntrc_dmaToBus(sUsbStubBuf, 512);
    ntrc_finishGameNoScrambleCmd0(romEmu);
}
void __time_critical_func(kzcap_usbReadCmd1)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word; (void)pio;
    ntrc_finishGameNoScrambleCmd1(romEmu);
}
void __time_critical_func(kzcap_usbEventCmd0)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word; (void)pio;
    ntrc_finishGameNoScrambleCmd0(romEmu);
}
void __time_critical_func(kzcap_usbEventCmd1)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    (void)word;
    ntrc_beginWrite(pio, 4);
    ntrc_writeWord(pio, 0x80000000u);        // "no event" (last-event flag, event 0)
    ntrc_finishGameNoScrambleCmd1(romEmu);
}
