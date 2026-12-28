#include "common.h"
#include <stdio.h>
#include "ntrCardRom.h"
#include "powerSaving.h"
#include "ntrCardRomGameNoScramble.h"

#ifdef KZ_CAPTURE
#include "hardware/dma.h"
#include "hardware/structs/nvic.h"
#include "hardware/structs/sio.h"

volatile u32 gKzUnknownCmds, gKzUnknownCmd0, gKzUnknownCmd1;    // shown in the capture report (KZINFO)
volatile u32 gKzAbortCmds;      // answers not given because the handler started after the command had ended (fix C)

// Fix C/D. In RAM: it runs from the card interrupt, and it has to finish before the next command starts.
void __not_in_flash("sdcmd") __attribute__((noinline)) ntrc_kzResyncBus(ntr_rom_emu_t* romEmu, pio_hw_t* pio)
{
    // As resetNtrCard(), but with the state machine left running: drop both fifos (the command's second word is in
    // the receive fifo), clear the shift counters and any stalled "out", then jump to "start". "start" releases the
    // bus and waits for CEB to rise and fall again, so the state machine picks up the next whole command, whatever the
    // DS is clocking now. Nothing is driven onto the bus in between: the DS reads FF for the rest of this command.
    // Only call this from a cmd0 or cmd1 handler (wordIdx 0 or 1), never while a payload is coming in (wordIdx >= 2):
    // the payload loop counts its own words and keeps the software in step only if nothing restarts it part-way.
    hw_xor_bits(&pio->sm[0].shiftctrl, PIO_SM0_SHIFTCTRL_FJOIN_RX_BITS);
    hw_xor_bits(&pio->sm[0].shiftctrl, PIO_SM0_SHIFTCTRL_FJOIN_RX_BITS);
    hw_set_bits(&pio->ctrl, 1u << PIO_CTRL_SM_RESTART_LSB);
    pio->sm[0].instr = gKzPioAnswerAddr - 8;     // "jmp start" (a jmp's encoding is its target address)
    nvic_hw->icpr = 1u << PIO0_IRQ_0;            // the dropped word may have pended the interrupt again
    romEmu->wordIdx = 0;
    // readDataDestination/Limit/CompleteHandler need no clearing: called only from cmd0/cmd1 handlers (wordIdx 0 or
    // 1), they are still zero from the last payload's end (ntrCardIrq.S payloadComplete) or from boot; only
    // ntrc_finishGameNoScrambleCmd1WithReadPayload sets them, together with wordIdx = 2. (s12: 6 bytes of RAM.)
}

// Fix C, called by an E4/E5 handler that starts with the state machine already past the 8th command byte
// (ntrCardRomGameSd.cpp). Out of line, so that the handlers' on-time path only grows by the one compare.
// Late is not yet too late: a DS that sets a gap before the data (ROMCTRL latency1; kizuna-gbavm's player uses 0x20
// clocks, 4.8 us) gives no data clocks for that long, and an answer queued inside the gap goes out right, as on
// build-s10. So the answer is dropped only when the DS is really clocking data or the command is over: CEB high, or
// WREB low at any moment in about 0.3 us (a data clock is 150 ns, half of it low). Returns true if it dropped it.
bool __not_in_flash("sdcmd") __attribute__((noinline)) ntrc_kzAbortLate(ntr_rom_emu_t* romEmu, pio_hw_t* pio)
{
    for (int i = 0; i < 12; i++)
    {
        u32 in = sio_hw->gpio_in;
        if ((in & (1u << PIN_CEB)) || !(in & (1u << PIN_WREB)))
        {
            gKzAbortCmds++;                      // counted only here: the status lines add it to sdc and late
            ntrc_kzResyncBus(romEmu, pio);
            return true;
        }
    }
    return false;                                // inside the DS's gap: answer as usual
}

// #66, payload by DMA. A payload the DS sends to the card (F6 SD write, R4 BB/BD) used to be taken one card interrupt
// per word: 128 interrupts for a sector. The card bus state machine's receive fifo holds 4 words, 2.4 us of bus time,
// so any one of those interrupts that late made the state machine stall, the DS's clocks went on, bytes were lost and
// the sector was written to the SD card damaged, with no error to the DS. Now DMA channel 1 takes the words from the
// fifo as they arrive (byte-swapped like the interrupt's "rev"), the fifo's interrupt is off meanwhile, and DMA_IRQ_0
// at the end runs the completion handler and turns it back on; the next command's first word waits in the fifo for
// that. Left exposed: the interrupt for the command's second word itself, which starts the DMA (more than ~2.4 us late
// still loses bytes). gKzRxStalls counts the stalls (PIO FDEBUG RXSTALL, state machine 0), checked at every payload's
// end: rxs= / rxst= on the status lines.
#define KZ_PAYLOAD_DMA_CH 1
#define KZ_RXSTALL (1u << PIO_FDEBUG_RXSTALL_LSB)
volatile u32 gKzRxStalls;
static ntrc_read_data_complete_handler_t sKzPayloadDone;

