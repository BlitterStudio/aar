/*
 * Context switch of libaar's cooperative threads (libaar/src/threads.c),
 * profile A64. Linked into every libc-flavour app; the freestanding flavour
 * has no threads.
 *
 * A switched-out thread keeps its state on its own stack, 176 bytes from the
 * saved sp up:
 *
 *   0    x19-x28
 *   80   x29, x30
 *   96   d8-d15
 *   160  FPCR, FPSR
 *
 * These are the registers AAPCS64 asks a callee to preserve, plus FPCR and
 * FPSR: the rounding mode, flush-to-zero and the cumulative exception flags
 * belong to the thread, as C11 makes the floating-point environment per
 * thread. A new thread starts with the FPCR and FPSR of the thread that
 * created it. x18 is not touched.
 *
 * SPDX-License-Identifier: MIT
 */
	.arch armv8-a

/* void aar_thread_switch(void **save_sp, void *next_sp)
 * Saves the running thread's state on its stack, stores sp in *save_sp, and
 * resumes the thread whose saved sp is next_sp. Returns when another switch
 * resumes the saved thread. */
	.section .text.aar_thread_switch, "ax", %progbits
	.global aar_thread_switch
	.hidden aar_thread_switch
	.type aar_thread_switch, %function
	.balign 4
aar_thread_switch:
	sub	sp, sp, #176
	stp	x19, x20, [sp, #0]
	stp	x21, x22, [sp, #16]
	stp	x23, x24, [sp, #32]
	stp	x25, x26, [sp, #48]
	stp	x27, x28, [sp, #64]
	stp	x29, x30, [sp, #80]
	stp	d8, d9, [sp, #96]
	stp	d10, d11, [sp, #112]
	stp	d12, d13, [sp, #128]
	stp	d14, d15, [sp, #144]
	mrs	x2, fpcr
	mrs	x3, fpsr
	stp	x2, x3, [sp, #160]
	mov	x2, sp
	str	x2, [x0]
	mov	sp, x1
	ldp	x2, x3, [sp, #160]
	msr	fpcr, x2
	msr	fpsr, x3
	ldp	x19, x20, [sp, #0]
	ldp	x21, x22, [sp, #16]
	ldp	x23, x24, [sp, #32]
	ldp	x25, x26, [sp, #48]
	ldp	x27, x28, [sp, #64]
	ldp	x29, x30, [sp, #80]
	ldp	d8, d9, [sp, #96]
	ldp	d10, d11, [sp, #112]
	ldp	d12, d13, [sp, #128]
	ldp	d14, d15, [sp, #144]
	add	sp, sp, #176
	ret
	.size aar_thread_switch, . - aar_thread_switch

/* void *aar_thread_frame(void *top, void (*entry)(void))
 * Builds the frame of a new thread below top (16-byte aligned) and returns
 * the sp to pass to aar_thread_switch, which then returns into entry with sp
 * at top. The callee-saved registers and the frame pointer start at zero. */
	.section .text.aar_thread_frame, "ax", %progbits
	.global aar_thread_frame
	.hidden aar_thread_frame
	.type aar_thread_frame, %function
	.balign 4
aar_thread_frame:
	sub	x0, x0, #176
	mov	x2, x0
	.rept 10
	stp	xzr, xzr, [x2], #16
	.endr
	mrs	x2, fpcr
	mrs	x3, fpsr
	stp	x2, x3, [x0, #160]
	str	x1, [x0, #88]
	ret
	.size aar_thread_frame, . - aar_thread_frame
