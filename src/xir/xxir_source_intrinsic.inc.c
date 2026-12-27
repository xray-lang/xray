/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_intrinsic.inc.c - Built-in functions that are one instruction
 *
 * KEY CONCEPT:
 *   A direct call of `len` or `assert` needs no function. The query keeps one
 *   declaration for the name, made at its first use.
 */
#include "xxir_core_source_identity.h"

static uint32_t source_intrinsic_declaration(SourceContext *ctx, const XrCoreIntrinsicDesc *descriptor,
    XrXirType result, uint32_t parameter_count) {
    uint32_t *known = &ctx->intrinsic_declarations[descriptor->id];
    if (*known) return *known;
    XrXirSourceQueryModule *modules = source_query_append(ctx, ctx->query.modules,
        &ctx->query.module_count, &ctx->query_module_capacity, sizeof(*modules));
    if (!modules) return 0;
    ctx->query.modules = modules;
    /* Core identity has no source-position/content-hash claim in this snapshot. */
    modules[ctx->query.module_count - 1] = (XrXirSourceQueryModule) {XIR_CORE_INSTRUCTION_MODULE, NULL, {{0}}};
    SourceName symbol = {.name = source_owned_text(ctx, descriptor->source_name)};
    if (!symbol.name || !source_query_declare(ctx, &symbol, XR_XIR_SOURCE_INTRINSIC, 0,
        (XrXirSourceRange) {ctx->query.module_count - 1, 0, 0, 0, 0})) return 0;
    XrXirSourceType *parameters = source_alloc(ctx, parameter_count, sizeof(*parameters));
    if (!parameters) return 0;
    XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[symbol.declaration - 1];
    record->native_identity = (uint32_t) descriptor->id;
    record->exported = true;
    record->type = (XrXirSourceType) {result, 0, true};
    record->parameters = parameters;
    record->parameter_count = parameter_count;
    return *known = symbol.declaration;
}

/* What an editor shows for the call: the declared parameters, and the one that
 * each written argument fills. */
static bool source_assert_observe(SourceContext *ctx, uint32_t declaration, const uint32_t *formals, uint32_t count) {
    if (!ctx->call_observations) return true;
    XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[declaration - 1];
    XrXirSourceType *types = source_alloc(ctx, 2, sizeof(*types));
    const char **names = source_alloc(ctx, 2, sizeof(*names));
    uint32_t *modes = source_alloc(ctx, 2, sizeof(*modes)), *filled = source_alloc(ctx, count, sizeof(*filled));
    if (!types || !names || !modes || !filled) return false;
    names[0] = source_owned_text(ctx, "cond");
    names[1] = source_owned_text(ctx, "msg");
    if (!names[0] || !names[1]) return false;
    types[0] = source_query_type(ctx, XR_XIR_BOOL);
    types[1] = source_query_type(ctx, XR_XIR_STRING);
    modes[0] = modes[1] = XR_PARAM_READ;
    for (uint32_t i = 0; i < count; ++i) filled[i] = formals[i];
    record->parameters = types;
    record->parameter_names = names;
    record->parameter_modes = modes;
    XrXirSourceCall *observed = (XrXirSourceCall *) &ctx->calls.items[ctx->calls.count - 1];
    observed->signature = (XrXirSourceCallSignature) {.parameters = types, .parameter_count = 2,
        .result = source_query_type(ctx, XR_XIR_UNIT), .known = true};
    observed->argument_formals = filled;
    observed->argument_count = count;
    observed->argument_binding_known = true;
    return true;
}

/* Arguments run in the order that they are written, named or not. */
static bool source_assert(SourceContext *ctx, SourceNode *node, const SourceCallExprForm *call,
    const XrCoreIntrinsicDesc *descriptor, SourceValue *value) {
    if (call->arg_count < 1 || call->arg_count > 2 || call->type_arg_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "assert takes a bool and a string");
    SourceValue operands[2];
    bool given[2] = {false, false};
    uint32_t formals[2] = {0, 0};
    for (int i = 0; i < call->arg_count; ++i) {
        const char *label = call->arg_labels ? call->arg_labels[i].name : NULL;
        const int slot = label ? source_text_same(ctx, node, label, "msg") : i;
        if (!source_argument_name(ctx, node, call->arg_labels, i, slot ? "msg" : "cond")) return false;
        const XrXirType type = slot ? XR_XIR_STRING : XR_XIR_BOOL;
        if (ctx->diagnostic.status != XR_XIR_OK || !source_expression(ctx, call->arguments[i],
            (SourceExpectedType) {true, type, false}, &operands[slot])) return false;
        if (given[slot] || operands[slot].type != type || (call->arg_accesses && call->arg_accesses[i] != XR_CALL_ARG_PLAIN))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "assert takes a bool and a string");
        given[slot] = true;
        formals[i] = (uint32_t) slot;
    }
    if (!given[1] && !source_string_literal(ctx, node, "", 0, &operands[1])) return false;
    const uint32_t declaration = given[0] ? source_intrinsic_declaration(ctx, descriptor, XR_XIR_UNIT, 2) : 0;
    *value = (SourceValue) {.type = XR_XIR_UNIT};
    return declaration && source_recipe_record(ctx, (XrXirInstruction) {.op = XR_XIR_ASSERT_CONDITION,
        .type = XR_XIR_UNIT, .args = {operands[0].id, operands[1].id}}, NULL) &&
        source_query_target_token_reference(ctx, call->callee, declaration, XR_XIR_SOURCE_CALL) &&
        source_assert_observe(ctx, declaration, formals, (uint32_t) call->arg_count);
}
