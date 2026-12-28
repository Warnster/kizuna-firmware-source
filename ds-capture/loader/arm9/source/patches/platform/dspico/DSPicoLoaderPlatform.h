#pragma once
#include "../LoaderPlatform.h"
#include "DSPicoReadSdSectorsPatchCode.h"
#include "DSPicoReadSdSectorDmaPatchCode.h"
#include "DSPicoWriteSdSectorsPatchCode.h"

/// @brief Implementation of LoaderPlatform for the DS pico flashcard
class DSPicoLoaderPlatform : public LoaderPlatform
{
public:
    const IReadSectorsPatchCode* CreateSdReadPatchCode(
        PatchCodeCollection& patchCodeCollection, PatchHeap& patchHeap) const override
    {
        return patchCodeCollection.GetOrAddSharedPatchCode([&]
        {
            patchCodeCollection.SetLateStep(AddReadChecks, patchHeap);
            return new DSPicoReadSdSectorsPatchCode(patchHeap,
                patchCodeCollection.GetOrAddSharedPatchCode([&]
                {
                    return new DSPicoReadSdSectorsDirectPatchCode(patchHeap);
                }));
        });
    }

    const IReadSectorsDmaPatchCode* CreateSdReadDmaPatchCode(PatchCodeCollection& patchCodeCollection,
        PatchHeap& patchHeap, const void* miiCardDmaCopy32Ptr) const override
    {
        auto pollSdDataReadyPatchCode = patchCodeCollection.GetOrAddSharedPatchCode([&]
        {
            return new DSPicoReadSdSectorDmaPollSdDataReadyPatchCode(patchHeap);
        });

        return patchCodeCollection.AddUniquePatchCode<DSPicoReadSdSectorDmaPatchCode>(
            patchHeap, pollSdDataReadyPatchCode, miiCardDmaCopy32Ptr);
    }

    const IWriteSectorsPatchCode* CreateSdWritePatchCode(
        PatchCodeCollection& patchCodeCollection, PatchHeap& patchHeap) const override
    {
        return patchCodeCollection.GetOrAddSharedPatchCode([&]
        {
            return new DSPicoWriteSdSectorsPatchCode(patchHeap);
        });
    }

private:
    /// @brief Kizuna: adds the second read of a sector that came back all FF (an answer the capture firmware dropped
    ///        because it was late) to the readers made above. Run last and only in what is left of the patch heap:
    ///        all other patch code stays where it would be without this (a .kzr file can hold such an address, see
    ///        dsi/redraw/pack.py), and a game with no room left boots as before, unchecked.
    static void AddReadChecks(PatchCodeCollection& patchCodeCollection, PatchHeap& patchHeap)
    {
        auto read = patchCodeCollection.FindSharedPatchCode<DSPicoReadSdSectorsPatchCode>();
        auto direct = patchCodeCollection.FindSharedPatchCode<DSPicoReadSdSectorsDirectPatchCode>();
        if (!read || !direct)
            return;
        if (patchHeap.GetLargestFreeBlockSize() < SECTION_SIZE(dspico_readsdsectors_kz))
        {
            LOG_WARNING("No room to check card reads\n");
            return;
        }
        auto check = patchCodeCollection.AddUniquePatchCode<DSPicoReadSdSectorsKzPatchCode>(patchHeap, read, direct);
        auto poll = patchCodeCollection.FindSharedPatchCode<DSPicoReadSdSectorDmaPollSdDataReadyPatchCode>();
        if (!poll)
            return;
        if (patchHeap.GetLargestFreeBlockSize() < SECTION_SIZE(dspico_readsdsectordma_kz))
        {
            LOG_WARNING("No room to check card reads by DMA\n");
            return;
        }
        patchCodeCollection.AddUniquePatchCode<DSPicoReadSdSectorDmaKzPatchCode>(patchHeap, poll, check);
    }

public:
    LoaderPlatformType GetPlatformType() const override { return LoaderPlatformType::Slot1; }

    bool HasDmaSdReads() const override { return true; }
};
