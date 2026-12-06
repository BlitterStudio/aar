/*
 * Optional client-to-runtime debugger channel. The app cannot map it.
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_DEBUG_H
#define AAR_DEBUG_H

#include <aar/transport.h>

/* The port publishes VERSION after initializing its side of the channel.
 * Zero means no debugger. The other words are big-endian aligned stores. */
/* CAPS starts at zero. The runtime sets it before publishing the reply to
 * the first successful HALT and keeps it stable until detach or app end.
 * A version 1 runtime with zero CAPS supports inspection and continue only. */
#define AAR_DBG_VERSION_A32    1u
#define AAR_CB_DBG_VERSION     0x600u
#define AAR_CB_DBG_STOP        0x604u /* GDB signal, 0 while running or detached */
#define AAR_CB_DBG_REPLY       0x608u /* sequence of last completed command */
#define AAR_CB_DBG_RESULT      0x60cu /* int32 AAR_OK or AAR_E_* */
#define AAR_CB_DBG_BYTES       0x610u /* number of response bytes */
#define AAR_CB_DBG_CAPS        0x614u /* AAR_DBG_CAP_*; see below */
#define AAR_CB_DBG_COMMAND     0x640u /* client sequence, nonzero */
#define AAR_CB_DBG_OP          0x644u
#define AAR_CB_DBG_ADDRESS     0x648u /* A32 app virtual address */
#define AAR_CB_DBG_ARG         0x64cu /* memory byte count or breakpoint kind */
#define AAR_CB_DBG_DATA        0x680u /* platform writes byte payload here */
#define AAR_DBG_DATA_MAX       512u
#define AAR_DBG_A32_REG_BYTES  328u

#define AAR_DBG_CAP_BREAK      (1u << 0) /* GDB Z0/z0, ARM kind 4 */
#define AAR_DBG_CAP_STEP       (1u << 1) /* single ARM instruction step */

/* One command at a time. Client writes OP, ADDRESS and ARG, then publishes
 * COMMAND after a release barrier. Runtime acquires COMMAND, takes its
 * arguments, and publishes REPLY after writing RESULT, BYTES and DATA.
 * The result remains stable until a different command sequence is posted.
 * The client waits for REPLY to equal COMMAND before reading the result
 * with an acquire barrier. Unused arguments are 0. No command changes app
 * mappings, lifecycle or lease ownership. */
#define AAR_DBG_HALT          1u /* attach or interrupt; a loaded app halts before entry */
#define AAR_DBG_CONTINUE      2u /* resume the stopped app */
#define AAR_DBG_STEP          3u /* resume for one app instruction */
#define AAR_DBG_DETACH        4u /* clear breakpoints, drop debug mode and resume */
#define AAR_DBG_READ_REGS     5u /* r0..r15, CPSR, d0..d31, FPSCR; little-endian */
#define AAR_DBG_READ_MEM      6u /* read ARG bytes at ADDRESS into DATA */
#define AAR_DBG_BREAK_ADD     7u /* ARG 4: ARM instruction at aligned ADDRESS */
#define AAR_DBG_BREAK_REMOVE  8u /* same ADDRESS and ARG as BREAK_ADD */

/* STOP may change independently of the reply sequence. Nonzero means the
 * saved context is a user-mode frame and is stable for inspection until the
 * next resume, detach, or lifecycle stop. A continue/step reply reports
 * acceptance, not the next stop. The client must track application end via
 * the ordinary lifecycle fields. Breakpoint and memory operations require
 * the debug stop; a range outside this app's readable user mappings fails. */
AAR_STATIC_ASSERT(AAR_CB_DBG_VERSION == AAR_CB_STACK_DATA + AAR_CB_STACK_MAX,
                  "debugger follows stack snapshot");
AAR_STATIC_ASSERT(AAR_CB_DBG_DATA + AAR_DBG_DATA_MAX <= AAR_CB_BYTES,
                  "debugger payload fits the control block");

#endif
