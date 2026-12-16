/*
 * What the C-CODEGEN payload (conf_codegen.c) and the runner side
 * (runner/r_codegen.c) share: the variants the runner starts, the peer keyword
 * and the exit codes.
 *
 * Without a variant the payload judges the code generation group from inside.
 * The variants are behaviour the runner observes from outside:
 *
 *   fault-write-rx  allocates a DUAL region, reports the address of its rx view
 *                   and stores a word there: the app must end with a data fault
 *                   at that address
 *   fault-exec-rw   allocates a DUAL region, writes a function through rw, syncs
 *                   it, reports the rw address and calls the rw view: the app
 *                   must end with a fetch fault there
 *   fill            allocates regions of one heap granule until a call fails
 *                   (at most CONF_CODEGEN_FILL_MAX), reports the count and the
 *                   failing code, and returns without freeing any
 *
 * The keyword message is the conf_msg.h layout: a and b are the low and high
 * halves of an address or a count, c a code.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_CONF_CODEGEN_H
#define AAR_CONF_CODEGEN_H

#define CONF_CODEGEN_VARIANT_WRITE_RX "fault-write-rx"
#define CONF_CODEGEN_VARIANT_EXEC_RW "fault-exec-rw"
#define CONF_CODEGEN_VARIANT_FILL "fill"

/* a, b: the address the app is about to fault on. */
#define CONF_CODEGEN_ADDR "CONF-CODEGEN-ADDR"
/* a: regions the fill variant got, c: the code of the call that failed (0 when it
 * stopped at CONF_CODEGEN_FILL_MAX). */
#define CONF_CODEGEN_FILLED "CONF-CODEGEN-FILL"

#define CONF_CODEGEN_FILL_MAX 64u

/* Exit codes of the variants other than main. */
#define CONF_CODEGEN_OK 0
#define CONF_CODEGEN_NO_GROUP 2      /* the runtime does not declare AAR_GROUP_CODEGEN */
#define CONF_CODEGEN_ALLOC 3         /* code_alloc of a DUAL region failed */
#define CONF_CODEGEN_NO_FAULT 4      /* the access that must fault returned */
#define CONF_CODEGEN_PEER 5          /* the report could not be sent */
#define CONF_CODEGEN_BAD_VARIANT 6
#define CONF_CODEGEN_NO_CODE 7       /* the build has no instructions for this CPU */

#endif
