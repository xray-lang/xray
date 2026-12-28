/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_declarations.c - What one module may name in another
 *
 * KEY CONCEPT:
 *   The table answers these questions; whoever receives a table checks it first.
 */
#include "xty_declarations.h"

bool xr_xir_module_same_scope(const XrXirDeclarations *d, uint32_t from, uint32_t target) {
    if (!d || !d->modules || from >= d->module_count || target >= d->module_count) return false;
    uint32_t a = d->modules[from].lexical_scope, b = d->modules[target].lexical_scope;
    if (a > d->module_count || b > d->module_count) return false;
    if (a && d->modules[a - 1].lexical_scope) return false;
    if (b && d->modules[b - 1].lexical_scope) return false;
    return (a ? a - 1 : from) == (b ? b - 1 : target);
}

bool xr_xir_module_imports(const XrXirDeclarations *d, uint32_t from, uint32_t target) {
    if (from == target) return true;
    const XrXirSourceModule *module = &d->modules[from];
    for (uint32_t i = 0; i < module->dependency_count; ++i)
        if (module->dependencies[i] == target) return true;
    return false;
}

XR_FUNC uint32_t xr_xir_first_type_import(const XrXirTypeBindings *table, uint32_t caller) {
    /* Imports follow all forwards, grouped by consumer module. */
    if (!table->rows) return table->count;
    uint32_t lo=0,hi=table->count;
    while (lo<hi) {
        uint32_t mid=lo+(hi-lo)/2;
        const XrXirTypeBinding *row=&table->rows[mid];
        if (row->role==XR_XIR_TYPE_FORWARD || row->module<caller) lo=mid+1;
        else hi=mid;
    }
    return lo;
}

bool xr_xir_imports_type(const XrXirDeclarations *scope,uint32_t caller,
    uint32_t owner,XrXirBindingFamily family,uint32_t declaration) {
    if (!scope || !scope->modules || caller>=scope->module_count || owner>=scope->module_count ||
        (unsigned)family>=XR_XIR_BIND_FAMILIES) return false;
    if (xr_xir_module_imports(scope,caller,owner)) return true;
    const XrXirTypeBindings *table=&scope->type_bindings[family];
    uint32_t first = xr_xir_first_type_import(table, caller);
    for (uint32_t i=first;i<table->count && table->rows[i].module==caller;++i) {
        const XrXirTypeBinding *row=&table->rows[i];
        if ((row->role==XR_XIR_TYPE_SELECT || row->role==XR_XIR_TYPE_QUALIFY) &&
            row->owner==owner && row->declaration==declaration) return true;
    }
    return false;
}
