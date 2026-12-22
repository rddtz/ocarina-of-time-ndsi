@ Single-precision add, subtract, multiply and divide for the ARM946E-S, from ITCM, in place of libgcc's (its ARMv4T
@ build has no CLZ and divides bit by bit). Written to give the same bits as libgcc; NaNs, infinities and denormal
@ operands go to libgcc's own code, kept in main RAM as __gcc_f* (Makefile).
@ No difference in 32 million checks against libgcc under an ARM emulator (random, near-cancelling, tie, overflow and
@ denormal cases) and 4 million in melonDS (DSI_FP_SELFTEST). Cycles, mean of random operands: add 49 -> 38, multiply 30 -> 28, divide 125 -> 55.
	.syntax unified
	.arch armv5te
	.arm
	.text
	.align 2
	.macro FN name
	.global \name
	.type \name, %function
	.endm
	FN __aeabi_frsub
	FN __aeabi_fsub
	FN __subsf3
	FN __aeabi_fadd
	FN __addsf3
	FN __aeabi_fmul
	FN __mulsf3
	FN __aeabi_fdiv
	FN __divsf3

__aeabi_frsub:
	eor r0, r0, #0x80000000
	b __aeabi_fadd
__subsf3:
__aeabi_fsub:
	eor r1, r1, #0x80000000
__addsf3:
__aeabi_fadd:
	mov ip, #0xff
	ands r2, ip, r0, lsr #23
	andsne r3, ip, r1, lsr #23
	teqne r2, ip
	teqne r3, ip
	beq fadd_special
	subs ip, r2, r3           @ exponent difference
	eorlo r0, r0, r1          @ the larger exponent first
	eorlo r1, r0, r1
	eorlo r0, r0, r1
	rsblo ip, ip, #0
	cmp ip, #25
	bxhi lr                   @ the smaller one does not change the larger one
	rsb r3, ip, #32
	teq r0, r1
	bic r1, r1, #0xff000000
	orr r1, r1, #0x800000     @ 24-bit mantissa
	mov r3, r1, lsl r3        @ the bits shifted out, 1/2 unit at bit 31
	bmi 2f
	@ same signs: the aligned mantissa added to the packed value
	add r1, r0, r1, lsr ip
	eor r0, r0, r1
	tst r0, #0x1800000        @ the implicit bit was added too: one or two units of the exponent
	bne 1f
	cmp r3, #0x80000000       @ round to nearest, ties to even
	adc r0, r1, #0
	biceq r0, r0, #1
	bx lr
1:	@ sum >= 2: one bit down
	eor r0, r0, r1
	mov ip, r0, lsr #23
	sub r1, r1, ip, lsl #23
	add r1, r1, #0x800000
	movs r1, r1, lsr #1
	mov r3, r3, rrx
	and r2, ip, #0xff
	cmp r2, #0xfe
	beq 9f
	add r0, r1, ip, lsl #23
	cmp r3, #0x80000000
	adc r0, r0, #0
	biceq r0, r0, #1
	bx lr
9:	mov r0, ip, lsl #23       @ overflow: infinity
	add r0, r0, #0x800000
	bx lr
2:	@ opposite signs
	cmp ip, #0
	beq 4f
3:	rsbs r3, r3, #0
	sbc r1, r0, r1, lsr ip
	eor r0, r0, r1
	tst r0, #0x800000
	bne 5f
	cmp r3, #0x80000000
	adc r0, r1, #0
	biceq r0, r0, #1
	bx lr
4:	@ equal exponents: exact; the larger magnitude first
	bic r2, r0, #0xff000000
	orr r2, r2, #0x800000
	cmp r2, r1
	beq 6f
	bhi 3b
	sub r1, r1, r2            @ |b| - |a|, sign of b
	eor r0, r0, #0x80000000
	mov r0, r0, lsr #23
	sub r0, r0, #1
	mov r1, r1, lsl #9        @ as below: fraction window at the top
	mov r3, #0
	mov r2, r0
	b 7f
5:	@ borrow from the exponent: normalize (S|E-1 in the exponent field, the fraction not normalized)
	mov r2, r1, lsr #23
	mov r1, r1, lsl #9
	orr r1, r1, r3, lsr #23
	mov r3, r3, lsl #9
7:	clz ip, r1
	mov r1, r1, lsl ip
	and r0, r2, #0xff
	subs r0, r0, ip           @ exponent of the result
	ble 8f
	sub r2, r2, ip
	sub r2, r2, #1
	mov r0, r1, lsr #8
	add r0, r0, r2, lsl #23
	mov r1, r1, lsl #24
	orr r1, r1, r3, lsr #8
	cmp r1, #0x80000000
	adc r0, r0, #0
	biceq r0, r0, #1
	bx lr
6:	mov r0, #0
	bx lr
8:	@ denormal result: always exact
	rsb r0, r0, #9
	mov r1, r1, lsr r0
	mov r2, r2, lsr #8
	orr r0, r1, r2, lsl #31
	bx lr
fadd_special:
	movs r2, r0, lsl #1
	beq 1f
	movs r3, r1, lsl #1
	bne 2f
	cmp r2, #0xff000000       @ a + 0 = a
	bxlo lr
2:	ldr pc, =__gcc_fadd
1:	movs r3, r1, lsl #1
	andeq r0, r0, r1          @ -0 only for -0 + -0
	bxeq lr
	cmp r3, #0xff000000
	movlo r0, r1              @ 0 + b = b
	bxlo lr
	b 2b

	.balign 4
