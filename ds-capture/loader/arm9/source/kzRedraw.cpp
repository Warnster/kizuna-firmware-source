#ifdef KZ_REDRAW
#include "common.h"
#include "sharedMemory.h"
#include "ndsHeader.h"
#include "ModuleParamsLocator.h"
#include "moduleParams.h"
#include "SdkVersion.h"
#include "kzRedrawFile.h"
#include "cache.h"
#include "kzRedraw.h"
#include "kzSound.h"

kz_redraw_t gKzRedraw;

#define REG32(a)    (*(volatile u32*)(a))
#define REG16(a)    (*(volatile u16*)(a))
#define REG8(a)     (*(volatile u8*)(a))
#define FILE_HEADER ((kzr_header_t*)KZR_FILE_ADDRESS)

// ---- the DSpico ----
/// @brief One card command. A write sends \p words of \p data, then zeros.
static void cardCommand(u32 cmdHi, u32 cmdLo, u32 settings, u32* data, u32 words, bool write)
{
    while (REG32(0x040001A4) & 0x80000000u) { }
    REG8(0x040001A1) = 0x80;                                    // enable, ROM mode, no card interrupt
    REG32(0x040001A8) = __builtin_bswap32(cmdHi);
    REG32(0x040001AC) = __builtin_bswap32(cmdLo);
    REG32(0x040001A4) = 0x80000000u | settings;
    u32 i = 0;
    do
    {
        if (REG32(0x040001A4) & 0x00800000u)
        {
            if (write)
                REG32(0x04100010) = i < words ? data[i++] : 0;
            else
            {
                u32 v = REG32(0x04100010);
                if (i < words) data[i++] = v;
            }
        }
    } while (REG32(0x040001A4) & 0x80000000u);
}

/* #92 (always ready): no wait for a viewer. The page can only connect once the DSpico's USB is up, which is from the
 * first Kizuna command on, so a wait here (it was up to 6 s, viewerReady) was the only window to connect and blocked the
 * game. Now: if the firmware knows command EF (B7 page word 5 bit 0; an older one switches its card bus off at an EF),
 * one hello switches it to pass-through right away, so the sender's first packet is not lost to the mode switch. With
 * \p status, one packet with that record follows (kzRedrawFile.h, KZR_STATUS_MODE); the firmware drops it if no viewer is
 * there. The sender itself sends only while a viewer is connected and sends its full state again whenever the firmware's
 * host generation (ED bits 3-2, firmware s14) changes. Returns whether the firmware knows EF. */
static bool announce(const u32* status = nullptr)
{
    static u32 page[128];
    u16 oldSlot = REG16(0x04000204), oldCard = REG16(0x040001A0);
    REG16(0x04000204) = oldSlot & ~0x0800;                      // slot to the ARM9; the ARM7 waits for our answer
    cardCommand(0xB7000000, 0, 0x21444000 | 0x200, page, 128, false);
    bool knows = page[0] == 0x41435A4B && (page[1] & 0xFFFF) == 0x3150 && (page[5] & 1);
    if (knows)
    {
        cardCommand(0xEF0000FF, 0, 0x61486000, nullptr, 0, true);
        if (status)
        {
            // packet 0, as the sender's first: "KZR1", number 0 | words << 16, the record; one 512-byte piece
            const u32 packet[] = { 0x31525A4B, 4u << 16, status[0], status[1], status[2], status[3] };
            cardCommand(0xEF000000, sizeof(packet) << 16, 0x61486000, (u32*)packet, sizeof(packet) / 4, true);
        }
    }
    REG16(0x040001A0) = oldCard;
    REG16(0x04000204) = oldSlot;
    LOG_DEBUG("KZR: firmware knows EF %d (page caps %x)\n", knows, page[5]);
    return knows;
}

/// @brief The game starts without capture: tells the page why, if it is open now (no wait).
static void tellViewer(u32 reason, u32 gameCode, u32 fileHash)
{
    const u32 status[] = { 0x44000000u | KZR_STATUS_MODE << 16 | reason, gameCode, gKzRedraw.arm9Hash, fileHash };
    LOG_DEBUG("KZR: not installed (reason %d): game %x, file for %x\n", reason, gKzRedraw.arm9Hash, fileHash);
    announce(status);
}

// kzRedrawHash: kzRedrawHash.s

