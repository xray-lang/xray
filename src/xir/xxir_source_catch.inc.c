/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_catch.inc.c - Ordered error regions, panic regions and scoped handler bindings
 *
 * KEY CONCEPT:
 *   A handler filters by one concrete enum type. Pattern handlers narrow the
 *   Error first and then reuse the typed match tree on the narrowed value, so
 *   a failed type, variant, literal or range test continues with the next
 *   handler and an unmatched error propagates unchanged. A panic handler
 *   protects exactly the blocks of its try body; nested bodies keep their own
 *   innermost handler, and no handler protects itself or its siblings.
 */
#include "base/xunicode.h"
#include "base/xutf8.h"

static bool source_catch_binding_name(SourceContext *ctx, const XrCatchClause *clause) {
    if (clause->is_panic || clause->pattern || clause->type || !clause->var_name) return true;
    size_t length = source_text_size(ctx, clause->var_name);
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    uint32_t first = 0;
    (void)xr_utf8_decode(clause->var_name, length, &first);
    if (!xr_unicode_is_upper(first)) return true;
    AstNode site = {0};
    site.line = clause->var_line; site.column = clause->var_column;
    return source_fail(ctx, &site, XR_XIR_BAD_TYPE,
        "E0334: bare catch name must not start with an uppercase letter; use catch (e: TypeName) to filter by type");
}

/* The first alternative names the handler's enum type. An Error carries no
 * static type arguments, so a generic enum states them there; the remaining
 * alternatives are checked against that type exactly as match patterns are
 * checked against a scrutinee. */
static bool source_catch_pattern_type(SourceContext *ctx, AstNode *pattern, XrXirType *type) {
    AstNode *path = pattern->type == AST_PATTERN_ADT ? pattern->as.pattern_adt.variant :
        pattern->type == AST_PATTERN_LITERAL ? pattern->as.pattern_literal.value : NULL;
    if (!path || path->type != AST_MEMBER_ACCESS || !path->as.member_access.object)
        return source_fail(ctx, pattern, XR_XIR_BAD_TYPE, "catch pattern must name an enum variant");
    SourceTypeArguments arguments = {0}; SourceName *owner = NULL, *binding = NULL;
    if (!source_nominal_path(ctx, path->as.member_access.object, &arguments, &binding, &owner)) return false;
    if (!owner || owner->kind != SOURCE_NOMINAL ||
        ctx->nominals.declarations[owner->index].kind != XR_XIR_NOMINAL_ENUM)
        return source_fail(ctx, pattern, XR_XIR_BAD_TYPE, "catch pattern must name a visible enum variant");
    if (arguments.count != ctx->nominals.declarations[owner->index].parameter_count)
        return source_fail(ctx, pattern, XR_XIR_BAD_TYPE, "catch pattern must state the enum's type arguments");
    return source_nominal_apply(ctx, owner, arguments.refs, arguments.count, type);
}
/* Only the enum tag can reject this arm. Its payload bindings become live
 * together on the accepted edge, never while the sibling handlers are tested. */
static bool source_catch_flat_variant(const SourceMatchArm *arm) {
    if (arm->count != 1) return false;
    const SourceMatchPattern *variant = arm->patterns;
    if (!variant->selection.owner || variant->node->type != AST_PATTERN_ADT) return false;
    for (uint32_t i = 0; i < variant->count; ++i) {
        const SourceMatchPattern *field = variant->fields[i];
        if (field && !field->binding && !field->any) return false;
    }
    return true;
}
static bool source_catch_pattern(SourceContext *ctx, AstNode *root, XrXirType *type, SourceMatchArm *arm) {
    uint32_t count = 1;
    AstNode **alternatives = &root;
    if (root->type == AST_PATTERN_MULTI) {
        if (root->as.pattern_multi.count <= 0 || !root->as.pattern_multi.patterns)
            return source_fail(ctx, root, XR_XIR_BAD_STRUCTURE, "catch pattern requires alternatives");
        count = (uint32_t)root->as.pattern_multi.count;
        alternatives = root->as.pattern_multi.patterns;
    }
    if (!alternatives[0] || !source_catch_pattern_type(ctx, alternatives[0], type)) return false;
    XrHirBodyScope previous = {0};
    if (!source_hir_scope_declare(ctx,root,&previous,&arm->typed_scope)) return false;
    ctx->bodies[ctx->function].typed_scope = arm->typed_scope;
    arm->count = count; arm->bindings = NULL;
    arm->patterns = source_alloc(ctx, count, sizeof(*arm->patterns));
    if (!arm->patterns) return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!alternatives[i] || !source_match_pattern(ctx, alternatives[i], *type, &arm->patterns[i], 0) ||
            !source_pattern_bindings(ctx, &arm->patterns[i], arm, i, 0)) return false;
        for (SourceName *symbol = arm->bindings; symbol; symbol = symbol->next) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (symbol->index != i + 1)
                return source_fail(ctx, alternatives[i], XR_XIR_BAD_TYPE, "alternative is missing a common binding");
        }
    }
    ctx->bodies[ctx->function].typed_scope = previous;
    if (!source_catch_flat_variant(arm)) ctx->bodies[ctx->function].lexical_unresolved = true;
    return true;
}
/* A handler without an error predecessor is checked but never executed: its
 * pattern bindings name a placeholder that no published graph can reference. */
