/* Position-independent cold entry with the MMU off. No stack, IRQ or DMA. */
	.syntax unified
	.arm
	.text
	.align 2
	.global xgb_probe_entry, xgb_probe_result, xgb_probe_end
xgb_probe_entry:
	cpsid if
	mrc p15, 0, r0, c0, c0, 5
	adr r1, xgb_probe_result
	str r0, [r1]
	dsb sy
1:	wfi
	b 1b
xgb_probe_result:
	.word 0xffffffff
xgb_probe_end:
