/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_dependencies.inc.c - Capture the same checked graph before producer destruction
 */
#include "../module/xmodule_graph.h"
static const char *query_dependency_path(const XrModuleSpec *spec) {
    const char *path = xr_module_spec_import_name(spec);
    return path ? path : spec->canonical;
}
static bool query_same_text(const char *a, const char *b) {
    return a && b ? !strcmp(a, b) : a == b;
}
/* A project that declares a package is a package itself, so its own modules carry that
 * identity as well. Only a module of another package is a package dependency. */
static bool query_dependency_kind(const XrModuleSpec *spec, const XrModuleSpec *entry,
    XrXirSourceDependencyKind *result) {
    switch (spec->kind) {
    case XR_MOD_STDLIB: *result = XR_XIR_DEPENDENCY_STDLIB; break;
    case XR_MOD_FILE: *result = XR_XIR_DEPENDENCY_FILE; break;
    case XR_MOD_PACKAGE:
        *result = entry->kind == XR_MOD_PACKAGE &&
            query_same_text(spec->authority.namespace_id, entry->authority.namespace_id) &&
            query_same_text(spec->authority.physical_root, entry->authority.physical_root) ?
            XR_XIR_DEPENDENCY_FILE : XR_XIR_DEPENDENCY_PACKAGE;
        break;
    case XR_MOD_MEMORY: *result = XR_XIR_DEPENDENCY_MEMORY; break;
    case XR_MOD_HISTORY: *result = XR_XIR_DEPENDENCY_HISTORY; break;
    default: return false;
    }
    return true;
}
