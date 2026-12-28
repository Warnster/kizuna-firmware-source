.section ".itcm", "ax"
.arm

// r0: the game's entry point + 8. The two instructions skipped are the SDK's "mov r12, #0x04000000; str r12, [r12, #0x208]"
// (interrupts off). kzRedrawInstall has checked that they are.
.global kzJumpToArm9EntryPoint
.type kzJumpToArm9EntryPoint, %function
kzJumpToArm9EntryPoint:
    push {r0}
    mov r12, #0x04000000
    str r12, [r12, #0x208]
    mov r0, #0
    mov r1, #0
    mov r2, #0
    mov r3, #0
    mov r4, #0
    mov r5, #0
    mov r6, #0
    mov r7, #0
    mov r8, #0
    mov r9, #0
    mov r10, #0
    mov r11, #0
    mov lr, #0
    pop {pc}
