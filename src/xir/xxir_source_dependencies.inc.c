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
static bool query_dependency_kind(XrModuleKind kind, XrXirSourceDependencyKind *result) {
    switch (kind) {
    case XR_MOD_STDLIB: *result = XR_XIR_DEPENDENCY_STDLIB; break;
    case XR_MOD_FILE: *result = XR_XIR_DEPENDENCY_FILE; break;
    case XR_MOD_PACKAGE: *result = XR_XIR_DEPENDENCY_PACKAGE; break;
    case XR_MOD_MEMORY: *result = XR_XIR_DEPENDENCY_MEMORY; break;
    case XR_MOD_HISTORY: *result = XR_XIR_DEPENDENCY_HISTORY; break;
    default: return false;
    }
    return true;
}
