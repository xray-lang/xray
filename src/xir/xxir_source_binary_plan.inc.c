/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_binary_plan.inc.c - Syntax adapters and mechanical binary lowering
 */
static bool source_binary_operator(uint32_t operator,XrXirTypedBinaryOperator *operation) {
    switch(operator) {
    case XR_HIR_ADD:*operation=XR_XIR_TYPED_BINARY_ADD;break;
    case XR_HIR_SUBTRACT:*operation=XR_XIR_TYPED_BINARY_SUB;break;
    case XR_HIR_MULTIPLY:*operation=XR_XIR_TYPED_BINARY_MUL;break;
    case XR_HIR_DIVIDE:*operation=XR_XIR_TYPED_BINARY_DIV;break;
    case XR_HIR_REMAINDER:*operation=XR_XIR_TYPED_BINARY_REM;break;
    case XR_HIR_BIT_AND:*operation=XR_XIR_TYPED_BINARY_AND;break;
    case XR_HIR_BIT_OR:*operation=XR_XIR_TYPED_BINARY_OR;break;
    case XR_HIR_BIT_XOR:*operation=XR_XIR_TYPED_BINARY_XOR;break;
    case XR_HIR_SHIFT_LEFT:*operation=XR_XIR_TYPED_BINARY_SHL;break;
    case XR_HIR_SHIFT_RIGHT:*operation=XR_XIR_TYPED_BINARY_SHR;break;
    case XR_HIR_EQUAL:*operation=XR_XIR_TYPED_BINARY_EQ;break;
    case XR_HIR_UNEQUAL:*operation=XR_XIR_TYPED_BINARY_NE;break;
    case XR_HIR_LESS:*operation=XR_XIR_TYPED_BINARY_LT;break;
    case XR_HIR_LESS_EQUAL:*operation=XR_XIR_TYPED_BINARY_LE;break;
    case XR_HIR_GREATER:*operation=XR_XIR_TYPED_BINARY_GT;break;
    case XR_HIR_GREATER_EQUAL:*operation=XR_XIR_TYPED_BINARY_GE;break;
    default:return false;
    }
    return true;
}
static const XrHirDefinition *source_comparison_declaration(SourceContext *ctx, const SourceName *owner) {
    if (!owner) return NULL;
    const XrHirDefinition *definition;
    if (owner->checked_library) {
        if (owner->module >= ctx->tree->view.module_count) return NULL;
        const XrHirDefId scope = ctx->tree->view.modules[owner->module].definition;
        const XrHirDefId id = xr_hir_tree_find(ctx->tree->tree, scope, owner->name, source_text_size(ctx, owner->name));
        if (!id) return NULL;
        definition = &ctx->tree->view.definitions[id - 1];
    } else {
        if (!owner->node) return NULL;
        definition = source_definition(ctx, owner->node);
    }
    return definition->kind == XR_HIR_DEF_STRUCT || definition->kind == XR_HIR_DEF_CLASS ||
        definition->kind == XR_HIR_DEF_ENUM ? definition : NULL;
}
static const XrHirDefinition *source_comparison_owner(SourceContext *ctx, XrXirType type) {
    const XrXirTypeNode *row = xr_xir_type_node(&ctx->types, type);
    if (!row || row->kind != XR_XIR_TYPE_NOMINAL || row->nominal.declaration >= ctx->nominals.count) return NULL;
    return source_comparison_declaration(ctx, ctx->nominal_sources[row->nominal.declaration]);
}
static const SourceName *source_operator_method(SourceContext *ctx, const XrXirTypeNode *owner,
    const XrHirDefinition *target) {
    if (!owner || owner->kind != XR_XIR_TYPE_NOMINAL || owner->nominal.declaration >= ctx->nominals.count)
        return NULL;
    const SourceName *method = NULL;
    if (target->origin) {
        uint32_t item;
        if (xr_hir_items_find_scope(ctx->items, target->module, target->origin, &item))
            method = xr_hir_items_binding(ctx->items, item);
    } else {
        /* An overload has no unique name. Use the same function that the
         * checked outline supplied to the tree before relocation. */
        const SourceName *nominal = ctx->nominal_sources[owner->nominal.declaration];
        if (!nominal || !nominal->checked_library || nominal->module != target->module ||
            !nominal->operators || !target->outline_function) return NULL;
        method = nominal->operators[target->outline_function - 1];
    }
    return method && method->kind == SOURCE_FUNCTION && method->index < ctx->function_count &&
        ctx->identities[method->index].nominal_owner == owner->nominal.declaration + 1 ? method : NULL;
}
#include "xxir_source_derived_comparisons.inc.c"
/* Only a failed expression needs to spell out the available signatures.
 * This reports declarations without choosing or retrying a call. */
