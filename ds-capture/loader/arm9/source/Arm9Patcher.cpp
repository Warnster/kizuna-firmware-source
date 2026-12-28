#include "common.h"
#include "ModuleParamsLocator.h"
#include "AutoloadAdjuster.h"
#include "SdkVersion.h"
#include "patches/PatchCollection.h"
#include "patches/PatchContext.h"
#include "sharedMemory.h"
#include "patches/arm9/sdk2to4/CardiReadCardPatch.h"
#include "patches/arm9/sdk2to4/CardiTryReadCardDmaPatch.h"
#include "patches/arm9/sdk5/CardiIsRomDmaAvailablePatch.h"
#include "patches/arm9/sdk5/CardiReadCardWithHashInternalAsyncPatch.h"
#include "patches/arm9/sdk5/CardiReadRomWithCpuPatch.h"
#include "patches/arm9/CardiReadRomIdCorePatch.h"
#include "patches/arm9/OSResetSystemPatch.h"
#include "patches/arm9/PokemonDownloaderArm9Patch.h"
#include "patches/arm9/DSProtectArm9Patch.h"
#include "patches/arm9/LastWindowCrcPatch.h"
#include "patches/arm9/NandSave/FaceTrainingNandSavePatch.h"
#include "patches/arm9/NandSave/JamWithTheBandNandSavePatch.h"
#include "patches/arm9/NandSave/NintendoDSGuideNandSavePatch.h"
#include "patches/arm9/NandSave/WarioWareDiyNandSavePatch.h"
#include "patches/arm9/OverlayPatches/FsStartOverlayHookPatch.h"
#include "patches/arm9/OverlayPatches/DSProtectPatches/DSProtectOverlayPatch.h"
#include "patches/arm9/OverlayPatches/DSProtectPatches/DSProtectPuyoPuyo7Patch.h"
#include "patches/arm9/OverlayPatches/PokemonIr/PokemonIrApPatch.h"
#include "patches/arm9/OverlayPatches/KirbySuperStarUltra/KirbySuperStarUltraPatch.h"
#include "patches/arm9/OverlayPatches/RabbidsGoHome/RabbidsGoHomePatch.h"
#include "patches/arm9/OverlayPatches/GoldenSunDarkDawn/GoldenSunDarkDawnOverlayHookPatch.h"
#include "SecureSysCallsUnusedSpaceLocator.h"
#include "fastSearch.h"
#include "gameCode.h"
#include "cache.h"
#include "ApList.h"
#include "patches/platform/LoaderPlatform.h"
#include "errorDisplay/ErrorDisplay.h"
#include "Arm9Patcher.h"
#ifdef KZ_REDRAW
#include "kzRedraw.h"
#endif
#ifdef KZ_CAPTURE
#include <string.h>
#include "kzCapture.h"
#include "kz9_bin.h"
#include <stdio.h>

u32 gKzSharedAddress = 0;
u32 gKzSubQueue = 0;             // the second screen's block queue in main RAM (kzgame.c), 0 = none
u32 gKzHeapFree = 0;

/* ARM9 part. The game's ARM9 may not run or touch the ARM7's arena, and the ARM9 patch heap has only ~120 bytes left
 * once Pico Loader's own patches are in. So: code (kz9.bin, at most 512 bytes) into the last 512 bytes of the ITCM, which
 * Diamond does not use (it fills the first 0x6E8) and this loader does not use while loading (first 0x3D8); the 64-byte
 * shared state into the patch heap, 32-byte aligned (cache lines), where the ARM7 reaches it too. OS_Halt
 * ("mov r0,#0 / mcr p15,0,r0,c7,c0,4 / bx lr") becomes "ldr pc,[pc,#-4] / address". Only if exactly one OS_Halt. */
#define KZ_ITCM_CODE_OFFSET     0x7000                  // ITCM offset of the code
#define KZ_ITCM_GAME_BASE       0x01FF8000              // where the game sees the ITCM
#define KZ_ITCM_LOADER_BASE     0x01000000              // where this loader sees it
#define KZ_SHARED_SIZE          64
#define KZ_SUBQ_ADDRESS         0x023DE000              // 8 KB under the game's heap top

/* The SDK keeps, per use, a bit mask of the video memory banks given to it (13 u16 in a row). Every SDK function that
 * writes a VRAMCNT register (0x04000240-0x04000249) also updates that record, so its address sits in the literal pools
 * next to the register addresses. Returns the address named most often there, or 0 when no address clearly leads. */