void __not_in_flash("sdcmd") __attribute__((noinline)) ntrc_kzPayloadByDma(ntr_rom_emu_t* romEmu, u32* dst, u32 len,
    ntrc_read_data_complete_handler_t done)
{
    pio_hw_t* pio = pio0_hw;
    hw_clear_bits(&pio->inte0, PIO_INTR_SM0_RXNEMPTY_BITS);    // the payload words go to the DMA, not to the interrupt
    nvic_hw->icpr = 1u << PIO0_IRQ_0;                           // a word already waiting must not run the handler now
    sKzPayloadDone = done;
    romEmu->wordIdx = 0;                                        // what follows the payload is the next command
    dma_channel_hw_t* ch = &dma_hw->ch[KZ_PAYLOAD_DMA_CH];
    ch->read_addr = (uintptr_t)&pio->rxf[0];
    ch->write_addr = (uintptr_t)dst;
    ch->transfer_count = len >> 2;
    ch->ctrl_trig = DMA_CH0_CTRL_TRIG_EN_BITS | DMA_CH0_CTRL_TRIG_BSWAP_BITS | DMA_CH0_CTRL_TRIG_INCR_WRITE_BITS
        | (DMA_SIZE_32 << DMA_CH0_CTRL_TRIG_DATA_SIZE_LSB)
        | (KZ_PAYLOAD_DMA_CH << DMA_CH0_CTRL_TRIG_CHAIN_TO_LSB)            // chained to itself: no chain
        | (DREQ_PIO0_RX0 << DMA_CH0_CTRL_TRIG_TREQ_SEL_LSB);
}

static void __not_in_flash("sdcmd") ntrc_kzPayloadDmaIrq(void)
{
    dma_hw->ints0 = 1u << KZ_PAYLOAD_DMA_CH;
    pio_hw_t* pio = pio0_hw;
    if (pio->fdebug & KZ_RXSTALL) { pio->fdebug = KZ_RXSTALL; gKzRxStalls++; }
    sKzPayloadDone(&gNtrRomEmu);
    hw_set_bits(&pio->inte0, PIO_INTR_SM0_RXNEMPTY_BITS);
}

// Card reset (main.cpp resetNtrCard): stop a payload in progress. Its interrupt is masked first, so that the abort
// cannot raise a completion (RP2040-E13), and the fifo's interrupt is back on.
void ntrc_kzPayloadDmaReset(void)
{
    hw_clear_bits(&dma_hw->inte0, 1u << KZ_PAYLOAD_DMA_CH);
    dma_channel_abort(KZ_PAYLOAD_DMA_CH);
    dma_hw->ints0 = 1u << KZ_PAYLOAD_DMA_CH;
    hw_set_bits(&dma_hw->inte0, 1u << KZ_PAYLOAD_DMA_CH);
    hw_set_bits(&pio0_hw->inte0, PIO_INTR_SM0_RXNEMPTY_BITS);
}

void ntrc_kzPayloadDmaInit(void)
{
    dma_channel_claim(KZ_PAYLOAD_DMA_CH);
    irq_set_exclusive_handler(DMA_IRQ_0, ntrc_kzPayloadDmaIrq);
    irq_set_priority(DMA_IRQ_0, 0x40);                          // as the card interrupt: neither interrupts the other
    hw_set_bits(&dma_hw->inte0, 1u << KZ_PAYLOAD_DMA_CH);
    irq_set_enabled(DMA_IRQ_0, true);
}
#endif

void ntrc_gameNoScrambleCmd1Unknown(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
#ifdef KZ_CAPTURE
    // Fix D: an unknown command means the command words were garbled or read out of step. Stock turns the card bus
    // off until the next card reset, which ends the session. Here the bus is put back in step at the next command
    // instead, and the command is counted (unk=, u0/u1). (A payload interrupt that is late does not cause this: the
    // state machine counts the payload's clocks itself and resyncs at CEB; see sd/test/late/README.txt.)
    gKzUnknownCmds++;
    gKzUnknownCmd0 = romEmu->cmd0;
    gKzUnknownCmd1 = word;
    dma_channel_abort(0);                        // a sector still going out would feed the next command's answer
    ntrc_kzResyncBus(romEmu, pio);
#else
    ntrc_noPayload(pio);
    ntrc_finishGameNoScrambleCmd1(romEmu);

    //do not receive further commands until card reset
    irq_set_enabled(PIO0_IRQ_0, false);

    puts("Unknown game command");
    printf("%08X%08X\n", romEmu->cmd0, romEmu->cmd1);
#endif
}

void __time_critical_func(ntrc_gameNoScrambleCmd0Dummy)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_finishGameNoScrambleCmd0(romEmu);
}

void __time_critical_func(ntrc_gameNoScrambleCmd1Dummy0)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_finishGameNoScrambleCmd1(romEmu);
}

void __time_critical_func(ntrc_gameNoScrambleCmd1Dummy4)(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_finishGameNoScrambleCmd1(romEmu);
}

void __scratch_y("cpu0") ntrc_gameNoScrambleReadIdCmd0(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio)
{
    ntrc_beginWrite(pio, 4);
    ntrc_writeWord(pio, romEmu->cardId);
    ntrc_finishGameNoScrambleCmd0(romEmu);
}

extern void ntrc_gameNoScrambleCmd0Handler(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);
extern void ntrc_gameNoScrambleCmd1Handler(ntr_rom_emu_t* romEmu, u32 word, pio_hw_t* pio);

void __time_critical_func(ntrc_setGameNoScrambleMode)(void)
{
    gNtrRomEmu.cmd0Handler = ntrc_gameNoScrambleCmd0Handler;
    gNtrRomEmu.cmd1Handler = ntrc_gameNoScrambleCmd1Handler;
    gNtrRomEmu.mode = NTR_CARD_MODE_GAME_NO_SCRAMBLE;
    pwr_enableAfterBootPowerSaving();
}