static bool source_arithmetic_refusal(SourceContext *ctx, SourceNode *site, uint32_t code,
    XrXirType left, XrXirType right, const char *reason) {
    if (code == XR_HIR_ADD && left == XR_XIR_STRING && right != XR_XIR_STRING) {
        XrXirWitness witness;
        XrXirStatus status = source_stringable_witness(ctx, right, &witness);
        if (status == XR_XIR_OK)
            return source_fail(ctx, site, XR_XIR_BAD_TYPE,
                "E0324: to put a value in a string, use interpolation such as \"x${value}\"");
        if (status != XR_XIR_BAD_TYPE)
            return source_fail(ctx, site, status, "Stringable witness selection failed");
    }
    const bool number = xr_xir_type_is_number(left);
    const XrXirType subject = number ? right : left;
    const XrHirDefinition *owner = source_comparison_owner(ctx, subject);
    if (!owner || !owner->arithmetic)
        return source_fail_types(ctx, site, XR_XIR_BAD_TYPE, reason, left, "and", right);
    const XrXirTypeNode *type = xr_xir_type_node(&ctx->types, subject);
    static const char *const symbols[] = { " + ", " - ", " * ", " / ", " % " };
    char message[sizeof(ctx->diagnostic.message)];
    SourceCollectionText text = {message, 0, sizeof(message) - 1};
    XrValueFormatSink sink = {&text, source_collection_write};
    bool ok = xr_value_format_text(sink, "E0324: no operator for `") && source_type_text(ctx, sink, left, false) &&
        xr_value_format_text(sink, symbols[code]) && source_type_text(ctx, sink, right, false) &&
        xr_value_format_text(sink, "`");
    uint32_t candidates = 0;
    XrXirType other = XR_XIR_UNIT;
    for (uint32_t d = owner->first; d && ok; ) {
        if (!source_request_poll(ctx, site)) return false;
        const XrHirDefinition *decl = &ctx->tree->view.definitions[d - 1];
        d = decl->next;
        if (decl->kind != XR_HIR_DEF_METHOD || decl->operator_code != code + 1) continue;
        const SourceName *method = source_operator_method(ctx, type, decl);
        if (!method) continue;
        const XrXirFunction *function = &ctx->functions[method->index];
        if (function->parameter_count != 2 || xr_xir_type_is_number(function->parameters[0]) != number) continue;
        other = function->parameters[number ? 0 : 1];
        ok = xr_value_format_text(sink, candidates++ ? ", `" : ". Available: `") &&
            source_type_text(ctx, sink, function->parameters[0], false) && xr_value_format_text(sink, symbols[code]) &&
            source_type_text(ctx, sink, function->parameters[1], false) && xr_value_format_text(sink, "`");
    }
    if (ok && candidates == 1 && xr_xir_type_is_number(other) && xr_xir_type_is_number(number ? left : right))
        ok = xr_value_format_text(sink, number ? ". Convert the left operand with `as " : ". Convert the right operand with `as ") &&
            source_type_text(ctx, sink, other, false) && xr_value_format_text(sink, "`");
    message[text.used] = 0;
    return ok ? source_fail(ctx, site, XR_XIR_BAD_TYPE, message) :
        source_fail_types(ctx, site, XR_XIR_BAD_TYPE, reason, left, "and", right);
}
static bool source_binary_check(SourceContext *ctx,SourceNode *site,uint32_t operation,
    XrXirType left,XrXirType right,XrXirTypedBinary *output) {
    XrXirTypedBinaryOperator logical;
    if(!source_binary_operator(operation,&logical))return source_fail(ctx,site,XR_XIR_BAD_STRUCTURE,"unknown arithmetic operator");
    XrXirSourceRange range=source_query_range(ctx,site,NULL);
    XrXirTypedBinaryInput input={.origin={site?source_origin(ctx, site):0,range.module,range.line,range.column,range.end_line,range.end_column},
        .operation=logical,.left=left,.right=right,
        .argument=source_expression_argument(ctx,site)};
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirProofContext proof={&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    XrXirTypedConversionContext context={&ctx->compile,&ctx->types,&proof,ctx->request};
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_binary_check(&context,&input,output,&reason);
    if (status == XR_XIR_OK) return true;
    if (status == XR_XIR_BAD_TYPE && operation == XR_HIR_ADD && ctx->duration_module) {
        const SourceName *duration = source_duration_name(ctx);
        if (duration && ((duration->type == left && xr_xir_type_is_number(right)) ||
            (duration->type == right && xr_xir_type_is_number(left))))
            return source_fail(ctx, site, status, "E0324: a number added to a duration needs a unit, for example 5ms or 5s");
    }
    if (status == XR_XIR_BAD_TYPE && operation >= XR_HIR_EQUAL && operation <= XR_HIR_GREATER_EQUAL) {
        const XrHirDefinition *owner = source_comparison_owner(ctx, left);
        if (owner && left == right) {
            if (operation < XR_HIR_LESS)
                return source_fail(ctx, site, status, "E0324: values of this type cannot be compared with `==`. "
                    "Add '@derive(Eq)' or declare 'operator =='");
            return source_fail_types(ctx, site, status,
                "E0324: this comparison requires 'operator <'", left, NULL, right);
        }
        if (owner && owner->comparisons)
            return source_fail_types(ctx, site, status,
                "E0324: both operands of a comparison must have the same exact type", left, "and", right);
    }
    if (status == XR_XIR_BAD_TYPE && reason && !strcmp(reason, "E0324: this operator does not take values of these types")) {
        if (operation <= XR_HIR_REMAINDER) return source_arithmetic_refusal(ctx, site, operation, left, right, reason);
        return source_fail_types(ctx, site, status, reason, left, "and", right);
    }
    return source_fail(ctx, site, status, reason);
}
/* Arguments stay in source order even for a reversed comparison. */
static bool source_observe_operator(SourceContext *ctx, SourceNode *node, const SourceName *method,
    const XrHirArgument *arguments, uint32_t count) {
    static const char *const comparisons[] = {"==", "!=", "<", "<=", ">", ">="};
    if (!ctx->observe) return true;
    uint32_t code = source_operator(node);
    const char *symbol = code >= XR_HIR_EQUAL && code <= XR_HIR_GREATER_EQUAL ?
        comparisons[code - XR_HIR_EQUAL] : method->name;
    const XrXirSourceRange token = source_query_range(ctx, node, symbol);
    uint32_t *formals = source_alloc(ctx, count, sizeof(*formals));
    if (!formals) return false;
    for (uint32_t side = 0; side < count; ++side) formals[side] = arguments[side].parameter - 1;
    return source_observe_name(ctx, token, method->declaration) && source_observe_call(ctx,
        (XrXirObservedCall){.at = token, .target = method->declaration, .argument_count = count, .formals = formals});
}

static bool source_operator_invoke(SourceContext *ctx, SourceNode *node, const SourceName *method,
    SourceSubstitution substitution, SourceValue *arguments, const XrHirArgument *parameters,
    SourceValue *value) {
    const uint32_t index = method->index, count = ctx->functions[index].parameter_count;
    XrXirType result;
    if (!count || count > 2) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid operator arity");
    if (!source_substitute(ctx, &substitution, ctx->functions[index].result, 0, &result)) return false;
    if (!source_instantiation_prove(ctx, node, (XrXirDeclarationContext){XR_XIR_CONTEXT_FUNCTION, index, 0},
        substitution)) return false;
    SourceCallPlan plan = {.family = SOURCE_CALL_FUNCTION, .function_parameters = ctx->functions[index].parameters,
        .declaration = {.function = index}, .prefix = substitution, .substitution = substitution, .values = arguments};
    if (!source_hir_call_prepare(ctx, node, &plan, count)) return false;
    for (uint32_t p = 0; p < count; ++p) {
        XrXirTypedCallUseInput access = {.kind = XR_XIR_TYPED_CALL_ACCESS, .formal = p, .argument = p,
            .access = XR_CALL_ARG_PLAIN};
        if (!source_hir_call_use(ctx, node, &plan, access, NULL, NULL)) return false;
    }
    XrXirInstruction instruction = {.op = XR_XIR_CALL, .type = result, .immediate = index};
    if (!source_hir_call_commit(ctx, node, &plan, arguments, count, count) ||
        !source_type_arguments(ctx, node, substitution.types, substitution.count, &instruction) ||
        (parameters && !source_observe_operator(ctx, node, method, parameters, count)) ||
        !source_hir_call_group(ctx, plan.signature, instruction, arguments, value)) return false;
    return true;
}

/* A literal pair has no tuple object. Evaluate the two complete lists
 * first, then call the member selectors until a mismatch decides the
 * result. A member can be borrowed even when it cannot be copied. */
static bool source_tuple_comparison(SourceContext *ctx, SourceNode *node, const SourceBinaryForm *form,
    SourceValue *value) {
    const XrHirTreeView *tree = &ctx->tree->view;
    const XrHirCall *call = &tree->calls[node->row.operator_call - 1];
    const uint32_t code = source_operator(node);
    const bool order = code >= XR_HIR_LESS;
    const SourceName *equal = source_tree_name(ctx, tree->library[XR_HIR_LIBRARY_EQUAL]);
    const SourceName *less = order ? source_tree_name(ctx, call->callable) : NULL;
    const uint32_t count = form->left->row.count;
    if (!equal || equal->kind != SOURCE_FUNCTION || equal->index >= ctx->function_count ||
        (order && (!less || less->kind != SOURCE_FUNCTION || less->index >= ctx->function_count)) ||
        count < 2 || count >= UINT32_MAX / 2 ||
        tree->arguments[call->first_argument].parameter == tree->arguments[call->first_argument + 1].parameter)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "tuple comparison lost its parameters");
    SourceValue *pairs = source_recipe_storage(ctx, 2 * count, sizeof(*pairs));
    SourceValue *inputs = source_recipe_storage(ctx, 2 * (count + 1), sizeof(*inputs));
    uint32_t *jumps = source_recipe_storage(ctx, count + 1, sizeof(*jumps));
    if (!pairs || !inputs || !jumps) return false;
    for (uint32_t side = 0; side < 2; ++side) {
        const SourceTupleLiteralForm tuple = source_tuple_literal_form(ctx, side ? form->right : form->left);
        const uint32_t slot = tree->arguments[call->first_argument + side].parameter - 1;
        if (tuple.count < 0 || (uint32_t)tuple.count != count || !tuple.elements || slot > 1)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "tuple comparison lost its members");
        for (uint32_t i = 0; i < count; ++i) {
            SourceValue *member = &pairs[2 * i + slot];
            if (!expression(ctx, tuple.elements[i], member)) return false;
            /* The tuple would have a version of its own. */
            if (xr_xir_type_move_only(&ctx->types, member->type) == XR_XIR_UNIT) source_recipe_hold(ctx, member->id);
        }
    }
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    for (uint32_t i = 0; i <= count; ++i) {
        SourceValue result;
        uint32_t branch = 0;
        if (i == count) {
            bool tied = !order || code == XR_HIR_LESS_EQUAL || code == XR_HIR_GREATER_EQUAL;
            if (!source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_CONST_BOOL, .type = XR_XIR_BOOL,
                .immediate = tied}, &result)) return false;
        } else {
            SourceValue *pair = &pairs[2 * i];
            if (pair[0].type != pair[1].type)
                return source_fail_types(ctx, node, XR_XIR_BAD_TYPE,
                    "E0324: these tuple members have different types", pair[0].type, "and", pair[1].type);
            const SourceSubstitution element = {&pair[0].type, 1};
            /* A closed array of built-in values has the same typed equality
             * here as outside a tuple. Calling the element selector would
             * materialize each row and create a call frame for the walk. */
            if (xr_xir_type_is_array(&ctx->types, pair[0].type) &&
                (uint32_t)xr_xir_comparison_element(&ctx->types, pair[0].type) < XR_XIR_CONSTRUCTED_TYPE_BASE &&
                !xr_xir_comparison_optional_arrays(&ctx->types, pair[0].type)) {
                if (!source_binary_apply(ctx, node, XR_HIR_EQUAL, pair[0], pair[1], &result)) return false;
            } else if (!source_operator_invoke(ctx, node, equal, element, pair, NULL, &result)) return false;
            branch = body->count;
            if (!source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_BRANCH, .type = XR_XIR_UNIT,
                .args = {result.id}, .targets = {0, body->block_count}}, NULL) || !begin_block(ctx)) return false;
            if (order && !source_operator_invoke(ctx, node, less, element, pair, NULL, &result)) return false;
        }
        inputs[2 * i] = (SourceValue){.id = body->current_block.identity, .type = XR_XIR_UNIT};
        inputs[2 * i + 1] = result;
        jumps[i] = body->count;
        if (!source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_JUMP, .type = XR_XIR_UNIT}, NULL)) return false;
        if (i < count) {
            body->recipes[branch].instruction.targets[0] = body->block_count;
            if (!begin_block(ctx)) return false;
        }
    }
    const uint32_t join = body->block_count;
    if (!begin_block(ctx)) return false;
    for (uint32_t i = 0; i <= count; ++i) body->recipes[jumps[i]].instruction.targets[0] = join;
    if (!source_recipe_group(ctx, (XrXirInstruction){.op = XR_XIR_PHI, .type = XR_XIR_BOOL}, inputs,
        2 * (count + 1), value)) return false;
    return code != XR_HIR_UNEQUAL || source_negation(ctx, *value, value);
}

