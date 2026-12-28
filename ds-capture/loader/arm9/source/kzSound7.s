#ifdef KZ_REDRAW
// Kizuna game sound (ADR 0003, issue #64): the ARM7 half. Written from GBATEK; no SDK code.
//
// The loader copies this to NWRAM slot C5 and gives the slot to the ARM7, which sees it at KZ_SND7_ARM7 (0x03128000).
// Each store of the game's ARM7 code that writes the sound chip is replaced by a branch to a trampoline (kzSound.cpp),
// which does the store, then calls kzSnd7Log with r0 = address, r1 = value, r2 = size (0: 1 byte, 1: 2, 2: 4).
// The call may change r0-r3 and r12 only; the trampoline saves them.
//
// The log is two 32 KB slots, C6 and C7, at 0x03130000 and 0x03138000. The ARM9 owns one and the ARM7 the other, and
// once a frame the ARM9 swaps them (dsi/redraw/kzsnd.c). The ARM7 cannot read the slot registers in DS mode, so it
// tells which slot is its own by the magic word the ARM9 writes at the start of a slot before it hands it over: a slot
// the ARM7 does not own is not there for it (reads 0, writes are lost). A record is written before the count that
// makes it visible; if the slot went away meanwhile, the record is written again in the other one. The ARM9 may then
// see it twice, which is harmless: the sound chip ends up the same.
//
// Slot header (words): 0 magic, 1 records, 2 last line, 3 frames since handover, 4 frame (ARM9), 5 line (ARM9),
// 6 handover number (ARM9), 7 records lost because the slot was full. Records from +32, two words each:
// (lines since the start of the handover frame) << 12 | size << 10 | (address - 0x04000400), value.

#define LOG_MAGIC   0x37535A4B      // "KZS7"
#define LOG0        0x03130000
#define LOG_RECORDS 4092            // (0x8000 - 32) / 8
#define VCOUNT      0x04000006

    .section ".rodata.kzSound7", "a"
    .arch armv4t
    .arm
    .balign 4
    .global kzSound7
    .global kzSound7End
kzSound7:
kzSnd7Log:
    sub r3, r0, #0x04000000
    sub r3, r3, #0x400
    cmp r3, #0x120                  // 0x04000400-0x0400051F only (anything below wraps to a large number)
    bxhs lr
    stmfd sp!, {r4-r6, lr}
    orr r3, r3, r2, lsl #10
    mrs r12, cpsr
    orr r2, r12, #0x80
    msr cpsr_c, r2                  // interrupts off: an interrupt may write the sound chip too
    ldr r4, =LOG_MAGIC
    ldr r0, =LOG0
    mov r6, #2                      // at most one second try
1:  ldr r2, [r0]
    cmp r2, r4
    beq 2f
    eor r0, r0, #0x8000             // the other slot
    ldr r2, [r0]
    cmp r2, r4
    bne 9f                          // neither is ours: no sender (or not yet)
2:  ldr r5, =VCOUNT
    ldrh r2, [r5]
    ldr r5, [r0, #8]
    cmp r2, r5
    ldrlo r5, [r0, #12]             // the line went back: a new frame began
    addlo r5, r5, #1
    strlo r5, [r0, #12]
    str r2, [r0, #8]
    ldr r5, [r0, #12]
    add r2, r2, r5, lsl #8          // line + frames * 263
    rsb r5, r5, r5, lsl #3
    add r2, r2, r5
    orr r2, r3, r2, lsl #12
    ldr r5, [r0, #4]
    ldr lr, =LOG_RECORDS
    cmp r5, lr
    ldrhs r5, [r0, #28]
    addhs r5, r5, #1
    strhs r5, [r0, #28]
    bhs 9f
    add lr, r0, #32
    add lr, lr, r5, lsl #3
    str r2, [lr]                    // the key, then the value (stmia would store r1 first)
    str r1, [lr, #4]
    add r5, r5, #1
    str r5, [r0, #4]
    ldr r2, [r0]                    // still ours?
    cmp r2, r4
    beq 9f
    subs r6, r6, #1
    eorne r0, r0, #0x8000
    bne 1b
9:  msr cpsr_c, r12
    ldmfd sp!, {r4-r6, lr}
    bx lr
    .pool
    .balign 4
kzSound7End:
#endif
