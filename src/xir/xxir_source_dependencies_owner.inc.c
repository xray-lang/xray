/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_dependencies_owner.inc.c - Transactional dependency facts on the snapshot ledger
 */
#include "xxir_source_dependencies.inc.c"
_Static_assert(_Alignof(SourceQueryMemory)>=_Alignof(XrXirSourceDependency) &&
    sizeof(SourceQueryMemory)%_Alignof(XrXirSourceDependency)==0 &&
    sizeof(XrXirSourceDependency)%_Alignof(uint32_t)==0, "dependency snapshot alignment");
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_dependencies_copy(
    XrXirSourceSnapshot *snapshot, const XrModuleGraph *graph) {
    if (!snapshot || snapshot->dependencies_ready || !graph || !graph->specs ||
        graph->spec_count <= 0 || (uint32_t)graph->spec_count > snapshot->view.module_count ||
        graph->topo_count != graph->spec_count || !graph->topo_order || graph->has_cycle ||
        graph->entry_index < 0 || graph->entry_index >= graph->spec_count) return XR_XIR_BAD_STRUCTURE;
    const uint32_t count = (uint32_t)graph->spec_count;
    const XrModuleSpec *entry = &graph->specs[graph->entry_index];
    const char *entry_path = entry->source_path ? entry->source_path : entry->canonical;
    if (!entry_path) return XR_XIR_BAD_STRUCTURE;
    SourceQueryCopy copy = {snapshot, XR_XIR_OK};
    uint64_t row_bytes = (uint64_t)count * sizeof(XrXirSourceDependency);
    if (row_bytes > SIZE_MAX) return XR_XIR_BUDGET;
    size_t bytes = (size_t)row_bytes;
    size_t entry_length = query_length(&copy, entry_path);
    size_t paths = entry_length;
    /* The graph stays immutable until publication. Check every edge against
     * the completed prefix, then copy directly into the snapshot. No graph
     * pointer or intermediate per-module import array survives this call. */
    bool *seen = xir_compile_calloc(&snapshot->context, count, sizeof(*seen), &copy.status);
    if (!seen) return copy.status;
    for (uint32_t i = 0; i < count && copy.status == XR_XIR_OK; ++i) {
        int index = graph->topo_order[i];
        if (index < 0 || index >= graph->spec_count || seen[index]) {
            copy.status = XR_XIR_BAD_STRUCTURE; break;
        }
        const XrModuleSpec *spec = &graph->specs[index];
        XrXirSourceDependencyKind kind;
        const char *path = query_dependency_path(spec);
        if (!path || !query_dependency_kind(spec, entry, &kind) ||
            spec->dep_count < 0 || (spec->dep_count && !spec->dep_indices)) {
            copy.status = XR_XIR_BAD_STRUCTURE; break;
        }
        size_t length = query_length(&copy, path);
        if (copy.status != XR_XIR_OK || length > SIZE_MAX - paths ||
            (size_t)spec->dep_count > (SIZE_MAX - bytes) / sizeof(uint32_t)) {
            copy.status = XR_XIR_BUDGET; break;
        }
        paths += length;
        bytes += (size_t)spec->dep_count * sizeof(uint32_t);
        for (int j = 0; j < spec->dep_count; ++j) {
            int target = spec->dep_indices[j];
            if (target < 0 || target >= graph->spec_count || !seen[target]) {
                copy.status = XR_XIR_BAD_STRUCTURE; break;
            }
        }
        seen[index] = true;
    }
    xr_compile_resources_free(seen);
    if (copy.status != XR_XIR_OK) return copy.status;
    if (paths > SIZE_MAX - bytes) return XR_XIR_BUDGET;
    XrXirSourceDependency *rows = query_allocate(&copy, bytes + paths, 1);
    if (!rows) return copy.status;
    uint32_t *edges = (uint32_t *)(rows + count);
    char *text = (char *)rows + bytes;
    XrXirSourceDependencies owned = {rows, count, UINT32_MAX, text};
    memcpy(text, entry_path, entry_length);
    text += entry_length;
    for (uint32_t i = 0; i < count; ++i) {
        int index = graph->topo_order[i];
        const XrModuleSpec *spec = &graph->specs[index];
        const char *path = query_dependency_path(spec);
        size_t length = strlen(path) + 1;
        memcpy(text, path, length);
        rows[i].module = (uint32_t)index;
        (void)query_dependency_kind(spec, entry, &rows[i].kind);
        rows[i].path = text;
        rows[i].imports = spec->dep_count ? edges : NULL;
        rows[i].import_count = (uint32_t)spec->dep_count;
        for (int j = 0; j < spec->dep_count; ++j) *edges++ = (uint32_t)spec->dep_indices[j];
        text += length;
        if (index == graph->entry_index) owned.entry = i;
    }
    snapshot->dependencies = owned;
    snapshot->dependencies_ready = true;
    return XR_XIR_OK;
}
XR_FUNC const XrXirSourceDependencies *xr_xir_compile_source_snapshot_dependencies(
    const XrXirSourceSnapshot *snapshot) {
    return snapshot && snapshot->dependencies_ready ? &snapshot->dependencies : NULL;
}
