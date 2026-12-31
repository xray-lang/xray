/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_closure_parameters.inc.c - Callable modes on authentic parameters
 *
 * KEY CONCEPT:
 *   A ref parameter names the caller's Cell while queries expose its element.
 *   Contextual modes do not invent source tokens or capture authority.
 */
static bool closure_parameters(SourceContext *ctx, SourceNode *node, const SourceCaptureScan *scan,
    XrXirCallableParameter *parameters, const XrXirTypeNode *context) {
    if (!source_capture_parameters(ctx, node, scan)) return false;
    uint32_t scope=0;
    if(!xr_hir_items_find_scope(ctx->items,ctx->module,source_origin(ctx, node),&scope))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"closure parameter scope was not reserved");
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceFunctionDeclForm decl = source_function_decl_form(ctx, node);
    if(!source_move_parameters(ctx,ctx->function,decl.params,(uint32_t)decl.param_count,scan->count))return false;
    for (int i = 0; i < decl.param_count; ++i) {
        SourceParameter *param = decl.params[i];
        XrXirType type;
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if ((source_parameter_form(ctx, param).passing_mode != XR_PARAM_READ && source_parameter_form(ctx, param).passing_mode != XR_PARAM_REF && source_parameter_form(ctx, param).passing_mode!=XR_PARAM_MOVE) ||
            (source_parameter_form(ctx, param).default_value&&(source_item(ctx, node) != XR_HIR_DEF_FUNCTION||source_parameter_form(ctx, param).passing_mode==XR_PARAM_REF||source_parameter_form(ctx, param).is_rest)) || source_parameter_form(ctx, param).pattern ||
            (source_parameter_form(ctx, param).is_rest && (source_item(ctx, node) != XR_HIR_DEF_FUNCTION || i+1!=decl.param_count ||
                source_parameter_form(ctx, param).passing_mode!=XR_PARAM_READ || !source_parameter_form(ctx, param).type)))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this parameter form is not available in a function value");
        XrParamMode mode = source_parameter_form(ctx, param).passing_mode;
        if (context && (uint32_t)mode != context->parameters[i].mode)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "closure parameter mode differs from its callable context");
        bool by_reference = mode == XR_PARAM_REF;
        if (source_parameter_form(ctx, param).type) {
            if (!source_type(ctx, source_parameter_form(ctx, param).type, &type) ||
                !source_callback_type(ctx, param, &type)) return false;
        } else if (!context) {
            /* The call around it told the tree what it passes, though not what it wants back. */
            if (!source_tree_type(ctx, source_definition(ctx, param)->value, 0, &type))
                return source_fail_at(ctx, source_parameter_form(ctx, param).line, source_parameter_form(ctx, param).column,
                    XR_XIR_BAD_TYPE, "E0365: the program does not tell the type of this parameter; write it");
        } else {
            type = context->parameters[i].type;
            if (by_reference) type = xr_xir_cell_element(&ctx->types, type);
        }
        if (type == XR_XIR_UNIT && !by_reference)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "closure parameter cannot be unit");
        if(source_parameter_form(ctx, param).is_rest) {
            if(!source_array_element_type(ctx,type,&type))return false;
            ctx->identities[ctx->function].promises|=XR_XIR_FUNCTION_REST;
        }
        SourceName *symbol = source_parameter_name(ctx,node,param,scope+1);
        if (!symbol) return false;
        symbol->kind = SOURCE_LOCAL; symbol->index = scan->count + (uint32_t)i;
        symbol->type=type;symbol->mutable=by_reference||mode==XR_PARAM_MOVE;symbol->declared_mode=mode;
        XrXirType physical=type;
        if (by_reference && !source_ref_parameter_type(ctx, param, type, &physical)) return false;
        body->parameters[symbol->index]=physical;
        XrXirSourceRange range = {ctx->module, source_parameter_form(ctx, param).line, source_parameter_form(ctx, param).column, source_parameter_form(ctx, param).line, 0};
        if (source_parameter_form(ctx, param).column > 0 && source_text_size(ctx, source_parameter_form(ctx, param).name) <= (size_t)(INT_MAX - source_parameter_form(ctx, param).column))
            range.end_column = source_parameter_form(ctx, param).column + (int)source_text_size(ctx, source_parameter_form(ctx, param).name);
        if (!source_query_declare(ctx, symbol, XR_XIR_SOURCE_PARAMETER, body->declaration, range) ||
            /* A mode that comes from the place has no word in the source. */
            (source_parameter_form(ctx, param).mode_span.line > 0 &&
                !source_query_mode(ctx, symbol->declaration, mode, source_parameter_form(ctx, param).mode_span))) return false;
        if(!source_hir_parameter_declared(ctx,symbol))return false;
        source_query_binding_type(ctx, symbol);
        parameters[i] = (XrXirCallableParameter){physical, mode,
            source_parameter_form(ctx, param).type ? source_type_ref_form(ctx, source_parameter_form(ctx, param).type).parameter_escaping : context && context->parameters[i].escaping};
    }
    uint32_t escapes = 0;
    for (int i = 0; i < decl.param_count; ++i) escapes += parameters[i].escaping != 0;
    uint32_t *ordinals = escapes ? source_alloc(ctx, escapes, sizeof(*ordinals)) : NULL;
    if (escapes && !ordinals) return false;
    uint32_t at = 0;
    for (uint32_t i = 0; i < (uint32_t)decl.param_count; ++i)
        if (parameters[i].escaping) ordinals[at++] = scan->count + i;
    ctx->functions[ctx->function].escaping_parameter_count = escapes;
    ctx->functions[ctx->function].escaping_parameters = ordinals;
    return true;
}
