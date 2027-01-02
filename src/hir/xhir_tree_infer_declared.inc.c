/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_declared.inc.c - The types of all that is written, for readers of the tree
 *
 * KEY CONCEPT:
 *   Bodies ask only for the types they need. Whoever shows a program needs all
 *   it says, also where nothing uses it or where a body has a mistake.
 */

/* A test and what runs around it fail with an error that they do not declare. */
static bool runs_for_test(HirTyper *t, const XrHirSignature *signature) {
    for (uint32_t a = 0; a < signature->attribute_count; ++a) {
        const uint32_t kind = HIR_ROWS(ATTRIBUTES, XrHirAttribute)[signature->first_attribute + a].kind;
        if (kind >= ATTR_TEST && kind <= ATTR_AFTER_ALL)
            return true;
    }
    return false;
}
static void keep_declared_error(HirTyper *t, XrHirDefId callable) {
    const uint32_t row = def_at(t, callable)->signature;
    if (!row)
        return;
    const XrHirSignature signature = HIR_ROWS(SIGNATURES, XrHirSignature)[row - 1];
    XrHirTypeId error = error_type(t, signature.throws_type);
    if (error && runs_for_test(t, &signature)) {
        const XrXirType members[] = {xr_hir_type_of(error), xr_hir_type_of(prelude_type(t, "TestFailure", NULL, 0))};
        error = xr_hir_pool_union(t->tree, XR_XIR_TYPE_UNION, members, 2);
    }
    HIR_ROWS(SIGNATURES, XrHirSignature)[row - 1].error = error;
}

/* A declaration of a name that stands for a type, holds a value, or runs. */
static void keep_declared_type(HirTyper *t, XrHirDefId definition) {
    const XrHirDefinition row = *def_at(t, definition);
    switch ((XrHirDefKind)row.kind) {
    case XR_HIR_DEF_CLASS: case XR_HIR_DEF_STRUCT: case XR_HIR_DEF_ENUM: {
        XrHirTypeId type = self_type(t, definition);
        def_at(t, definition)->value = type;
        break;
    }
    case XR_HIR_DEF_ALIAS: {
        XrHirTypeId type = written_type(t, row.type);
        def_at(t, definition)->value = type;
        break;
    }
    case XR_HIR_DEF_FUNCTION: case XR_HIR_DEF_METHOD: case XR_HIR_DEF_CONSTRUCTOR:
        keep_declared_error(t, definition);
        break;
    case XR_HIR_DEF_FIELD: case XR_HIR_DEF_VARIANT: case XR_HIR_DEF_PARAMETER:
    case XR_HIR_DEF_RECEIVER: case XR_HIR_DEF_BINDING:
        (void)value_type(t, definition);
        break;
    default: break;
    }
}

/* The type that parameter `at` of a call has there, or zero. */
static XrHirTypeId formal_type(HirTyper *t, const XrHirCall *call, const HirBinder *binder, uint32_t at) {
    const HirParameters parameters = parameters_of(t, call->callable);
    XrHirTypeId declared = value_type(t, node_at(t, parameters.nodes[at])->data);
    return binder->count ? substitute_with(t, declared, binder) : declared;
}

/* What the call of a member of a built-in type runs on, or zero. */
static XrHirTypeId native_receiver(HirTyper *t, XrHirId callee) {
    const XrHirId object = child_of(t, callee, 0);
    const XrHirNode *row = node_at(t, object);
    if (row->kind == XR_HIR_NODE_TYPE_NAME)
        return written_type(t, row->data);
    const XrHirDefId named = named_builtin(t, object);
    return named ? applied_type(t, named, NULL, 0) : row->type;
}

/* A call names what it runs by a declaration, or by a member of a built-in type
 * that no function of the library carries out. An operator can be one too. */
static void keep_call(HirTyper *t, XrHirId node, uint32_t row) {
    XrHirCall call = HIR_ROWS(CALLS, XrHirCall)[row - 1];
    const XrHirId callee = child_of(t, node, 0);
    const XrHirMemberName *named = node_at(t, callee)->kind == XR_HIR_NODE_FIELD ? member_row(t, callee) : NULL;
    if (!call.callable && named && named->native_type)
        call.callable = named->target;
    const XrNativeMemberDeclaration *member = NULL;
    if (named && named->native_type && !call.callable) {
        const XrNativeTypeDeclaration *type = xr_native_declaration_by_id(named->native_type);
        member = type && named->native && named->native <= type->member_count ? &type->members[named->native - 1] : NULL;
        XR_DCHECK(!member || member->id == named->native, "members stand in the order of their ids");
    }
    if (!member && !call.callable)
        return;
    const uint32_t count = member ? member->parameter_count : parameters_of(t, call.callable).count;
    HirBinder binder = {.count = call.type_count <= HIR_BINDER_LIMIT ? call.type_count : 0};
    if (binder.count)
        memcpy(binder.with, HIR_ROWS(CALL_TYPES, XrHirTypeId) + call.first_type, binder.count * sizeof(*binder.with));
    const XrHirTypeId self = member ? native_receiver(t, callee) : 0;
    if (!open_formals(t, row, count))
        return;
    const uint32_t first = HIR_ROWS(CALLS, XrHirCall)[row - 1].first_formal;
    for (uint32_t p = 0; p < count && healthy(t); ++p) {
        XrHirTypeId type = member ? declared_type(t, self, 0, member->parameters[p].type) : formal_type(t, &call, &binder, p);
        HIR_ROWS(CALL_TYPES, XrHirTypeId)[first + p] = type;
    }
    HIR_ROWS(CALL_TYPES, XrHirTypeId)[first + count] = node_at(t, node)->type;
}

/* After every body is read: what stands in the program but decided nothing. */
static void keep_written_types(HirTyper *t) {
    for (XrHirDefId d = 1; d <= HIR_COUNT(DEFINITIONS) && healthy(t); ++d) {
        if (def_at(t, d)->module >= HIR_COUNT(MODULES))
            continue;
        t->here.module = def_at(t, d)->module;
        keep_declared_type(t, d);
    }
    for (uint32_t m = 0; m < HIR_COUNT(MODULES) && healthy(t); ++m) {
        const XrHirModule module = HIR_ROWS(MODULES, XrHirModule)[m];
        t->here.module = m;
        for (uint32_t i = 0; i < module.type_count && healthy(t); ++i) {
            if (syntax_at(t, module.first_type + i)->kind == XR_HIR_SYNTAX_MENTION)
                continue;
            XrHirTypeId type = written_type(t, module.first_type + i);
            HIR_ROWS(TYPES, XrHirTypeSyntax)[module.first_type + i - 1].type = type;
        }
        for (uint32_t i = 0; i < module.node_count && healthy(t); ++i) {
            const XrHirNode *row = node_at(t, module.first_node + i);
            const uint32_t call = row->kind == XR_HIR_NODE_CALL ? row->data :
                (row->kind == XR_HIR_NODE_BINARY || row->kind == XR_HIR_NODE_UNARY) ? row->operator_call : 0;
            if (call)
                keep_call(t, module.first_node + i, call);
        }
    }
}
