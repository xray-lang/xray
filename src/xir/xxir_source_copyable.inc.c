/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_copyable.inc.c - What a signature promises about its type parameters
 *
 * KEY CONCEPT:
 *   A container gives out copies of its parts, so `Array<T>` asks for a copyable
 *   `T`. A signature that names `Array<T>` says so already and the parameter need
 *   not repeat it. The type of an error says the same. Only the signature counts:
 *   a type that is used inside a body or in a private field never adds a promise.
 */
#define SOURCE_COPYABLE_DEPTH 64u
/* Marks in `promised` the parameters that `type` asks to be copyable. With
 * `copied`, the value of `type` itself has to be. */
static bool source_copyable_parameters(SourceContext *ctx, XrXirType type, bool copied, bool *promised,
    uint32_t count, uint32_t depth) {
    const uint32_t id = (uint32_t)type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
        if (copied && id - XR_XIR_TYPE_PARAMETER_BASE < count) promised[id - XR_XIR_TYPE_PARAMETER_BASE] = true;
        return true;
    }
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (!node || !node->parameter_span) return true;
    if (depth > SOURCE_COPYABLE_DEPTH) return source_fail(ctx, NULL, XR_XIR_BUDGET, "this type is nested too deeply");
    if (!source_request_poll(ctx, NULL)) return false;
    /* A message and the result of a task can reach more than one reader. */
    const bool container = node->kind == XR_XIR_TYPE_ARRAY || node->kind == XR_XIR_TYPE_SET || node->kind == XR_XIR_TYPE_MAP ||
        node->kind == XR_XIR_TYPE_TASK || xr_xir_type_kind_is_channel_endpoint(node->kind);
    if (node->kind == XR_XIR_TYPE_NOMINAL) {
        const XrXirNominalDeclaration *declared = &ctx->nominals.declarations[node->nominal.declaration];
        for (uint32_t a = 0; a < node->nominal.argument_count; ++a) {
            const bool asked = declared->constraints && a < declared->parameter_count &&
                declared->constraints[a].markers & XR_XIR_CONSTRAINT_COPYABLE;
            if (!source_copyable_parameters(ctx, node->nominal.arguments[a],
                    asked || (copied && declared->kind != XR_XIR_NOMINAL_CLASS), promised, count, depth + 1)) return false;
        }
        return true;
    }
    const bool inside = container || (copied && (node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_TUPLE ||
        node->kind == XR_XIR_TYPE_UNION || node->kind == XR_XIR_TYPE_DATA_UNION));
    for (uint32_t p = 0; p < node->parameter_count && node->parameters; ++p)
        if (!source_copyable_parameters(ctx, node->parameters[p].type, inside, promised, count, depth + 1)) return false;
    return source_copyable_parameters(ctx, node->element, inside, promised, count, depth + 1) &&
        source_copyable_parameters(ctx, node->result, inside, promised, count, depth + 1);
}
/* An error and the value of an Atomic are copied for whoever reads them. */
static bool source_says_copyable(const XrXirConstraint *constraint) {
    return constraint->markers & (XR_XIR_CONSTRAINT_COPYABLE | XR_XIR_CONSTRAINT_ERROR | XR_XIR_CONSTRAINT_ATOMIC_VALUE |
        XR_XIR_CONSTRAINT_ATOMIC_NUMBER | XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN | XR_XIR_CONSTRAINT_INTEGER |
        XR_XIR_CONSTRAINT_CLASS);
}
/* Adds the promises to a list of constraints. The list may belong to the type
 * around a method, so the method gets a list of its own. */
