/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef XR_TEST_VM_ALLOC_REPORT_H
#define XR_TEST_VM_ALLOC_REPORT_H

#include "vm_death.h"
#include "vm/register/xrbc.h"

static bool allocation_report(const VmDeathReport *report, const XrtLocationOwner *locations,
    XrXirValueStatus status, uint32_t *source) {
    if (report->status != 1 || report->written) return false;
    for (uint32_t id = 0; id <= xrt_locations_count(locations); ++id) {
        const XrtSourceLocation *point = id ? xrt_locations_get(locations, id) : NULL;
        char where[1024] = "unknown source", text[1200];
        if (point) {
            int n = snprintf(where, sizeof(where), "%.*s:%u:%u", (int)point->path_length, point->path,
                point->line, point->column);
            if (n <= 0 || (size_t)n >= sizeof(where)) return false;
            if (point->end_line)
                snprintf(where + n, sizeof(where) - (size_t)n, "-%u:%u", point->end_line, point->end_column);
        }
        int length = snprintf(text, sizeof(text), "XR_RUN_6002: value operation rejected (status %u) at %s\n",
            (unsigned)status, where);
        if (length > 0 && (size_t)length == report->length && !memcmp(report->error, text, report->length)) {
            *source = id;
            return true;
        }
    }
    return false;
}

#endif
