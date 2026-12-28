#include "common.h"
#include <stdio.h>
#include "r4.h"
#include "ntrCardRom.h"
#include "ntrCardRomGameNoScramble.h"

#ifdef KZ_CAPTURE
// Capture build: these handlers live in ordinary RAM instead of core 0's 4 KB stack page (scratch Y). They grew with the
// deferred starts below, and every byte in that page is a byte less for core 0's stack, which sits right above the
// card command tables.
#define SD_CODE __not_in_flash("sdcmd")
#else
#define SD_CODE __scratch_y("cpu0")
#endif

static u8 sSdSectorBuf[1024];
static u32 sCurSdSector = 0xFFFFFFFF;
static u32 sSdSectorBuffersSectors[2] = { 0xFFFFFFFF, 0xFFFFFFFF };
static u32 sBufferIndex = 0;
static u32 sReadSector;
static bool sReadBusy = false;
static bool sWriteBusy = false;
static bool sNextWriteBlockQueued = false;
static bool sNextWriteIsLast = false;
static u32 sNextWriteSector = 0xFFFFFFFF;

#ifdef KZ_CAPTURE
// Kizuna capture build: never fault when the SD card is still busy.
// The stock handlers call __breakpoint() (a HardFault without a debugger: core 0 stops for good) when a new read or
// write cannot start because the SD state machine is not idle. That happens when the read-ahead started by the last E5
// of one read has not finished (or not even started: it only runs in the main loop) when the next read's E3 or a
// write's F6 arrives. The stock firmware gets away with it because its main loop does nothing else; the capture build's
// main loop also runs USB. Here the start is remembered instead and made by the E4 poll once the card is idle: the DS
// polls E4 after every E3 and F6 anyway and simply sees "not ready" a little longer.
static bool sDeferredRead = false;          // read sReadSector into buffer sBufferIndex once the SD is idle
static bool sDeferredWrite = false;         // write buffer sBufferIndex to sDeferredWriteSector once the SD is idle
static bool sDeferredWriteKeepOpen = false;
static u32 sDeferredWriteSector;
extern "C" { volatile u32 gKzSdDeferredReads, gKzSdAdoptedReads, gKzSdDeferredWrites; }
// Late-answer detector. E4 and E5 are answered from the first command word, which arrives after 4 of the 8 command
// bytes; the data phase follows the 8th byte with no gap. If the card bus state machine is already waiting for its
// answer (program step 8, "out x, 31") when the handler for the FIRST word starts, the interrupt was served more than
// 0.6 us late and the DS has probably read garbage. gKzPioAnswerAddr is set by main() once the program is loaded.
//
// Fix C: such a late answer is not given at all once the DS is clocking its data (KZ_LATE_START, then
// ntrc_kzAbortLate, which lets an answer inside a gap before the data through; counted in late= and abort=). Given
// late, it went out
// on the NEXT command's clocks (the write loop counts clocks and ignores CEB): the DS read FF for this command, the
// state machine missed the next one, and every later sector of a read came one sector out of step. Aborted, the DS
// reads FF once (E4: "not ready" to a player that wants exactly 1, E5: an FF sector that the player reads again) and
// the firmware stays in step with it: an E4 changes nothing (the next poll sees the same state), an E5 moves on to the
// next sector as if it had been sent (see ntrc_gameGetSdDataCmd0).
// A handler that starts in time but whose length or data word the state machine had to wait for (it stalled at
// "out x, 31" or "pull": the sticky TXSTALL flag, cleared at the start) answered at the last moment or too late:
// counted in late= only.
#define KZ_LATE_START(pio) ((pio)->sm[0].addr == gKzPioAnswerAddr)
#define KZ_TXSTALL (1u << PIO_FDEBUG_TXSTALL_LSB)      // state machine 0's bit
extern "C" { volatile u32 gKzLateCmds, gKzSdCmds; u32 gKzPioAnswerAddr = 0xFFFFFFFF; }
extern "C" void ntrc_gameNoScrambleCmd1Unknown(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);

#endif

