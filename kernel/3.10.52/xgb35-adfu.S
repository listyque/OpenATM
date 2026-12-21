/* RESTART2("adfu") on CPU0 after soft_restart has disabled the MMU and caches. */
.syntax unified
.arm
.text
.align 2
.global xgb35_adfu_entry
.type xgb35_adfu_entry,%function
xgb35_adfu_entry:
    cpsid if
    @ Match the board's factory watchdog handoff. The early loader consumes
    @ this pair before checking the keys or selecting a boot target.
    ldr r0, =0xb01500b8
    mov r1, #0x19
    str r1, [r0]
    ldr r0, =0xb0200000
    mov r1, #0
    str r1, [r0, #4]
    ldr r1, [r0]
    bic r1, r1, #(1 << 18)       @ undo our four-core secondary vector remap
    str r1, [r0]
    dsb sy
    isb
    ldr r0, =0xb406f7f0
    ldr r1, =0x41444655
    ldr r2, =0xa55a1234
    str r2, [r0, #4]
    str r1, [r0]
    dsb sy

    @ __owl_wdt_start and __owl_wdt_keepalive in the factory kernel.
    ldr r0, =0xb01c0100
    ldr r1, [r0]
    orr r1, r1, #(1 << 26)
    str r1, [r0]
    ldr r0, =0xb0150000
    ldr r1, [r0]
    and r1, r1, #0x7f
    ldr r2, =12000000
    mul r1, r2, r1
    lsr r1, r1, #9
    lsl r1, r1, #1               @ two seconds
    ldr r0, =0xb0020620
    str r1, [r0]
    movw r1, #0xff09             @ reset mode, prescaler 255, enable
    str r1, [r0, #8]
    dsb sy
1:  b 1b                         @ keep the watchdog clock running until reset
    .ltorg
.size xgb35_adfu_entry, .-xgb35_adfu_entry
