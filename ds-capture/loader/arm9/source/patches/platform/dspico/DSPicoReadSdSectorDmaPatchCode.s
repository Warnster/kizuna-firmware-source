.cpu arm946e-s
.section "dspico_readsdsectordma", "ax"
.syntax unified
.thumb

// r0 = src sector
// r1 = previous src sector
// r2 = dma channel
// r3 = dst
.global dspico_readSdSectorDma
.type dspico_readSdSectorDma, %function
dspico_readSdSectorDma:
    push {r2,r3,r4,r5,r6,r7,lr}
    adr r5, readRequestSettings
    // readRequestSettings, regBase, cardDataRegAddress, miiCardDmaCopy32Ptr, pollSdDataReadyPtr
    ldmia r5, {r2,r4,r5,r6,r7}
    movs r3, #0x80
    strb r3, [r4, #0x9] // select rom mode, without irq

    cmp r1, #0 // if first sector
    beq 1f // first sector, skip poll
    blx r7 // pollSdDataReady
1:
    subs r1, r0, r1
    cmp r1, #1 // if sequential
    beq readDataWithDma

    // card_romSetCmd(0xE300000000000000ull | sector);
    movs r3, #0xE3
    str r3, [r4, #0x10] // E3 00 00 00
    movs r3, r0
    rors r3, r4 // ror 24
    str r3, [r4, #0x14] // AA XX CC XX
    strb r0, [r4, #0x17] // AA XX CC DD
    lsrs r3, r0, #16
    strb r3, [r4, #0x15]

    // card_romStartXfer
    str r2, [r4, #0xC] // REG_MCCNT1 = MCCNT1_ENABLE | settings;

    blx r7 // pollSdDataReady

readDataWithDma:
    pop {r0,r2} // dma channel, dst
    movs r1, r5 // src = 0x04100010
    movs r3, #1
    lsls r3, r3, #9 // (1 << 9) = 512 = count
    blx r6

3:
    ldrb r0, [r4, #0xF]
    lsrs r0, r0, #8
    bcs 3b
    // r0 is zero here

    str r0, [r4, #0x14] // 00 00 00 00
    movs r0, #0xE5
    str r0, [r4, #0x10] // E5 00 00 00

    // Kizuna: with a gap of 0x20 clocks before the answer, see DSPicoReadSdSectorsPatchCode.s
    ldr r0,= 0xA1444020

    movs r1, #0xC0
    strb r1, [r4, #0x9] // select rom mode, with irq

    str r0, [r4, #0xC] // REG_MCCNT1 = MCCNT1_ENABLE | settings;

    pop {r4,r5,r6,r7,pc} // popping pc is safe for armv4t when not switching mode

.balign 4

readRequestSettings:
    .word 0xA0406000

regBase:
    .word 0x04000198

cardDataRegAddress:
    .word 0x04100010

.global dspico_readSdSectorDma_miiCardDmaCopy32Ptr
dspico_readSdSectorDma_miiCardDmaCopy32Ptr:
    .word 0

.global dspico_readSdSectorDma_pollSdDataReadyPtr
dspico_readSdSectorDma_pollSdDataReadyPtr:
    .word 0

.pool

.section "dspico_readsdsectordma_pollSdDataReady", "ax"
.thumb
.global dspico_readSdSectorDma_pollSdDataReady
.type dspico_readSdSectorDma_pollSdDataReady, %function
dspico_readSdSectorDma_pollSdDataReady:
    ldrb r3, [r4, #0xF]
    lsrs r3, r3, #8
    bcs dspico_readSdSectorDma_pollSdDataReady
    // r3 is zero here

    // card_romSetCmd(0xE400000000000000ull);
    str r3, [r4, #0x14] // 00 00 00 00
    movs r3, #0xE4
    str r3, [r4, #0x10] // E4 00 00 00

    // card_romStartXfer
    ldr r3,= 0xA7446020 // Kizuna: with the gap
    str r3, [r4, #0xC] // REG_MCCNT1 = MCCNT1_ENABLE | settings;

1:
    ldrb r3, [r4, #0xE]
    lsrs r3, r3, #8
    bcc 1b

    ldr r3, [r5] // [0x04100010]
    // Kizuna (#74): ready only on exactly 1. An E4 the card did not answer in time reads FFFFFFFF, which is not ready.
    cmp r3, #1
    bne dspico_readSdSectorDma_pollSdDataReady
    bx lr

// Kizuna: the poll at the end goes through a pointer, so that the look at the last sector can be put in front of it
// (dspico_readsdsectordma_kz). This section keeps its size to the byte: other patch code must stay where it was.
.global dspico_finishReadSdSectorDma
.type dspico_finishReadSdSectorDma, %function
dspico_finishReadSdSectorDma:
    push {r4,r5,lr}
    adr r5, dspico_readSdSectorDma_finishPollPtr
    ldmia r5, {r3,r4,r5} // the poll, regBase, cardDataRegAddress

    movs r0, #0x80
    strb r0, [r4, #0x9] // select rom mode, without irq

    blx r3
    pop {r4,r5,pc}

.balign 4

.pool

.global dspico_readSdSectorDma_finishPollPtr
dspico_readSdSectorDma_finishPollPtr:
    .word 0
    .word 0x04000198
    .word 0x04100010

// Kizuna: see dspico_readSdSectorsDirectChecked. The DMA puts a sector the firmware dropped in the game's memory as
// all FF. So before the next sector is waited for, and when the read ends, the sector fetched last is looked at and,
// if it is all FF, read again by the CPU. Put in the patch heap last, like the look itself.
.section "dspico_readsdsectordma_kz", "ax"
.thumb

// Called by dspico_readSdSectorDma in place of the poll: r0 = the sector asked for, r4 and r5 as for the poll, and
// where the sector goes is the second word on the stack. Keeps r0-r2 and r4-r7.
.global dspico_readSdSectorDma_kzPoll
.type dspico_readSdSectorDma_kzPoll, %function
dspico_readSdSectorDma_kzPoll:
    push {r0-r2,lr}
    adr r2, dspico_readSdSectorDma_kz_last
    ldr r1, [r2] // where the last sector went, 0: none
    ldr r3, [r2, #4] // its number
    adds r3, #1
    cmp r1, #0
    beq 1f
    cmp r3, r0
    bne 1f
    // The firmware has the sector after it ready, or is fetching it; after the second read it is there again.
    subs r0, r3, #1
    ldr r3, dspico_readSdSectorDma_kz_checkSdSectorPtr
    bl 9f
1:
    ldr r0, [sp]
    ldr r3, [sp, #20]
    adr r2, dspico_readSdSectorDma_kz_last
    str r3, [r2]
    str r0, [r2, #4]
    pop {r0-r2}
    ldr r3, dspico_readSdSectorDma_kz_pollSdDataReadyPtr
    bl 9f
    pop {pc}

// Called by dspico_finishReadSdSectorDma in place of the poll.
.global dspico_readSdSectorDma_kzFinishPoll
.type dspico_readSdSectorDma_kzFinishPoll, %function
dspico_readSdSectorDma_kzFinishPoll:
    push {lr}
    adr r2, dspico_readSdSectorDma_kz_last
    ldr r1, [r2]
    cmp r1, #0
    beq 1f
    ldr r0, [r2, #4]
    movs r3, #0
    str r3, [r2] // none follows
    ldr r3, dspico_readSdSectorDma_kz_checkSdSectorPtr
    bl 9f
1:
    ldr r3, dspico_readSdSectorDma_kz_pollSdDataReadyPtr
    bl 9f
    pop {pc}

9:
    bx r3

.balign 4

dspico_readSdSectorDma_kz_last:
    .word 0
    .word 0 // its sector

.global dspico_readSdSectorDma_kz_pollSdDataReadyPtr
dspico_readSdSectorDma_kz_pollSdDataReadyPtr:
    .word 0

.global dspico_readSdSectorDma_kz_checkSdSectorPtr
dspico_readSdSectorDma_kz_checkSdSectorPtr:
    .word 0

.end
