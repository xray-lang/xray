/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_checked_ranges.inc.c - Own executable diagnostic ranges for cold libraries
 */
#include "../types/xty_copy_control.h"

typedef struct SourceCheckedRangeBuilder {
    XirCheckedSourceRange *rows;
    uint32_t count, capacity;
} SourceCheckedRangeBuilder;

static XrXirStatus source_checked_range_add(SourceCheckedRangeBuilder *builder, uint32_t module,
    uint32_t function, uint32_t point, XrXirSourceRange range, bool required) {
    if (range.line <= 0 || range.column <= 0)
        return required ? XR_XIR_BAD_STRUCTURE : XR_XIR_OK;
    XirCheckedSourceRange location = {function, point, (uint32_t)range.line, (uint32_t)range.column,
        (uint32_t)range.end_line, (uint32_t)range.end_column};
    if (range.module != module || !xir_checked_source_range_valid(&location)) return XR_XIR_BAD_STRUCTURE;
    if (builder->count == UINT32_MAX || (builder->rows && builder->count >= builder->capacity))
        return XR_XIR_BAD_STRUCTURE;
    if (builder->rows) builder->rows[builder->count] = location;
    ++builder->count;
    return XR_XIR_OK;
}

static XrXirStatus source_checked_ranges_function(const SourceContext *ctx, const XrXirModule *module,
    const XrXirSourceDebugFunction *debug, SourceCheckedRangeBuilder *builder) {
    const XrXirFunction *function = &module->functions[debug->function];
    bool contains_assertion = false;
    uint32_t progress = 0;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        XrXirStatus status = xir_receive_step(ctx->request, &progress);
        if (status != XR_XIR_OK) return status;
        if (function->instructions[i].op == XR_XIR_PANIC_ERROR) {
            contains_assertion = true;
            break;
        }
    }
    if (!contains_assertion) return XR_XIR_OK;
    if (!debug->points) return XR_XIR_BAD_STRUCTURE;

    uint32_t owner = module->declarations->functions[debug->function].module;
    if (debug->declaration && debug->declaration <= ctx->query.declaration_count) {
        XrXirSourceRange declared = ctx->query.declarations[debug->declaration - 1].range;
        XrXirStatus status = source_checked_range_add(builder, owner, debug->function, 0, declared, false);
        if (status != XR_XIR_OK) return status;
    }
    for (uint32_t i = 0; i < debug->instruction_count; ++i) {
        XrXirStatus status = xir_receive_step(ctx->request, &progress);
        if (status != XR_XIR_OK) return status;
        bool required = function->instructions[i].op == XR_XIR_PANIC_ERROR;
        status = source_checked_range_add(builder, owner, debug->function, i + 1, debug->points[i].range, required);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

static XrXirStatus source_checked_ranges_pass(const SourceContext *ctx, const XrXirModule *module,
    const XrXirSourceDebugFunction *functions, SourceCheckedRangeBuilder *builder) {
    uint32_t progress = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        XrXirStatus status = xir_receive_step(ctx->request, &progress);
        if (status != XR_XIR_OK) return status;
        status = source_checked_ranges_function(ctx, module, &functions[f], builder);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

static XrXirStatus source_checked_ranges_collect(const SourceContext *ctx, XrXirArtifact *artifact,
    const XrXirSourceDebugFunction *functions) {
    if (artifact->module.linkage_kind != XR_XIR_LIBRARY) return XR_XIR_OK;
    if (artifact->source_ranges.rows || artifact->source_ranges.count) return XR_XIR_BAD_STRUCTURE;
    SourceCheckedRangeBuilder measure = {0};
    XrXirStatus status = source_checked_ranges_pass(ctx, &artifact->module, functions, &measure);
    if (status != XR_XIR_OK || !measure.count) return status;

    XirCheckedSourceRange *rows = xir_type_copy_zero(&artifact->context, measure.count,
        sizeof(*rows), &status, ctx->request);
    if (!rows) return status;
    SourceCheckedRangeBuilder publish = {rows, 0, measure.count};
    status = source_checked_ranges_pass(ctx, &artifact->module, functions, &publish);
    if (status == XR_XIR_OK && publish.count != measure.count) status = XR_XIR_BAD_STRUCTURE;
    if (status != XR_XIR_OK) {
        xr_compile_resources_free(rows);
        return status;
    }
    artifact->source_ranges = (XirCheckedSourceRanges){rows, publish.count};
    return XR_XIR_OK;
}
