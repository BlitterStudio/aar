/*
 * Context switch of libaar's cooperative threads (libaar/src/threads.c),
 * profile A32, and the thread pointer that thread-local accesses read.
 * Linked into every libc-flavour app; the freestanding flavour has no threads.
 *
 * A switched-out thread keeps its state on its own stack, 112 bytes from the
 * saved sp up:
 *
 *   0    d8-d15
 *   64   FPSCR
 *   68   padding
 *   72   r4-r12, lr    (r12 is padding that keeps the frame a multiple of 16)
 *
 * These are the registers AAPCS asks a callee to preserve, plus FPSCR: the
 * rounding mode, flush-to-zero and the cumulative exception flags belong to
 * the thread, as C11 makes the floating-point environment per thread. A new
 * thread starts with the FPSCR of the thread that created it.
 *
 * SPDX-License-Identifier: MIT
 */
	.syntax unified
	.arch armv7-a
	.cpu cortex-a9
	.fpu neon
	.arm

/* void aar_thread_switch(void **save_sp, void *next_sp)
 * Saves the running thread's state on its stack, stores sp in *save_sp, and
 * resumes the thread whose saved sp is next_sp. Returns when another switch
 * resumes the saved thread. */
	.section .text.aar_thread_switch, "ax", %progbits
	.global aar_thread_switch
	.hidden aar_thread_switch
	.type aar_thread_switch, %function
aar_thread_switch:
	push	{r4-r12, lr}
	vmrs	r2, fpscr
	sub	sp, sp, #8
	str	r2, [sp]
	vpush	{d8-d15}
	str	sp, [r0]
	mov	sp, r1
	vpop	{d8-d15}
	ldr	r2, [sp], #8
	vmsr	fpscr, r2
	pop	{r4-r12, lr}
	bx	lr
	.size aar_thread_switch, . - aar_thread_switch

/* void *aar_thread_frame(void *top, void (*entry)(void))
 * Builds the frame of a new thread below top (16-byte aligned) and returns
 * the sp to pass to aar_thread_switch, which then returns into entry with sp
 * at top. The callee-saved registers start at zero. */
	.section .text.aar_thread_frame, "ax", %progbits
	.global aar_thread_frame
	.hidden aar_thread_frame
	.type aar_thread_frame, %function
aar_thread_frame:
	sub	r0, r0, #112
	mov	r2, #0
	mov	r3, #0
	mov	r12, r0
	.rept 14
	strd	r2, r3, [r12], #8
	.endr
	vmrs	r2, fpscr
	str	r2, [r0, #64]
	str	r1, [r0, #108]
	bx	lr
	.size aar_thread_frame, . - aar_thread_frame

/* void *__aeabi_read_tp(void)
 * The thread pointer of the running thread, for code built with -mtp=soft.
 * The ARM EABI lets this helper change r0 only; it reads the word that the
 * scheduler sets at every switch, pc-relative, so it needs no relocation. */
	.section .text.__aeabi_read_tp, "ax", %progbits
	.global __aeabi_read_tp
	.type __aeabi_read_tp, %function
__aeabi_read_tp:
	ldr	r0, 1f
0:	ldr	r0, [pc, r0]
	bx	lr
	.balign 4
1:	.word	aar_thread_tp - (0b + 8)
	.size __aeabi_read_tp, . - __aeabi_read_tp
