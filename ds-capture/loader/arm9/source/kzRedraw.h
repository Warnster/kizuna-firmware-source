#pragma once
/* Kizuna redraw sender for the DSi (KZ_REDRAW builds only), see common/kzRedrawFile.h and dsi/redraw/README.md. */
#include "common.h"

struct kz_redraw_t
{
    u32 arm9End;            // end of the game's unpacked ARM9 binary (Arm9Patcher)
    u32 installed;          // the game is patched and the sender goes into NWRAM
    u32 boost;              // keep the ARM9 at 133 MHz
    u32 sound;              // the sender takes the game's sound (KZR_FLAG_SOUND)
    u32 arm9Size;           // size of the unpacked ARM9 binary, and
    u32 arm9Hash;           // its hash (kzRedrawFile.h), taken before the loader patches it: the game version
};
extern kz_redraw_t gKzRedraw;

/// @brief Checks the file at KZR_FILE_ADDRESS, the DSpico's firmware and the viewer, and patches the game in memory.
/// Changes nothing unless everything fits. The ARM7 must be waiting: this uses the card slot.
void kzRedrawInstall(u32 fileSize, bool apListRead);
/// @brief The hash of kzRedrawFile.h (KZR_HASH_START) over \p bytes at \p words.
extern "C" u32 kzRedrawHash(const u32* words, u32 bytes);
/// @brief Maps the DSi's extra memory to the ARM9 and copies the sender there. Before the DSi registers are locked.
void kzRedrawCopyToNwram();
/// @brief Enters the game after the first two instructions of its start-up code, which the relay has replaced.
extern "C" void kzJumpToArm9EntryPoint(void* address);
