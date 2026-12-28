#include "common.h"
#include <string.h>
#include "ipc.h"
#include "ipcCommands.h"
#include "loader/DldiDriver.h"

static u8 sDldiBuffer[16 * 1024] alignas(32);
static DldiDriver sDldiDriver = DldiDriver((dldi_header_t*)sDldiBuffer);

[[gnu::target("thumb")]]
static bool readSectorsWithPatchCode(u32 sector, u32 count, void* buffer)
{
    typedef void (*patch_code_read_sd_sectors_t)(u32 srcSector, void* dst, u32 sectorCount);
    (*(patch_code_read_sd_sectors_t*)0x037F8000)(sector, buffer, count);
    return true;
}

[[gnu::target("thumb")]]
static bool writeSectorsWithPatchCode(u32 sector, u32 count, const void* buffer)
{
    typedef void (*patch_code_write_sd_sectors_t)(u32 dstSector, const void* src, u32 sectorCount);
    (*(patch_code_write_sd_sectors_t*)0x037F8004)(sector, buffer, count);
    return true;
}

// Kizuna (#74): the DSpico DLDI driver the launcher hands over takes any nonzero E4 answer as "ready"
// (bl e4; cmp r0, #0; beq ...). An E4 that the card did not answer in time reads FFFFFFFF, so the driver went on to
// read a sector that was not in the card's buffer yet, or to the next write while the last one was not done, with no
// error: wrong FAT and directory sectors were written back to the card. Here every such test becomes "ready only on 1"
// (cmp r0, #1; bne ...), in the copy the loader uses itself and patches into homebrew. Only a driver with the 'PICO'
// magic whose E4 function and tests look exactly as expected is changed. Returns the number of tests changed.
static int kzStrictDspicoE4(dldi_header_t* driver, u32 size)
{
    if (driver->driverMagic != 0x4F434950) // 'PICO'
        return 0;
    u32* words = (u32*)driver;
    u32 count = size / 4;
    u32 base = driver->driverStartAddress;
    u32 e4Func = 0;
    for (u32 i = sizeof(dldi_header_t) / 4 + 1; i < count; i++)
    {
        // push {...}; mov r3, #0xE4: the function that sends E4 and returns its answer word
        if (words[i] == 0xE3A030E4 && (words[i - 1] >> 16) == 0xE92D)
        {
            if (e4Func)
                return 0; // more than one: not the driver this was written for
            e4Func = base + (i - 1) * 4;
        }
    }
    if (!e4Func)
        return 0;
    int changed = 0;
    for (u32 i = sizeof(dldi_header_t) / 4; i + 2 < count; i++)
    {
        u32 bl = words[i];
        if ((bl >> 24) != 0xEB)
            continue;
        s32 offset = (s32)(bl << 8) >> 6;
        if (base + i * 4 + 8 + offset != e4Func)
            continue;
        if (words[i + 1] == 0xE3500000 && (words[i + 2] >> 24) == 0x0A) // cmp r0, #0; beq
        {
            words[i + 1] = 0xE3500001;                                  // cmp r0, #1
            words[i + 2] = (words[i + 2] & 0x00FFFFFF) | 0x1A000000;     // bne, same target
            changed++;
        }
    }
    return changed;
}

bool dldi_init()
{
    auto driver = (const dldi_header_t*)gLoaderHeader.dldiDriver;
    if (!driver || driver->dldiMagic != DLDI_MAGIC || driver->driverMagic == DLDI_DRIVER_MAGIC_NONE)
    {
        LOG_DEBUG("No dldi driver found\n");

        // Need to initialize before getting the patch code
        sendToArm9(IPC_COMMAND_ARM9_INITIALIZE_SD_CARD);
        if (!receiveFromArm9())
        {
            LOG_ERROR("Sd card initialization failed\n");
            return false;
        }

        // Try to get the patch code
        sendToArm9(IPC_COMMAND_ARM9_GET_SD_FUNCTIONS);
        if (!receiveFromArm9())
        {
            LOG_ERROR("Getting patch code failed\n");
            return false;
        }

        LOG_DEBUG("Using patch code sd read/write\n");
        ((dldi_header_t*)sDldiBuffer)->readSectorsFuncAddress = (u32)readSectorsWithPatchCode;
        ((dldi_header_t*)sDldiBuffer)->writeSectorsFuncAddress = (u32)writeSectorsWithPatchCode;
    }
    else
    {
        u32 driverSize = 1 << driver->driverSize;
        if (driverSize > sizeof(sDldiBuffer))
        {
            LOG_ERROR("Not enough space for dldi driver of size %d\n", driverSize);
            return false;
        }

        memcpy(sDldiBuffer, driver, driverSize);
        int strictE4 = kzStrictDspicoE4((dldi_header_t*)sDldiBuffer, driverSize);
        if (strictE4)
            LOG_DEBUG("DSpico DLDI: %d E4 tests made strict\n", strictE4);

        sDldiDriver.Relocate();
        sDldiDriver.PrepareForUse();

        if (!sDldiDriver.Startup())
        {
            LOG_ERROR("DLDI startup failed\n");
            return false;
        }

        sendToArm9(IPC_COMMAND_ARM9_INITIALIZE_SD_CARD);
        if (!receiveFromArm9())
        {
            LOG_ERROR("Sd card initialization failed\n");
            return false;
        }
    }

    return true;
}

extern "C" bool dldi_readSectors(void* buffer, u32 sector, u32 count)
{
    return sDldiDriver.ReadSectors(sector, count, buffer);
}

extern "C" bool dldi_writeSectors(const void* buffer, u32 sector, u32 count)
{
    return sDldiDriver.WriteSectors(sector, count, buffer);
}

bool dldi_patchTo(dldi_header_t* stub)
{
    return sDldiDriver.PatchTo(stub);
}

void dldi_copyTo(void* target)
{
    memcpy(target, sDldiBuffer, sizeof(sDldiBuffer));
}
