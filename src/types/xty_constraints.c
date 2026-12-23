/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_constraints.c - Owned constraint arrays and allocation rollback
 */
#include "xty_constraints.h"
#include "xcompile_memory.h"
#include "xty_copy_control.h"
#include "xty_pool.h"
#include "xty_interface.h"
#include "xty_view.h"
#include "../base/xmalloc.h"
#include <string.h>

void xr_xir_compile_interface_applications_free(XrXirInterfaceApplication *applications, uint32_t count) {
    if (!applications) return;
    for (uint32_t i = 0; i < count; ++i) xr_compile_resources_free((void *)applications[i].arguments);
    xr_compile_resources_free(applications);
}
XR_FUNC XrXirStatus xr_xir_compile_interface_applications_copy_verified(const XrXirCompileContext *compile_context, const XrXirInterfaceApplication *source, uint32_t count, XrCompileRequestControl *control, XrXirInterfaceApplication **output) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!output) return XR_XIR_BAD_STRUCTURE;

    if (!!source != !!count) return XR_XIR_BAD_STRUCTURE;
    allocation_status=xir_type_copy_poll(control);if(allocation_status!=XR_XIR_OK)return allocation_status;
    if (!count) { *output = NULL; return XR_XIR_OK; }
    if ((uint64_t)count * sizeof(*source) > SIZE_MAX) return XR_XIR_BUDGET;

    XrXirInterfaceApplication *copy = xir_type_copy_zero(compile_context, count, sizeof(*copy), &allocation_status,control);
    if (!copy) return allocation_status;
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 0; i < count; ++i) {
        status=xir_type_copy_rows(control,i);if(status!=XR_XIR_OK)break;
        const XrXirInterfaceApplication *from = &source[i];
        if (!!from->arguments != !!from->argument_count) { status = XR_XIR_BAD_STRUCTURE; break; }
        uint64_t bytes = (uint64_t)from->argument_count * sizeof(*from->arguments);
        if (bytes > SIZE_MAX) { status = XR_XIR_BUDGET; break; }
        XrXirType *arguments = xir_type_copy_bytes(compile_context, from->arguments, from->argument_count, sizeof(*arguments), &allocation_status,control);
        if (bytes && !arguments) { status = allocation_status; break; }

        copy[i] = (XrXirInterfaceApplication){from->declaration, arguments, from->argument_count};
    }
    if(status==XR_XIR_OK)status=xir_type_copy_poll(control);
    if (status != XR_XIR_OK) { xr_xir_compile_interface_applications_free(copy, count); return status; }
    *output = copy; return XR_XIR_OK;
}
void xr_xir_compile_constraint_array_free(XrXirConstraint *constraints, uint32_t count) {
    if (!constraints) return;
    for (uint32_t i = 0; i < count; ++i)
        xr_xir_compile_interface_applications_free((XrXirInterfaceApplication *)constraints[i].interfaces, constraints[i].interface_count);
    xr_compile_resources_free(constraints);
}
XR_FUNC XrXirStatus xr_xir_compile_constraint_array_copy_verified(const XrXirCompileContext *compile_context, const XrXirConstraint *source, uint32_t count, XrCompileRequestControl *control, XrXirConstraint **output) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!output) return XR_XIR_BAD_STRUCTURE;

    if (!!source != !!count) return XR_XIR_BAD_STRUCTURE;
    allocation_status=xir_type_copy_poll(control);if(allocation_status!=XR_XIR_OK)return allocation_status;
    if (!count) { *output = NULL; return XR_XIR_OK; }
    if ((uint64_t)count * sizeof(*source) > SIZE_MAX) return XR_XIR_BUDGET;

    XrXirConstraint *copy = xir_type_copy_zero(compile_context, count, sizeof(*copy), &allocation_status,control);
    if (!copy) return allocation_status;
    for (uint32_t i = 0; i < count; ++i) {
        allocation_status=xir_type_copy_rows(control,i);
        if(allocation_status!=XR_XIR_OK) {xr_xir_compile_constraint_array_free(copy,count);return allocation_status;}
        XrXirInterfaceApplication *applications = NULL;
        XrXirStatus status = xr_xir_compile_interface_applications_copy_verified(compile_context, source[i].interfaces, source[i].interface_count, control, &applications);
        if (status != XR_XIR_OK) { xr_xir_compile_constraint_array_free(copy, count); return status; }
        copy[i] = (XrXirConstraint){source[i].markers, applications, source[i].interface_count};
    }
    allocation_status=xir_type_copy_poll(control);
    if(allocation_status!=XR_XIR_OK) {xr_xir_compile_constraint_array_free(copy,count);return allocation_status;}
    *output = copy; return XR_XIR_OK;
}
static XrXirStatus constraint_record_name(XrXirLiteral from, XrXirLiteral to) {

    if (!from.bytes || !to.bytes || !from.length || !to.length) return XR_XIR_BAD_STRUCTURE;
    return from.length == to.length && !memcmp(from.bytes,to.bytes,from.length) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
static XrXirStatus constraint_record_identity(const XrXirTypes *from_types,
    const XrXirInterfaceApplication *from, const XrXirTypes *to_types,
    const XrXirInterfaceApplication *to) {
    if (!from_types || !to_types || !from_types->interfaces || !to_types->interfaces ||
        !from_types->interfaces->declarations || !to_types->interfaces->declarations ||
        from->declaration >= from_types->interfaces->count || to->declaration >= to_types->interfaces->count ||
        (!!from->arguments != !!from->argument_count) || (!!to->arguments != !!to->argument_count))
        return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceDeclaration *a = &from_types->interfaces->declarations[from->declaration];
    const XrXirInterfaceDeclaration *b = &to_types->interfaces->declarations[to->declaration];
    if (a->parameter_count != b->parameter_count || from->argument_count != a->parameter_count ||
        to->argument_count != b->parameter_count) return XR_XIR_BAD_TYPE;
    XrXirStatus status = constraint_record_name(a->module,b->module);
    return status == XR_XIR_OK ? constraint_record_name(a->name,b->name) : status;
}
XrXirStatus xr_xir_compile_constraint_records_match(const XrXirCompileContext *compile_context, const XrXirTypes *from_types, XrXirConstraint from, const XrXirTypes *to_types, XrXirConstraint to, uint32_t parameter_count) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    if (!budget || (!!from.interfaces != !!from.interface_count) || (!!to.interfaces != !!to.interface_count))
        return XR_XIR_BAD_STRUCTURE;

    if (from.markers != to.markers || from.interface_count != to.interface_count) return XR_XIR_BAD_TYPE;
    if (!from.interface_count) return XR_XIR_OK;
    if (parameter_count > XR_XIR_TYPE_PARAMETER_LIMIT - XR_XIR_TYPE_PARAMETER_BASE) return XR_XIR_BAD_STRUCTURE;
    uint64_t bytes = (uint64_t)parameter_count * sizeof(XrXirType);
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;

    XrXirType *parameters = parameter_count ? xir_compile_alloc(compile_context, (size_t)bytes, &allocation_status) : NULL;
    if (parameter_count && !parameters) {  return allocation_status; }
    for (uint32_t p = 0; p < parameter_count; ++p) parameters[p] = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + p);
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 0; i < from.interface_count && status == XR_XIR_OK; ++i) {

        const XrXirInterfaceApplication *a = &from.interfaces[i], *b = &to.interfaces[i];
        status = constraint_record_identity(from_types,a,to_types,b);
        for (uint32_t p = 0; p < a->argument_count && status == XR_XIR_OK; ++p)
            status = xr_xir_compile_type_substitution_matches_between(budget, from_types, to_types, parameters, parameter_count, a->arguments[p], b->arguments[p]);
    }
    xr_compile_resources_free(parameters);  return status;
}