static bool source_catch_placeholders(SourceContext *ctx, const SourceMatchArm *arm) {
    for (SourceName *symbol = arm->bindings; symbol; symbol = symbol->next)
        if (!((ctx)->diagnostic.status == XR_XIR_OK) ||
            !source_match_bind(ctx, symbol, (SourceValue){.id=UINT32_MAX, .type=symbol->type,.place={0}})) return false;
    return true;
}
static bool source_catch_body(SourceContext *ctx, XrCatchClause *clause, SourceMatchArm *arm,
    SourceValue error, bool test_pattern, SourceMatchFailure **failures, uint32_t *accepted) {
    SourceName *locals = ctx->locals, *scope = ctx->scope;
    XrHirBodyScope typed_scope=ctx->bodies[ctx->function].typed_scope;
    if (arm && arm->typed_scope.owner) {
        if (error.id != UINT32_MAX && test_pattern && source_catch_flat_variant(arm)) {
            if (!source_match_variant_test(ctx,arm->patterns->selection.variant,error,failures)) return false;
            test_pattern = false;
        }
        if (!source_hir_scope_activate(ctx,arm->typed_scope,typed_scope)) return false;
    }
    else {XrHirBodyScope previous={0};if(!source_hir_scope_enter(ctx,clause->body,&previous))return false;}
    if (clause->var_name) {
        SourceName *binding = source_alloc(ctx,1,sizeof(*binding));
        if (!binding) return false;
        *binding = (SourceName){.next=locals,.name=clause->var_name,.imported=NULL,.node=clause->body,.kind=SOURCE_LOCAL,
            .index=error.id,.module=ctx->module,.type=error.type,.mutable=false,
            .construction=false,.declaration=0,.inferred=false,.checked_library=false};
        ctx->locals = binding;
        XrXirSourceRange range = {ctx->module,clause->var_line,clause->var_column,
            clause->var_line,clause->var_column+(uint32_t)source_text_size(ctx, clause->var_name)};
        if (!source_query_declare(ctx,binding,XR_XIR_SOURCE_BINDING,ctx->bodies[ctx->function].declaration,range)) return false;
        if(!source_hir_value_declared(ctx,clause->body,binding,error))return false;
        source_query_binding_type(ctx,binding);
    } else if (clause->pattern) {
        bool bound = error.id == UINT32_MAX ? source_catch_placeholders(ctx,arm) :
            source_match_alternatives(ctx,arm,error,test_pattern,failures);
        if (!bound) return false;
    }
    if (accepted) *accepted=ctx->bodies[ctx->function].count;
    bool ok = scoped_statement(ctx,clause->body);
    ctx->locals = locals; ctx->scope = scope;source_hir_scope_leave(ctx,typed_scope);return ok;
}
static bool source_catch_snapshot(SourceContext *ctx, XrXirInitializationRegion *region) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    region->function=ctx->functions[ctx->function];
    if (!source_region_emit(ctx,&region->function,false)) return false;
    region->next=body->initialization_regions; body->initialization_regions=region;
    return true;
}
static bool source_dead_catch(SourceContext *ctx, XrCatchClause *clause, SourceMatchArm *arm,
    XrXirType type, uint32_t checkpoint) {
    SourceFunction *body = &ctx->bodies[ctx->function], saved = *body;
    XrXirGeneric generic = ctx->generics[ctx->function];
    bool returned = ctx->returned;
    SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;
    uint32_t count = 0;
    for (SourceLoop *loop = ctx->loop; loop; loop = loop->parent) ++count;
    SourceLoop *loops = count ? source_alloc(ctx,count,sizeof(*loops)) : NULL;
    if (count && !loops) return false;
    uint32_t i = 0;
    for (SourceLoop *loop = ctx->loop; loop; loop = loop->parent) loops[i++] = *loop;
    XrXirInitializationRegion *region=NULL;
    if (source_constructor_active(ctx)) {
        region=source_alloc(ctx,1,sizeof(*region));
        if (!region) return false;
        region->parent=body->initialization_parent; region->checkpoint=checkpoint;
        region->first_instruction=body->count; region->first_block=body->block_count;
        body->initialization_parent=region;
    }
    body->error_context = NULL;
    /* Probe unreachable handlers for diagnostics without contributing errors
     * to the inference of enclosing, reachable handlers. */
    body->catch_inference_boundary=body->local_handler;
    bool ok = begin_block(ctx) && source_catch_body(ctx,clause,arm,(SourceValue){.id=UINT32_MAX,.type=type,.place={0}},true,NULL,NULL);
    if (ok && region) ok=source_catch_snapshot(ctx,region);
    i = 0;
    for (SourceLoop *loop = ctx->loop; loop; loop = loop->parent) *loop = loops[i++];
    if (clause->pattern) saved.lexical_unresolved = true;
    saved.saw_return = body->saw_return;
    saved.initialization_regions=body->initialization_regions;
    if (ok) ok=source_plan_discard(ctx,saved.expression_count);
    saved.recipe_storage=body->recipe_storage;
    saved.expressions=body->expressions;saved.expression_count=body->expression_count;
    if(ok)ok=source_hir_discard_to(ctx,saved.typed_projections);
    /* Discard probe instructions while keeping the current owners of grown
     * arrays. Deferred checks own their spans, so live argument counts rewind. */
    saved.operands=body->operands;saved.operand_capacity=body->operand_capacity;
    saved.debug_bindings=body->debug_bindings;saved.debug_binding_capacity=body->debug_binding_capacity;
    generic.arguments=ctx->generics[ctx->function].arguments;
    saved.type_capacity=body->type_capacity;
    saved.pending_errors=body->pending_errors;saved.try_regions=body->try_regions;
    *body = saved; ctx->generics[ctx->function] = generic; ctx->returned = returned;
    ctx->facts=facts;ctx->epochs=epochs;
    return ok;
}
static bool source_catch_join(SourceContext *ctx, uint32_t *joins, uint32_t *count) {
    if (ctx->returned) return true;
    joins[(*count)++] = ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL);
}
static bool source_catch_accept(SourceContext *ctx,XrCatchClause *clause,uint32_t instruction) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    if (instruction>=body->count) return source_fail(ctx,clause->body,XR_XIR_BAD_STRUCTURE,"catch acceptance lacks an instruction");
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    XrXirSourceDebugPoint *point=&body->recipes[instruction].debug;
    if (!point->statement) {
        if (clause->body->node_id==UINT32_MAX) return source_fail(ctx,clause->body,XR_XIR_BUDGET,"catch source identity exhausted");
        point->range=(XrXirSourceRange){ctx->module,clause->var_line,clause->var_column,0,0};
        point->statement=clause->body->node_id+1;
    }
    point->flags|=XR_XIR_SOURCE_DEBUG_HANDLER_ACCEPT;return true;
}
typedef struct SourceCatchDispatch {
    TryCatchNode *attempt;
    const XrXirType *types, *bindings;
    SourceMatchArm *patterns;
    const bool *irrefutable;
    SourceValue error;
    uint32_t checkpoint, *joins, *count;
    SourceHandlerRecipe *route;
} SourceCatchDispatch;
static bool source_catch_dispatch(SourceContext *ctx,const SourceCatchDispatch *dispatch) {
    TryCatchNode *attempt=dispatch->attempt;const XrXirType *types=dispatch->types;
    SourceMatchArm *patterns=dispatch->patterns;SourceValue error=dispatch->error;
    uint32_t checkpoint=dispatch->checkpoint,*joins=dispatch->joins,*count=dispatch->count;
    SourceHandlerRecipe *route=dispatch->route;
    SourceFunction *body = &ctx->bodies[ctx->function];
    bool consumed = false, inferred = false;
    for (int i = 0; i < attempt->catch_count; ++i) {
        XrCatchClause *clause = attempt->catch_clauses[i];
        if (clause->is_panic) continue;
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (consumed) {
            if (!source_dead_catch(ctx,clause,&patterns[i],types[i],checkpoint)) return false;
            continue;
        }
        SourceValue bound = error;
        SourceMatchFailure *failures = NULL;
        uint32_t branch = UINT32_MAX, first=body->count;
        XrXirType binding_type=dispatch->bindings[i];
        if (binding_type != XR_XIR_ERROR) {
            SourceValue test;
            if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ERROR_IS,XR_XIR_BOOL,{error.id},{0},binding_type,{0}},&test)) return false;
            branch = body->count;
            if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_BRANCH,XR_XIR_UNIT,{test.id},{0},0,{0}},NULL)) return false;
            body->recipes[branch].instruction.targets[0] = body->block_count;
            if (!begin_block(ctx) ||
                !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ERROR_NARROW,binding_type,{error.id},{0},0,{0}},&bound)) return false;
            inferred=types[i]==XR_XIR_ERROR;
            consumed=inferred;
        } else consumed = true;
        uint32_t accepted=0;
        if (!source_catch_body(ctx,clause,&patterns[i],bound,!dispatch->irrefutable || !dispatch->irrefutable[i],
            &failures,&accepted) ||
            !source_catch_join(ctx,joins,count) || !source_catch_accept(ctx,clause,accepted)) return false;
        route->selectors[route->selector_count++]=(XrXirSourceDebugSelector){first,accepted,
            branch==UINT32_MAX ? UINT32_MAX : body->count};
        if (branch != UINT32_MAX) {
            uint32_t next = body->block_count;
            body->recipes[branch].instruction.targets[1] = next;
            for (SourceMatchFailure *failure = failures; failure; failure = failure->next) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                body->recipes[failure->instruction].instruction.targets[failure->target] = next;
            }
            if (!begin_block(ctx)) return false;
        }
    }
    if (!consumed || inferred) {
        route->propagation=body->count;
        route->parent=body->error_context ? body->error_context->route : NULL;
        if (body->error_context) {
            if (!source_error_edge(ctx,error)) return false;
            route->propagation_edge=body->error_context->edges;
        } else if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_THROW,XR_XIR_UNIT,{error.id},{0},0,{0}},NULL)) return false;
    }
    return true;
}
/* The handler block begins with its selector; the body's blocks are patched
 * afterwards, so blocks already owned by a nested handler keep it. */
