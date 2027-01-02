/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts_calls.inc.c - Every call that the text writes
 *
 * KEY CONCEPT:
 *   A call has the types of its own parameters, and each written argument the
 *   parameter it goes to.
 */
/* The object that a call runs on, when it runs a method of a declared type. */
static bool facts_receives(const SourceFacts *f, XrHirDefId callable) {
    return facts_def(f, callable)->kind == XR_HIR_DEF_METHOD && facts_signature(f, callable)->receiver;
}
/* The type of the object in front of the dot, or the type that stands there by
 * its name. One that would need type arguments to be a type has none. */
static XrXirSourceType facts_call_owner(SourceFacts *f, XrHirId callee, XrHirDefId place) {
    const XrHirId object = facts_written_child(f, callee, 0);
    const XrHirNode *row = facts_node(f, object);
    if (row->kind == XR_HIR_NODE_TYPE_NAME) return facts_type(f, row->data ? f->view->types[row->data - 1].type : 0, place);
    const XrHirDefId subject = row->kind == XR_HIR_NODE_REFERENCE ? facts_subject(f, row->data) : 0;
    if (facts_def(f, subject)->kind == XR_HIR_DEF_BUILTIN_TYPE) return facts_scalar(facts_text(f, facts_def(f, subject)->name));
    if (facts_is_type(facts_def(f, subject)->kind))
        return facts_type(f, facts_seen_parameters(f, subject) ? 0 : facts_def(f, subject)->value, place);
    return facts_type(f, row->type, place);
}
static void facts_call_parameters(SourceFacts *f, const XrHirCall *call, XrXirSourceType owner, XrHirDefId place,
    const XrNativeMemberDeclaration *member, XrXirSourceCallSignature *output) {
    const uint32_t receives = output->receiver_count, count = call->formal_count - 1;
    /* The function behind a member of a built-in type lists the object itself. */
    const bool listed = member && call->callable;
    const uint32_t extra = listed ? 0 : receives;
    XrXirSourceType *types = facts_take(f, count + extra, sizeof(*types));
    uint32_t *flags = NULL;
    if (extra && types) types[0] = owner;
    for (uint32_t p = 0; types && p < count; ++p)
        types[p + extra] = facts_type(f, f->view->call_types[call->first_formal + p], place);
    const XrHirId node = facts_def(f, call->callable)->node;
    const XrHirDefinition *last = facts_def(f, count && call->callable ? facts_node(f, facts_child(f, node, count + 1))->data : 0);
    const bool rest = last->kind == XR_HIR_DEF_PARAMETER && last->flags & XR_HIR_DEF_REST;
    if (member || rest) flags = facts_take(f, count + extra, sizeof(*flags));
    for (uint32_t p = 0; flags && member && !listed && p < count; ++p)
        flags[p] = (member->parameters[p].optional ? XR_XIR_SOURCE_CALL_OPTIONAL : 0u) |
            (member->parameters[p].variadic ? XR_XIR_SOURCE_CALL_VARIADIC : 0u);
    if (flags && rest) flags[count + extra - 1] |= XR_XIR_SOURCE_CALL_VARIADIC;
    output->parameters = types;
    output->parameter_count = count + extra;
    output->parameter_flags = flags;
    output->result = facts_type(f, f->view->call_types[call->first_formal + count], place);
    output->known = true;
    for (uint32_t p = 0; types && p < output->parameter_count; ++p) output->known &= types[p].known;
    output->known &= output->result.known;
}
/* Every argument says which parameter takes it. Only the first one of those
 * that one parameter takes together has its name. */
