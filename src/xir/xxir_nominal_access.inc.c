#include "xxir_native_opaque.h"
/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_nominal_access.inc.c - Declaration-bound field and construction authority
 */
#include "xxir_path_prelude.h"

/* A callable can carry a JSON prelude enum even when the consumer never
 * spells JSON. This grants type visibility only, after ordinary declaration
 * admission has established a unique owner and canonical ordinal table. */
static bool json_prelude_enum_type(const XrXirNominalIdentity *identity) {
    if (identity->kind != XR_XIR_NOMINAL_ENUM || identity->exported != 1 || identity->arity ||
        identity->field_count || identity->flags || identity->parent || identity->native.native_id ||
        !identity->variants || !xir_path_prelude_literal(identity->module, xir_json_types_canonical))
        return false;

    for (size_t index = 0; index < sizeof(xir_json_enums) / sizeof(*xir_json_enums); ++index) {
        const XirPreludeEnum *schema = &xir_json_enums[index];
        if (!xir_path_prelude_literal(identity->name, schema->name)) continue;
        if (identity->variant_count != schema->variant_count) return false;
        for (uint32_t variant = 0; variant < identity->variant_count; ++variant) {
            const XrXirNominalVariant *row = &identity->variants[variant];
            if (row->field_count || !xir_path_prelude_literal(row->name, schema->variants[variant]))
                return false;
        }
        return true;
    }
    return false;
}

/* A direct import may expose an already-public nominal as the exact result
 * of its public top-level function. Only the type and public reads travel
 * with that value. Its constructor, mutation and module bindings stay with
 * their declaration owner and ordinary direct imports. */
static XrXirStatus result_access_step(XirResultAccess *search) {
    if (!search->remaining) return XR_XIR_BUDGET;
    --search->remaining;
    return xir_receive_step(search->control, &search->rows);
}

static XrXirStatus result_import_edge(XirResultAccess *search,
    const XrXirSourceModule *source, uint32_t target) {
    if (source->dependency_count && !source->dependencies) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = 0; i < source->dependency_count; ++i) {
        XrXirStatus status = result_access_step(search);
        if (status != XR_XIR_OK) return status;
        if (source->dependencies[i] == target) return XR_XIR_OK;
    }
    return XR_XIR_BAD_TYPE;
}

static XrXirStatus result_signature_access(const XrXirModule *module, uint32_t caller,
    uint32_t owner, XrXirType type, uint32_t row, XirResultAccess *search) {
    XrXirStatus status = result_access_step(search);
    if (status != XR_XIR_OK) return status;
    const XrXirDeclarations *scope = module->declarations;
    const XrXirFunctionIdentity *id = &scope->functions[row];
    if (module->functions[row].result != type || id->exported != 1 || id->module == caller ||
        id->module == owner || id->module >= scope->module_count || id->nominal_owner ||
        id->method_kind != XR_XIR_NON_MEMBER || id->cleanup_owner || id->capture_owner ||
        id->test_role || id->member_access != XR_XIR_MEMBER_PUBLIC) return XR_XIR_BAD_TYPE;
    status = result_import_edge(search, &scope->modules[caller], id->module);
    if (status != XR_XIR_OK) return status;
    return result_import_edge(search, &scope->modules[id->module], owner);
}

static XrXirStatus imported_function_returns(const XrXirModule *module, uint32_t caller,
    uint32_t owner, XrXirType type, XirResultAccess *search) {
    if (!search || !module->functions) return XR_XIR_BAD_TYPE;
    XrXirStatus status = xir_receive_poll(search->control);
    if (status != XR_XIR_OK) return status;
    uint32_t *hint = &search->hints[(caller ^ (uint32_t)type) % 16u];
    if (*hint && *hint <= module->function_count) {
        status = result_signature_access(module, caller, owner, type, *hint-1, search);
        if (status != XR_XIR_BAD_TYPE) return status;
    }
    for (uint32_t row = 0; row < module->function_count; ++row) {
        status = result_signature_access(module, caller, owner, type, row, search);
        if (status == XR_XIR_OK) *hint = row + 1;
        if (status != XR_XIR_BAD_TYPE) return status;
    }
    return XR_XIR_BAD_TYPE;
}

