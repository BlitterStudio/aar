/*
 * What the C-BLOCK payload (conf_block.c) and the runner side (runner/r_block.c)
 * share: the variants, the arguments and the exit codes.
 *
 * The operator names the stores the suite may use: aar-conf BLOCK=<rw>,<ro>. The
 * runner passes them as two arguments, conf:block=<rw> and conf:block-ro=<ro> (the
 * second only when the ro part is there), so that each fits in AAR_MIN_ARG_BYTES. The rw store is overwritten by the tests; the ro store must be one
 * the platform lists as AAR_BLOCKF_READONLY and is only read.
 *
 * Variants (conf:variant=<name>):
 *   main           the payload rows (C-BLOCK.1 to C-BLOCK.14)
 *   persist-write  opens the rw store for writing, writes the pattern of
 *                  conf:seed=<n> to its first and last sector and returns
 *                  without block_flush or block_close
 *   persist-read   checks that the rw store is not in use, opens it for
 *                  writing and reads the pattern of conf:seed back
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_CONF_BLOCK_H
#define AAR_CONF_BLOCK_H

#include <stdint.h>

#define CONF_BLOCK_VARIANT_MAIN "main"
#define CONF_BLOCK_VARIANT_PERSIST_WRITE "persist-write"
#define CONF_BLOCK_VARIANT_PERSIST_READ "persist-read"

/* Exit codes of the persist variants. */
#define CONF_BLOCK_OK 0
#define CONF_BLOCK_NO_GROUP 2     /* the runtime does not declare AAR_GROUP_BLOCK */
#define CONF_BLOCK_NO_STORE 3     /* no conf:block argument, or no conf:seed */
#define CONF_BLOCK_OPEN 4         /* block_open of the rw store failed */
#define CONF_BLOCK_IO 5           /* a read or write failed */
#define CONF_BLOCK_IN_USE 6       /* block_list still shows the store open for writing */
#define CONF_BLOCK_DIFFERS 7      /* the data read back is not the pattern written */
#define CONF_BLOCK_BAD_VARIANT 8
#define CONF_BLOCK_NOMEM 9        /* no memory for a sector buffer */

/* Byte i of sector s of the pattern with seed k. */
static inline uint8_t conf_block_byte(uint64_t s, uint32_t i, uint32_t k)
{
    return (uint8_t)((uint32_t)s * 31u + i * 7u + k * 13u + (i >> 8));
}

#endif