static u32 kzFindGxVramState(const u32* start, const u32* end)
{
    enum { N = 24 };
    u32 addr[N]; u16 count[N]; int used = 0;
    for (const u32* p = start; p < end; p++)
    {
        if (*p < 0x04000240 || *p > 0x04000249)
            continue;
        for (const u32* q = p - 6; q <= p + 6; q++)
        {
            if (q < start || q >= end || q == p)
                continue;
            u32 v = *q;
            if (v < (u32)start || v >= 0x023C0000 || (v & 1))
                continue;
            int i = 0;
            while (i < used && addr[i] != v) i++;
            if (i == used)
            {
                if (used == N) continue;
                addr[used] = v; count[used] = 0; used++;
            }
            count[i]++;
        }
    }
    int best = -1, second = 0;
    for (int i = 0; i < used; i++)
    {
        if (best < 0 || count[i] > count[best]) { if (best >= 0 && count[best] > second) second = count[best]; best = i; }
        else if (count[i] > second) second = count[i];
    }
    if (best < 0 || count[best] < 8 || count[best] < 2 * second)
        return 0;
    return addr[best];
}

/* Is a viewer listening right now? Capture is only switched on when the answer is yes at launch, so a game started
 * without a viewer runs exactly as under the stock loader (no hook is installed).
 * 1. B7 page read: the capture firmware answers with a page starting "KZCAP1". This must come first: a stock DSpico
 *    firmware switches its card bus off when it sees a command it does not know, such as ED.
 * 2. ED status, once a frame for up to KZ_VIEWER_WAIT_FRAMES: the first ED makes the firmware start its USB port, the PC
 *    then needs a moment to find it and the viewer to open it (status bit 1).
 * Card registers as in kzgame.c; the loader's ARM9 owns the slot here (it has just read the game from the SD card). */
#define KZ_VIEWER_WAIT_FRAMES   240
#define KZ_REG32(a)             (*(volatile u32*)(a))
#define KZ_REG16(a)             (*(volatile u16*)(a))
#define KZ_REG8(a)              (*(volatile u8*)(a))
static void kzCardRead(u32 cmdHi, u32 settings, u32* dst, u32 words)
{
    while (KZ_REG32(0x040001A4) & 0x80000000u) { }
    KZ_REG8(0x040001A1) = 0x80;                                 // enable, ROM mode, no card interrupt
    KZ_REG32(0x040001A8) = __builtin_bswap32(cmdHi);
    KZ_REG32(0x040001AC) = 0;
    KZ_REG32(0x040001A4) = 0x80000000u | settings;
    u32 i = 0;
    do
    {
        if (KZ_REG32(0x040001A4) & 0x00800000u)
        {
            u32 v = KZ_REG32(0x04100010);
            if (i < words) dst[i++] = v;
        }
    } while (KZ_REG32(0x040001A4) & 0x80000000u);
}

static void kzWaitFrame()
{
    while (KZ_REG16(0x04000006) == 192) { }
    while (KZ_REG16(0x04000006) != 192) { }
}

static bool kzViewerConnected()
{
    static u32 page[128];
    u16 oldSlot = KZ_REG16(0x04000204), oldCard = KZ_REG16(0x040001A0);
    KZ_REG16(0x04000204) = oldSlot & ~0x0800;                   // slot to the ARM9
    bool connected = false, firmware = false;
    kzCardRead(0xB7000000, 0x21444000 | 0x200, page, 128);
    for (int i = 0; i < 32 && !firmware; i++)
        firmware = page[i] == 0x41435A4B && (page[i + 1] & 0xFFFF) == 0x3150;
    for (int frame = 0; firmware && !connected && frame < KZ_VIEWER_WAIT_FRAMES; frame++)
    {
        u32 status = 0;
        kzCardRead(0xED000000, 0x27446000, &status, 1);
        connected = (status >> 24) == 0x4B && (status & 2);
        if (!connected)
            kzWaitFrame();
    }
    KZ_REG16(0x040001A0) = oldCard;
    KZ_REG16(0x04000204) = oldSlot;
    LOG_DEBUG("KZ: capture firmware %d, viewer %d\n", firmware, connected);
    return connected;
}

