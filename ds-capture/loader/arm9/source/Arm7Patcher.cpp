#include "common.h"
#include <libtwl/mem/memNtrWram.h>
#include "ModuleParamsLocator.h"
#include "SdkVersion.h"
#include "sharedMemory.h"
#include "gameCode.h"
#include "cache.h"
#include "errorDisplay/ErrorDisplay.h"
#include "patches/PatchCollection.h"
#include "patches/PatchContext.h"
#include "patches/platform/LoaderPlatform.h"
#include "patches/arm7/sdk2to4/CardiTaskThreadPatch.h"
#include "patches/arm7/sdk5/CardiDoTaskFromArm9Patch.h"
#include "patches/arm7/OsGetInitArenaLoPatch.h"
#include "patches/arm7/DisableArm7WramClearPatch.h"
#include "patches/arm7/sdk5/Sdk5DsiSdCardRedirectPatch.h"
#include "patches/arm7/PokemonDownloaderArm7Patch.h"
#include "patches/arm7/cheats/CheatEnginePatch.h"
#include "Arm7Patcher.h"
#ifdef KZ_REDRAW
#include "kzRedraw.h"
#include "kzSound.h"
#endif
#ifdef KZ_CAPTURE
#include <string.h>
#include "kzCapture.h"
#include "kz7_bin.h"
#include <stdio.h>

/* ARM7 part: the game's main loop calls the BIOS halt (thumb "swi 6 / bx lr") through a veneer
 * "ldr r12,[pc] / bx r12 / address|1". Point that address at kz7_halt (ARM code).
 * Both live in an autoload block that the ARM7's start-up code copies to WRAM, and Pico Loader keeps no ARM7 autoload map,
 * so the SDK's own table is read: the ARM7 crt0 literal pool holds (list start, list end, first source address), the list
 * holds (destination, size, bss size) per block, sources follow each other. Diamond EU: table 0x023A92F8..0x023A931C,
 * sources from 0x023801B0; block 2 is 0x0238028C -> 0x037F8000 (0xF70C bytes) and holds the halt (-> 0x038010F2) and its
 * veneer (-> 0x037F8530). Patched only if exactly one veneer points at a halt. */
static u32 kzArm7InitialToFinal(const nds_header_ntr_t* romHeader, u32 initial)
{
    const u32* w = (const u32*)romHeader->arm7LoadAddress;
    u32 lo = romHeader->arm7LoadAddress, hi = lo + romHeader->arm7Size;
    for (u32 i = 0; i + 2 < 0x400 / 4; i++)
    {
        u32 listStart = w[i], listEnd = w[i + 1], source = w[i + 2];
        if (listStart < lo || listEnd > hi || listEnd <= listStart || (listEnd - listStart) % 12 != 0
            || listEnd - listStart > 12 * 8 || source < lo || source >= hi)
            continue;
        for (const u32* e = (const u32*)listStart; e < (const u32*)listEnd; e += 3)
        {
            if (initial >= source && initial < source + e[1])
                return e[0] + (initial - source);
            source += e[1];
        }
        return initial; // a table was found, but this address is not in an autoload block
    }
    return 0;
}

static bool kzPatchArm7Halt(const nds_header_ntr_t* romHeader, u32 target)
{
    const u16* code = (const u16*)romHeader->arm7LoadAddress;
    u32 halfwords = romHeader->arm7Size / 2;
    u32* hit = nullptr;
    int hits = 0;
    for (u32 i = 0; i + 1 < halfwords; i++)
    {
        if (code[i] != 0xDF06 || code[i + 1] != 0x4770)
            continue;
        u32 final = kzArm7InitialToFinal(romHeader, (u32)&code[i]);
        if (final == 0)
            continue;
        const u32 veneer[] = { 0xE59FC000, 0xE12FFF1C, final | 1 };
        const u32* words = (const u32*)romHeader->arm7LoadAddress;
        for (u32 j = 0; j + 2 < romHeader->arm7Size / 4; j++)
        {
            if (words[j] == veneer[0] && words[j + 1] == veneer[1] && words[j + 2] == veneer[2])
            {
                hit = (u32*)&words[j];
                hits++;
            }
        }
    }
    LOG_DEBUG("KZ: ARM7 halt veneers: %d\n", hits);
    if (hits != 1)
        return false;
    hit[2] = target; // bit 0 clear: bx switches to ARM
    return true;
}
#endif

static u32 correctAddress(u32 address, const nds_header_ntr_t* romHeader)
{
    if (gIsDsiMode && romHeader->unitCode == 0)
    {
        return address & ~0xC00000; // 0x023...
    }
    else
    {
        return address | 0x800000; // make sure it ends up in the right place while in 16MB mode
    }
}

