#pragma once
/* Kizuna redraw sender for the DSi (issues #23, #25, #36, #37): the per-game file /_pico/redraw/GAME.kzr, made by
 * dsi/redraw/pack.py. The ARM7 reads it into the DSi's extra main memory; the ARM9 (kzRedraw.cpp) installs it.
 *
 * Version 2 holds no words of the game (docs/adr/0002-game-files-carry-no-game-words.md): wherever the sender needs one
 * (an instruction it moved, a constant of a moved function), the file has a hole, and the loader fills it from the game
 * it has just loaded. The file is for one game version: arm9Hash is the hash of the unpacked ARM9 program (KZR_HASH), and
 * with any other the game starts as with the stock loader. That hash also stands for every word the ARM9 holes and patches
 * expect. Holes and patches in overlays are in a table in NWRAM (one of the sections) for dsi/redraw/overlay.S, which
 * checks the hash of each overlay the same way. */
#define KZR_FILE_ADDRESS    0x02800000
#define KZR_FILE_MAX        0x000C0000
#define KZR_MAGIC           0x47525A4B      // "KZRG"
#define KZR_VERSION         2
#define KZR_FLAG_BOOST      1               // run the ARM9 at 133 MHz
#define KZR_FLAG_SOUND      2               // the sender takes the game's sound (kzSound.h): its queue leaves NWRAM-C slots 5-7 free

/* FNV-1a over the little-endian words of `bytes` (rounded down to words), then the length; dsi/redraw/ndsrom.py kzhash. */
#define KZR_HASH_START      0x811C9DC5u
#define KZR_HASH_PRIME      0x01000193u

struct kzr_header_t
{
    u32 magic, version, gameCode, flags;
    u32 entry;                              // the game's ARM9 entry point: its first two words are replaced
    u32 arm9Hash, arm9Size;                 // the game version: the unpacked ARM9 program as the loader has it
    u32 sectionCount, sectionOffset;        // kzr_section_t: what goes into NWRAM
    u32 patchCount, patchOffset;            // kzr_patch_t, in the ARM9 program
    u32 holeCount, holeOffset;              // kzr_hole_t, whose source is in the ARM9 program
    u32 checksum;                           // sum of all words of the file, with this one as 0
};
struct kzr_section_t { u32 address, size, offset; };
// address: bit 0 = 4 bytes (else 2)
struct kzr_patch_t { u32 address, newValue; };
// count units of 4 bytes (dst bit 0) or 2 from the game at src to dst (an NWRAM address inside a section). A 4-byte unit
// takes the bits of mask from the game and keeps the others; a 2-byte unit is all the game's.
struct kzr_hole_t { u32 dst, src, count, mask; };

/* What the loader tells the page when it has a file for the game but starts it without capture (kzRedraw.cpp): one
 * packet with a record that every reader already skips, 'D' (a DMA, for the record only) with mode KZR_STATUS_MODE:
 * 'D' << 24 | KZR_STATUS_MODE << 16 | reason, game code, hash of the game's ARM9 program, hash the file is for. */
#define KZR_STATUS_MODE         0xFE
#define KZR_STATUS_VERSION      1           // another version of the game: "this version of the game isn't supported yet"
#define KZR_STATUS_BAD_FILE     2           // the file is damaged, of another format, or not for this game code
#define KZR_STATUS_STARTUP      3           // the game's start-up code is not what the file expects
#define KZR_STATUS_NO_AP_LIST   4           // the card has no /_pico/aplist.bin: a game with anti-piracy code would crash
                                            // once patched (#115), so it starts without capture