XR_FUNC XrXirStatus xir_nominal_result_access(const XrXirCompileContext *compile_context,
    const XrXirModule *module, uint32_t function, XrXirType type, uint32_t field,
    XrXirNominalAccess access, XirResultAccess *search) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;

    if (!module || !module->declarations || !module->types || !module->types->nominals ||
        !module->declarations->modules || !module->declarations->functions ||
        function >= module->function_count ||
        access < XR_XIR_NOMINAL_CONSTRUCT || access > XR_XIR_NOMINAL_TYPE ||
        ((access == XR_XIR_NOMINAL_CONSTRUCT || access == XR_XIR_NOMINAL_TYPE) && field)) return XR_XIR_BAD_STRUCTURE;
    const XrXirDeclarations *scope = module->declarations;
    const XrXirFunctionIdentity *caller = &scope->functions[function];
    if (caller->module >= scope->module_count || (scope->modules[caller->module].dependency_count &&
        !scope->modules[caller->module].dependencies)) return XR_XIR_BAD_STRUCTURE;
    const XrXirNominalTable *table = module->types->nominals;
    const XrXirTypeNode *node = xr_xir_type_node(module->types,type);
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL) return XR_XIR_BAD_TYPE;
    uint32_t declaration=node->nominal.declaration;
    if (declaration>=table->count) return XR_XIR_BAD_TYPE;
    XrXirNominalIdentity identity;
    if (table->declarations) {
        const XrXirNominalDeclaration *d = &table->declarations[declaration];
        identity = (XrXirNominalIdentity) {d->module, d->name, d->exported, d->parameter_count, NULL, d->field_count, d->kind, d->variants, d->variant_count, d->flags, d->native,d->parent};
    } else identity = table->identities[declaration];
    uint32_t declaring_module = UINT32_MAX;
    for (uint32_t m = 0; m < scope->module_count; ++m) {
        const XrXirSourceModule *candidate = &scope->modules[m];

        if (candidate->name_length == identity.module.length &&
            !memcmp(candidate->name, identity.module.bytes, identity.module.length)) { declaring_module = m; break; }
    }
    if (declaring_module == UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
    if (declaring_module != caller->module) {
        if (!identity.exported && !xr_xir_module_same_scope(scope, caller->module, declaring_module)) return XR_XIR_BAD_TYPE;

        /* A public signature can carry the governed UTF-8 error even when the
         * caller has no direct reference to its prelude owner. */
        if (!xr_xir_imports_type(scope,caller->module,declaring_module,XR_XIR_BIND_NOMINAL,declaration) &&
            !(access == XR_XIR_NOMINAL_TYPE && (xr_xir_nominal_native_utf8_error(&identity) ||
                json_prelude_enum_type(&identity) ||
                xir_path_prelude_type(scope, table, declaration)))) {
            if (!identity.exported || identity.native.native_id ||
                (identity.kind != XR_XIR_NOMINAL_STRUCT && identity.kind != XR_XIR_NOMINAL_CLASS) ||
                (access != XR_XIR_NOMINAL_TYPE && access != XR_XIR_NOMINAL_READ)) return XR_XIR_BAD_TYPE;
            XrXirStatus status = imported_function_returns(module, caller->module, declaring_module, type, search);
            if (status != XR_XIR_OK) return status;
        }
    }
    if (access == XR_XIR_NOMINAL_TYPE) return XR_XIR_OK;
    if(xir_native_opaque_nominal(identity.native.native_id) && access!=XR_XIR_NOMINAL_READ)
        return XR_XIR_BAD_TYPE;
    if (access == XR_XIR_NOMINAL_CONSTRUCT && identity.kind == XR_XIR_NOMINAL_STRUCT &&
        (identity.flags & XR_XIR_NOMINAL_MODULE_LITERAL) && !xr_xir_module_same_scope(scope, caller->module, declaring_module))
        return XR_XIR_BAD_TYPE;
    if (access != XR_XIR_NOMINAL_CONSTRUCT && field >= identity.field_count) return XR_XIR_BAD_STRUCTURE;
    uint32_t first = access == XR_XIR_NOMINAL_CONSTRUCT ? 0 : field;
    uint32_t end = access == XR_XIR_NOMINAL_CONSTRUCT ? identity.field_count : field + 1;
    for (uint32_t f = first; f < end; ++f) {

        uint32_t flags = table->declarations ? table->declarations[declaration].fields[f].flags : identity.fields[f].flags;
        if ((flags & (XR_XIR_FIELD_PRIVATE | XR_XIR_FIELD_PROTECTED)) && caller->nominal_owner != declaration + 1)
            return XR_XIR_BAD_TYPE;
        if (access == XR_XIR_NOMINAL_WRITE && !(flags & XR_XIR_FIELD_MUTABLE)) return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xr_xir_compile_nominal_access(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t function, XrXirType type, uint32_t field,
    XrXirNominalAccess access) {
    return xir_nominal_result_access(context, module, function, type, field, access, NULL);
}

#include "xxir_buffer_storage_auth.h"
static XrXirStatus type_access_edge(const XrXirTypes *types, XrXirType type,
    uint32_t earlier, unsigned char *pending,bool storage_scope) {


    if (type==XR_XIR_BUFFER_STORAGE && !storage_scope) return XR_XIR_BAD_TYPE;
    if (!xr_xir_type_node(types, type)) return XR_XIR_OK;
    uint32_t index = (uint32_t) type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (index >= earlier) return XR_XIR_BAD_TYPE;
    return xir_type_pending_mark(pending,index);
}
XR_FUNC XrXirStatus xir_type_result_access(const XrXirCompileContext *compile_context, const XrXirModule *module, uint32_t function, XrXirType type, XirTypeScratch *scratch, XirResultAccess *search) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!xir_compile_context_valid(compile_context) || !scratch ||
        scratch->resources!=compile_context->resources) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *remaining = &compile_state;
    if (!module || !remaining || function >= module->function_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirTypes *types = module->types;
    bool storage_scope=xir_buffer_storage_scope(module->declarations,function);
    if (type==XR_XIR_BUFFER_STORAGE && !storage_scope) return XR_XIR_BAD_TYPE;
    if (!types || !xr_xir_type_node(types, type)) return XR_XIR_OK;
    uint32_t count = (uint32_t) type - XR_XIR_CONSTRUCTED_TYPE_BASE + 1;
    unsigned char *pending = xir_type_scratch_pending(compile_context, scratch, count, &allocation_status);
    if (!pending) {  return allocation_status; }
    XrXirStatus status=xir_type_pending_mark(pending,count-1);
    uint32_t at=count;
    while (at && status==XR_XIR_OK) {
        uint32_t i=0; bool found=false;
        status=xir_type_pending_next(pending,&at,&i,&found);
        if (status!=XR_XIR_OK || !found) break;
        const XrXirTypeNode *node = &types->nodes[i];
        if (node->kind == XR_XIR_TYPE_NOMINAL) {
            status = xir_nominal_result_access(remaining, module, function, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+i), 0, XR_XIR_NOMINAL_TYPE, search);
            for (uint32_t a = 0; a < node->nominal.argument_count && status == XR_XIR_OK; ++a)
                status = type_access_edge(types, node->nominal.arguments[a], i, pending,storage_scope);
        } else if (node->kind == XR_XIR_TYPE_CALLABLE || node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind==XR_XIR_TYPE_DATA_UNION) {
            if (node->kind == XR_XIR_TYPE_CALLABLE) {
                status = type_access_edge(types, node->result, i, pending,storage_scope);
                if (status == XR_XIR_OK) status = type_access_edge(types, node->element, i, pending,storage_scope);
            }
            for (uint32_t p = 0; p < node->parameter_count && status == XR_XIR_OK; ++p)
                status = type_access_edge(types, node->parameters[p].type, i, pending,storage_scope);
        } else if (node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_TASK || node->kind == XR_XIR_TYPE_ITERATOR) {
            status = type_access_edge(types, node->element, i, pending,storage_scope);
            if (status == XR_XIR_OK) status = type_access_edge(types, node->result, i, pending,storage_scope);
        } else if (node->kind == XR_XIR_TYPE_FIXED_ARRAY || node->kind == XR_XIR_TYPE_ARRAY || node->kind == XR_XIR_TYPE_SET || node->kind == XR_XIR_TYPE_CELL ||
                   node->kind == XR_XIR_TYPE_SLICE || (node->kind == XR_XIR_TYPE_MUT_SLICE || node->kind == XR_XIR_TYPE_ITERATOR || xr_xir_type_kind_is_channel_endpoint(node->kind) ||
                   node->kind == XR_XIR_TYPE_PTR || node->kind == XR_XIR_TYPE_MUT_PTR) ||
                   node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_ATOMIC || node->kind == XR_XIR_TYPE_TASK)
            status = type_access_edge(types, node->element, i, pending,storage_scope);
        else status = XR_XIR_BAD_TYPE;
    }
    return status;
}

XR_FUNC XrXirStatus xr_xir_compile_type_access_scratch(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t function, XrXirType type, XirTypeScratch *scratch) {
    return xir_type_result_access(context, module, function, type, scratch, NULL);
}

XR_FUNC XrXirStatus xr_xir_compile_type_access(const XrXirCompileContext *compile_context,
    const XrXirModule *module, uint32_t function, XrXirType type) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XirTypeScratch scratch={compile_context->resources,NULL,0};
    XrXirStatus status=xr_xir_compile_type_access_scratch(compile_context,module,function,type,&scratch);
    xir_type_scratch_free(&scratch);return status;
}
