/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_statements.inc.c - Executable statements and their source sites
 */
#include "xxir_source_throw.inc.c"
/* Resolve a provide key path, `key` or `module.key`, to its declaration.
 * NULL with an OK status means the path names no declaration. */
static SourceName *source_provide_key_symbol(SourceContext *ctx, SourceNode *key) {
    SourceName *symbol = NULL;
    if (source_form(ctx, key) == AST_VARIABLE) {
        symbol = visible_name(ctx, source_variable_form(ctx, key).name);
        if (symbol && symbol->kind == SOURCE_IMPORT)
            symbol = imported_declaration(ctx, symbol, symbol->imported);
    } else if (source_form(ctx, key) == AST_MEMBER_ACCESS && source_member_access_form(ctx, key).object &&
               source_form(ctx, source_member_access_form(ctx, key).object) == AST_VARIABLE) {
        SourceName *space = visible_name(ctx, source_variable_form(ctx, source_member_access_form(ctx, key).object).name);
        /* Evaluating the key records the qualifier reference; resolving here does not. */
        if (space && space->kind == SOURCE_MODULE)
            symbol = imported_declaration(ctx, space, source_member_access_form(ctx, key).name);
    }
    return symbol;
}
static bool source_provide_keys(SourceContext *ctx, SourceNode *node) {
    SourceProvideBlockForm block = source_provide_block_form(ctx, node);
    if (!block.bindings || block.count < 1 || !block.body)
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid provide block");
    typedef struct Binding { SourceValue key,box; const SourceName *symbol; bool spread; } Binding;
    Binding *bindings=source_alloc(ctx,(size_t)block.count,sizeof(*bindings));
    if (!bindings) return false;
    for (int i = 0; i < block.count; ++i) {
        SourceNode *key = block.bindings[i].key;
        if (!block.bindings[i].value)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid provide binding");
        if (!key) {
            /* A spread is evaluated in order with the other entries and applied in its place. */
            const SourceName *context = source_prelude_name(ctx, "Context");
            SourceValue snapshot;
            if (!expression(ctx, block.bindings[i].value, &snapshot)) return false;
            const XrXirTypeNode *type = xr_xir_type_node(&ctx->types, snapshot.type);
            if (!context || context->kind != SOURCE_NOMINAL || !type || type->kind != XR_XIR_TYPE_NOMINAL ||
                type->nominal.declaration != context->index)
                return source_fail(ctx, block.bindings[i].value, XR_XIR_BAD_TYPE,
                    "provide spread requires a Context snapshot");
            bindings[i].box = snapshot;
            bindings[i].spread = true;
            continue;
        }
        if (source_form(ctx, key) != AST_VARIABLE && source_form(ctx, key) != AST_MEMBER_ACCESS)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid provide binding");
        SourceName *symbol = source_provide_key_symbol(ctx, key);
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (symbol && symbol->mutable)
            return source_fail(ctx, key, XR_XIR_BAD_TYPE, "provide key must be a const ContextKey binding");
        bool is_const = symbol && ((symbol->kind == SOURCE_SLOT && !ctx->slots[symbol->index].mutable) ||
            (symbol->kind == SOURCE_LOCAL && symbol->declared_const));
        SourceValue value;
        if (!expression(ctx, key, &value)) return false;
        const SourceName *canonical = source_prelude_name(ctx, "ContextKey");
        const XrXirTypeNode *type = xr_xir_type_node(&ctx->types, value.type);
        if (!canonical || canonical->kind != SOURCE_NOMINAL || !type || type->kind != XR_XIR_TYPE_NOMINAL ||
            type->nominal.declaration != canonical->index || type->nominal.argument_count != 1)
            return source_fail(ctx, key, XR_XIR_BAD_TYPE, "provide requires a ContextKey");
        if (!is_const)
            return source_fail(ctx, key, XR_XIR_BAD_TYPE, "provide key must be a const ContextKey binding");
        for (int j = 0; j < i; ++j)
            if (!bindings[j].spread && bindings[j].symbol == symbol)
                return source_fail(ctx, key, XR_XIR_BAD_TYPE, "provide names the same ContextKey twice");
        bindings[i].symbol = symbol;
        XrXirType element = type->nominal.arguments[0];
        uint32_t constructor=source_hir_nominal_defaults(ctx,type->nominal.declaration).constructor;
        if(!constructor || ctx->identities[constructor].method_kind!=XR_XIR_CONSTRUCTOR)
            return source_fail(ctx,key,XR_XIR_BAD_STRUCTURE,"canonical ContextKey initializer is missing");
        SourceValue provided;
        if (!source_copy_type(ctx, block.bindings[i].value, element) ||
            !source_plan_expression(ctx, block.bindings[i].value, (SourceExpectedType){true,element,false,false}, &provided))
            return false;
        XrXirInstruction init={.op=XR_XIR_CALL,.type=value.type,.immediate=constructor};
        bindings[i].key=value;
        if(!source_type_arguments(ctx,key,&element,1,&init) ||
            !source_recipe_group(ctx,init,&provided,1,&bindings[i].box)) return false;
    }
    for(int i=0;i<block.count;++i) {
        XrXirInstruction push={.op=XR_XIR_TASK_LOCAL_PUSH,.type=XR_XIR_UNIT,
            .args={bindings[i].key.id,bindings[i].box.id}};
        if (bindings[i].spread)
            push=(XrXirInstruction){.op=XR_XIR_CONTEXT_SPREAD,.type=XR_XIR_UNIT,.args={bindings[i].box.id,0}};
        if(!source_recipe_record(ctx,push,NULL) || !source_provide_cleanup(ctx,node)) return false;
    }
    return true;
}
static bool source_statement_body(SourceContext *ctx, SourceNode *node, bool top) {
    if (!node || !((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (ctx->returned) return source_unreachable_statement(ctx, node);
    switch (source_form(ctx, node)) {
    case AST_SCOPE_BLOCK: return source_task_scope(ctx,node);
    case AST_SELECT_STMT: {
        ++ctx->flow_alternatives;
        bool selected=source_facts_kill(ctx,node)&&source_select(ctx,node);
        --ctx->flow_alternatives;
        return selected&&source_facts_kill(ctx,node);
    }
    case AST_DEFER_STMT: return source_defer(ctx, node);
    case AST_TRY_CATCH: {
        /* Handlers are alternative paths: no fact about a binding they write survives, and none is learned inside. */
        ++ctx->flow_alternatives;
        bool tried = source_facts_kill(ctx, node) && source_try(ctx, node);
        --ctx->flow_alternatives;
        return tried && source_facts_kill(ctx, node);
    }
    case AST_IF_STMT: return source_if(ctx, node);
    case AST_WHILE_STMT:
        if (!source_loop_label_allowed(ctx,node,ctx->loop,source_while_stmt_form(ctx, node).label)) return false;
        return source_loop(ctx, node, source_while_stmt_form(ctx, node).condition, source_while_stmt_form(ctx, node).body, NULL);
    case AST_FOR_STMT: return source_for(ctx, node);
    case AST_FOR_IN_STMT: {
        ++ctx->flow_alternatives;
        bool iterated = source_facts_kill(ctx, node) && source_for_in(ctx, node);
        --ctx->flow_alternatives;
        return iterated && source_facts_kill(ctx, node);
    }
    case AST_INC: case AST_DEC: return source_increment(ctx, node);
    case AST_BREAK_STMT: case AST_CONTINUE_STMT: return source_loop_exit(ctx, node);
    case AST_FUNCTION_DECL: return top ? source_repl_function_binding(ctx,node) : source_nested_function(ctx,node);
    case AST_TYPE_ALIAS: return true;
    case AST_IMPORT_STMT: case AST_EXPORT_STMT: case AST_STRUCT_DECL: case AST_CLASS_DECL: case AST_ENUM_DECL: case AST_INTERFACE_DECL:
        return top || source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "nested declarations are not admitted");
    case AST_VAR_DECL: case AST_CONST_DECL: return source_binding(ctx, node, top);
    case AST_DESTRUCTURE_DECL: return source_destructure_binding(ctx,node,top);
    case AST_DESTRUCTURE_ASSIGN: return source_tuple_assignment(ctx,node);
    case AST_EXPR_STMT: {
        SourceValue value; SourceNode *expr=source_expr_stmt_form(ctx, node);
        SourceNode *operand = expr;
        for (uint32_t depth = ctx->depth; source_form(ctx, operand) == AST_GROUPING; ++depth) {
            if (depth >= 128) return source_fail(ctx,operand,XR_XIR_BUDGET,"expression statement grouping depth exhausted");
            operand = source_grouping_form(ctx, operand);
        }
        bool spawn = source_form(ctx, operand) == AST_GO_EXPR && source_go_expr_form(ctx, operand).spawn_kind == XR_SPAWN_COROUTINE;
        bool discarded = spawn && source_go_expr_form(ctx, operand).explicit_discard;
        if (top && node == ctx->repl_tail && !discarded) return source_repl_result(ctx,node);
        if (spawn) {
            if (!expression(ctx,expr,&value)) return false;
            const XrXirTypeNode *task = xr_xir_type_node(&ctx->types,value.type);
            if (!discarded && !(ctx->task_scope && ctx->task_scope->function == ctx->function) &&
                task && task->kind == XR_XIR_TYPE_TASK && task->result != XR_XIR_NEVER)
                return source_fail(ctx,node,XR_XIR_BAD_TYPE, "E0705: go task may return an error. "
                    "Bind and await it, use scope, or explicitly discard with '_ = go'");
            return true;
        }
        bool appended = false;
        if (!source_string_append_statement(ctx, expr, &appended)) return false;
        if (appended) return true;
        if (source_form(ctx, expr)!=AST_MATCH_EXPR) return expression(ctx,expr,&value);
        SourceExpressionPlan *plan=source_plan_collect(ctx,expr,(SourceExpectedType){false,XR_XIR_UNIT, false, false});
        if (!plan) return false;
        plan->statement_match=true;
        return source_plan_complete(ctx,plan,&value);
    }
    case AST_THROW_STMT: return source_throw(ctx,node);
    case AST_YIELD_STMT: return source_generator_yield(ctx,node,top);
    case AST_RETURN_STMT: {
        if (ctx->bodies[ctx->function].cleanup_depth)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "E0395: defer cannot return from its owning function");
        if (source_constructor_active(ctx)) return source_constructor_return(ctx, node);
        if (top || !ctx->bodies[ctx->function].node || source_return_stmt_form(ctx, node).value_count > 1)
            return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "invalid return placement or arity");
        if (source_return_stmt_form(ctx, node).value_count && source_form(ctx, source_return_stmt_form(ctx, node).values[0]) == AST_MOVE_EXPR)
            return source_fail(ctx, source_return_stmt_form(ctx, node).values[0], XR_XIR_BAD_STRUCTURE,
                "E0356: return move is not allowed; return the value directly");
        SourceValue value = {0};
        SourceFunction *body = &ctx->bodies[ctx->function];
        bool generator=(ctx->identities[ctx->function].promises & XR_XIR_FUNCTION_GENERATOR)!=0;
        XrXirType completion=generator ? XR_XIR_UNIT : ctx->functions[ctx->function].result;
        XrXirType expected = body->infer_result ? XR_XIR_UNIT : completion;
        if (source_return_stmt_form(ctx, node).value_count && !source_plan_expression(ctx, source_return_stmt_form(ctx, node).values[0], (SourceExpectedType){!body->infer_result,expected, false, false}, &value)) return false;
        if (body->infer_result && !body->saw_return) ctx->functions[ctx->function].result = value.type;
        body->saw_return = true;
        if (value.type != (generator ? XR_XIR_UNIT : ctx->functions[ctx->function].result))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "return type does not match declaration");
        if(!source_task_scope_transfer(ctx,node,0))return false;
        ctx->returned = true;
        return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_RETURN, XR_XIR_UNIT, {value.type == XR_XIR_UNIT ? 0 : value.id, 0}, {0, 0}, 0, {0}}, NULL);
    }
    case AST_PROVIDE_BLOCK: case AST_BLOCK: {
        SourceNode *provide=source_form(ctx, node)==AST_PROVIDE_BLOCK?node:NULL;
        if(provide) node=source_provide_block_form(ctx, provide).body;
        if (ctx->depth >= 128) return source_fail(ctx, node, XR_XIR_BUDGET, "source block depth exhausted");
        SourceName *saved = ctx->locals, *scope = ctx->scope;
        SourceFunction *body = &ctx->bodies[ctx->function]; uint32_t entry = body->frontier;
        XrXirTypedBodyScope typed_scope={0};if(!source_hir_scope_enter(ctx,node,&typed_scope))return false;
        ctx->scope = saved; ++ctx->depth; ++body->lexical_depth;
        bool ok = (!provide || source_provide_keys(ctx,provide)) && source_block_functions(ctx, node);
        for (int i = 0; ok && i < source_block_form(ctx, node).count; ++i)
            ok = statement(ctx, source_block_form(ctx, node).statements[i], false);
        --ctx->depth; --body->lexical_depth; ctx->locals=saved;ctx->scope=scope;
        return source_scope_end(ctx, typed_scope, entry) && ok;
    }
    default: return source_fail_syntax(ctx, node, "statement");
    }
}
static bool statement(SourceContext *ctx, SourceNode *node, bool top) {
    if (!source_request_poll(ctx, node)) return false;
    XrXirSourceDebugPoint saved=ctx->debug_point;
    uint32_t function=ctx->debug_function;
    bool entry=ctx->debug_entry,jump_entry=ctx->debug_jump_entry;
    ctx->debug_point=(XrXirSourceDebugPoint){0};ctx->debug_function=ctx->function;
    ctx->debug_entry=false;ctx->debug_jump_entry=false;
    XrXirSourceRange range=source_query_range(ctx,node,NULL);
    if (node && source_form(ctx, node)!=AST_BLOCK && source_form(ctx, node)!=AST_TRY_CATCH && range.line>0 && range.column>0) {
        if (source_origin(ctx, node)==UINT32_MAX || !((ctx)->diagnostic.status == XR_XIR_OK)) {
            ctx->debug_point=saved;ctx->debug_function=function;
            ctx->debug_entry=entry;ctx->debug_jump_entry=jump_entry;
            return source_fail(ctx,node,XR_XIR_BUDGET,"source statement identity exhausted");
        }
        ctx->debug_point=(XrXirSourceDebugPoint){.range=range,.statement=source_origin(ctx, node)+1};
        ctx->debug_entry=true;
        ctx->debug_jump_entry=source_form(ctx, node)==AST_BREAK_STMT || source_form(ctx, node)==AST_CONTINUE_STMT || source_form(ctx, node)==AST_THROW_STMT;
    }
    bool temporary = node && !ctx->returned &&
        (source_form(ctx, node)==AST_VAR_DECL || source_form(ctx, node)==AST_CONST_DECL ||
         source_form(ctx, node)==AST_DESTRUCTURE_DECL || source_form(ctx, node)==AST_DESTRUCTURE_ASSIGN ||
         source_form(ctx, node)==AST_EXPR_STMT || source_form(ctx, node)==AST_INC || source_form(ctx, node)==AST_DEC ||
         source_form(ctx, node)==AST_RETURN_STMT || source_form(ctx, node)==AST_THROW_STMT || source_form(ctx, node)==AST_YIELD_STMT);
    SourceFullExpression parent=ctx->bodies[ctx->function].expression;
    bool ok=(!temporary || source_full_expression(ctx,node,parent,true)) && source_statement_body(ctx,node,top);
    if (ok && temporary && !ctx->returned) ok=source_full_expression(ctx,node,parent,false);
    ctx->bodies[ctx->function].expression=parent;
    ctx->debug_point=saved;ctx->debug_function=function;
    ctx->debug_entry=entry;ctx->debug_jump_entry=jump_entry;return ok;
}
