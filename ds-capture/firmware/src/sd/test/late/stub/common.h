// Host stub of firmware/src/common.h for the card bus simulation (late_host_test.cpp).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef __cplusplus
#include <deque>
#include <map>
#include <vector>
#endif
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32;
typedef unsigned int uint;
#define PIN_CEB 10
#define PIN_WREB 11
#define __scratch_y(x)
#define __scratch_x(x)
#define __not_in_flash(x)
#define __time_critical_func(f) f
#define __not_in_flash_func(f) f
extern int gBreakpoints;
#define __breakpoint() (gBreakpoints++)
// ntrCardRom.h checks the struct layout for the ARM assembly; pointers are 8 bytes here.
#define static_assert(...)
#ifdef __cplusplus
struct SdCard {                     // an operation takes a few main-loop steps
    int state = 0; u8* buf; u32 sector; int stepsLeft; bool write;
    bool IsReady() const { return state == 0; }
    bool TryBeginReadSectors(u8* d, u32 s, u32) { if (state) return false; buf = d; sector = s; write = false; state = 1; stepsLeft = 3; return true; }
    bool TryBeginWriteSectors(const u8* d, u32 s, u32, bool) { if (state) return false; buf = (u8*)d; sector = s; write = true; state = 1; stepsLeft = 3; return true; }
    void Update();
};
extern SdCard gSdCard;
#endif
