/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_dependencies_owner.inc.c - Transactional dependency facts on the snapshot ledger
 */
_Static_assert(_Alignof(SourceQueryMemory)>=_Alignof(XrXirSourceDependency) &&
    sizeof(SourceQueryMemory)%_Alignof(XrXirSourceDependency)==0 &&
    sizeof(XrXirSourceDependency)%_Alignof(uint32_t)==0, "dependency snapshot alignment");
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_dependencies_copy(
    XrXirSourceSnapshot *snapshot, const XrXirSourceDependencies *source) {
    if (!snapshot || !source || snapshot->dependencies_ready) return XR_XIR_BAD_STRUCTURE;
    SourceQueryCopy copy = {snapshot, XR_XIR_OK};
    const XrXirSourceView *view = &snapshot->view;
    if (!source->count || source->count > view->module_count || !source->entries ||
        source->entry >= source->count || !source->entry_path) return XR_XIR_BAD_STRUCTURE;
    uint32_t *positions = xir_compile_calloc(&snapshot->context, view->module_count,
        sizeof(*positions), &copy.status);
    if (!positions) return copy.status;
    for (uint32_t i = 0; i < source->count && ((&copy)->status == XR_XIR_OK); ++i) {
        const XrXirSourceDependency *row = &source->entries[i];
        if (row->module >= view->module_count || positions[row->module] ||
            (unsigned)row->kind > XR_XIR_DEPENDENCY_HISTORY || !row->path ||
            (!!row->imports != !!row->import_count)) { copy.status = XR_XIR_BAD_STRUCTURE; break; }
        positions[row->module] = i + 1;
    }
    for (uint32_t i = 0; i < source->count && ((&copy)->status == XR_XIR_OK); ++i) {
        const XrXirSourceDependency *row = &source->entries[i];
        for (uint32_t j = 0; j < row->import_count && ((&copy)->status == XR_XIR_OK); ++j) {
            uint32_t target = row->imports[j];
            if (target >= view->module_count || !positions[target] || positions[target] > i) {
                copy.status = XR_XIR_BAD_STRUCTURE; break;
            }
        }
    }
    xr_compile_resources_free(positions);
    if (copy.status != XR_XIR_OK) return copy.status;
    /* All rows, edges and strings share the snapshot lifetime. Size the
     * immutable graph before linking its only persistent allocation. */
    uint64_t row_bytes = (uint64_t)source->count * sizeof(XrXirSourceDependency);
    if (row_bytes > SIZE_MAX) return XR_XIR_BUDGET;
    size_t bytes = (size_t)row_bytes;
    for (uint32_t i = 0; i < source->count; ++i) {
        uint32_t count = source->entries[i].import_count;
        if (count > (SIZE_MAX - bytes) / sizeof(uint32_t)) return XR_XIR_BUDGET;
        bytes += (size_t)count * sizeof(uint32_t);
    }
    size_t paths = bytes;
    size_t entry = query_length(&copy, source->entry_path);
    if (copy.status != XR_XIR_OK || entry > SIZE_MAX - bytes) return XR_XIR_BUDGET;
    bytes += entry;
    for (uint32_t i = 0; i < source->count; ++i) {
        size_t length = query_length(&copy, source->entries[i].path);
        if (copy.status != XR_XIR_OK || length > SIZE_MAX - bytes) return XR_XIR_BUDGET;
        bytes += length;
    }
    XrXirSourceDependency *rows = query_allocate(&copy, bytes, 1);
    if (!rows) return copy.status;
    uint32_t *edges = (uint32_t *)(rows + source->count);
    char *text = (char *)rows + paths;
    XrXirSourceDependencies owned = {rows, source->count, source->entry, text};
    memcpy(text, source->entry_path, entry);
    text += entry;
    for (uint32_t i = 0; i < source->count; ++i) {
        const XrXirSourceDependency *row = &source->entries[i];
        size_t length = strlen(row->path) + 1;
        memcpy(text, row->path, length);
        rows[i] = (XrXirSourceDependency){row->module, row->kind, text,
            row->import_count ? edges : NULL, row->import_count};
        text += length;
        if (row->import_count) {
            memcpy(edges, row->imports, (size_t)row->import_count * sizeof(*edges));
            edges += row->import_count;
        }
    }
    snapshot->dependencies = owned;
    snapshot->dependencies_ready = true;
    return XR_XIR_OK;
}
XR_FUNC const XrXirSourceDependencies *xr_xir_compile_source_snapshot_dependencies(
    const XrXirSourceSnapshot *snapshot) {
    return snapshot && snapshot->dependencies_ready ? &snapshot->dependencies : NULL;
}