__mulsf3:
__aeabi_fmul:
	mov ip, #0xff
	ands r2, ip, r0, lsr #23
	andsne r3, ip, r1, lsr #23
	teqne r2, ip
	teqne r3, ip
	beq fmul_special
	add r2, r2, r3
	eor ip, r0, r1
	mov r0, r0, lsl #8
	orr r0, r0, #0x80000000
	bic r1, r1, #0xff000000
	orr r1, r1, #0x800000
	umull r3, r1, r0, r1      @ mantissa in r1 (bit 23 or 22), the bits below it in r3
	and r0, ip, #0x80000000
	cmp r1, #0x800000
	movlo r1, r1, lsl #1
	orrlo r1, r1, r3, lsr #31
	movlo r3, r3, lsl #1
	sbc r2, r2, #127
	cmp r2, #253
	bhi 1f
	orr r0, r0, r1
	cmp r3, #0x80000000
	adc r0, r0, r2, lsl #23
	biceq r0, r0, #1
	bx lr
1:	bgt 2f
	cmn r2, #25               @ below the smallest normal
	bxle lr                   @ the signed zero
	rsb r2, r2, #1
	cmp r3, #0
	mov r1, r1, lsl #1        @ the mantissa and a sticky bit, 1 - r2 bits to drop
	orrne r1, r1, #1
	orr r0, r0, r1, lsr r2
	rsb r2, r2, #32
	mov r1, r1, lsl r2
	cmp r1, #0x80000000
	adc r0, r0, #0
	biceq r0, r0, #1
	bx lr
2:	orr r0, r0, #0x7f000000   @ overflow: infinity
	orr r0, r0, #0x800000
	bx lr
fmul_special:
	bics r2, r0, #0x80000000
	bicsne r3, r1, #0x80000000
	bne 1f
	and r2, ip, r0, lsr #23
	and r3, ip, r1, lsr #23
	teq r2, ip
	teqne r3, ip
	eorne r0, r0, r1          @ a zero times a finite value
	andne r0, r0, #0x80000000
	bxne lr
1:	ldr pc, =__gcc_fmul

	.balign 4
__divsf3:
__aeabi_fdiv:
	mov ip, #0xff
	ands r2, ip, r0, lsr #23
	andsne r3, ip, r1, lsr #23
	teqne r2, ip
	teqne r3, ip
	beq fdiv_special
	sub r2, r2, r3
	add r3, r2, #125          @ results that may leave the normal range: libgcc
	cmp r3, #250
	bhi fdiv_slow
	eor ip, r0, r1
	mov ip, ip, lsr #31
	add r2, r2, ip, lsl #8    @ sign above the exponent
	push {r4, r5}
	mov r1, r1, lsl #8
	orr r1, r1, #0x80000000   @ B * 2^8
	adr r3, div_tab - 128
	ldrb r3, [r3, r1, lsr #24]
	bic r0, r0, #0xff000000
	orr r0, r0, #0x800000     @ A
	add r3, r3, #256          @ 2^9 / b, 8 bits right
	mov ip, r1, lsr #9
	mla r4, ip, r3, r3        @ (+ r3: rounded up)
	mov r3, r3, lsl #22
	rsb r4, r4, #0
	umull ip, r5, r3, r4      @ r5 = 2^30 / b, 16 bits right, not above
	mov r1, r1, lsr #8        @ B
	cmp r0, r1
	movlo r0, r0, lsl #1      @ A / B in [1, 2)
	adc r2, r2, #125
	mov r3, r0, lsl #3
	umull ip, r4, r3, r5      @ A * 2^24 / B, from below
	mov r4, r4, lsr #9
	mul r3, r4, r1
	rsb r0, r3, r0, lsl #15   @ remainder / 2^9
	umull ip, r3, r5, r0
	mov r3, r3, lsr #12
	mul ip, r3, r1
	add r4, r3, r4, lsl #9
	rsb r0, ip, r0, lsl #9
	cmp r0, r1
	adc r0, r4, #1
	mov r0, r0, lsr #1        @ (a quotient is never halfway)
	add r0, r0, r2, lsl #23
	pop {r4, r5}
	bx lr
fdiv_special:
	bics r2, r0, #0x80000000  @ 0 / finite nonzero
	bne fdiv_slow
	bics r2, r1, #0x80000000
	beq fdiv_slow
	cmp r2, #0x7f000000
	eorlo r0, r0, r1
	andlo r0, r0, #0x80000000
	bxlo lr
fdiv_slow:
	ldr pc, =__gcc_fdiv
	.ltorg
div_tab:
	.byte 254,250,246,242,239,235,231,228,224,221,217,214,210,207,204,201
	.byte 198,194,191,188,185,182,179,177,174,171,168,165,163,160,157,155
	.byte 152,150,147,145,142,140,138,135,133,131,128,126,124,122,120,117
	.byte 115,113,111,109,107,105,103,101,99,97,95,94,92,90,88,86
	.byte 84,83,81,79,78,76,74,73,71,69,68,66,64,63,61,60
	.byte 58,57,55,54,52,51,50,48,47,45,44,43,41,40,39,37
	.byte 36,35,33,32,31,30,28,27,26,25,23,22,21,20,19,18
	.byte 16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1