static void kzInstallArm9(const nds_header_ntr_t* romHeader, PatchContext& patchContext)
{
    gKzSharedAddress = 0;
    gKzSubQueue = 0;
    const u32* hdr = (const u32*)kz9_bin;
    if (!kzIsSupportedGame(romHeader->gameCode) || hdr[0] != 0x39475A4B || kz9_bin_size > 0x8000 - KZ_ITCM_CODE_OFFSET)
        return;
    if (!kzViewerConnected())
        return;
    u32* start = (u32*)romHeader->arm9LoadAddress;
    u32* end = (u32*)(romHeader->arm9LoadAddress + 0x300000 < 0x02380000 ? romHeader->arm9LoadAddress + 0x300000 : 0x02380000);
    u32* found = nullptr;
    int count = 0;
    for (u32* p = start; p + 3 <= end; p++)
    {
        if (p[0] == 0xE3A00000 && p[1] == 0xEE070F90 && p[2] == 0xE12FFF1E)
        {
            found = p;
            count++;
        }
    }
    if (count != 1)
    {
        LOG_DEBUG("KZ: ARM9 OS_Halt copies: %d, capture not installed\n", count);
        return;
    }
    // The game's wireless start-up maps bank D to the ARM7 with "mov r0,#0x82 / strb r0,[r1]", r1 = 0x04000243 loaded
    // from the literal pool just before (Diamond ADAE: 0x02090F08). The strb becomes a call to kz9_wireless_entry.
    // Without exactly one such place the capture is not installed: it could not stand aside for wireless play.
    u32* wireless = nullptr;
    int wirelessCount = 0;
    for (u32* p = start + 4; p + 2 <= end; p++)
    {
        if (p[0] != 0xE3A00082 || p[1] != 0xE5C10000)
            continue;
        for (u32* q = p - 4; q < p; q++)
        {
            if ((*q & 0xFFFFF000) == 0xE59F1000 && *(u32*)((u32)q + 8 + (*q & 0xFFF)) == 0x04000243)
            {
                wireless = p + 1;
                wirelessCount++;
                break;
            }
        }
    }
    if (wirelessCount != 1)
    {
        LOG_DEBUG("KZ: wireless start-up sites: %d, capture not installed\n", wirelessCount);
        return;
    }
    u32 largest = patchContext.GetPatchHeap().GetLargestFreeBlockSize();
    gKzHeapFree = largest;
    if (largest < KZ_SHARED_SIZE + 31)
    {
        LOG_DEBUG("KZ: no room in the ARM9 patch heap (largest free block %d)\n", largest);
        return;
    }
    u8* mem = (u8*)patchContext.GetPatchHeap().Alloc(KZ_SHARED_SIZE + 31);
    u8* shared = (u8*)(((u32)mem + 31) & ~31u);
    memset(shared, 0, KZ_SHARED_SIZE);
    u8* code = (u8*)(KZ_ITCM_LOADER_BASE + KZ_ITCM_CODE_OFFSET);
    memcpy(code, kz9_bin, kz9_bin_size);
    ((u32*)code)[3] = (u32)shared;                              // header slot kz_shared9
    u32 gxState = kzFindGxVramState(start, end);
    ((u32*)code)[4] = gxState;                                  // header slot kz_gxstate9 (0: bank D is only used where the game maps it)
    LOG_DEBUG("KZ: SDK bank record at 0x%X\n", gxState);
    // Second screen: its block queue needs 8 KB of main RAM that both processors reach and the game never uses. The
    // SDK's heap-top constant 0x023E0000 (Diamond ADAE: two copies, in the arena set-up) is lowered by 8 KB and the
    // queue put there. If the constant is not found exactly twice the game runs with the captured screen only.
    {
        u32* heapTop[2];
        int heapTopCount = 0;
        for (u32* p = start; p < end; p++)
        {
            if (*p == 0x023E0000)
            {
                if (heapTopCount < 2)
                    heapTop[heapTopCount] = p;
                heapTopCount++;
            }
        }
        if (heapTopCount == 2)
        {
            *heapTop[0] = KZ_SUBQ_ADDRESS;
            *heapTop[1] = KZ_SUBQ_ADDRESS;
            memset((void*)KZ_SUBQ_ADDRESS, 0, 0x2000);
            gKzSubQueue = KZ_SUBQ_ADDRESS;
        }
        LOG_DEBUG("KZ: heap-top constants: %d, second screen %s\n", heapTopCount, gKzSubQueue ? "on" : "off");
    }
    ((u32*)code)[6] = gKzSubQueue;                              // header slot kz_subq9
    u32 wirelessTarget = KZ_ITCM_GAME_BASE + KZ_ITCM_CODE_OFFSET + hdr[5];
    *wireless = 0xEB000000 | (((wirelessTarget - ((u32)wireless + 8)) >> 2) & 0x00FFFFFF);     // bl kz9_wireless_entry
    found[0] = 0xE51FF004;                                      // ldr pc, [pc, #-4]
    found[1] = KZ_ITCM_GAME_BASE + KZ_ITCM_CODE_OFFSET + hdr[1];
    gKzSharedAddress = (u32)shared;
    LOG_DEBUG("KZ: ARM9 code in ITCM, OS_Halt at 0x%p, shared 0x%X\n", found, gKzSharedAddress);
}
#endif

