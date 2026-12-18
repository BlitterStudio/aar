/* ZZ9000 surface adapter for the built-in Picasso96 display.
 * Included by aar_serve.c, not compiled separately.
 * SPDX-License-Identifier: MIT
 */
#include <libraries/aar_zz9000.h>

#ifndef AAR_SERVE_HOST
#define X_AAR_EXT() \
    ((const aar_client_ext_zz9000 *)AARExt(AAR_PLATFORM_ZZ9000, AAR_EXT_ZZ9000_CLIENT))
#define X_AAR_SURFACE_ALLOC(ext, bytes, handle, mem) \
    ((ext)->surface_alloc((bytes), (handle), (APTR *)(mem)))
#endif

static LONG zz_surface_alloc(void *ctx, ULONG bytes, ULONG *handle, void **mem)
{
    const aar_client_ext_zz9000 *ext = X_AAR_EXT();
    (void)ctx;
    if (!AAR_CLIENT_EXT_ZZ9000_COVERS(ext, surface_free) || !ext->surface_alloc ||
        !ext->surface_free)
        return AAR_E_NOSYS;
    return X_AAR_SURFACE_ALLOC(ext, bytes, handle, mem);
}

static void zz_surface_free(void *ctx, ULONG handle)
{
    const aar_client_ext_zz9000 *ext = X_AAR_EXT();
    (void)ctx;
    (void)ext->surface_free(handle);
}

static LONG zz_surface_can_copy(void *ctx, const void *src, const void *board)
{
    const aar_client_ext_zz9000 *ext = X_AAR_EXT();
    (void)ctx;
    if (!AAR_CLIENT_EXT_ZZ9000_COVERS(ext, surface_copy) || !ext->surface_can_copy ||
        !ext->surface_copy)
        return AAR_E_NOSYS;
    return ext->surface_can_copy(src, board);
}

static LONG zz_surface_copy(void *ctx, const void *src, ULONG src_pitch, void *dst,
                            ULONG dst_pitch, ULONG row_bytes, ULONG rows)
{
    const aar_client_ext_zz9000 *ext = X_AAR_EXT();
    (void)ctx;
    return ext->surface_copy(src, src_pitch, dst, dst_pitch, row_bytes, rows);
}

static LONG zz_surface_blank_in(void *ctx, const void *board, ULONG *us)
{
    const aar_client_ext_zz9000 *ext = X_AAR_EXT();
    (void)ctx;
    *us = 0;
    if (!AAR_CLIENT_EXT_ZZ9000_COVERS(ext, scanout_blank_in) || !ext->scanout_blank_in)
        return AAR_E_NOSYS;
    return ext->scanout_blank_in(board, us);
}

static LONG zz_surface_scale_target(void *ctx, const void *src, void *dst, ULONG dst_pitch,
                                    ULONG row_bytes, ULONG rows)
{
    const aar_client_ext_zz9000 *ext = X_AAR_EXT();
    (void)ctx;
    if (!AAR_CLIENT_EXT_ZZ9000_COVERS(ext, surface_scale_target) || !ext->surface_scale_target)
        return AAR_E_NOSYS;
    return ext->surface_scale_target(src, dst, dst_pitch, row_bytes, rows);
}

static const struct aar_serve_surface_ops zz_surface_ops = {
    NULL, zz_surface_alloc, zz_surface_free, zz_surface_can_copy, zz_surface_copy, 1u,
    zz_surface_blank_in, zz_surface_scale_target
};
