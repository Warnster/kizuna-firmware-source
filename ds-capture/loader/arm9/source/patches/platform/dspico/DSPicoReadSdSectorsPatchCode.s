.cpu arm7tdmi
.section "dspico_readsdsectors", "ax"
.syntax unified
.thumb

// r0 = src sector
// r1 = dst
// r2 = sector count
.global dspico_readSdSectors
.type dspico_readSdSectors, %function
dspico_readSdSectors:
    push {r0,r1,r2,r4-r7,lr}
    pop {r4,r5,r6}

1:
    // card_romSetCmd(0xE300000000000000ull | sector);
    adr r2, read_request_settings
    ldmia r2, {r1,r2}
    movs r0, #0xE3
    str r0, [r2, #0x10] // E3 00 00 00
    movs r0, r4
    rors r0, r2 // ror 24
    str r0, [r2, #0x14] // AA XX CC XX
    strb r4, [r2, #0x17] // AA XX CC DD
    lsrs r0, r4, #16
    strb r0, [r2, #0x15]

    // card_romStartXfer
    movs r0, #0x80
    strb r0, [r2, #0x9]
    str r1, [r2, #0xC] // REG_MCCNT1 = MCCNT1_ENABLE | settings;

    ldr r3, dspico_readsdsectors_readDirectAddress
    bl blx_r3

    pop {r4-r7,pc} // popping pc is safe for armv4t when not switching mode

blx_r3:
    bx r3

.balign 4

read_request_settings:
    .word 0xA0406000

reg_base:
    .word 0x04000198

.global dspico_readsdsectors_readDirectAddress
dspico_readsdsectors_readDirectAddress:
    .word 0

.pool

.section "dspico_readsdsectors_readdirect", "ax"
.thumb
.global dspico_readSdSectorsDirect
.type dspico_readSdSectorsDirect, %function
dspico_readSdSectorsDirect:
    push {r4,r6,r7,lr}
    b poll_read_done
1:
    movs r0, #0xE5
    str r0, [r2, #0x10] // E5 00 00 00
    movs r0, #0
    str r0, [r2, #0x14] // 00 00 00 00

// Kizuna: every answer is asked for after a gap of 0x20 clocks (latency1, 4.8 us at 6.7 MHz; about 3 % of a sector's
// time). The capture firmware answers from an interrupt that USB work can hold up by more than the 0.6 us it has
// without a gap; an answer that would come too late is not sent at all, and the DS reads FF.
    ldr r0,= 0xA1444020

    // card_romStartXfer
3:
    ldrb r4, [r2, #0xF]
    lsrs r4, r4, #8
    bcs 3b

    str r0, [r2, #0xC] // REG_MCCNT1 = MCCNT1_ENABLE | settings;

    movs r0, #128
    ldr r4,= 0x04100000
2:
    ldrb r3, [r2, #0xE]
    lsrs r3, r3, #8
    bcc 2b

    ldr r3, [r4, #0x10]
    stmia r5!, {r3}
    subs r0, #1
    bne 2b

    subs r6, #1 // count -= len

    // card_romWaitBusy
poll_read_done:
3:
    ldrb r1, [r2, #0xF]
    lsrs r1, r1, #8
    bcs 3b

    // card_romSetCmd(0xE400000000000000ull);
    movs r1, #0xE4
    str r1, [r2, #0x10] // E4 00 00 00
    movs r1, #0
    str r1, [r2, #0x14] // 00 00 00 00

    // card_romStartXfer
    ldr r1,= 0xA7446020 // with the gap, see above
    str r1, [r2, #0xC] // REG_MCCNT1 = MCCNT1_ENABLE | settings;

4:
    ldrb r1, [r2, #0xE]
    lsrs r1, r1, #8
    bcc 4b

    movs r1, #0x41
    lsls r1, r1, #20 // 0x04100000
    ldr r1, [r1, #0x10]
    // Kizuna (#74): ready only on exactly 1. An E4 the card did not answer in time reads FFFFFFFF, which is not ready.
    cmp r1, #1
    bne poll_read_done

    cmp r6, #0
    bne 1b

    pop {r4,r6,r7,pc}

.balign 4

.pool

// Kizuna: the capture firmware (s11 and later) does not send an answer that would come too late. The DS then reads FF
// for the whole sector, the firmware moves on to the next one, and nothing tells the reader. So every sector read is
// looked at, and one that is all FF is read again, twice at most: a sector that really is all FF costs two more reads
// and is then taken.
// This section is put in the patch heap last, in what is left (see DSPicoLoaderPlatform.h): the sections above keep
// their sizes and places, and where nothing is left the reads stay unchecked.
.section "dspico_readsdsectors_kz", "ax"
.thumb

// Called by dspico_readSdSectors in place of dspico_readSdSectorsDirect:
// r4 = sector, r5 = dst, r6 = sector count, r2 = card registers; r7 is free; leaves r0-r3 as the plain read does.
.global dspico_readSdSectorsDirectChecked
.type dspico_readSdSectorsDirectChecked, %function
dspico_readSdSectorsDirectChecked:
    ldr r3, dspico_readsdsectors_kz_directAddress
    adr r0, dspico_readsdsectors_kz_busy
    ldr r0, [r0]
    cmp r0, #0
    bne 9f // this is our own second read: no look at it here
    push {r4,r5,r6,lr}
    bl 9f
    pop {r4,r5,r6}
    bl dspico_readsdsectors_kz_look
    pop {pc}

// r0 = sector, r1 = where it is in memory. Reads it again if it is all FF. Keeps r4-r7.
.global dspico_checkSdSector
.type dspico_checkSdSector, %function
dspico_checkSdSector:
    push {r4-r7,lr}
    movs r4, r0
    movs r5, r1
    movs r6, #1
    bl dspico_readsdsectors_kz_look
    pop {r4-r7,pc}

// r4 = first sector, r5 = where it is, r6 = count. Keeps r0-r3; changes r4-r7.
dspico_readsdsectors_kz_look:
    push {r0-r3,lr}
    cmp r6, #0
    beq 5f
1:
    movs r7, #2 // times a sector is read again
2:
    movs r2, #127
    lsls r2, r2, #2
3:
    ldr r0, [r5, r2]
    adds r0, #1
    bne 4f // a word that is not FFFFFFFF: the sector came
    subs r2, #4
    bpl 3b

    cmp r7, #0
    beq 4f
    subs r7, #1
    adr r3, dspico_readsdsectors_kz_busy
    str r3, [r3]
    movs r0, r4
    movs r1, r5
    movs r2, #1
    ldr r3, dspico_readsdsectors_kz_readAddress
    bl 9f // dspico_readSdSectors(sector, dst, 1)
    adr r3, dspico_readsdsectors_kz_busy
    movs r0, #0
    str r0, [r3]
    b 2b
4:
    adds r4, #1
    movs r0, #1
    lsls r0, r0, #9
    adds r5, r5, r0
    subs r6, #1
    bne 1b
5:
    pop {r0-r3,pc}

9:
    bx r3

.balign 4

.global dspico_readsdsectors_kz_directAddress
dspico_readsdsectors_kz_directAddress:
    .word 0

.global dspico_readsdsectors_kz_readAddress
dspico_readsdsectors_kz_readAddress:
    .word 0

dspico_readsdsectors_kz_busy:
    .word 0

.end