extern "C" void SD_CODE ntrc_gameReqSdReadCmd1(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_noPayload(pio);
    sCurSdSector = 0xFFFFFFFF;
#ifdef KZ_CAPTURE
    if (word == sReadSector && (sReadBusy || sDeferredRead) && sSdSectorBuffersSectors[sBufferIndex] != word)
    {
        // The read-ahead in flight (or waiting to start) is exactly this sector, into the current buffer: keep it.
        // E4 reports it ready when it is done.
        gKzSdAdoptedReads++;
        ntrc_finishGameNoScrambleCmd1(romEmu);
        return;
    }
    sReadSector = word;
    if (sSdSectorBuffersSectors[sBufferIndex] != word)
    {
        sSdSectorBuffersSectors[0] = 0xFFFFFFFF;
        sSdSectorBuffersSectors[1] = 0xFFFFFFFF;
        sBufferIndex = 0;
        if (gSdCard.TryBeginReadSectors(&sSdSectorBuf[0], sReadSector, 1))
        {
            sReadBusy = true;
            sDeferredRead = false;
        }
        else
        {
            // SD still busy with the previous read-ahead: E4 starts this read when the card is idle
            sReadBusy = false;
            sDeferredRead = true;
            gKzSdDeferredReads++;
        }
    }
    else
    {
        sDeferredRead = false;
    }
#else
    sReadSector = word;
    if (sSdSectorBuffersSectors[sBufferIndex] != word)
    {
        sSdSectorBuffersSectors[0] = 0xFFFFFFFF;
        sSdSectorBuffersSectors[1] = 0xFFFFFFFF;
        sBufferIndex = 0;
        if (!gSdCard.TryBeginReadSectors(&sSdSectorBuf[0], sReadSector, 1))
        {
            __breakpoint();
        }
        sReadBusy = true;
    }
#endif
    ntrc_finishGameNoScrambleCmd1(romEmu);
}

extern "C" void SD_CODE ntrc_gameGetSdStatCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
#ifdef KZ_CAPTURE
    if (KZ_LATE_START(pio) && ntrc_kzAbortLate(romEmu, pio))
        return;                             // before any state changes: the DS's next E4 sees the same state
    pio->fdebug = KZ_TXSTALL;
#endif
    ntrc_beginWrite(pio, 4);

    bool sdReady;
#ifdef KZ_CAPTURE
    if (sWriteBusy && sDeferredWrite)
    {
        sdReady = false;
        if (gSdCard.TryBeginWriteSectors(&sSdSectorBuf[sBufferIndex * 512], sDeferredWriteSector, 1, sDeferredWriteKeepOpen))
        {
            sDeferredWrite = false;
        }
    }
    else if (!sWriteBusy && sDeferredRead)
    {
        sdReady = false;
        if (gSdCard.TryBeginReadSectors(&sSdSectorBuf[sBufferIndex * 512], sReadSector, 1))
        {
            sDeferredRead = false;
            sReadBusy = true;
        }
    }
    else
#endif
    if (sWriteBusy)
    {
        sdReady = gSdCard.IsReady();
        if (sdReady && !sNextWriteBlockQueued)
        {
            sWriteBusy = false;
        }
    }
    else
    {
        if (sSdSectorBuffersSectors[sBufferIndex] == sReadSector)
        {
            sdReady = true;
        }
        else if (sReadBusy && gSdCard.IsReady())
        {
            sSdSectorBuffersSectors[sBufferIndex] = sReadSector;
            sdReady = true;
            sReadBusy = false;
        }
        else
        {
            sdReady = false;
        }
    }

    ntrc_writeWord(pio, sdReady ? 1 : 0);
    ntrc_finishGameNoScrambleCmd0(romEmu);
#ifdef KZ_CAPTURE
    gKzSdCmds++;
    if (pio->fdebug & KZ_TXSTALL) gKzLateCmds++;
#endif

    if (sWriteBusy && sdReady && sNextWriteBlockQueued)
    {
        if (!gSdCard.TryBeginWriteSectors(&sSdSectorBuf[sBufferIndex * 512], sNextWriteSector, 1, !sNextWriteIsLast))
        {
            __breakpoint();
        }

        sNextWriteBlockQueued = false;
        sNextWriteIsLast = false;
        sNextWriteSector = 0xFFFFFFFF;
    }
}