void* Arm7Patcher::ApplyPatches(const LoaderPlatform* loaderPlatform, u32 cheatsLength, void*& cheatsPtr, bool runInDSiMode) const
{
    cheatsPtr = nullptr;
    auto romHeader = (const nds_header_ntr_t*)TWL_SHARED_MEMORY->ntrSharedMem.romHeader;
    auto twlRomHeader = (const nds_header_twl_t*)TWL_SHARED_MEMORY->twlRomHeader;
    ModuleParamsLocator moduleParamsLocator;
    auto moduleParams = moduleParamsLocator.FindModuleParams(romHeader);
    SdkVersion sdkVersion = moduleParams ? moduleParams->sdkVersion : 0u;
    if (!moduleParams && romHeader->gameCode == GAMECODE("AS2E"))
    {
        // Spider-Man 2 (USA) is probably the only game without module params
        sdkVersion = 0x02004F50;
    }
    std::unique_ptr<IAutoloadAdjuster> arm7Autoload; // TODO unused
    std::unique_ptr<IAutoloadAdjuster> arm7iAutoload;
    if (runInDSiMode)
    {
        auto arm7iModuleParams = (const module_params_twl_t*)(twlRomHeader->arm7LoadAddress + twlRomHeader->arm7iModuleParamsAddress);
        arm7iAutoload = std::make_unique<AutoloadAdjuster<autoload_list_entry_sdk5_t>>(
            (autoload_list_entry_sdk5_t*)arm7iModuleParams->autoloadListStart,
            (autoload_list_entry_sdk5_t*)arm7iModuleParams->autoloadListEnd,
            arm7iModuleParams->autoloadStart);
    }
    PatchCollection patchCollection;
    LOG_DEBUG("Arm7 region: 0x%x - 0x%x\n", romHeader->arm7LoadAddress, romHeader->arm7LoadAddress + romHeader->arm7Size);
    PatchContext patchContext
    {
        (void*)romHeader->arm7LoadAddress,
        romHeader->arm7Size,
        std::move(arm7Autoload),
        (romHeader->SupportsDsiMode()) ? (void*)twlRomHeader->arm7iLoadAddress : nullptr,
        (romHeader->SupportsDsiMode()) ? twlRomHeader->arm7iSize : 0,
        std::move(arm7iAutoload),
        sdkVersion,
        romHeader->gameCode,
        romHeader->softwareVersion,
        loaderPlatform
    };
    void* patchSpaceStart = nullptr;
    if (sdkVersion != 0)
    {
        mem_setNtrWramMapping(MEM_NTR_WRAM_ARM9, MEM_NTR_WRAM_ARM9);
        auto arm7ArenaPatch = new OsGetInitArenaLoPatch();
        patchCollection.AddPatch(arm7ArenaPatch);

        if (!arm7ArenaPatch->FindPatchTarget(patchContext))
        {
            ErrorDisplay().PrintError("Failed to apply arm7 patches.");
        }

        const u32 arm7PatchSpaceSize = 0x800;
        void* privateWramHeapStart = arm7ArenaPatch->GetArm7PrivateWramArenaLo();
        u32 mainMemoryArenaLo = (u32)arm7ArenaPatch->GetMainMemoryArenaLo();
        if (0x0380F780 - (u32)privateWramHeapStart - 0x2100 >= arm7PatchSpaceSize)
        {
            patchSpaceStart = privateWramHeapStart;
            arm7ArenaPatch->SetArm7PrivateWramArenaLo((u8*)patchSpaceStart + arm7PatchSpaceSize);
        }
        else
        {
            LOG_DEBUG("Arm 7 patches placed in main memory\n");
            patchSpaceStart = (void*)correctAddress(mainMemoryArenaLo, romHeader);
            mainMemoryArenaLo += arm7PatchSpaceSize;
        }

        patchContext.GetPatchHeap().AddFreeSpace(patchSpaceStart, arm7PatchSpaceSize);

        if (cheatsLength > 0)
        {
            void* cheats = (void*)correctAddress(mainMemoryArenaLo, romHeader);
            LOG_DEBUG("Cheats placed at 0x%p\n", cheats);
            cheatsPtr = cheats;
            patchCollection.AddPatch(new CheatEnginePatch(cheats));
            mainMemoryArenaLo += cheatsLength;
        }

#ifdef KZ_CAPTURE
        if (gKzSharedAddress != 0 && *(const u32*)kz7_bin == 0x37475A4B)
        {
            mainMemoryArenaLo = (mainMemoryArenaLo + 3) & ~3u;
            u32 partGame = mainMemoryArenaLo;                     // the ARM7 reaches its whole main-RAM arena
            u8* partWrite = (u8*)correctAddress(mainMemoryArenaLo, romHeader);
            u32 partSize = (((const u32*)kz7_bin)[2] + 3) & ~3u;
            memset(partWrite, 0, partSize);
            memcpy(partWrite, kz7_bin, kz7_bin_size);
            ((u32*)partWrite)[3] = gKzSharedAddress;              // header slot kz_shared
            ((u32*)partWrite)[4] = gKzSubQueue;                   // header slot kz_subq
            mainMemoryArenaLo += partSize;
            bool ok7 = kzPatchArm7Halt(romHeader, partGame + ((const u32*)kz7_bin)[1]);
            LOG_DEBUG("KZ: ARM7 part at 0x%X, hook %d\n", partGame, ok7);
            if (!ok7)
            {
                ErrorDisplay().PrintError("Kizuna capture: ARM7 hook not found.");
            }
#ifdef KZ_DIAG
            {
                static char msg[128];
                snprintf(msg, sizeof(msg), "KZ diag 2 (A: continue)\nARM7 part %08lX\nARM7 hook %s\nshared %08lX",
                    (unsigned long)partGame, ok7 ? "OK" : "NOT FOUND", (unsigned long)gKzSharedAddress);
                ErrorDisplay().PrintWarning(msg);
            }
#endif
        }
#endif

#ifdef KZ_REDRAW
        if (gKzRedraw.installed && gKzRedraw.sound)
            kzSoundPatchArm7(romHeader);    // game sound: the ARM7's sound-chip stores also go to the sender
#endif

        if (romHeader->unitCode == 0) // seems only present on NITRO, not on HYBRID or LIMITED
        {
            patchCollection.AddPatch(new DisableArm7WramClearPatch());
        }

        if (sdkVersion.IsTwlSdk())
        {
            if (runInDSiMode && (twlRomHeader->HasNandAccess() || twlRomHeader->HasSdAccess()))
            {
                patchCollection.AddPatch(new Sdk5DsiSdCardRedirectPatch());
            }

            if (!twlRomHeader->IsDsiWare())
            {
                void* saveTmpBuffer = (void*)correctAddress(mainMemoryArenaLo, romHeader);
                mainMemoryArenaLo += 512;
                patchCollection.AddPatch(new CardiDoTaskFromArm9Patch(saveTmpBuffer));
            }
        }
        else
        {
            void* saveTmpBuffer = (void*)correctAddress(mainMemoryArenaLo, romHeader);
            mainMemoryArenaLo += 512;
            patchCollection.AddPatch(new CardiTaskThreadPatch(saveTmpBuffer));
        }

        if (*(vu32*)0x02FFF00C == GAMECODE("ADAJ") &&
            romHeader->arm9LoadAddress == 0x02004000 &&
            romHeader->arm9EntryAddress == 0x02004800)
        {
            // pokemon downloader
            patchCollection.AddPatch(new PokemonDownloaderArm7Patch());
        }

        arm7ArenaPatch->SetMainMemoryArenaLo((void*)mainMemoryArenaLo);

        // The arm7 patcher uses the fact that the ntr wram is mirrored over the entire 03 region.
        // Since the reserved patch space is smaller than the ntr wram, it will never overlap.
        // As a result, the patcher can use arm7 addresses for placing patches.
        // The arm7 will copy the patch data to the actual arm7 location afterwards.

        // If in DSi mode and the rom is a DSi rom, temporarily disable twl wram to let ntr wram cover the entire 03 region.
        u32 mbk6 = 0;
        u32 mbk7 = 0;
        u32 mbk8 = 0;
        if (runInDSiMode)
        {
            mbk6 = REG_MBK6;
            mbk7 = REG_MBK7;
            mbk8 = REG_MBK8;
            REG_MBK6 = 0;
            REG_MBK7 = 0;
            REG_MBK8 = 0;
        }

        if (!patchCollection.TryPerformPatches(patchContext))
        {
            ErrorDisplay().PrintError("Failed to apply arm7 patches.");
        }
        dc_flushAll();
        dc_drainWriteBuffer();
        ic_invalidateAll();

        // If in DSi mode and the rom is a DSi rom, restore twl wram.
        if (runInDSiMode)
        {
            REG_MBK6 = mbk6;
            REG_MBK7 = mbk7;
            REG_MBK8 = mbk8;
        }

        mem_setNtrWramMapping(MEM_NTR_WRAM_ARM7, MEM_NTR_WRAM_ARM7);
    }
    else
    {
        LOG_DEBUG("Module params not found!\n");
    }
    return (u32)patchSpaceStart < 0x03000000 ? nullptr : patchSpaceStart;
}