#define PARENT_SECTION_START    0x02001000
#define PARENT_SECTION_END      0x02003000

#define REQUIRED_PATCH_HEAP_SPACE   0x500

typedef void (*uncompress_func_t)(void* compressedEnd);

static const u32 sMiiUncompressBackwardPatternOld[] = { 0xE3500000, 0x0A000025, 0xE92D00F0, 0xE9100006 };
static const u32 sMiiUncompressBackwardPatternOld2[] = { 0xE3500000, 0x0A00002B, 0xE92D00F0, 0xE9100006 };
static const u32 sMiiUncompressBackwardPattern[] = { 0xE3500000, 0x0A000027, 0xE92D00F0, 0xE9100006 };
static const u32 sMiiUncompressBackwardPatternHybrid[] = { 0xE3500000, 0x0A000029, 0xE92D01F0, 0xE9100006 };

Arm9Patcher::PatchResult Arm9Patcher::ApplyPatches(const LoaderPlatform* loaderPlatform, const ApListEntry* apListEntry,
    bool isCloneBootRom, bool runInDSiMode, const loader_info_t* loaderInfo) const
{
    auto romHeader = (const nds_header_ntr_t*)TWL_SHARED_MEMORY->ntrSharedMem.romHeader;
    auto twlRomHeader = (const nds_header_twl_t*)TWL_SHARED_MEMORY->twlRomHeader;
    u32 arm9Size = romHeader->arm9Size;
    u32 arm9iSize = romHeader->SupportsDsiMode() ? twlRomHeader->arm9iSize : 0;
    u32 compressedEnd = 0;
    std::unique_ptr<IAutoloadAdjuster> arm9Autoload;
    std::unique_ptr<IAutoloadAdjuster> arm9iAutoload;
    module_params_ntr_t* moduleParams = nullptr;
    SdkVersion sdkVersion = 0u;
    if (romHeader->gameCode == GAMECODE("AS2E"))
    {
        // Spider-Man 2 (USA) is probably the only game without module params
        sdkVersion = 0x02004F50;
        arm9Autoload = std::make_unique<AutoloadAdjuster<autoload_list_entry_t>>(
            (autoload_list_entry_t*)0x0215DBA0,
            (autoload_list_entry_t*)0x0215DBB8,
            0x02157CC0);
    }
    else
    {
        moduleParams = ModuleParamsLocator().FindModuleParams(romHeader);
        if (moduleParams)
        {
            LOG_DEBUG("Module params found at 0x%p\n", moduleParams);
            sdkVersion = moduleParams->sdkVersion;
            LOG_DEBUG("Sdk version: 0x%x\n", sdkVersion);
            const u32* miiUncompressBackward = nullptr;
            if (moduleParams->compressedEnd)
            {
                miiUncompressBackward = FindMIiUncompressBackward(romHeader->arm9LoadAddress, sdkVersion);
                if (miiUncompressBackward)
                {
                    u32 originalBottom = *(u32*)(moduleParams->compressedEnd - 4);
                    // Some rom hacks decompress the arm9, but don't set compressedEnd to 0.
                    if (originalBottom < 4 * 1024 * 1024)
                    {
                        arm9Size = moduleParams->compressedEnd + originalBottom - romHeader->arm9LoadAddress;
                        ((uncompress_func_t)miiUncompressBackward)((void*)moduleParams->compressedEnd);
                    }
                    else
                    {
                        LOG_WARNING("Invalid originalBottom value found. Skipping arm9 decompression.\n");
                    }
                    compressedEnd = moduleParams->compressedEnd;
                    moduleParams->compressedEnd = 0;
                }
                else
                {
                    LOG_ERROR("MIi_UncompressBackward not found\n");
                }
            }

            if (sdkVersion.IsTwlSdk())
            {
                arm9Autoload = std::make_unique<AutoloadAdjuster<autoload_list_entry_sdk5_t>>(
                    (autoload_list_entry_sdk5_t*)moduleParams->autoloadListStart,
                    (autoload_list_entry_sdk5_t*)moduleParams->autoloadListEnd,
                    moduleParams->autoloadStart);
            }
            else
            {
                arm9Autoload = std::make_unique<AutoloadAdjuster<autoload_list_entry_t>>(
                    (autoload_list_entry_t*)moduleParams->autoloadListStart,
                    (autoload_list_entry_t*)moduleParams->autoloadListEnd,
                    moduleParams->autoloadStart);
            }

            if (runInDSiMode)
            {
                auto arm9iModuleParams = (module_params_twl_t*)(romHeader->arm9LoadAddress + twlRomHeader->arm9iModuleParamsAddress);
                if (arm9iModuleParams->magicBigEndian == MODULE_PARAMS_TWL_MAGIC_BE &&
                    arm9iModuleParams->magicLittleEndian == MODULE_PARAMS_TWL_MAGIC_LE)
                {
                    if (arm9iModuleParams->compressedEnd != 0)
                    {
                        LOG_DEBUG("Compressed arm9i found\n");
                        if (miiUncompressBackward)
                        {
                            arm9iSize = arm9iModuleParams->compressedEnd + *(u32*)(arm9iModuleParams->compressedEnd - 4) - twlRomHeader->arm9iLoadAddress;
                            ((uncompress_func_t)miiUncompressBackward)((void*)arm9iModuleParams->compressedEnd);
                            arm9iModuleParams->compressedEnd = 0;
                            LOG_DEBUG("Decompressed arm9i\n");
                        }
                        else
                        {
                            LOG_ERROR("Could not decompress arm9i\n");
                        }
                    }
                    arm9iAutoload = std::make_unique<AutoloadAdjuster<autoload_list_entry_sdk5_t>>(
                        (autoload_list_entry_sdk5_t*)arm9iModuleParams->autoloadListStart,
                        (autoload_list_entry_sdk5_t*)arm9iModuleParams->autoloadListEnd,
                        arm9iModuleParams->autoloadStart);
                }
            }
        }
        else
        {
            LOG_ERROR("Module params not found!\n");
        }
    }
#ifdef KZ_REDRAW
    gKzRedraw.arm9End = romHeader->arm9LoadAddress + arm9Size;     // unpacked: what the loader may patch in place
    // the game version a card file is for (issue #37): before any patch of the loader's own
    gKzRedraw.arm9Size = arm9Size;
    gKzRedraw.arm9Hash = gIsDsiMode ? kzRedrawHash((const u32*)romHeader->arm9LoadAddress, arm9Size) : 0;
#endif
    LOG_DEBUG("Arm9 region: 0x%x - 0x%x\n", romHeader->arm9LoadAddress, romHeader->arm9LoadAddress + arm9Size);
    PatchContext patchContext
    {
        (void*)romHeader->arm9LoadAddress,
        arm9Size,
        std::move(arm9Autoload),
        romHeader->SupportsDsiMode() ? (void*)twlRomHeader->arm9iLoadAddress : nullptr,
        arm9iSize,
        std::move(arm9iAutoload),
        sdkVersion,
        romHeader->gameCode,
        romHeader->softwareVersion,
        loaderPlatform
    };
    PatchCollection patchCollection;
    OSResetSystemPatch* osResetSystemPatch = nullptr;
    if (sdkVersion != 0)
    {
        if (*(vu32*)0x02FFF00C == GAMECODE("ADAJ") &&
            romHeader->arm9LoadAddress == 0x02004000 &&
            romHeader->arm9EntryAddress == 0x02004800)
        {
            // pokemon downloader
            patchContext.GetPatchHeap().AddFreeSpace((void*)0x023FF160, 0x6A0);
            patchCollection.AddPatch(new PokemonDownloaderArm9Patch(loaderInfo));
        }
        else
        {
            u32 availableParentSize = 0;
            if (isCloneBootRom)
            {
                availableParentSize = GetAvailableParentSectionSpace();
                LOG_DEBUG("0x%X bytes available in .parent section\n", availableParentSize);
            }

            if (availableParentSize >= REQUIRED_PATCH_HEAP_SPACE)
            {
                patchContext.GetPatchHeap().AddFreeSpace(
                    (void*)(PARENT_SECTION_END - REQUIRED_PATCH_HEAP_SPACE),
                    REQUIRED_PATCH_HEAP_SPACE);
                LOG_DEBUG("Placing patches in .parent section\n");
            }
            else
            {
                SecureSysCallsUnusedSpaceLocator().FindUnusedSpace(romHeader, patchContext.GetPatchHeap());
            }
        }

        if (sdkVersion.IsTwlSdk())
        {
            if (!twlRomHeader->IsDsiWare())
            {
                patchCollection.AddPatch(new CardiIsRomDmaAvailablePatch());
                patchCollection.AddPatch(new CardiReadRomWithCpuPatch());

                if (runInDSiMode)
                {
                    patchCollection.AddPatch(new CardiReadCardWithHashInternalAsyncPatch());
                }
            }
        }
        else
        {
            patchCollection.AddPatch(new CardiReadCardPatch());
            patchCollection.AddPatch(new CardiTryReadCardDmaPatch());
        }

        patchCollection.AddPatch(new CardiReadRomIdCorePatch());
        osResetSystemPatch = new OSResetSystemPatch(loaderInfo, runInDSiMode);
        patchCollection.AddPatch(osResetSystemPatch);
        AddGamePatches(patchCollection, romHeader->gameCode, apListEntry);

        if (moduleParams && compressedEnd != 0)
        {
            AddRestoreCompressedEndPatch(
                patchContext,
                romHeader->arm9AutoLoadDoneHookAddress,
                &moduleParams->compressedEnd,
                compressedEnd);
        }
    }
    if (!patchCollection.TryPerformPatches(patchContext))
    {
        ErrorDisplay().PrintError("Failed to apply arm9 patches.");
    }
#ifdef KZ_CAPTURE
    if (moduleParams)
    {
        kzInstallArm9(romHeader, patchContext);
#ifdef KZ_DIAG
        static char msg[128];
        snprintf(msg, sizeof(msg), "KZ diag 1 (A: continue)\nARM9 heap largest free %lu\nshared %08lX (0 = not installed)\nARM9 load %08lX",
            (unsigned long)gKzHeapFree, (unsigned long)gKzSharedAddress, (unsigned long)romHeader->arm9LoadAddress);
        ErrorDisplay().PrintWarning(msg);
#endif
    }
#endif
    dc_flushAll();
    dc_drainWriteBuffer();
    ic_invalidateAll();

    void** softResetCheatsPointer = nullptr;
    if (osResetSystemPatch != nullptr)
    {
        softResetCheatsPointer = osResetSystemPatch->GetCheatsPointerAtTarget();
    }

    return PatchResult
    {
        .softResetCheatsPointer = softResetCheatsPointer
    };
}