// ---- holes and patches ----
/// @brief Where the word that will be at \p address is now, or 0 when it is not part of the ARM9 program.
static u32 locate(u32 address, const nds_header_ntr_t* romHeader, const module_params_ntr_t* params)
{
    // blocks that the game's start-up code copies into place (ITCM, DTCM); a TWL SDK game (Pokemon Black) has 16-byte
    // entries, with the static initialiser before the bss size, as Arm9Patcher reads them
    u32 from = params->autoloadStart;
    u32 stride = SdkVersion(params->sdkVersion).IsTwlSdk() ? sizeof(autoload_list_entry_sdk5_t) : sizeof(autoload_list_entry_t);
    for (u32 at = params->autoloadListStart; at + stride <= params->autoloadListEnd; at += stride)
    {
        auto e = (const autoload_list_entry_t*)at;              // address and size come first in both forms
        if (address >= e->targetAddress && address < e->targetAddress + e->size)
            return address - e->targetAddress + from;
        from += e->size;
    }
    return address >= romHeader->arm9LoadAddress && address < params->autoloadStart ? address : 0;
}

/// @brief Where NWRAM address \p dst (\p bytes long) is in the file, or 0.
static u32 inFile(u32 dst, u32 bytes)
{
    auto sections = (const kzr_section_t*)(KZR_FILE_ADDRESS + FILE_HEADER->sectionOffset);
    for (u32 i = 0; i < FILE_HEADER->sectionCount; i++)
    {
        if (dst >= sections[i].address && dst + bytes <= sections[i].address + sections[i].size)
            return KZR_FILE_ADDRESS + sections[i].offset + dst - sections[i].address;
    }
    return 0;
}

/// @brief Checks that every hole and patch has its place, then (\p write) fills the holes in the file from the game
/// (ADR 0002) and patches the game. The ARM9 hash has been checked, so the game holds the words the file was made for.
static bool holesAndPatches(const nds_header_ntr_t* romHeader, const module_params_ntr_t* params, bool write)
{
    auto holes = (const kzr_hole_t*)(KZR_FILE_ADDRESS + FILE_HEADER->holeOffset);
    for (u32 i = 0; i < FILE_HEADER->holeCount; i++)
    {
        u32 unit = holes[i].dst & 1 ? 4 : 2;
        u32 to = inFile(holes[i].dst & ~1u, unit * holes[i].count);
        u32 from = locate(holes[i].src, romHeader, params);
        if (!to || !from || !locate(holes[i].src + unit * holes[i].count - 1, romHeader, params))
        {
            LOG_DEBUG("KZR: hole %x <- %x has no place\n", holes[i].dst, holes[i].src);
            return false;
        }
        for (u32 k = 0; write && k < holes[i].count; k++)
        {
            if (unit == 4)
                ((u32*)to)[k] = (((u32*)from)[k] & holes[i].mask) | (((u32*)to)[k] & ~holes[i].mask);
            else
                ((u16*)to)[k] = ((u16*)from)[k];
        }
    }
    auto patches = (const kzr_patch_t*)(KZR_FILE_ADDRESS + FILE_HEADER->patchOffset);
    for (u32 i = 0; i < FILE_HEADER->patchCount; i++)
    {
        u32 at = locate(patches[i].address & ~1u, romHeader, params);
        if (!at)
        {
            LOG_DEBUG("KZR: patch %x has no place\n", patches[i].address);
            return false;
        }
        if (!write)
            continue;
        if (patches[i].address & 1)
            *(u32*)at = patches[i].newValue;
        else
            *(u16*)at = patches[i].newValue;
    }
    return true;
}