static void facts_call_arguments(SourceFacts *f, XrHirId node, const XrHirCall *call, const XrNativeMemberDeclaration *member,
    XrXirSourceCall *output) {
    const uint32_t count = facts_node(f, node)->count ? facts_node(f, node)->count - 1 : 0;
    XrXirSourceArgument *arguments = facts_take(f, count, sizeof(*arguments));
    uint32_t last = 0;
    for (uint32_t a = 0; arguments && a < count; ++a) {
        const XrHirArgument *row = &f->view->arguments[call->first_argument + a];
        const uint32_t parameter = row->parameter;
        const XrHirId value = facts_written_child(f, node, a + 1);
        const bool spread = facts_node(f, value)->kind == XR_HIR_NODE_SPREAD;
        arguments[a].formal = UINT32_MAX;
        if (parameter && parameter != last && !spread) {
            arguments[a].formal = parameter - 1 + output->signature.receiver_count;
            if (!row->label) arguments[a].parameter = facts_parameter_name(f, call, member, parameter - 1);
        }
        if (facts_is_literal(f, value)) {
            arguments[a].line = (int)f->view->spans[value - 1].line;
            arguments[a].column = (int)f->view->spans[value - 1].column;
        }
        last = parameter;
    }
    output->arguments = arguments;
    output->argument_count = count;
    output->argument_binding_known = call->fits && output->signature.known;
}
/* A value that is called has the parameters in its type. */
static void facts_call_value(SourceFacts *f, XrHirTypeId type, XrHirDefId place, XrXirSourceCallSignature *output) {
    const XrXirTypeNode *callable = type ? xr_xir_type_node(f->view->pool, xr_hir_type_of(type)) : NULL;
    if (!callable || callable->kind != XR_XIR_TYPE_CALLABLE) return;
    XrXirSourceType *types = facts_take(f, callable->parameter_count, sizeof(*types));
    for (uint32_t p = 0; types && p < callable->parameter_count; ++p) {
        const XrXirType taken = callable->parameters[p].type;
        const bool lent = xr_xir_type_is_cell(f->view->pool, taken);
        types[p] = facts_type(f, xr_hir_type_id(lent ? xr_xir_cell_element(f->view->pool, taken) : taken), place);
    }
    if (types && callable->flags & XR_XIR_CALLABLE_REST) {
        uint32_t *flags = facts_take(f, callable->parameter_count, sizeof(*flags));
        if (flags) flags[callable->parameter_count - 1] = XR_XIR_SOURCE_CALL_VARIADIC;
        output->parameter_flags = flags;
    }
    output->callable = facts_type(f, type, place);
    output->parameters = types;
    output->parameter_count = callable->parameter_count;
    output->result = facts_type(f, xr_hir_type_id(callable->result), place);
    output->known = output->callable.known;
}
static void facts_call_scope(SourceFacts *f, XrHirDefId place, XrXirSourceCallSignature *output) {
    const XrHirDefId scope = facts_scope(f, place);
    const uint32_t count = facts_seen_parameters(f, scope);
    const char **names = facts_take(f, count, sizeof(*names));
    uint32_t end = count;
    for (XrHirDefId at = scope; names && at; at = facts_def(f, at)->parent) {
        const XrHirSignature *signature = facts_signature(f, at);
        end -= signature->type_parameter_count;
        for (uint32_t p = 0; p < signature->type_parameter_count; ++p)
            names[end + p] = facts_text(f, facts_def(f, signature->first_type_parameter + p)->name);
    }
    output->type_parameters = names;
    output->type_parameter_count = count;
    output->type_parameter_owner = facts_declaration(f, scope);
}
/* The type whose declaration has the method. An object can have one from a
 * class that its own class extends. */
