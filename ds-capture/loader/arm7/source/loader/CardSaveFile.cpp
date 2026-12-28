#include <string.h>
#include <memory>
#include "CardSaveFile.h"

#define FILL_BUFFER_SIZE (32 * 1024)

static FRESULT fillTo(FIL* file, FSIZE_t offset, FSIZE_t end, BYTE fillValue)
{
    auto fillBuffer = std::make_unique<BYTE[]>(FILL_BUFFER_SIZE);
    BYTE* fillBytes = fillBuffer.get();
    memset(fillBytes, fillValue, FILL_BUFFER_SIZE);

    FRESULT result = f_lseek(file, offset);
    if (result != FR_OK)
        return result;

    // Align to 512 bytes, then write in up to 32 KB blocks
    if ((offset & 511) != 0)
    {
        UINT toWrite = 512 - (offset & 511);
        if (toWrite > end - offset)
            toWrite = end - offset;
        UINT written = 0;
        result = f_write(file, fillBytes, toWrite, &written);
        if (result != FR_OK)
            return result;
        if (written != toWrite)
            return FR_DENIED;
        offset += toWrite;
    }
    while (offset < end)
    {
        UINT toWrite = (end - offset) < FILL_BUFFER_SIZE ? (UINT)(end - offset) : FILL_BUFFER_SIZE;
        UINT written = 0;
        result = f_write(file, fillBytes, toWrite, &written);
        if (result != FR_OK)
            return result;
        if (written != toWrite)
            return FR_DENIED; // card full
        offset += toWrite;
    }
    return FR_OK;
}

FRESULT OpenAndExpandCardSaveFile(FIL* file, const TCHAR* path, FSIZE_t saveSize, BYTE fillValue,
    card_save_file_state_t* state)
{
    state->created = f_stat(path, nullptr) == FR_NO_FILE;
    state->initialSize = 0;

    FRESULT result = f_open(file, path, FA_OPEN_ALWAYS | FA_READ | FA_WRITE);
    if (result != FR_OK)
        return result;

    state->initialSize = f_size(file);
    if (state->initialSize >= saveSize)
        return FR_OK;

    if (state->initialSize == 0)
    {
        // One contiguous block, so the cluster link map always fits. FR_DENIED: no free block that big.
        result = f_expand(file, saveSize, 1);
        if (result != FR_OK && result != FR_DENIED)
            return result;
    }
    if (f_size(file) < saveSize)
    {
        // Existing data to keep, or no contiguous block: grow the cluster chain wherever there is room
        result = f_lseek(file, saveSize);
        if (result != FR_OK)
            return result;
        if (f_tell(file) != saveSize)
            return FR_DENIED; // card full
    }

    return fillTo(file, state->initialSize, saveSize, fillValue);
}

FRESULT MakeCardSaveClusterTable(FIL* file, DWORD* clusterTab, UINT clusterTabWords)
{
    clusterTab[0] = clusterTabWords;
    file->cltbl = clusterTab;
    FRESULT result = f_lseek(file, CREATE_LINKMAP);
    if (result != FR_OK)
        file->cltbl = nullptr;
    return result;
}

void AbandonCardSaveFile(FIL* file, const TCHAR* path, const card_save_file_state_t* state)
{
    if (file->obj.fs == nullptr)
        return; // never opened
    file->cltbl = nullptr;
    if (f_size(file) > state->initialSize &&
        f_lseek(file, state->initialSize) == FR_OK)
    {
        f_truncate(file); // frees the clusters past initialSize and marks the entry for writing
    }
    f_close(file);
    if (state->created)
        f_unlink(path);
}
