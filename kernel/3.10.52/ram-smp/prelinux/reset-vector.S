/* ATS3605 secondary reset entry. Runs from high SRAM with no stack or MMU.
 * The primary publishes a physical entry point and 0x55aa, then issues SEV. */
.syntax unified
.arm
.text
.ifndef CPU1_MAILBOX
.equ CPU1_MAILBOX, 0xb0158050
.endif
    .globl xgb35_reset_vector
xgb35_reset_vector:
vector_start:
    b secondary_reset
    .rept 7
    b parked
    .endr
parked:
    wfe
    b parked
secondary_reset:
    /* Match the four MPIDR samples used on entry by the board's reset code. */
    .rept 4
    mrc p15, 0, r0, c0, c0, 5
    .endr
    ands r0, r0, #3
    beq parked
    mrc p15, 4, r1, c15, c0, 0   /* SCU base (CBAR) */
    add r1, r1, #8               /* SCU CPU power status, one byte per core */
    mov r2, #0
    strb r2, [r1, r0]
    sub r0, r0, #1
    ldr r1, =CPU1_MAILBOX
    add r1, r1, r0, lsl #3
    str r2, [r1]
    movw r3, #0x2222
    str r3, [r1, #4]
    dsb sy
    movw r3, #0x55aa
wait_entry:
    wfe
    ldr r0, [r1, #4]
    cmp r0, r3
    bne wait_entry
    dmb sy
    ldr r0, [r1]
    cmp r0, #0
    beq wait_entry
    bx r0
    .ltorg
    .space 512 - (. - vector_start)
