#pragma once
#include "sections.h"
#include "patches/PatchCode.h"
#include "../IReadSectorsPatchCode.h"

DEFINE_SECTION_SYMBOLS(dspico_readsdsectors);
DEFINE_SECTION_SYMBOLS(dspico_readsdsectors_readdirect);

extern "C" void dspico_readSdSectors(u32 srcSector, void* dst, u32 sectorCount);
extern "C" void dspico_readSdSectorsDirect();

extern u32 dspico_readsdsectors_readDirectAddress;

class DSPicoReadSdSectorsDirectPatchCode : public PatchCode
{
public:
    explicit DSPicoReadSdSectorsDirectPatchCode(PatchHeap& patchHeap)
        : PatchCode(SECTION_START(dspico_readsdsectors_readdirect), SECTION_SIZE(dspico_readsdsectors_readdirect), patchHeap) { }

    const void* GetReadSdSectorsDirectFunction() const
    {
        return GetAddressAtTarget((void*)dspico_readSdSectorsDirect);
    }
};

class DSPicoReadSdSectorsPatchCode : public PatchCode, public IReadSectorsPatchCode
{
public:
    DSPicoReadSdSectorsPatchCode(PatchHeap& patchHeap, const DSPicoReadSdSectorsDirectPatchCode* readSdSectorsDirectPatchCode)
        : PatchCode(SECTION_START(dspico_readsdsectors), SECTION_SIZE(dspico_readsdsectors), patchHeap)
    {
        dspico_readsdsectors_readDirectAddress = (u32)readSdSectorsDirectPatchCode->GetReadSdSectorsDirectFunction();
    }

    const ReadSectorsFunc GetReadSectorsFunction() const override
    {
        return (const ReadSectorsFunc)GetAddressAtTarget((void*)dspico_readSdSectors);
    }
};

DEFINE_SECTION_SYMBOLS(dspico_readsdsectors_kz);

extern "C" void dspico_readSdSectorsDirectChecked();
extern "C" void dspico_checkSdSector(u32 sector, void* data);
extern u32 dspico_readsdsectors_kz_directAddress;
extern u32 dspico_readsdsectors_kz_readAddress;

/// @brief Kizuna: makes the reader above read a sector again when it came back all FF, which is what the DS gets
///        when the capture firmware drops a late answer. Made last, when the other patch code has its place.
class DSPicoReadSdSectorsKzPatchCode : public PatchCode
{
public:
    DSPicoReadSdSectorsKzPatchCode(PatchHeap& patchHeap, const DSPicoReadSdSectorsPatchCode* readSdSectorsPatchCode,
        const DSPicoReadSdSectorsDirectPatchCode* readSdSectorsDirectPatchCode)
        : PatchCode(SECTION_START(dspico_readsdsectors_kz), SECTION_SIZE(dspico_readsdsectors_kz), patchHeap)
    {
        dspico_readsdsectors_kz_directAddress = (u32)readSdSectorsDirectPatchCode->GetReadSdSectorsDirectFunction();
        dspico_readsdsectors_kz_readAddress = (u32)readSdSectorsPatchCode->GetReadSectorsFunction();
        dspico_readsdsectors_readDirectAddress = (u32)GetAddressAtTarget((void*)dspico_readSdSectorsDirectChecked);
    }

    /// @brief The look at one sector that is in memory already.
    const void* GetCheckSectorFunction() const
    {
        return GetAddressAtTarget((void*)dspico_checkSdSector);
    }
};
