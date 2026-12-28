// Kizuna ROM relocator for the DSpico: a program that runs from the RP2040's RAM, never from flash.
//
// The owner drops relocator.uf2 onto the DSpico's RPI-RP2 drive. The bootloader loads it into RAM and runs it. It
// finds the dsimode.nds (WRFU Tester v0.60) and default.nds that the DSpico's current DSi firmware carries, leaves them
// where they are, and writes the ROM table the key-free Kizuna capture firmware reads (reloc_core.c). It says what it
// did on a USB serial port named "Kizuna ROM relocator", one line a second:
//
//   KZRELOC OK ...     table written (or already there). After 3 seconds the DSpico goes back to the RPI-RP2 drive
//                      by itself: copy the key-free Kizuna firmware onto it next (or before: the order does not matter).
//   KZRELOC FAIL ...   nothing was written; the DSpico stays on this message until unplugged. Its old firmware is
//                      untouched (the relocator only ever writes the table's sector, 0x1FF000).
//
// So "the RPI-RP2 drive came back" means success. This file and reloc_core.c hold no key material.
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/ssi.h"
#include "hardware/sync.h"
#include "reloc_core.h"
#include "kzRomTable.h"

static void f_read(void* c, uint32_t off, uint8_t* dst, uint32_t len)
{
    (void)c;
    memcpy(dst, (const uint8_t*)(XIP_NOCACHE_NOALLOC_BASE + off), len);   // uncached: always what the chip holds now
}
static void f_erase(void* c, uint32_t off, uint32_t len) { (void)c; flash_range_erase(off, len); }
static void f_program(void* c, uint32_t off, const uint8_t* src, uint32_t len) { (void)c; flash_range_program(off, src, len); }

// Flash size from the chip's JEDEC id (command 9F: manufacturer, type, capacity = log2 of the size in bytes).
// The SDK's flash_do_cmd is not available in a RAM-only (no_flash) build, so this does the same by hand: take the
// flash out of XIP, drive chip select through the QSPI pad override, clock four bytes through the SSI, and finish by
// putting the flash back into plain 03h read mode for XIP, which f_read relies on.
static uint32_t __no_inline_not_in_flash_func(flash_size)(uint8_t id[3])
{
    void (*connect)(void) = (void (*)(void))rom_func_lookup(ROM_FUNC_CONNECT_INTERNAL_FLASH);
    void (*exit_xip)(void) = (void (*)(void))rom_func_lookup(ROM_FUNC_FLASH_EXIT_XIP);
    void (*flush)(void) = (void (*)(void))rom_func_lookup(ROM_FUNC_FLASH_FLUSH_CACHE);
    void (*enter_xip)(void) = (void (*)(void))rom_func_lookup(ROM_FUNC_FLASH_ENTER_CMD_XIP);
    uint8_t tx[4] = { 0x9F, 0, 0, 0 }, rx[4] = { 0 };
    connect();
    exit_xip();
    hw_write_masked(&ioqspi_hw->io[1].ctrl, IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_VALUE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_BITS);
    for (int i = 0; i < 4; i++)
    {
        ssi_hw->dr0 = tx[i];
        while (!(ssi_hw->sr & SSI_SR_RFNE_BITS)) { }
        rx[i] = (uint8_t)ssi_hw->dr0;
    }
    hw_write_masked(&ioqspi_hw->io[1].ctrl, IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_VALUE_HIGH << IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_BITS);
    flush();        // also releases the chip-select override
    enter_xip();
    memcpy(id, rx + 1, 3);
    return (rx[3] >= 0x13 && rx[3] <= 0x19) ? 1u << rx[3] : 0;      // 512 KB .. 32 MB, else unknown
}

static uint8_t sBuf[KZR_SECTOR];

int main(void)
{
    stdio_init_all();
    uint8_t id[3];
    uint32_t size = flash_size(id);
    kzr_report_t rep;
    memset(&rep, 0, sizeof rep);
    kzr_result_t r = size ? kzr_write_table(&(kzr_flash_t){ 0, f_read, f_erase, f_program }, size, sBuf, &rep) : KZR_ERR_TOO_SMALL;

    static char msg[400];
    const char* what;
    switch (r)
    {
    case KZR_WROTE:         what = "OK found your DSpico's own ROMs and wrote the Kizuna ROM table. Next: copy the Kizuna firmware onto the RPI-RP2 drive"; break;
    case KZR_ALREADY:       what = "OK the Kizuna ROM table was already there. Next: copy the Kizuna firmware onto the RPI-RP2 drive"; break;
    case KZR_ERR_NO_DSI:    what = "FAIL no DSi ROM (WRFU Tester) in this DSpico's flash. Nothing was changed. Use the upload route instead"; break;
    case KZR_ERR_NO_KEYS:   what = "FAIL a ROM in flash has no Blowfish tables, so it could not boot a console. Nothing was changed"; break;
    case KZR_ERR_TOO_SMALL: what = "FAIL the flash chip is smaller than 2 MB (or its size could not be read). Nothing was changed"; break;
    case KZR_ERR_OVERLAP:   what = "FAIL a ROM lies where the Kizuna firmware or its boot stub goes. Nothing was changed"; break;
    case KZR_ERR_WRONG_DSI: what = "FAIL the DSi ROM in flash is not WRFU Tester v0.60. Nothing was changed. Use the upload route instead"; break;
    case KZR_ERR_AMBIGUOUS: what = "FAIL more than one ROM of the same kind in flash. Nothing was changed. Use the upload route instead"; break;
    case KZR_ERR_IN_USE:    what = "FAIL the place for the Kizuna ROM table holds other data. Nothing was changed"; break;
    default:                what = "FAIL the table did not read back correctly (flash fault). The ROMs are untouched; try once more"; break;
    }
    static char extra[48];
    extra[0] = 0;
    if (r >= KZR_ERR_NO_DSI && r != KZR_ERR_TOO_SMALL && rep.bad_at)
        snprintf(extra, sizeof extra, ", problem at 0x%08lX", (unsigned long)(XIP_BASE + rep.bad_at));
    snprintf(msg, sizeof msg, "KZRELOC %s. [result %d, flash %lu KB (id %02X %02X %02X), DSi ROM %.4s at 0x%08lX %lu bytes, "
             "DS ROM %.4s at 0x%08lX %lu bytes, ROMs found %lu%s]\r\n",
             what, (int)r, (unsigned long)(size >> 10), id[0], id[1], id[2],
             rep.dsi.size ? rep.dsi.game_code : "-", (unsigned long)(rep.dsi.size ? XIP_BASE + rep.dsi.off : 0), (unsigned long)rep.dsi.size,
             rep.ds.size ? rep.ds.game_code : "-", (unsigned long)(rep.ds.size ? XIP_BASE + rep.ds.off : 0), (unsigned long)rep.ds.size,
             (unsigned long)rep.roms_found, extra);

    bool ok = r == KZR_WROTE || r == KZR_ALREADY;
    for (int n = 0; ; n++)
    {
        printf("%s", msg);
        sleep_ms(1000);
        if (ok && n >= 2)
            reset_usb_boot(0, 0);      // back to the RPI-RP2 drive, ready for the firmware file
    }
}
