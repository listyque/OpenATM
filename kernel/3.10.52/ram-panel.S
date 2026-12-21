/* Return to the live ADFU RAM service after initializing the LCD. */
.syntax unified
.arch armv7-a
.arm
.text
	push	{r4, lr}
	mov	r4, sp
	ldr	sp, =0x01f30000
	ldr	r0, =0xb0150004
	ldr	r1, [r0]
	tst	r1, #0x1000
	bne	2f
	/* Same DEVPLL sequence as the normal XGB35 block0 loader. */
	ldr	r1, =0x114
	str	r1, [r0]
	dsb	sy
	mov	r2, #0x40000
1:	subs	r2, r2, #1
	bne	1b
	orr	r1, r1, #0x1000
	str	r1, [r0]
2:	ldr	r0, =0x01f30000
	add	r1, r0, #2048
3:	mcr	p15, 0, r0, c7, c10, 1
	add	r0, r0, #32
	cmp	r0, r1
	blo	3b
	dsb	sy
	mov	r0, #0
	mcr	p15, 0, r0, c7, c5, 0
	mcr	p15, 0, r0, c7, c5, 6
	dsb	sy
	isb
	ldr	ip, =0x01f30004
	blx	ip
	/* Match the clocks measured on this board with a working LCD. */
	ldr	r0, =0xb0150000
	ldr	r1, =0x1111
	str	r1, [r0, #0x30]
	ldr	r1, =0x108
	str	r1, [r0, #0x10]
	dsb	sy
	/* Four vertical bars in landscape. Each 320-pixel scanline is one colour. */
	ldr	r0, =0x01f40000
	adr	ip, bars
	mov	r3, #4
5:	ldr	r1, [ip], #4
	ldr	r2, =19200	/* 120 scanlines of 160 pairs of RGB565 pixels */
6:	str	r1, [r0], #4
	subs	r2, r2, #1
	bne	6b
	subs	r3, r3, #1
	bne	5b
	ldr	r0, =0x01f40000
	ldr	r1, =0x01f8b000
4:	mcr	p15, 0, r0, c7, c10, 1
	add	r0, r0, #32
	cmp	r0, r1
	blo	4b
	dsb	sy
	mov	sp, r4
	mov	r0, #0
	pop	{r4, pc}
bars:	.word	0xf800f800, 0x07e007e0, 0x001f001f, 0xffffffff
	.ltorg
	/* Second host-controlled observation: latch path 1 as xgbdisplay does. */
	.org	0x180
	ldr	r0, =0xb02f0144
	mov	r1, #1
	str	r1, [r0]
	dsb	sy
	mov	r0, #0
	bx	lr