static bool source_panic_handler(SourceContext *ctx, XrCatchClause *clause, uint32_t first, uint32_t end,
    uint32_t *joins, uint32_t *count) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t handler = body->block_count;
    SourceValue caught = {.id=0, .type=XR_XIR_UNIT,.place={0}};
    if (!begin_block(ctx) || !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PANIC_CATCH,
            clause->var_name ? XR_XIR_PANIC_INFO : XR_XIR_UNIT,{0},{0},0,{0}},&caught) ||
        !source_catch_body(ctx,clause,NULL,caught,true,NULL,NULL) || !source_catch_join(ctx,joins,count)) return false;
    for (uint32_t b = first; b < end; ++b) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        uint32_t owner=body->blocks[b].panic_scope;
        if(owner&&(owner-1<first||owner-1>=end))continue;
        if (!body->blocks[b].block.panic) body->blocks[b].block.panic = handler;
    }
    return true;
}
static XrXirStatus source_catch_type_proof(SourceContext *ctx, XrXirType type) {
    XrXirDeclarations declarations;
    XrXirModule view = source_module_view(ctx,&declarations);
    XrXirProofContext context = {&view,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    XrXirStatus status = xr_xir_compile_type_markers_prove(&ctx->compile, &context, type, XR_XIR_CONSTRAINT_ERROR);
    return status == XR_XIR_OK ? xr_xir_compile_type_access(&ctx->compile, &view, ctx->function, type) : status;
}
static bool source_catch_error_coverage(SourceContext *ctx,TryCatchNode *attempt,
    const XrXirType *types,const SourceMatchArm *patterns,int limit,bool *complete) {
    for (int i=0;i<limit;++i) {
        XrCatchClause *clause=attempt->catch_clauses[i];
        complete[i]=!clause->is_panic && !clause->pattern;
        if (clause->is_panic || !clause->pattern) continue;
        uint32_t rows=0;
        for (int j=0;j<limit;++j) {
            if (types[j]!=types[i] || attempt->catch_clauses[j]->is_panic) continue;
            if (patterns[j].count>UINT32_MAX-rows)
                return source_fail(ctx,clause->body,XR_XIR_BUDGET,"catch pattern coverage exhausted");
            rows+=patterns[j].count;
        }
        SourceMatchPattern **matrix=rows ? source_alloc(ctx,rows,sizeof(*matrix)) : NULL;
        if (rows && !matrix) return false;
        uint32_t at=0;
        for (int j=0;j<limit;++j) {
            if (types[j]!=types[i] || attempt->catch_clauses[j]->is_panic) continue;
            for (uint32_t k=0;k<patterns[j].count;++k) matrix[at++]=&patterns[j].patterns[k];
        }
        if (!source_pattern_coverage(ctx,(SourcePatternMatrix){&types[i],matrix,1,rows},0,&complete[i])) return false;
    }
    return true;
}
static bool source_try(SourceContext *ctx, AstNode *node) {
    TryCatchNode *attempt = &node->as.try_catch;
    if (attempt->catch_count < 1 || !attempt->catch_clauses)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"try requires error handlers");
    XrXirType *types = source_alloc(ctx,attempt->catch_count,sizeof(*types));
    SourceMatchArm *patterns = source_alloc(ctx,attempt->catch_count,sizeof(*patterns));
    uint32_t *joins = source_alloc(ctx,(size_t)attempt->catch_count+1,sizeof(*joins)), count = 0;
    if (!types || !patterns || !joins) return false;
    XrCatchClause *panic = NULL;
    int infer_clause=-1;
    bool ordinary = false;
    for (int i = 0; i < attempt->catch_count; ++i) {
        XrCatchClause *clause = attempt->catch_clauses[i]; types[i] = XR_XIR_ERROR;
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!clause || !clause->body || (clause->pattern && (clause->var_name || clause->is_panic)))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"malformed catch clause");
        if (!source_catch_binding_name(ctx,clause)) return false;
        if (clause->is_panic) {
            if (panic) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"try allows one catch panic clause");
            if (clause->type && (!source_type(ctx,clause->type,&types[i]) || types[i] != XR_XIR_PANIC_INFO))
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"catch panic binding must have type PanicInfo");
            types[i] = XR_XIR_PANIC_INFO; panic = clause;
            continue;
        }
        ordinary = true;
        /* A pattern's own path names its enum; the parser's head annotation is
         * only an analyzer hint and is never read here. */
        if (clause->pattern) {
            if (!source_catch_pattern(ctx,clause->pattern,&types[i],&patterns[i])) return false;
        } else if (clause->type && (!source_type(ctx,clause->type,&types[i]) || !xr_xir_type_is_enum(&ctx->types,types[i])))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"typed catch requires a concrete enum type");
        if (types[i]==XR_XIR_ERROR && clause->var_name && infer_clause<0) infer_clause=i;
        if (types[i] != XR_XIR_ERROR) {
            XrXirStatus status = source_catch_type_proof(ctx,types[i]);
            if (status != XR_XIR_OK) return source_fail(ctx,node,status,"catch target lacks its definition-time type proof");
        }
    }
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t checkpoint=body->count, first = 0;
    if (panic) {
        if (!body->block_count && !begin_block(ctx)) return false;
        first = body->block_count;
        if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{first,0},0,{0}},NULL) || !begin_block(ctx)) return false;
    }
    SourceErrorContext handler = {0}, *outer = body->error_context;
    handler.frontier = body->frontier;
    if (ordinary) {
        handler.route=source_alloc(ctx,1,sizeof(*handler.route));if (!handler.route) return false;
        handler.route->propagation=UINT32_MAX;body->error_context=&handler;
    }
    bool *complete=source_alloc(ctx,attempt->catch_count,sizeof(*complete));
    if (!complete) return false;
    if (!source_catch_error_coverage(ctx,attempt,types,patterns,attempt->catch_count,complete)) return false;
    SourceLocalHandler *local=source_alloc(ctx,1,sizeof(*local));
    if (!local) return false;
    *local=(SourceLocalHandler){.previous=body->local_handler,.types=types,.complete=complete,
        .count=(uint32_t)attempt->catch_count,.infer_binding=infer_clause>=0,.incoming=XR_XIR_NEVER};
    body->local_handler=local;
    SourceTryRegion *region=ordinary ? source_try_region_begin(ctx,node) : NULL;
    if(ordinary&&!region)return false;
    bool ok = scoped_statement(ctx,attempt->try_body);
    if(region)body->active_try=region->parent;
    body->local_handler=local->previous;
    body->error_context = outer;
    if (!ok) return false;
    uint32_t end = body->block_count;
    if (!handler.count && !panic) {
        for (int i = 0; i < attempt->catch_count; ++i)
            if (!source_dead_catch(ctx,attempt->catch_clauses[i],&patterns[i],types[i],checkpoint)) return false;
        return true;
    }
    if (!source_catch_join(ctx,joins,&count)) return false;
    if (handler.count) {
        uint32_t target = body->block_count;
        if (!begin_block(ctx)) return false;
        SourceValue *inputs = source_alloc(ctx,(size_t)handler.count*2,sizeof(*inputs));
        if (!inputs) return false;
        uint32_t at = handler.count;
        for (SourceErrorEdge *edge = handler.edges; edge; edge = edge->next) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            body->recipes[edge->jump].instruction.targets[0] = target;
            --at;edge->input=at;inputs[at*2] = (SourceValue){.id=edge->block,.type=XR_XIR_UNIT,.place={0}}; inputs[at*2+1] = edge->value;
        }
        SourceValue error;
        if (!source_recipe_group(ctx,(XrXirInstruction){XR_XIR_PHI,XR_XIR_ERROR,{0},{0},0,{0}},inputs,handler.count*2,&error)) return false;
        SourceHandlerRecipe *route=handler.route;
        if (body->handler_count==UINT32_MAX) return source_fail(ctx,node,XR_XIR_BUDGET,"source handler identity exhausted");
        route->selectors=source_alloc(ctx,attempt->catch_count,sizeof(*route->selectors));if (!route->selectors) return false;
        route->identity=++body->handler_count;route->error=error.id;
        route->next=body->handler_recipes;body->handler_recipes=route;
        const XrXirType *bindings=types;
        bool *irrefutable=NULL;
        if (infer_clause>=0 && local->incoming!=XR_XIR_NEVER && local->incoming!=XR_XIR_ERROR) {
            bool *prefix=source_alloc(ctx,attempt->catch_count,sizeof(*prefix));
            if (!prefix || !source_catch_error_coverage(ctx,attempt,types,patterns,infer_clause,prefix)) return false;
            SourceLocalHandler preceding={.types=types,.complete=prefix,.count=(uint32_t)infer_clause};
            XrXirType remaining;
            if (!source_local_escape(ctx,node,local->incoming,&preceding,false,&remaining)) return false;
            if (xr_xir_type_is_enum(&ctx->types,remaining) &&
                source_catch_type_proof(ctx,remaining)==XR_XIR_OK) {
                XrXirType *inferred=source_alloc(ctx,attempt->catch_count,sizeof(*inferred));
                if (!inferred) return false;
                for (int i=0;i<attempt->catch_count;++i) inferred[i]=types[i];
                inferred[infer_clause]=remaining;
                bindings=inferred;
                irrefutable=prefix;
                /* Once the preceding handlers cover a nominal type, the
                 * last pattern for that type needs no final payload test.
                 * Its type guard still forwards every other error. */
                for (int i=0;i<infer_clause;++i) {
                    if (!attempt->catch_clauses[i]->pattern) continue;
                    for (int j=i+1;j<infer_clause;++j)
                        if (types[j]==types[i]) { irrefutable[i]=false;break; }
                }
            }
        }
        SourceCatchDispatch dispatch={attempt,types,bindings,patterns,irrefutable,error,checkpoint,joins,&count,route};
        if (!source_catch_dispatch(ctx,&dispatch)) return false;
    } else for (int i = 0; i < attempt->catch_count; ++i)
        if (!attempt->catch_clauses[i]->is_panic &&
            !source_dead_catch(ctx,attempt->catch_clauses[i],&patterns[i],types[i],checkpoint)) return false;
    if (panic && !source_panic_handler(ctx,panic,first,end,joins,&count)) return false;
    ctx->returned = count == 0;
    if (!count) return true;
    uint32_t target = body->block_count;
    if (!begin_block(ctx)) return false;
    for (uint32_t i = 0; i < count; ++i) body->recipes[joins[i]].instruction.targets[0] = target;
    return true;
}
