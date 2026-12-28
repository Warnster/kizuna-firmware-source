#pragma once
/* Kizuna game sound (KZ_REDRAW builds, ADR 0003, issue #64). The ARM7 stores that write the sound chip are found by code
 * shape (dsi/redraw/snd7find.py is the same search in Python), each is replaced by a branch to a trampoline that does the
 * store and logs it (kzSound7.s), and the log goes to the ARM9 sender (dsi/redraw/kzsnd.c) through NWRAM slots C6/C7.
 * Addresses: dsi/redraw/kzmap.h (KZ_SND9, KZ_SND7, KZ_SNDLOG, and the ARM7 window below). */
#include "common.h"
#include "ndsHeader.h"

#define KZ_SND9_ADDRESS         0x030A6000      // the sender's sound state: word 0 = on, word 1 = log slot it holds (1 = C7)
#define KZ_SND7_ADDRESS         0x030A8000      // slot C5 as the ARM9 sees it while the loader fills it
#define KZ_SNDLOG_ADDRESS       0x030B0000      // slots C6 and C7 as the ARM9 sees them
#define KZ_SND7_ARM7_ADDRESS    0x03128000      // slot C5 as the ARM7 sees it
#define KZ_SND_LOG_MAGIC        0x37535A4B      // "KZS7": this log slot is the ARM7's (kzSound7.s)
/* The ARM7's NWRAM-C window: 0x03100000-0x0313FFFF, 256 KB image, so slot n sits at 0x03100000 + n * 32 KB. Set by the
 * loader's ARM7 while it still may (NdsLoader::RemapWram); the game never uses these mirrors of its shared WRAM. */
#define KZ_SND_ARM7_MBK8        ((0x28u << 19) | (3u << 12) | (0x20u << 3))

/// @brief Finds the game's ARM7 sound-chip stores and replaces each with a branch to a trampoline. The trampolines and
/// the logger are built in a buffer that kzSoundCopyToNwram puts in slot C5. Call while the ARM7 program is in main
/// memory, before it starts. @return The number of stores patched (0: no game sound).
u32 kzSoundPatchArm7(const nds_header_ntr_t* romHeader);
/// @brief Copies the logger and trampolines to slot C5, readies log slot C6, and hands both to the ARM7. Call from
/// kzRedrawCopyToNwram, after it has mapped NWRAM to the ARM9 and cleared it.
void kzSoundCopyToNwram();