const u32* Arm9Patcher::FindMIiUncompressBackward(u32 arm9LoadAddress, SdkVersion sdkVersion) const
{
    const u32* miiUncompressBackwardPattern;
    if (sdkVersion <= 0x2017532)
    {
        miiUncompressBackwardPattern = sMiiUncompressBackwardPatternOld;
    }
    else
    {
        miiUncompressBackwardPattern = sMiiUncompressBackwardPattern;
    }

    const u32* miiUncompressBackward = fastSearch16((const u32*)arm9LoadAddress, 0x1000, miiUncompressBackwardPattern);
    if (!sdkVersion.IsTwlSdk() && !miiUncompressBackward)
    {
        miiUncompressBackward = fastSearch16((const u32*)arm9LoadAddress, 0x1000, sMiiUncompressBackwardPatternOld2);
    }
    if (sdkVersion.IsTwlSdk() && !miiUncompressBackward)
    {
        miiUncompressBackward = fastSearch16((const u32*)arm9LoadAddress, 0x1000, sMiiUncompressBackwardPatternHybrid);
    }

    return miiUncompressBackward;
}

void Arm9Patcher::AddGamePatches(PatchCollection& patchCollection, u32 gameCode, const ApListEntry* apListEntry) const
{
    OverlayHookPatch* overlayHookPatch;
    if (gameCode == GAMECODE("BO5P") || gameCode == GAMECODE("BO5E") || gameCode == GAMECODE("BO5J"))
    {
        overlayHookPatch = new GoldenSunDarkDawnOverlayHookPatch();
        overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(334, 0, DSProtectVersion::v2_01, ~0u));
        overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(335, 0, DSProtectVersion::v2_01s, ~0u));
    }
    else
    {
        overlayHookPatch = new FsStartOverlayHookPatch();
        if (apListEntry)
        {
            AddDSProtectPatches(patchCollection, overlayHookPatch, apListEntry);
        }
        AddGameSpecificPatches(patchCollection, overlayHookPatch, gameCode);
    }

    patchCollection.AddPatch(overlayHookPatch);
}