void kzRedrawInstall(u32 fileSize, bool apListRead)
{
    gKzRedraw.installed = 0;
    gKzRedraw.boost = 0;
    auto romHeader = (const nds_header_ntr_t*)TWL_SHARED_MEMORY->ntrSharedMem.romHeader;
    auto header = FILE_HEADER;
    u32 sum = 0;
    for (u32 i = 0; i < fileSize / 4; i++)
        sum += ((u32*)KZR_FILE_ADDRESS)[i];
    if (fileSize < sizeof(kzr_header_t) || header->magic != KZR_MAGIC || header->version != KZR_VERSION
        || header->gameCode != romHeader->gameCode || sum != 2 * header->checksum || header->entry != romHeader->arm9EntryAddress)
    {
        LOG_DEBUG("KZR: file not for this game, or damaged\n");
        tellViewer(KZR_STATUS_BAD_FILE, romHeader->gameCode, 0);
        return;
    }
    if (header->arm9Hash != gKzRedraw.arm9Hash || header->arm9Size != gKzRedraw.arm9Size)
    {
        LOG_DEBUG("KZR: another version of the game (%d bytes)\n", gKzRedraw.arm9Size);
        tellViewer(KZR_STATUS_VERSION, romHeader->gameCode, header->arm9Hash);
        return;
    }
    if (!(REG16(0x04000130) & 4))                               // SELECT held: double speed only, for comparison
    {
        gKzRedraw.boost = header->flags & KZR_FLAG_BOOST;
        LOG_DEBUG("KZR: speed only\n");
        return;
    }
    // Games with DSProtect (HeartGold/SoulSilver, Platinum, ...) check their own code and crash on the first change
    // (undefined instruction, white screen) unless Pico Loader has patched the protection out, which it can only do
    // from /_pico/aplist.bin. Without that list there is no telling whether this game has the protection: no sender.
    if (!apListRead)
    {
        LOG_DEBUG("KZR: no /_pico/aplist.bin\n");
        tellViewer(KZR_STATUS_NO_AP_LIST, romHeader->gameCode, header->arm9Hash);
        return;
    }
    auto params = ModuleParamsLocator().FindModuleParams(romHeader);
    if (!params || params->autoloadStart > gKzRedraw.arm9End
        || *(u32*)header->entry != 0xE3A0C301 || *(u32*)(header->entry + 4) != 0xE58CC208)
    {
        LOG_DEBUG("KZR: start-up code not as expected\n");
        tellViewer(KZR_STATUS_STARTUP, romHeader->gameCode, header->arm9Hash);
        return;
    }
    if (!holesAndPatches(romHeader, params, false))
    {
        tellViewer(KZR_STATUS_BAD_FILE, romHeader->gameCode, header->arm9Hash);
        return;
    }
    if (!announce())                                            // a firmware without EF: no sender
        return;
    holesAndPatches(romHeader, params, true);
    dc_flushAll();
    dc_drainWriteBuffer();
    ic_invalidateAll();
    gKzRedraw.boost = header->flags & KZR_FLAG_BOOST;
    // Game sound needs the slot registers open while the game runs (bootArm9). A game with a capture file always runs
    // in DS mode (NdsLoader), DSi-enhanced ones too: they tell DSi mode by SCFG_A9ROM & 3 == 1, and in DS mode it
    // reads 3 (NITRO BIOS) whether or not the registers stay open.
    gKzRedraw.sound = header->flags & KZR_FLAG_SOUND;
    gKzRedraw.installed = 1;
    LOG_DEBUG("KZR: installed: %d holes filled, %d patches\n", header->holeCount, header->patchCount);
}

void kzRedrawCopyToNwram()
{
    // all 768 KB to the ARM9 (slot byte: bit 7 on, bits 2-4 place, bits 0-1 owner, 0 = ARM9), in one piece at 0x03000000
    REG32(0x04004040) = 0x8C888480;
    REG32(0x04004044) = 0x8C888480; REG32(0x04004048) = 0x9C989490;
    REG32(0x0400404C) = 0x8C888480; REG32(0x04004050) = 0x9C989490;
    REG32(0x04004054) = (0x04u << 20) | (3u << 12);
    REG32(0x04004058) = (0x10u << 19) | (3u << 12) | (0x08u << 3);
    REG32(0x0400405C) = (0x18u << 19) | (3u << 12) | (0x10u << 3);

    for (u32 a = 0x03000000; a < 0x030C0000; a += 4)
        REG32(a) = 0;
    auto sections = (const kzr_section_t*)(KZR_FILE_ADDRESS + FILE_HEADER->sectionOffset);
    for (u32 i = 0; i < FILE_HEADER->sectionCount; i++)
    {
        for (u32 k = 0; k < sections[i].size; k += 4)
            REG32(sections[i].address + k) = REG32(KZR_FILE_ADDRESS + sections[i].offset + k);
    }
    kzSoundCopyToNwram();
    dc_flushAll();
    dc_drainWriteBuffer();
    ic_invalidateAll();
}
#endif
