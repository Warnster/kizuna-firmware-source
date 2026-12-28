#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
typedef uint32_t u32; typedef uint8_t u8; typedef uint16_t u16; typedef uint64_t u64;
#define __scratch_y(x)
#define __not_in_flash(x)
extern int gBreakpoints;
#define __breakpoint() (gBreakpoints++)
struct pio_hw_t { struct { u32 addr; } sm[4]; u32 fdebug; };   // addr never "out x, 31" here: nothing is late
#define PIO_FDEBUG_TXSTALL_LSB 24
struct ntr_rom_emu_t { u32 cmd0, cmd1; int wordIdx; bool r4Mode; u32* readDataDestination; void (*done)(ntr_rom_emu_t*); };
typedef void (*ntrc_read_data_complete_handler_t)(ntr_rom_emu_t*);
extern u32 gLastWord; extern const u8* gLastDma;
static inline void ntrc_noPayload(pio_hw_t*) {}
static inline void ntrc_beginWrite(pio_hw_t*, int) {}
static inline void ntrc_beginRead(pio_hw_t*, int) {}
static inline void ntrc_writeWord(pio_hw_t*, u32 w) { gLastWord = w; }
static inline void ntrc_dmaToBus(const void* d, u32) { gLastDma = (const u8*)d; }
static inline void ntrc_finishGameNoScrambleCmd0(ntr_rom_emu_t* r) { r->wordIdx = 1; }
static inline void ntrc_finishGameNoScrambleCmd1(ntr_rom_emu_t* r) { r->wordIdx = 0; }
static inline void ntrc_finishGameNoScrambleCmd1WithReadPayload(ntr_rom_emu_t* r, u32* dst, u32, ntrc_read_data_complete_handler_t cb) { r->readDataDestination = dst; r->done = cb; }
extern "C" { void ntrc_gameCmd0Dummy(ntr_rom_emu_t*, u32, pio_hw_t*); void ntrc_gameCmd1Unknown(ntr_rom_emu_t*, u32, pio_hw_t*);
             bool ntrc_kzAbortLate(ntr_rom_emu_t*, pio_hw_t*); extern volatile u32 gKzAbortCmds; }
#define NTR_CMD_ID_GAME_WRITE_SD_DATA 0xF6E10D98
#define WRITE_SD_DATA_IS_FIRST_FLAG 2
#define WRITE_SD_DATA_IS_LAST_FLAG 1
#define WRITE_SD_DATA_FLAGS_MASK 3
// fake SD card: an operation takes a number of main-loop steps
struct SdCard {
    int state = 0; u8* buf; u32 sector; int stepsLeft; bool write;
    bool IsReady() const { return state == 0; }
    bool TryBeginReadSectors(u8* d, u32 s, u32) { if (state) return false; buf = d; sector = s; write = false; state = 1; stepsLeft = 2; return true; }
    bool TryBeginWriteSectors(const u8* d, u32 s, u32, bool) { if (state) return false; buf = (u8*)d; sector = s; write = true; state = 1; stepsLeft = 2; return true; }
    void Update();
};
extern SdCard gSdCard;