/* Both expressions have been read in source order. Only their values may
 * trade places. The method and its exact parameter mapping came from HIR. */
static bool source_operator_call(SourceContext *ctx, SourceNode *node, SourceValue left, SourceValue right,
    SourceValue *value) {
    const XrHirTreeView *tree = &ctx->tree->view;
    const XrHirCall *call = &tree->calls[node->row.operator_call - 1];
    const XrHirDefinition *target = &tree->definitions[call->callable - 1];
    const XrHirArgument *parameters = &tree->arguments[call->first_argument];
    const bool derived = target->kind == XR_HIR_DEF_FUNCTION;
    const uint32_t code = source_operator(node);
    const bool arithmetic = code <= XR_HIR_REMAINDER || code == XR_HIR_NEGATE;
    const XrXirType subject = arithmetic && xr_xir_type_is_number(left.type) ? right.type : left.type;
    const XrXirTypeNode *owner = xr_xir_type_node(&ctx->types, subject);
    const SourceName *method = derived ? source_tree_name(ctx, call->callable) : source_operator_method(ctx, owner, target);
    if (arithmetic) {
        if (!method || derived || ctx->functions[method->index].parameter_count != node->row.count)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "arithmetic call lost its declared method");
        if (!source_method_receiver_imported(ctx, node, subject, &ctx->identities[method->index])) return false;
        const SourceSubstitution sub = {owner->nominal.arguments, owner->nominal.argument_count};
        SourceValue operands[] = {left, right};
        return source_operator_invoke(ctx, node, method, sub, operands, parameters, value);
    }
    const bool parameter = derived && xr_xir_type_is_parameter(left.type);
    const bool elements = derived && owner && (owner->kind == XR_XIR_TYPE_TUPLE ||
        (source_operator(node) < XR_HIR_LESS && (owner->kind == XR_XIR_TYPE_ARRAY || owner->kind == XR_XIR_TYPE_NULLABLE)));
    if (!method || method->kind != SOURCE_FUNCTION || method->index >= ctx->function_count ||
        (!parameter && !elements && (!owner || owner->kind != XR_XIR_TYPE_NOMINAL)) || left.type != right.type)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "comparison call lost its declared method");
    const uint32_t index = method->index;
    const SourceSubstitution substitution = derived ? (SourceSubstitution){&left.type, 1} :
        (SourceSubstitution){owner->nominal.arguments, owner->nominal.argument_count};
    if (parameter) {
        XrXirDeclarations declarations;
        XrXirModule view = source_module_view(ctx, &declarations);
        XrXirProofContext proof = {&view, {XR_XIR_CONTEXT_FUNCTION, ctx->function, 0}};
        XrXirStatus status = xr_xir_compile_type_markers_prove(&ctx->compile, &proof, left.type,
            source_operator(node) >= XR_HIR_LESS ? XR_XIR_CONSTRAINT_COMPARABLE : XR_XIR_CONSTRAINT_EQUAL);
        if (status != XR_XIR_OK) return source_fail(ctx, node, status, "E0324: this type parameter lacks the comparison");
    } else if (derived && !elements && !source_derived_comparison_arguments(ctx, node, owner, source_operator(node) >= XR_HIR_LESS))
        return false;
    if (!derived && source_operator(node) >= XR_HIR_LESS && substitution.count) {
        const XrHirDefinition *decl = source_comparison_owner(ctx, left.type);
        if (decl && (decl->comparisons & XR_HIR_DERIVES_EQUAL)) {
            if (!source_derived_comparison_arguments(ctx, node, owner, false)) return false;
            if (!source_conditional_fields(ctx, decl, substitution, false, 0))
                return source_fail_types(ctx, node, XR_XIR_BAD_TYPE, "E0358: this order requires 'Equal'",
                    left.type, NULL, left.type);
        }
    }
    if (!parameter && !elements && !source_method_receiver_imported(ctx, node, left.type, &ctx->identities[index]))
        return false;
    SourceValue arguments[2];
    arguments[parameters[0].parameter - 1] = left;
    arguments[parameters[1].parameter - 1] = right;
    if (!source_operator_invoke(ctx, node, method, substitution, arguments, derived ? NULL : parameters, value))
        return false;
    const bool negate = code == XR_HIR_UNEQUAL || (!derived && (code == XR_HIR_LESS_EQUAL || code == XR_HIR_GREATER_EQUAL));
    return !negate || source_negation(ctx, *value, value);
}
static bool source_binary_emit(SourceContext *ctx,const XrXirTypedBinary *node,
    SourceValue left,SourceValue right,SourceValue *value) {
    return source_conversion_emit(ctx,&node->left,&left) && source_conversion_emit(ctx,&node->right,&right) &&
        source_recipe_record(ctx,xr_xir_typed_binary_instruction(node,left.id,right.id),value);
}
static bool source_binary_apply(SourceContext *ctx,SourceNode *node,uint32_t operation,
    SourceValue left,SourceValue right,SourceValue *value) {
    XrXirTypedBinary typed;
    return source_binary_check(ctx,node,operation,left.type,right.type,&typed) && source_binary_emit(ctx,&typed,left,right,value);
}

static bool source_arithmetic_step(SourceContext *ctx, SourceNode *site, SourceValue left, SourceValue *value) {
    SourceValue right;
    if (!expression(ctx, source_child(ctx, site, 1), &right)) return false;
    if (site->row.operator_call && !source_made(site))
        return source_operator_call(ctx, site, left, right, value);
    XrXirTypedBinary binary;
    if (!source_binary_check(ctx, site, source_operator(site), left.type, right.type, &binary)) return false;
    bool folded = false;
    if (source_constant_context(ctx) &&
        !source_constant_binary(ctx, site, &binary, left, right, value, &folded)) return false;
    return folded || source_binary_emit(ctx, &binary, left, right, value);
}
