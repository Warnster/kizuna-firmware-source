.section ".itcm", "ax"
.arm

// u32 kzRedrawHash(const u32* words, u32 bytes): the hash of common/kzRedrawFile.h (dsi/redraw/ndsrom.py kzhash), FNV-1a
// over the words, then the length. Eight words a turn with one block load: Arm9Patcher hashes the whole unpacked program
// (about 1 MB) at every start, and single loads from main memory delayed the game by 7 frames in the emulator.
.global kzRedrawHash
.type kzRedrawHash, %function
kzRedrawHash:
    push {r4-r11, lr}
    ldr r12, =0x811C9DC5
    ldr lr, =0x01000193
    bic r2, r1, #3
    add r2, r0, r2              // end of the words
1:  add r3, r0, #32
    cmp r3, r2
    bhi 2f
    ldmia r0!, {r3-r10}
    eor r12, r12, r3
    mul r12, lr, r12
    eor r12, r12, r4
    mul r12, lr, r12
    eor r12, r12, r5
    mul r12, lr, r12
    eor r12, r12, r6
    mul r12, lr, r12
    eor r12, r12, r7
    mul r12, lr, r12
    eor r12, r12, r8
    mul r12, lr, r12
    eor r12, r12, r9
    mul r12, lr, r12
    eor r12, r12, r10
    mul r12, lr, r12
    b 1b
2:  cmp r0, r2
    ldrlo r3, [r0], #4
    eorlo r12, r12, r3
    mullo r12, lr, r12
    blo 2b
    eor r12, r12, r1
    mul r0, lr, r12
    pop {r4-r11, pc}
.pool