extern "C" void SD_CODE ntrc_gameGetSdDataCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
#ifdef KZ_CAPTURE
    // An E5 not answered still counts as sent: the DS has read its FF sector and goes on to the next one, so the
    // firmware does too, and only that one sector is wrong (the player reads an all-FF sector again, with its own E3).
    // Staying put instead would put every later sector of the read one out of step, and E5 has no sector number for
    // the DS to ask again with.
    bool kzAbort = KZ_LATE_START(pio) && ntrc_kzAbortLate(romEmu, pio);
    if (!kzAbort)
    {
        pio->fdebug = KZ_TXSTALL;
        ntrc_beginWrite(pio, 512);
        ntrc_dmaToBus(&sSdSectorBuf[sBufferIndex * 512], 512);     // without scrambling to save time
        gKzSdCmds++;
        if (pio->fdebug & KZ_TXSTALL) gKzLateCmds++;
    }
#else
    ntrc_beginWrite(pio, 512);

    // without scrambling to save time
    ntrc_dmaToBus(&sSdSectorBuf[sBufferIndex * 512], 512);
#endif
    sReadSector++;

    sBufferIndex = 1 - sBufferIndex;

#ifdef KZ_CAPTURE
    if (!sReadBusy)
    {
        // This buffer is about to be overwritten by the read-ahead: forget which sector it held. (The stock code keeps
        // the old tag, so a new read of that older sector would be answered with the read-ahead's data.)
        sSdSectorBuffersSectors[sBufferIndex] = 0xFFFFFFFF;
        if (gSdCard.TryBeginReadSectors(&sSdSectorBuf[sBufferIndex * 512], sReadSector, 1))
        {
            sReadBusy = true;
            sDeferredRead = false;
        }
        else
        {
            sDeferredRead = true;       // E4 (or the next E3) starts it
            gKzSdDeferredReads++;
        }
    }
#else
    if (!sReadBusy)
    {
        if (!gSdCard.TryBeginReadSectors(&sSdSectorBuf[sBufferIndex * 512], sReadSector, 1))
        {
            __breakpoint();
        }
        sReadBusy = true;
    }
#endif

#ifdef KZ_CAPTURE
    romEmu->wordIdx = !kzAbort;         // ntrc_finishGameNoScrambleCmd0; aborted: the bus was resynced, wordIdx stays 0
#else
    ntrc_finishGameNoScrambleCmd0(romEmu);
#endif
}

extern "C" void SD_CODE ntrc_gameGetSdDataCmd1(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    // we still need to advance the state
    ntrc_finishGameNoScrambleCmd1(romEmu);
}

extern "C" void SD_CODE ntrc_gameWriteSdDataCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    if ((word & ~WRITE_SD_DATA_FLAGS_MASK) != NTR_CMD_ID_GAME_WRITE_SD_DATA)
    {
        ntrc_gameCmd0Dummy(romEmu, word, pio);
        return;
    }

    ntrc_beginRead(pio, 512);
    sCurSdSector = 0xFFFFFFFF;
    sSdSectorBuffersSectors[0] = 0xFFFFFFFF;
    sSdSectorBuffersSectors[1] = 0xFFFFFFFF;
#ifdef KZ_CAPTURE
    // whatever read-ahead was wanted or is in flight is of no use any more (its buffer tags are gone)
    sReadBusy = false;
    sDeferredRead = false;
#endif

    ntrc_finishGameNoScrambleCmd0(romEmu);
}

static void SD_CODE sdWritePayloadComplete(ntr_rom_emu_t* romEmu)
{
    bool isFirst = (romEmu->cmd0 & WRITE_SD_DATA_IS_FIRST_FLAG) != 0;
    bool isLast = (romEmu->cmd0 & WRITE_SD_DATA_IS_LAST_FLAG) != 0;
    if (isFirst)
    {
#ifdef KZ_CAPTURE
        if (!gSdCard.TryBeginWriteSectors(&sSdSectorBuf[sBufferIndex * 512], romEmu->cmd1, 1, !isLast))
        {
            // SD still busy with a read-ahead: E4 starts the write when the card is idle
            sDeferredWrite = true;
            sDeferredWriteSector = romEmu->cmd1;
            sDeferredWriteKeepOpen = !isLast;
            gKzSdDeferredWrites++;
        }
#else
        if (!gSdCard.TryBeginWriteSectors(sSdSectorBuf, romEmu->cmd1, 1, !isLast))
        {
            __breakpoint();
        }
#endif
        sWriteBusy = true;
    }
    else
    {
        sNextWriteBlockQueued = true;
        sNextWriteIsLast = isLast;
        sNextWriteSector = romEmu->cmd1;
    }
}

