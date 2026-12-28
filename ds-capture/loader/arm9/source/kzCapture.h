#pragma once
/* Kizuna capture (KZ_CAPTURE builds only). The in-game code is in kzgame/kzgame.c, built into two position-independent
 * parts: kz9.bin (ARM9 hook + shared state) goes into the ARM9 patch heap, which the game's ARM9 may run and access;
 * kz7.bin (the row sender) goes into the ARM7's main-RAM arena and gets the shared state's address in its header. */
#include "common.h"

/// @brief Set by the ARM9 patch step when the ARM9 part is installed: game address of the shared state, else 0.
extern u32 gKzSharedAddress;
extern u32 gKzSubQueue;

/// @brief Largest free block of the ARM9 patch heap seen by the ARM9 patch step (diagnostics).
extern u32 gKzHeapFree;

/// @brief Supported games: one entry per game code (game and region) that has run on a real DS with capture on.
/// Pearl, HeartGold and SoulSilver use the same engine and bank layout but have not been run on hardware, so they are
/// not listed. ADAE is Diamond, North America (the cartridge used for every hardware session so far).
static inline bool kzIsSupportedGame(u32 gameCode)
{
    return gameCode == ('A' | 'D' << 8 | 'A' << 16 | 'E' << 24);
}
