#pragma once
#include "fat/ff.h"

// Kizuna (#154): the file side of setting up a retail card save, kept free of loader headers so the host test
// (loader/tests/cardsave) runs this same code on a FAT32 image.
//
// The save is read and written through a cluster link map that must fit the shared save_file_info_t (29 words, so at
// most 14 fragments). A new save is therefore allocated as one contiguous block when the card has one. If anything
// fails after the file was touched, AbandonCardSaveFile gives its clusters back to the FAT (and deletes a file this
// code created), so a failed start leaves no 0-byte save and no orphaned clusters behind.

struct card_save_file_state_t
{
    bool created;       // the file did not exist before OpenAndExpandCardSaveFile
    FSIZE_t initialSize; // size of the file before it was expanded
};

/// Opens or creates the save file at \p path and makes it \p saveSize bytes, every new byte \p fillValue.
/// On return \p state says what to undo; on FR_OK the file is open with its pointer at the end of the fill.
FRESULT OpenAndExpandCardSaveFile(FIL* file, const TCHAR* path, FSIZE_t saveSize, BYTE fillValue,
    card_save_file_state_t* state);

/// Builds the save's cluster link map in \p clusterTab (\p clusterTabWords words). FR_NOT_ENOUGH_CORE when the file
/// has too many fragments for it.
FRESULT MakeCardSaveClusterTable(FIL* file, DWORD* clusterTab, UINT clusterTabWords);

/// After a failure: takes back the clusters added by OpenAndExpandCardSaveFile (the file returns to its initial
/// size, or is deleted if it was created), then closes the file.
void AbandonCardSaveFile(FIL* file, const TCHAR* path, const card_save_file_state_t* state);