static const XrXirConstraint *source_copyable_constraints(SourceContext *ctx, const XrXirConstraint *constraints,
    const bool *promised, uint32_t count) {
    uint32_t added = 0;
    for (uint32_t p = 0; p < count; ++p)
        added += promised[p] && !source_says_copyable(&constraints[p]);
    if (!added) return constraints;
    XrXirConstraint *extended = source_alloc(ctx, count, sizeof(*extended));
    for (uint32_t p = 0; extended && p < count; ++p) {
        extended[p] = constraints[p];
        if (promised[p] && !source_says_copyable(&constraints[p])) extended[p].markers |= XR_XIR_CONSTRAINT_COPYABLE;
    }
    return extended;
}
static bool source_function_copyable(SourceContext *ctx, uint32_t index) {
    XrXirGeneric *generic = &ctx->generics[index];
    const XrXirFunction *function = &ctx->functions[index];
    const uint32_t count = generic->parameter_count;
    if (!count) return true;
    bool *promised = source_alloc(ctx, count, sizeof(*promised));
    if (!promised || !source_copyable_parameters(ctx, function->result, false, promised, count, 0) ||
        !source_copyable_parameters(ctx, function->error_type, true, promised, count, 0)) return false;
    for (uint32_t p = 0; p < function->parameter_count; ++p)
        if (!source_copyable_parameters(ctx, function->parameters[p], false, promised, count, 0)) return false;
    generic->constraints = source_copyable_constraints(ctx, generic->constraints, promised, count);
    if (!generic->constraints) return false;
    const uint32_t declaration = ctx->bodies[index].declaration;
    XrXirSourceDeclaration *record = declaration ? (XrXirSourceDeclaration *)&ctx->query.declarations[declaration - 1] : NULL;
    if (record && record->generic_parameter_count == count) record->generic_constraints = generic->constraints;
    source_retire_array(ctx, promised);
    return true;
}
/* A method of an interface promises for its own parameters. What it asks of a
 * parameter of the interface has to be written on the interface. */
static bool source_interface_method_copyable(SourceContext *ctx, uint32_t interface, uint32_t member) {
    const XrXirInterfaceDeclaration *owner = &ctx->interfaces.declarations[interface];
    XrXirInterfaceMethod *method = (XrXirInterfaceMethod *)&owner->methods[member];
    const uint32_t outer = owner->parameter_count, own = method->own_parameter_count, count = outer + own;
    const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types, method->signature);
    if (!own || !signature) return true;
    bool *promised = source_alloc(ctx, count, sizeof(*promised));
    if (!promised || !source_copyable_parameters(ctx, signature->result, false, promised, count, 0) ||
        !source_copyable_parameters(ctx, signature->element, true, promised, count, 0)) return false;
    for (uint32_t p = 0; p < signature->parameter_count; ++p)
        if (!source_copyable_parameters(ctx, signature->parameters[p].type, false, promised, count, 0)) return false;
    method->constraints = source_copyable_constraints(ctx, method->constraints, promised + outer, own);
    if (!method->constraints) return false;
    const uint32_t declaration = ctx->interface_member_declarations[interface] ? ctx->interface_member_declarations[interface][member] : 0;
    XrXirSourceDeclaration *record = declaration ? (XrXirSourceDeclaration *)&ctx->query.declarations[declaration - 1] : NULL;
    for (uint32_t p = 0; p < outer; ++p) promised[p] = false;
    if (record && record->generic_parameter_count == count)
        record->generic_constraints = source_copyable_constraints(ctx, record->generic_constraints, promised, count);
    source_retire_array(ctx, promised);
    return ctx->diagnostic.status == XR_XIR_OK;
}
/* The promises of the functions before `end` and of every interface. A body, a
 * default argument and a witness read them later. */
static bool source_signatures_copyable(SourceContext *ctx, uint32_t end) {
    for (uint32_t f = 0; f < end; ++f)
        if (ctx->bodies[f].node && !ctx->bodies[f].checked_library && !source_function_copyable(ctx, f)) return false;
    for (uint32_t i = 0; i < ctx->interfaces.count; ++i)
        for (uint32_t m = 0; m < ctx->interfaces.declarations[i].method_count; ++m)
            if (!source_interface_method_copyable(ctx, i, m)) return false;
    ctx->signatures_promised = true;
    return ctx->diagnostic.status == XR_XIR_OK;
}