bool xr_xir_constraint_argument_shape(const XrXirTypes *types, XrXirType type, uint32_t count) {
    if (type == XR_XIR_UNIT || xr_xir_type_is_cell(types, type)) return false;
    uint32_t id = (uint32_t)type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT)
        return id - XR_XIR_TYPE_PARAMETER_BASE < count;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node ? node->parameter_span <= count : type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type) ||
        type == XR_XIR_STRING || type == XR_XIR_JSON_VALUE || type == XR_XIR_NEVER || type == XR_XIR_ERROR || type == XR_XIR_BUFFER_STORAGE;
}
XrXirStatus xr_xir_compile_constraint_structure(const XrXirCompileContext *compile_context, const XrXirTypes *types, XrXirConstraint constraint, uint32_t count) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    if (!budget || (!!constraint.interfaces != !!constraint.interface_count)) return XR_XIR_BAD_STRUCTURE;
    if (constraint.markers & ~XR_XIR_CONSTRAINT_MASK) return XR_XIR_BAD_TYPE;
    if (!(((uint64_t)constraint.interface_count * sizeof(*constraint.interfaces)) <= SIZE_MAX)) return XR_XIR_BUDGET;
    const XrXirInterfaceTable *table = types ? types->interfaces : NULL;
    for (uint32_t i = 0; i < constraint.interface_count; ++i) {
        const XrXirInterfaceApplication *app = &constraint.interfaces[i];
        if (!table || !table->declarations || app->declaration >= table->count ||
            (!!app->arguments != !!app->argument_count)) return XR_XIR_BAD_STRUCTURE;
        if (app->argument_count != table->declarations[app->declaration].parameter_count) return XR_XIR_BAD_TYPE;
        if (!(((uint64_t)app->argument_count * sizeof(*app->arguments)) <= SIZE_MAX))
            return XR_XIR_BUDGET;
        for (uint32_t a = 0; a < app->argument_count; ++a) {
            if (!xr_xir_constraint_argument_shape(types, app->arguments[a], count)) return XR_XIR_BAD_TYPE;
            uint32_t borrowed=0;
            XrXirStatus status=xr_xir_compile_view_type_flags(budget,types,app->arguments[a],&borrowed);
            if (status!=XR_XIR_OK) return status;
            if (borrowed) return XR_XIR_BAD_TYPE;
        }
    }
    return XR_XIR_OK;
}