void Arm9Patcher::AddDSProtectPatches(
    PatchCollection& patchCollection, OverlayHookPatch* overlayHookPatch, const ApListEntry* apListEntry) const
{
    u32 regularOverlayId = apListEntry->GetRegularOverlayId();
    if (regularOverlayId != AP_LIST_OVERLAY_ID_INVALID)
    {
        if (regularOverlayId == AP_LIST_OVERLAY_ID_STATIC_ARM9)
        {
            patchCollection.AddPatch(new DSProtectArm9Patch(
                apListEntry->GetRegularOffset(), apListEntry->GetDSProtectVersion(),
                apListEntry->GetDSProtectFunctionMask()));
        }
        else
        {
            overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(
                regularOverlayId, apListEntry->GetRegularOffset(),
                apListEntry->GetDSProtectVersion(), apListEntry->GetDSProtectFunctionMask()));
        }
    }
    u32 sOverlayId = apListEntry->GetSOverlayId();
    if (sOverlayId != AP_LIST_OVERLAY_ID_INVALID)
    {
        auto version = apListEntry->GetDSProtectVersion();
        if (version < DSProtectVersion::v2_00s)
        {
            version = (DSProtectVersion)((u32)version - (u32)DSProtectVersion::v2_00 + (u32)DSProtectVersion::v2_00s);
        }
        if (sOverlayId == AP_LIST_OVERLAY_ID_STATIC_ARM9)
        {
            patchCollection.AddPatch(new DSProtectArm9Patch(
                apListEntry->GetSOffset(), version, ~0u));
        }
        else
        {
            overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(
                sOverlayId, apListEntry->GetSOffset(), version, ~0u));
        }
    }
}

