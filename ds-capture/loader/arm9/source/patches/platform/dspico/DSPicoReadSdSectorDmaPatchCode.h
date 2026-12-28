#pragma once
#include "sections.h"
#include "patches/PatchCode.h"
#include "../IReadSectorsDmaPatchCode.h"

DEFINE_SECTION_SYMBOLS(dspico_readsdsectordma);
DEFINE_SECTION_SYMBOLS(dspico_readsdsectordma_pollSdDataReady);

extern "C" void dspico_readSdSectorDma(u32 srcSector, u32 previousSrcSector, u32 dmaChannel, void* dst);
extern "C" void dspico_readSdSectorDma_pollSdDataReady();
extern "C" void dspico_finishReadSdSectorDma(void);

extern u32 dspico_readSdSectorDma_miiCardDmaCopy32Ptr;
extern u32 dspico_readSdSectorDma_pollSdDataReadyPtr;
extern u32 dspico_readSdSectorDma_finishPollPtr;

DEFINE_SECTION_SYMBOLS(dspico_readsdsectordma_kz);
extern "C" void dspico_readSdSectorDma_kzPoll(void);
extern "C" void dspico_readSdSectorDma_kzFinishPoll(void);
extern u32 dspico_readSdSectorDma_kz_pollSdDataReadyPtr;
extern u32 dspico_readSdSectorDma_kz_checkSdSectorPtr;

class DSPicoReadSdSectorDmaPollSdDataReadyPatchCode : public PatchCode
{
public:
    explicit DSPicoReadSdSectorDmaPollSdDataReadyPatchCode(PatchHeap& patchHeap)
        : PatchCode(SECTION_START(dspico_readsdsectordma_pollSdDataReady), SECTION_SIZE(dspico_readsdsectordma_pollSdDataReady), patchHeap)
    {
        dspico_readSdSectorDma_finishPollPtr = (u32)GetPollSdDataReadyFunction();
    }

    const void* GetPollSdDataReadyFunction() const
    {
        return GetAddressAtTarget((void*)dspico_readSdSectorDma_pollSdDataReady);
    }

    const IReadSectorsDmaPatchCode::ReadSectorsDmaFinishFunc GetReadSectorsDmaFinishFunction() const
    {
        return (const IReadSectorsDmaPatchCode::ReadSectorsDmaFinishFunc)GetAddressAtTarget((void*)dspico_finishReadSdSectorDma);
    }
};

class DSPicoReadSdSectorDmaPatchCode : public PatchCode, public IReadSectorsDmaPatchCode
{
public:
    DSPicoReadSdSectorDmaPatchCode(PatchHeap& patchHeap,
        const DSPicoReadSdSectorDmaPollSdDataReadyPatchCode* pollSdDataReadyPatchCode, const void* miiCardDmaCopy32Ptr)
        : PatchCode(SECTION_START(dspico_readsdsectordma), SECTION_SIZE(dspico_readsdsectordma), patchHeap)
        , _sdReadDmaFinishFunc(pollSdDataReadyPatchCode->GetReadSectorsDmaFinishFunction())
    {
        dspico_readSdSectorDma_miiCardDmaCopy32Ptr = (u32)miiCardDmaCopy32Ptr;
        dspico_readSdSectorDma_pollSdDataReadyPtr = (u32)pollSdDataReadyPatchCode->GetPollSdDataReadyFunction();
    }

    const ReadSectorsDmaFunc GetReadSectorsDmaFunction() const override
    {
        return (const ReadSectorsDmaFunc)GetAddressAtTarget((void*)dspico_readSdSectorDma);
    }

    const ReadSectorsDmaFinishFunc GetReadSectorsDmaFinishFunction() const override
    {
        return _sdReadDmaFinishFunc;
    }

private:
    const ReadSectorsDmaFinishFunc _sdReadDmaFinishFunc;
};

/// @brief Kizuna: the look at each sector a DMA read fetched (see DSPicoReadSdSectorsKzPatchCode). Made last.
class DSPicoReadSdSectorDmaKzPatchCode : public PatchCode
{
public:
    DSPicoReadSdSectorDmaKzPatchCode(PatchHeap& patchHeap,
        const DSPicoReadSdSectorDmaPollSdDataReadyPatchCode* pollSdDataReadyPatchCode,
        const DSPicoReadSdSectorsKzPatchCode* readSdSectorsKzPatchCode)
        : PatchCode(SECTION_START(dspico_readsdsectordma_kz), SECTION_SIZE(dspico_readsdsectordma_kz), patchHeap)
    {
        dspico_readSdSectorDma_kz_pollSdDataReadyPtr = (u32)pollSdDataReadyPatchCode->GetPollSdDataReadyFunction();
        dspico_readSdSectorDma_kz_checkSdSectorPtr = (u32)readSdSectorsKzPatchCode->GetCheckSectorFunction();
        dspico_readSdSectorDma_pollSdDataReadyPtr = (u32)GetAddressAtTarget((void*)dspico_readSdSectorDma_kzPoll);
        dspico_readSdSectorDma_finishPollPtr = (u32)GetAddressAtTarget((void*)dspico_readSdSectorDma_kzFinishPoll);
    }
};