extern "C" void SD_CODE ntrc_gameWriteSdDataCmd1(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    if ((romEmu->cmd0 & ~WRITE_SD_DATA_FLAGS_MASK) != NTR_CMD_ID_GAME_WRITE_SD_DATA)
    {
#ifdef KZ_CAPTURE
        // Fix D: a garbled F6 is resynced and counted like any other unknown command. (Stock calls the scrambled game
        // mode's handler here, which also turns the card bus off.)
        ntrc_gameNoScrambleCmd1Unknown(romEmu, word, pio);
#else
        ntrc_gameCmd1Unknown(romEmu, word, pio);
#endif
        return;
    }

    bool isFirst = (romEmu->cmd0 & WRITE_SD_DATA_IS_FIRST_FLAG) != 0;
    if (isFirst)
    {
        sNextWriteBlockQueued = false;
        sNextWriteIsLast = false;
        sNextWriteSector = 0xFFFFFFFF;
#ifdef KZ_CAPTURE
        // A read-ahead still in flight fills buffer sBufferIndex: take the write data into the other buffer, so the
        // SD driver cannot overwrite it before it is written.
        sDeferredWrite = false;
        sBufferIndex = gSdCard.IsReady() ? 0 : 1 - sBufferIndex;
#else
        sBufferIndex = 0;
#endif
    }
    else
    {
        sBufferIndex = 1 - sBufferIndex;
    }

    ntrc_finishGameNoScrambleCmd1WithReadPayload(romEmu,
        (u32*)&sSdSectorBuf[sBufferIndex * 512], 512, sdWritePayloadComplete);
}

#ifdef ENABLE_R4_MODE

extern "C" void SD_CODE ntrc_gameR4StartSdReadCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_beginWrite(pio, 4);
    u32 sector = (romEmu->cmd0 << 8) >> 9;
    u32 result = 0x1F4;
#ifdef KZ_CAPTURE
    sReadBusy = false;          // the R4 commands use the same sector buffer: no E3/E5 read-ahead survives them
    sDeferredRead = false;
#endif
    if (gSdCard.IsReady())
    {
        if (sector == sCurSdSector)
        {
            result = 0;
        }
        else
        {
            if (!gSdCard.TryBeginReadSectors(sSdSectorBuf, sector, 1))
            {
                __breakpoint();
            }
            sCurSdSector = sector;
            sSdSectorBuffersSectors[0] = 0xFFFFFFFF;
            sSdSectorBuffersSectors[1] = 0xFFFFFFFF;
        }
    }
    ntrc_writeWord(pio, result);
    ntrc_finishGameNoScrambleCmd0(romEmu);
}

extern "C" void SD_CODE ntrc_gameR4GetSdDataCmd1(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_beginWrite(pio, 512);
    ntrc_dmaToBus(sSdSectorBuf, 512);
    romEmu->wordIdx = 0;
}

extern "C" void SD_CODE ntrc_gameR4StartSdWriteCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_beginRead(pio, 512);
    sCurSdSector = 0xFFFFFFFF;
    sSdSectorBuffersSectors[0] = 0xFFFFFFFF;
    sSdSectorBuffersSectors[1] = 0xFFFFFFFF;
#ifdef KZ_CAPTURE
    sReadBusy = false;
    sDeferredRead = false;
    sDeferredWrite = false;
#endif
    sNextWriteBlockQueued = false;
    sNextWriteIsLast = false;
    sNextWriteSector = 0xFFFFFFFF;
    ntrc_finishGameNoScrambleCmd0(romEmu);
}

static void SD_CODE r4SdWritePayloadComplete(ntr_rom_emu_t* romEmu)
{
    if (__builtin_expect(!gSdCard.TryBeginWriteSectors(sSdSectorBuf, (romEmu->cmd0 << 8) >> 9, 1, false), false))
    {
        __breakpoint();
    }
}

extern "C" void SD_CODE ntrc_gameR4StartSdWriteCmd1(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_finishGameNoScrambleCmd1WithReadPayload(romEmu, (u32*)sSdSectorBuf, 512, r4SdWritePayloadComplete);
}

extern "C" void SD_CODE ntrc_gameR4GetSdWriteStatCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_beginWrite(pio, 4);
    u32 sdStat = 1;
    if (gSdCard.IsReady())
        sdStat = 0;
    ntrc_writeWord(pio, sdStat);
    ntrc_finishGameNoScrambleCmd0(romEmu);
}

#endif