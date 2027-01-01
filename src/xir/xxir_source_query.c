/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_query.c - The snapshot that a check leaves, with its own copy of everything
 *
 * KEY CONCEPT:
 *   The snapshot outlives the parser and the construction of the program.
 */
#include "xxir_source_query_internal.h"
#include "xxir_constraint_proof.h"
#include "xxir_internal.h"
#include "../shared/xr_core_intrinsic.h"
#include "../types/xcompile_memory.h"
#include "../types/xty_nominal.h"
#include "../types/xty_pool.h"
#include <string.h>
typedef struct SourceQueryCopy {
    XrXirSourceSnapshot *snapshot;
    XrXirStatus status;
} SourceQueryCopy;
/* Zeroed memory that lasts as long as the snapshot, or NULL for none and after
 * a failure. */
static void *query_allocate(SourceQueryCopy *copy, size_t count, size_t size) {
    if (copy->status != XR_XIR_OK || !count) return NULL;
    if (count > (SIZE_MAX - sizeof(SourceQueryMemory)) / size) {
        copy->status = XR_XIR_BUDGET;
        return NULL;
    }
    SourceQueryMemory *memory = xir_compile_calloc(&copy->snapshot->context, 1, sizeof(*memory) + count * size,
        &copy->status);
    if (!memory) return NULL;
    memory->next = copy->snapshot->memory;
    copy->snapshot->memory = memory;
    return memory + 1;
}
static void *query_copy(SourceQueryCopy *copy, const void *source, size_t count, size_t size) {
    void *memory = query_allocate(copy, count, size);
    if (memory) memcpy(memory, source, count * size);
    return memory;
}
static const char *query_string(SourceQueryCopy *copy, const char *source) {
    return source ? query_copy(copy, source, strlen(source) + 1, 1) : NULL;
}
static void query_modules(SourceQueryCopy *copy, const XrXirSourceView *source) {
    XrXirSourceQueryModule *modules = query_copy(copy, source->modules, source->module_count, sizeof(*modules));
    copy->snapshot->view.modules = modules;
    for (uint32_t i = 0; modules && i < source->module_count; ++i) {
        modules[i].identity = query_string(copy, source->modules[i].identity);
        modules[i].path = query_string(copy, source->modules[i].path);
    }
}
/* The names follow the rows in one block. */
static void query_declarations(SourceQueryCopy *copy, const XrXirSourceView *source) {
    const size_t rows = (size_t)source->declaration_count * sizeof(XrXirSourceDeclaration);
    size_t bytes = rows;
    for (uint32_t i = 0; i < source->declaration_count; ++i)
        if (source->declarations[i].name) bytes += strlen(source->declarations[i].name) + 1;
    unsigned char *storage = query_allocate(copy, bytes, 1);
    XrXirSourceDeclaration *declarations = (XrXirSourceDeclaration *)storage;
    copy->snapshot->view.declarations = declarations;
    if (!storage) return;
    memcpy(storage, source->declarations, rows);
    char *names = (char *)storage + rows;
    for (uint32_t i = 0; i < source->declaration_count; ++i) {
        if (!declarations[i].name) continue;
        const size_t length = strlen(declarations[i].name) + 1;
        declarations[i].name = memcpy(names, declarations[i].name, length);
        names += length;
    }
}
static void query_observed(SourceQueryCopy *copy, const XrXirSourceObserved *source) {
    XrXirSourceObserved *observed = &copy->snapshot->observed;
    *observed = *source;
    observed->names = query_copy(copy, source->names, source->name_count, sizeof(*source->names));
    observed->values = query_copy(copy, source->values, source->value_count, sizeof(*source->values));
    XrXirObservedCall *calls = query_copy(copy, source->calls, source->call_count, sizeof(*calls));
    observed->calls = calls;
    for (uint32_t i = 0; calls && i < source->call_count; ++i)
        calls[i].formals = query_copy(copy, calls[i].formals, calls[i].argument_count, sizeof(*calls[i].formals));
}
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_copy(const XrXirCompileContext *context,
    const XrXirSourceView *view, const XrXirSourceObserved *observed, XrXirSourceSnapshot **output) {
    if (!view || !xir_compile_context_valid(context) || !output || *output ||
        (view->module_count && !view->modules) || (view->declaration_count && !view->declarations))
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = XR_XIR_OK;
    XrXirSourceSnapshot *snapshot = xir_compile_calloc(context, 1, sizeof(*snapshot), &status);
    if (!snapshot) return status;
    snapshot->context = *context;
    snapshot->view = *view;
    SourceQueryCopy copy = {snapshot, XR_XIR_OK};
    query_modules(&copy, view);
    query_declarations(&copy, view);
    if (observed) query_observed(&copy, observed);
    if (copy.status == XR_XIR_OK) *output = snapshot;
    else xr_xir_compile_source_snapshot_free(snapshot);
    return copy.status;
}
XR_FUNC const XrXirSourceObserved *xr_xir_compile_source_snapshot_observed(const XrXirSourceSnapshot *snapshot) {
    return snapshot ? &snapshot->observed : NULL;
}
XR_FUNC const XrXirSourceView *xr_xir_compile_source_snapshot_view(const XrXirSourceSnapshot *snapshot) {
    return snapshot ? &snapshot->view : NULL;
}
XR_FUNC XrXirStatus xr_xir_compile_source_builtin_bind(XrXirSourceSnapshot *snapshot,
    XrXirSourceBuiltinBinding binding, const XrXirModule *checked) {
    bool equality = binding.builtin == XR_CORE_BUILTIN_EXPECT_EQUAL;
    bool throws = binding.builtin == XR_CORE_BUILTIN_EXPECT_THROWS;
    bool condition = binding.builtin == XR_CORE_BUILTIN_EXPECT;
    bool expectation = equality || throws || condition;
    uint32_t slot = equality ? 1 : throws ? 2 : condition ? 3 : 0;
    if (!snapshot || snapshot->builtin_bindings[slot].builtin ||
        (binding.builtin != XR_CORE_BUILTIN_ASSERT && !expectation) ||
        !checked || !snapshot->debug_ready || binding.function >= checked->function_count ||
        binding.function >= snapshot->debug.function_count || !binding.declaration ||
        binding.declaration > snapshot->view.declaration_count ||
        snapshot->debug.functions[binding.function].declaration != binding.declaration)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceDeclaration *declaration = &snapshot->view.declarations[binding.declaration - 1];
    if (declaration->kind != XR_XIR_SOURCE_INTRINSIC || declaration->native_identity != binding.builtin)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *function = &checked->functions[binding.function];
    if (function->parameter_count != (equality?5u:expectation?4u:2u) || !function->parameters ||
        (equality ? function->parameters[0] != function->parameters[1] :
            !throws && function->parameters[0] != XR_XIR_BOOL) ||
        function->parameters[equality?2u:1u] != XR_XIR_STRING ||
        function->result != XR_XIR_UNIT || (expectation ?
            (function->parameters[function->parameter_count-1] != XR_XIR_I64 ||
             function->parameters[function->parameter_count-2] != XR_XIR_I64 ||
             !xr_xir_type_is_enum(checked->types,function->error_type)) : function->error_type != XR_XIR_NEVER))
        return XR_XIR_BAD_TYPE;
    if (throws) {
        const XrXirTypeNode *action = xr_xir_callable_signature(checked->types, function->parameters[0]);
        const XrXirGeneric *generic = checked->generics ? &checked->generics[binding.function] : NULL;
        if (!action || action->parameter_count || action->result != XR_XIR_TYPE_PARAMETER_BASE ||
            action->element != XR_XIR_TYPE_PARAMETER_BASE+1 || !generic || generic->parameter_count != 2 ||
            xr_xir_binder_kind(generic,0) != XR_XIR_BINDER_RESULT_VARIABLE ||
            xr_xir_binder_kind(generic,1) != XR_XIR_BINDER_TYPE || !generic->constraints ||
            generic->constraints[1].markers != XR_XIR_CONSTRAINT_ERROR) return XR_XIR_BAD_TYPE;
    }
    snapshot->builtin_bindings[slot] = binding;
    return XR_XIR_OK;
}
XR_FUNC bool xr_xir_compile_source_builtin_binding(const XrXirSourceSnapshot *snapshot,
    uint32_t function, XrXirSourceBuiltinBinding *output) {
    if (!snapshot || !output) return false;
    for (size_t i = 0; i < sizeof(snapshot->builtin_bindings) / sizeof(*snapshot->builtin_bindings); ++i)
        if (snapshot->builtin_bindings[i].builtin && snapshot->builtin_bindings[i].function==function) {
            *output=snapshot->builtin_bindings[i]; return true;
        }
    return false;
}
XR_FUNC void xr_xir_compile_source_snapshot_free(XrXirSourceSnapshot *snapshot) {
    if (!snapshot) return;
    while (snapshot->memory) {
        SourceQueryMemory *next = snapshot->memory->next;
        xr_compile_resources_free(snapshot->memory); snapshot->memory = next;
    }
    xr_compile_resources_free(snapshot);
}
XR_FUNC void xr_xir_compile_source_result_free(XrXirSourceResult *result) {
    if (!result) return;
    xr_xir_compile_artifact_free(result->checked); xr_xir_compile_source_snapshot_free(result->snapshot);
    memset(result, 0, sizeof(*result));
}

#include "xxir_source_dependencies_owner.inc.c"

#include "xxir_source_debug_owner.inc.c"
