/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_layout_fixture.h - Inline layout of one type with its field offsets
 */
#ifndef XIR_LAYOUT_FIXTURE_H
#define XIR_LAYOUT_FIXTURE_H
#include "xir/xxir_internal.h"
#include "xir/xxir_storage.h"

enum { XIR_FIXTURE_LAYOUT_TYPES = 512, XIR_FIXTURE_LAYOUT_FIELDS = 2048 };

/* A failure preserves both outputs. */
static inline XrXirStatus xir_fixture_type_layout(const XrXirCompileContext *context,
    const XrXirTypes *types, XrXirType type, XrXirLayout *layout, uint32_t *offsets) {
    static XrXirStorageLayout layouts[XIR_FIXTURE_LAYOUT_TYPES];
    static uint32_t fields[XIR_FIXTURE_LAYOUT_FIELDS];
    uint32_t used = 0, index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (types->count > XIR_FIXTURE_LAYOUT_TYPES || index >= types->count) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = 0; i < types->count; ++i) {
        uint32_t count = types->nodes[i].nominal.field_count;
        if (count > XIR_FIXTURE_LAYOUT_FIELDS - used) return XR_XIR_BAD_STRUCTURE;
        layouts[i] = (XrXirStorageLayout){.field_offsets = count ? fields + used : NULL, .field_count = count};
        used += count;
    }
    XrXirStatus status = xir_value_storage_layouts(context, types, layouts, types->count);
    if (status != XR_XIR_OK) return status;
    *layout = layouts[index].value;
    for (uint32_t f = 0; f < layouts[index].field_count; ++f) offsets[f] = layouts[index].field_offsets[f];
    return XR_XIR_OK;
}
#endif // XIR_LAYOUT_FIXTURE_H
