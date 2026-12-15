/*
 * Calls that exist only in libaar-host, for tests and for a harness that
 * links the runner into its own process. An app never includes this header:
 * it is not part of AAR.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_HOST_H
#define AAR_HOST_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Resolves a shared-buffer token to the address the process uses for it. The
 * token is aar_shared.haddr of a live block; `offset` and `bytes` name a range
 * inside the block. Returns AAR_OK and stores the address in *out, or
 * AAR_E_INVAL for an unknown token or a range outside the block. This is what
 * the client side of a real platform does with the token.
 */
int aar_host_shared_resolve(uint32_t haddr, uint64_t offset, uint64_t bytes,
                            void **out);

/*
 * Copies count entries from first of the palette the runner converts shown
 * frames of the open CLUT8 surface with (0x00RRGGBB). With
 * AAR_DISPCAP_PALETTE_SYNC it changes only when a flipped frame is shown.
 * Returns AAR_OK, or AAR_E_INVAL without an open CLUT8 surface or for a range
 * outside 0..255.
 */
int aar_host_display_palette(uint32_t first, uint32_t count, uint32_t *rgb);

#ifdef __cplusplus
}
#endif

#endif