static XrXirSourceType facts_declaring_type(SourceFacts *f, XrHirDefId method, XrXirSourceType owner, XrHirDefId place) {
    const XrHirDefId type = facts_def(f, method)->parent;
    const XrXirTypeNode *node = owner.known ? xr_xir_type_node(f->view->pool, owner.type) : NULL;
    const bool inherits = facts_def(f, type)->kind == XR_HIR_DEF_CLASS && node && node->kind == XR_XIR_TYPE_NOMINAL &&
        f->view->nominals[node->nominal.declaration] != type;
    return inherits ? facts_type(f, facts_def(f, type)->value, place) : owner;
}
/* Operator expressions keep their source order and argument mapping. */
static void facts_operator_call(SourceFacts *f, XrHirId node) {
    const uint32_t reference = f->named[node];
    if (!reference) return;
    const XrHirDefId function = f->functions[node];
    const XrHirCall *call = &f->view->calls[facts_node(f, node)->operator_call - 1];
    XrXirSourceCall made = {.reference = reference - 1, .caller = facts_declaration(f, function), .selection_known = true,
        .module_initializer = !function, .range = FACT_AT(f, references, XrXirSourceReference, reference)->range};
    made.body = made.caller;
    const uint32_t count = facts_node(f, node)->count;
    const XrHirTypeId first = facts_node(f, facts_written_child(f, node, 0))->type;
    const bool reverse = count == 2 && xr_xir_type_is_number(xr_hir_type_of(first));
    const XrXirSourceType owner = facts_type(f,
        reverse ? facts_node(f, facts_written_child(f, node, 1))->type : first, function);
    facts_call_scope(f, function, &made.signature);
    if (call->formal_count) facts_call_parameters(f, call, owner, function, NULL, &made.signature);
    made.signature.owner_type = owner;
    XrXirSourceArgument *arguments = facts_take(f, count, sizeof(*arguments));
    for (uint32_t a = 0; arguments && a < count; ++a) arguments[a].formal = f->view->arguments[call->first_argument + a].parameter - 1;
    made.arguments = arguments;
    made.argument_count = count;
    made.argument_binding_known = made.signature.known;
    XrXirSourceCall *row = facts_row(f, &f->calls, sizeof(*row));
    if (row) *row = made;
}
static void facts_call(SourceFacts *f, uint32_t module, XrHirId node) {
    const XrHirCall *call = &f->view->calls[facts_node(f, node)->data - 1];
    XrHirId callee = facts_written_child(f, node, 0);
    if (facts_node(f, callee)->kind == XR_HIR_NODE_SPECIALIZE) callee = facts_written_child(f, callee, 0);
    const XrHirNode *named = facts_node(f, callee);
    const uint32_t reference = f->named[callee];
    const XrHirDefId function = f->functions[node];
    const bool declared = reference && FACT_AT(f, references, XrXirSourceReference, reference)->access == XR_XIR_SOURCE_CALL;
    XrXirSourceCall made = {.reference = declared ? reference - 1 : UINT32_MAX, .caller = facts_declaration(f, function),
        .range = {.module = module}, .module_initializer = !function};
    made.body = made.caller;
    if (reference) {
        made.range = FACT_AT(f, references, XrXirSourceReference, reference)->range;
        made.selection_known = true;
    }
    const XrHirMemberName *name = named->kind == XR_HIR_NODE_FIELD ? facts_member(f, named->member) : NULL;
    const XrNativeTypeDeclaration *type = name && name->native_type ? xr_native_declaration_by_id(name->native_type) : NULL;
    const XrNativeMemberDeclaration *member = type && name->native && name->native <= type->member_count ?
        &type->members[name->native - 1] : NULL;
    XrHirCall described = *call;
    if (member && !described.callable) described.callable = name->target;
    const bool receives = member ? described.callable && !member->is_static : facts_receives(f, described.callable);
    XrXirSourceType owner = named->kind != XR_HIR_NODE_SUPER ? facts_call_owner(f, callee, function) :
        facts_type(f, facts_def(f, facts_def(f, described.callable)->parent)->value, function);
    if (receives && !member) owner = facts_declaring_type(f, described.callable, owner, function);
    made.signature.receiver_count = receives;
    facts_call_scope(f, function, &made.signature);
    if (!declared) facts_call_value(f, named->type, function, &made.signature);
    else if (described.formal_count) facts_call_parameters(f, &described, owner, function, member, &made.signature);
    if (declared && (member ? !described.callable : facts_def(f, described.callable)->kind == XR_HIR_DEF_METHOD))
        made.signature.owner_type = owner;
    facts_call_arguments(f, node, call, member, &made);
    XrXirSourceCall *row = facts_row(f, &f->calls, sizeof(*row));
    if (row) *row = made;
}
static void facts_calls(SourceFacts *f) {
    for (uint32_t m = 0; m < f->view->module_count; ++m) {
        const XrHirModule *module = &f->view->modules[m];
        for (XrHirId n = module->first_node; facts_has_text(f, m) && n < module->first_node + module->node_count && facts_ok(f); ++n) {
            if (facts_node(f, n)->kind == XR_HIR_NODE_CALL && facts_node(f, n)->data) facts_call(f, m, n);
            if ((facts_node(f, n)->kind == XR_HIR_NODE_BINARY || facts_node(f, n)->kind == XR_HIR_NODE_UNARY) &&
                facts_node(f, n)->operator_call) facts_operator_call(f, n);
        }
    }
}
