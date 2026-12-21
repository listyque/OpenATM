/* Keep the proven OSC24M timer clock and reset lines enabled across handoff.
 * The full ATS3605 CMU driver will own these when it is ported. */
.syntax unified
.arm
.text
	movw r0, #0x00a4
	movt r0, #0xb015
	ldr r1, [r0]
	orr r1, r1, #(1 << 27)
	str r1, [r0]
	ldr r1, [r0, #8]
	orr r1, r1, #(1 << 27)
	str r1, [r0, #8]

	/* Keep the failure receipt readable through BootROM after expiry. */
	movw r0, #0xd8c0
	movt r0, #0xb406
	movw r1, #0x6501
	movt r1, #0x0618
	str r1, [r0]
	mov r1, #0
	str r1, [r0, #4]
	str r1, [r0, #8]
	movw r0, #0xf7f0
	movt r0, #0xb406
	movw r1, #0x4655
	movt r1, #0x4144
	str r1, [r0]
	movw r1, #0x1234
	movt r1, #0xa55a
	str r1, [r0, #4]

	movw r0, #0x0100
	movt r0, #0xb01c
	ldr r1, [r0]
	orr r1, r1, #(1 << 26)
	str r1, [r0]
	movw r0, #0
	movt r0, #0xb015
	ldr r1, [r0]
	and r1, r1, #0x7f
	movw r2, #0x1b00
	movt r2, #0x00b7
	mul r1, r1, r2
	lsr r1, r1, #9
	mov r2, #65
	mul r1, r1, r2
	movw r0, #0x0620
	movt r0, #0xb002
	str r1, [r0]
	movw r1, #0xff09
	str r1, [r0, #8]
	dsb sy