void Arm9Patcher::AddGameSpecificPatches(
    PatchCollection& patchCollection, OverlayHookPatch* overlayHookPatch, u32 gameCode) const
{
    switch (gameCode)
    {
        // Dragon Ball: Origins 2
        case GAMECODE("BDBE"):
        {
            // BDBE;2;1.23;111111;0x1FC;-1;0x0
            // BDBE;3;1.23;111111;0x47DC;-1;0x0
            overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(2, 0x1FC, DSProtectVersion::v1_23, ~0u));
            overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(3, 0x47DC, DSProtectVersion::v1_23, ~0u));
            break;
        }
        case GAMECODE("BDBJ"):
        {
            // BDBJ;2;1.23;111111;0x1FC;-1;0x0
            // BDBJ;3;1.23;111111;0x4C34;-1;0x0
            overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(2, 0x1FC, DSProtectVersion::v1_23, ~0u));
            overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(3, 0x4C34, DSProtectVersion::v1_23, ~0u));
            break;
        }
        case GAMECODE("BDBP"):
        {
            // BDBP;2;1.23;111111;0x1FC;-1;0x0
            // BDBP;3;1.23;111111;0x484C;-1;0x0
            overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(2, 0x1FC, DSProtectVersion::v1_23, ~0u));
            overlayHookPatch->AddOverlayPatch(new DSProtectOverlayPatch(3, 0x484C, DSProtectVersion::v1_23, ~0u));
            break;
        }
        // Puyo Puyo 7
        case GAMECODE("BYOJ"):
        {
            // BYOJ;9;1.08;100110;1.08;0x21AC;-1;0x0
            // BYOJ;12;1.08;100101;1.08;0xC568;-1;0x0
            // BYOJ;14;1.08;010101;1.08;0x13AB8;-1;0x0
            // BYOJ;15;1.08;010110;1.08;0x16DF0;-1;0x0
            // BYOJ;19;1.08;011010;1.08;0x17F8;-1;0x0
            overlayHookPatch->AddOverlayPatch(new DSProtectPuyoPuyo7Patch());
            break;
        }
        // Pokemon HeartGold & SoulSilver
        case GAMECODE("IPGD"):
        case GAMECODE("IPGE"):
        case GAMECODE("IPGF"):
        case GAMECODE("IPGI"):
        case GAMECODE("IPGJ"):
        case GAMECODE("IPGK"):
        case GAMECODE("IPGS"):
        case GAMECODE("IPKD"):
        case GAMECODE("IPKE"):
        case GAMECODE("IPKF"):
        case GAMECODE("IPKI"):
        case GAMECODE("IPKJ"):
        case GAMECODE("IPKK"):
        case GAMECODE("IPKS"):
        {
            overlayHookPatch->AddOverlayPatch(new PokemonIrApPatch(PokemonIrVersion::Hgss));
            break;
        }
        // Pokemon Black & White
        case GAMECODE("IRAD"):
        case GAMECODE("IRAF"):
        case GAMECODE("IRAI"):
        case GAMECODE("IRAJ"):
        case GAMECODE("IRAK"):
        case GAMECODE("IRAO"):
        case GAMECODE("IRAS"):
        case GAMECODE("IRBD"):
        case GAMECODE("IRBF"):
        case GAMECODE("IRBI"):
        case GAMECODE("IRBJ"):
        case GAMECODE("IRBK"):
        case GAMECODE("IRBO"):
        case GAMECODE("IRBS"):
        {
            overlayHookPatch->AddOverlayPatch(new PokemonIrApPatch(PokemonIrVersion::Bw1));
            break;
        }
        // Pokemon Black & White 2
        case GAMECODE("IRDD"):
        case GAMECODE("IRDF"):
        case GAMECODE("IRDI"):
        case GAMECODE("IRDJ"):
        case GAMECODE("IRDK"):
        case GAMECODE("IRDO"):
        case GAMECODE("IRDS"):
        case GAMECODE("IRED"):
        case GAMECODE("IREF"):
        case GAMECODE("IREI"):
        case GAMECODE("IREJ"):
        case GAMECODE("IREK"):
        case GAMECODE("IREO"):
        case GAMECODE("IRES"):
        {
            overlayHookPatch->AddOverlayPatch(new PokemonIrApPatch(PokemonIrVersion::Bw2));
            break;
        }
        // WarioWare: D.I.Y.
        case GAMECODE("UORE"):
        case GAMECODE("UORP"):
        case GAMECODE("UORJ"):
        {
            patchCollection.AddPatch(new WarioWareDiyNandSavePatch());
            break;
        }
        // Jam with the Band
        case GAMECODE("UXBP"):
        {
            patchCollection.AddPatch(new JamWithTheBandNandSavePatch());
            break;
        }
        // Face Training
        case GAMECODE("USKV"):
        {
            patchCollection.AddPatch(new FaceTrainingNandSavePatch());
            break;
        }
        // Nintendo DS Guide
        case GAMECODE("UGDA"):
        {
            patchCollection.AddPatch(new NintendoDSGuideNandSavePatch());
            break;
        }
        // Last Window: The Secret of Cape West
        case GAMECODE("YLUP"):
        {
            patchCollection.AddPatch(new LastWindowCrcPatch());
            break;
        }
        // Rabbids Go Home
        case GAMECODE("VRGE"):
        case GAMECODE("VRGV"):
        {
            overlayHookPatch->AddOverlayPatch(new RabbidsGoHomePatch());
            break;
        }
        // Kirby Super Star Ultra
        case GAMECODE("YKWE"):
        case GAMECODE("YKWJ"):
        case GAMECODE("YKWK"):
        case GAMECODE("YKWP"):
        {
            overlayHookPatch->AddOverlayPatch(new KirbySuperStarUltraPatch());
            break;
        }
    }
}

