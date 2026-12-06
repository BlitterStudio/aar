/*
 * Adapts the portable core's diagnostics to the ZZ9000 client extension.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_DIAG_ZZ9000_H
#define AAR_DIAG_ZZ9000_H

#include "aar_core.h"
#include <libraries/aar_zz9000.h>

AAR_STATIC_ASSERT(sizeof(struct aar_core_stats) == sizeof(AARZZ9000Stats),
                  "ZZ9000 stats size matches core");
#define AAR_DIAG_ASSERT_FIELD(field)                                                \
    AAR_STATIC_ASSERT(offsetof(struct aar_core_stats, field) ==                     \
                      offsetof(AARZZ9000Stats, field), "ZZ9000 stats offset: " #field)
AAR_DIAG_ASSERT_FIELD(size);
AAR_DIAG_ASSERT_FIELD(requests);
AAR_DIAG_ASSERT_FIELD(replies);
AAR_DIAG_ASSERT_FIELD(reply_busy);
AAR_DIAG_ASSERT_FIELD(bad_buf);
AAR_DIAG_ASSERT_FIELD(bad_entries);
AAR_DIAG_ASSERT_FIELD(msgs_taken);
AAR_DIAG_ASSERT_FIELD(sq_blocked);
AAR_DIAG_ASSERT_FIELD(msgs_sent);
AAR_DIAG_ASSERT_FIELD(logs);
AAR_DIAG_ASSERT_FIELD(logs_unclaimed);
AAR_DIAG_ASSERT_FIELD(events_posted);
AAR_DIAG_ASSERT_FIELD(events_merged);
AAR_DIAG_ASSERT_FIELD(events_dropped);
AAR_DIAG_ASSERT_FIELD(kicks);
AAR_DIAG_ASSERT_FIELD(kicks_coalesced);
AAR_DIAG_ASSERT_FIELD(maps);
#undef AAR_DIAG_ASSERT_FIELD

static inline LONG aar_core_ext_stats(AARHandle *h, AARZZ9000Stats *out)
{
    return aar_core_read_stats(h, out, out ? out->size : 0u);
}

#endif /* AAR_DIAG_ZZ9000_H */
