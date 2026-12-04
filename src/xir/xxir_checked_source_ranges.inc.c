/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Source locations are diagnostic observations attached to the ordinary Library.
 */
static void checked_source_ranges(CheckedCursor *c, XirCheckedSourceRanges *ranges) {
    if (c->status != XR_XIR_OK)
        return;
    const size_t wire_row_size = 24;
    /* checked_module only spends its child cursor's structural counters. */
    uint64_t limit = (uint64_t)c->structural.instructions + c->structural.functions;
    uint32_t available = limit > UINT32_MAX ? UINT32_MAX : (uint32_t)limit;
    uint32_t count = checked_count(c, ranges->count, &available, wire_row_size);
    XirCheckedSourceRange *rows = checked_array(c, ranges->rows, count, sizeof(*rows), wire_row_size);
    if (c->reading)
        *ranges = (XirCheckedSourceRanges){rows, rows ? count : 0};
    for (uint32_t i = 0; i < count && c->status == XR_XIR_OK; ++i) {
        XirCheckedSourceRange row = rows[i];
        row.function = checked_u32(c, row.function);
        row.point = checked_u32(c, row.point);
        row.line = checked_u32(c, row.line);
        row.column = checked_u32(c, row.column);
        row.end_line = checked_u32(c, row.end_line);
        row.end_column = checked_u32(c, row.end_column);
        if (c->reading)
            rows[i] = row;
    }
}


static XrXirStatus checked_source_range_rows_validate(const XrXirModule *module,
    const XirCheckedSourceRanges *ranges, XrCompileRequestControl *control) {
    const XrXirDeclarations *declarations = module->declarations;
    if (ranges->count && (!declarations || !declarations->functions ||
        !declarations->modules || !declarations->module_count))
        return XR_XIR_BAD_STRUCTURE;
    for (uint32_t r = 0; r < ranges->count; ++r) {
        XrXirStatus status = xir_type_copy_rows(control, r);
        if (status != XR_XIR_OK)
            return status;
        const XirCheckedSourceRange *row = &ranges->rows[r];
        if (row->function >= module->function_count ||
            row->point > module->functions[row->function].instruction_count ||
            declarations->functions[row->function].module >= declarations->module_count ||
            !xir_checked_source_range_valid(row))
            return XR_XIR_BAD_STRUCTURE;
        if (r) {
            const XirCheckedSourceRange *previous = row - 1;
            if (row->function < previous->function ||
                (row->function == previous->function && row->point <= previous->point))
                return XR_XIR_BAD_STRUCTURE;
        }
    }
    return XR_XIR_OK;
}

static inline XrXirStatus checked_source_ranges_validate(const XrXirArtifact *artifact,
    bool require_library_ranges, XrCompileRequestControl *control) {
    const XrXirModule *module = &artifact->module;
    const XirCheckedSourceRanges *ranges = &artifact->source_ranges;
    if (!!ranges->rows != !!ranges->count)
        return XR_XIR_BAD_STRUCTURE;
    if (module->linkage_kind != XR_XIR_LIBRARY || artifact->evaluation_only)
        return ranges->count ? XR_XIR_BAD_STRUCTURE : XR_XIR_OK;
    /* Only private pre-seal owners can omit the entire diagnostic inventory. */
    if (!require_library_ranges && !ranges->count)
        return XR_XIR_OK;
    if (module->stage != XR_XIR_CHECKED || (module->function_count && !module->functions))
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = checked_source_range_rows_validate(module, ranges, control);
    if (status != XR_XIR_OK)
        return status;

    uint32_t row = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        status = xir_type_copy_rows(control, f);
        if (status != XR_XIR_OK)
            return status;
        const XrXirFunction *function = &module->functions[f];
        if (function->instruction_count && !function->instructions)
            return XR_XIR_BAD_STRUCTURE;
        bool has_rows = row < ranges->count && ranges->rows[row].function == f;
        if (has_rows && !ranges->rows[row].point)
            ++row;
        bool has_panic = false;
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            status = xir_type_copy_rows(control, i);
            if (status != XR_XIR_OK)
                return status;
            bool exact = row < ranges->count && ranges->rows[row].function == f &&
                ranges->rows[row].point == i + 1;
            if (function->instructions[i].op == XR_XIR_PANIC_ERROR) {
                if (!exact)
                    return XR_XIR_BAD_STRUCTURE;
                has_panic = true;
            }
            row += exact;
        }
        if (has_rows != has_panic)
            return XR_XIR_BAD_STRUCTURE;
    }
    return row == ranges->count ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}