void Arm9Patcher::AddRestoreCompressedEndPatch(PatchContext& patchContext,
    u32 arm9AutoLoadDoneHookAddress, u32* moduleParamsCompressedEnd, u32 originalCompressedEndValue) const
{
    // Restore compressedEnd after first boot.
    // This is necessary to not break cloneboot.
    const u32 compressedEndFixCode[] =
    {
        0xE59F0014, // ldr r0,= moduleParamsCompressedEnd
        0xE59F1014, // ldr r1,= originalCompressedEndValue
        0xE5801000, // str r1, [r0]
        0xE59F0010, // ldr r0,= arm9AutoLoadDoneHookAddress
        0xE59F1000, // ldr r1, ret
        0xE5801000, // str r1, [r0]
        0xE12FFF1E, // ret: bx lr
        (u32)moduleParamsCompressedEnd,
        originalCompressedEndValue,
        arm9AutoLoadDoneHookAddress
    };

    void* fixDst = patchContext.GetPatchHeap().Alloc(sizeof(compressedEndFixCode));
    memcpy(fixDst, compressedEndFixCode, sizeof(compressedEndFixCode));
    *(u32*)arm9AutoLoadDoneHookAddress = 0xEA000000u | ((((int)fixDst - (int)arm9AutoLoadDoneHookAddress - 8) >> 2) & 0xFFFFFF);
}

u32 Arm9Patcher::GetAvailableParentSectionSpace() const
{
    u32 availableParentSize = 0;
    for (u32 ptr = PARENT_SECTION_END; ptr > PARENT_SECTION_START; ptr -= 32)
    {
        u32* segment = (u32*)(ptr - 32);
        if (segment[0] != 0 || segment[1] != 0 || segment[2] != 0 || segment[3] != 0 ||
            segment[4] != 0 || segment[5] != 0 || segment[6] != 0 || segment[7] != 0)
        {
            break;
        }

        availableParentSize += 32;
    }

    return availableParentSize;
}
