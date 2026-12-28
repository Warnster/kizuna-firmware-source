.cpu arm7tdmi
.section "patch_carditaskthread", "ax"
.syntax unified
.thumb

.global __patch_carditaskthread_entry_sdk4
.type __patch_carditaskthread_entry_sdk4, %function
__patch_carditaskthread_entry_sdk4:
    push {r4,lr}
    beq end_success
    b __patch_carditaskthread_mov_cardicommon_to_r4

.global __patch_carditaskthread_entry
.type __patch_carditaskthread_entry, %function
__patch_carditaskthread_entry:
    push {r4,lr}
.global __patch_carditaskthread_mov_cardicommon_to_r4
__patch_carditaskthread_mov_cardicommon_to_r4:
    mov r4, r9
.global __patch_carditaskthread_mov_command_to_r0
__patch_carditaskthread_mov_command_to_r0:
    ldr r0, [r4, #4] // r0 = command
#ifdef KZ_REDRAW
    bl kz_lock_card
#endif

    ldr r1,= 0x04000204
    ldrh r1, [r1]
.global __patch_carditaskthread_lsls_exmemstat_bit_to_r1
__patch_carditaskthread_lsls_exmemstat_bit_to_r1:
    lsls r1, r1, #20
    mvns r1, r1
    lsrs r1, r1, #31 // r1 = 0 when slot mapped to arm7, 1 when slot not mapped to arm7

    cmp r0, #2
        beq end_success // identify
    cmp r0, #6
        beq read_backup
    cmp r0, #7
        beq write_backup
    cmp r0, #8
        beq write_backup
    cmp r0, #9
        beq verify_backup

    // erase
    cmp r0, #10
        beq end_success
    cmp r0, #11
        beq end_success
    cmp r0, #12
        beq end_success
    cmp r0, #15
        beq end_success

end_fail:
    ldr r0, __patch_carditaskthread_failoffset
    b end

end_success:
    ldr r0, __patch_carditaskthread_successoffset
end:
#ifdef KZ_REDRAW
    adr r3, kz_locked
    ldr r2, [r3]
    cmp r2, #0
    beq 1f
    movs r2, #0
    str r2, [r3]
    ldr r3,= 0x027FFFE0
    strh r2, [r3, #4]
    str r2, [r3]
1:
#endif
    pop {r4}
    pop {r3}
    adds r3, r0
    bx r3

read_backup:
    bl read_write_verify_backup_common

    ldr r0, __patch_carditaskthread_readsave_asm_address
    bl blx_r0

    b end_success

write_backup:
    bl read_write_verify_backup_common

    ldr r0, __patch_carditaskthread_writesave_asm_address
    bl blx_r0

    b end_success

verify_backup:
    bl read_write_verify_backup_common

    push {r0}
    ldr r0, __patch_carditaskthread_verifysave_asm_address
    bl blx_r0
    pop {r1}
    str r0, [r1] // result
    b end_success

read_write_verify_backup_common:
    ldr r0, [r4]
    str r1, [r0] // result
    cmp r1, #0
        bne end_success
    ldr r1, [r0, #0xC] // src
    ldr r2, [r0, #0x10] // dst
    ldr r3, [r0, #0x14] // len
    cmp r3, #0
        beq end_success
    bx lr

blx_r0:
    bx r0

#ifdef KZ_REDRAW
// Kizuna redraw sender: it uses the card slot from the arm9 whenever the sdk's card lock (0x027FFFE0) is free, but the sdk
// does not take that lock for the save, and some games ask for save writes without marking the card library as in use.
// So take the lock here for the length of the request. Keeps r0. The sender (id 0x7F) sees another id in the lock and
// lets go after its current block, 0.15 ms at most. When the game itself holds the lock nothing changes.
kz_lock_card:
    ldr r1, __patch_carditaskthread_kz_lock_on
    cmp r1, #0
    beq 2f
    ldr r1,= 0x027FFFE0
    ldr r2, [r1]
    cmp r2, #0
    beq 1f
    cmp r2, #0x7F
    bne 2f
1:
    adr r3, kz_locked
    movs r2, #1
    str r2, [r3]
    movs r2, #0x7E
    bx pc
    nop
.arm
3:
    swp r3, r2, [r1]
    cmp r3, #0
    bne 3b
    strh r2, [r1, #4]
    bx lr
.thumb
2:
    bx lr

.balign 4
kz_locked:
    .word 0

.global __patch_carditaskthread_kz_lock_on
__patch_carditaskthread_kz_lock_on:
    .word 0
#endif

.balign 4

.global __patch_carditaskthread_failoffset
__patch_carditaskthread_failoffset:
    .word 0

.global __patch_carditaskthread_successoffset
__patch_carditaskthread_successoffset:
    .word 4

.global __patch_carditaskthread_readsave_asm_address
__patch_carditaskthread_readsave_asm_address:
    .word 0

.global __patch_carditaskthread_writesave_asm_address
__patch_carditaskthread_writesave_asm_address:
    .word 0

.global __patch_carditaskthread_verifysave_asm_address
__patch_carditaskthread_verifysave_asm_address:
    .word 0

.pool

.end