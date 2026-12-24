/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_iteration.inc.c - Owned container snapshots and per-iteration bindings
 *
 * KEY CONCEPT:
 *   One evaluated logical container feeds the existing loop and cleanup machinery.
 */
/* An optional guarded region: the emitter is in the then block until the guard closes. */
static bool source_guard_open(SourceContext *ctx, SourceValue condition, bool when_false, SourceGuard *guard) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t yes = body->block_count;
    *guard = (SourceGuard) {body->count, 0, false, when_false};
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_BRANCH, XR_XIR_UNIT, {condition.id},
            {when_false ? 0 : yes, when_false ? yes : 0}, 0, {0}}, NULL) && begin_block(ctx);
}
static bool source_guard_close(SourceContext *ctx, SourceGuard *guard) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!ctx->returned) {
        guard->jump = body->count; guard->jumped = true;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    }
    uint32_t join = body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[guard->branch].instruction.targets[guard->when_false ? 0 : 1] = join;
    if (guard->jumped) body->recipes[guard->jump].instruction.targets[0] = join;
    return true;
}
static bool source_iteration_binding(SourceContext *ctx, SourceNode *node,
    const char *name, SourceValue value) {
    if (source_text_same(ctx, NULL, name, "_")) return true;
    SourceName *symbol = source_alloc(ctx,1,sizeof(*symbol));
    if (!symbol) return false;
    *symbol = (SourceName){.next=ctx->locals,.name=name,.imported=NULL,.node=node,.kind=value.type==XR_XIR_UNIT ? SOURCE_UNIT_LOCAL : SOURCE_LOCAL,
            .index=value.id,.module=ctx->module,.type=value.type,.mutable=false,
            .construction=false,.declaration=0,.inferred=false,.checked_library=false};
    ctx->locals = symbol;
    if (!source_query_declare(ctx,symbol,XR_XIR_SOURCE_BINDING,
        ctx->bodies[ctx->function].declaration,source_query_range(ctx,node,name))) return false;
    if(!source_hir_value_declared(ctx,node,symbol,value))return false;
    source_query_binding_type(ctx,symbol);
    return true;
}
static bool source_for_in_body(SourceContext *ctx, SourceNode *node,
    SourceValue index, SourceValue element) {
    SourceForInStmtForm loop = source_for_in_stmt_form(ctx, node);
    SourceName *saved = ctx->locals, *scope = ctx->scope;
    XrXirTypedBodyScope typed_scope={0};if(!source_hir_scope_enter(ctx,node,&typed_scope))return false;
    ctx->scope = saved;
    bool ok = source_iteration_binding(ctx,node,loop.item_name,loop.is_keyvalue ? index : element) &&
        (!loop.is_keyvalue || source_iteration_binding(ctx,node,loop.value_name,element)) &&
        scoped_statement(ctx,loop.body);
    ctx->locals=saved;ctx->scope=scope;source_hir_scope_leave(ctx,typed_scope);
    return ok;
}
#include "xxir_source_iterator_loop.inc.c"
#include "xxir_source_iterable.inc.c"

/* Blocking recv produces only Value or Closed on its normal path. Testing
 * the governed Value arm before projecting it keeps the owner in the body. */
static bool source_receiver_loop(SourceContext *ctx, SourceNode *node, SourceValue receiver) {
    if (source_for_in_stmt_form(ctx, node).is_keyvalue)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a `for` over a Receiver gives one value at a time, so it names one variable");
    XrXirType element_type = xr_xir_channel_element(&ctx->types,receiver.type), recv_type;
    if (!source_channel_result_type(ctx,XR_NATIVE_DECLARATION_RECV,element_type,&recv_type)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    /* A receiver that is a parameter emits nothing, so the entry block may
     * not exist yet; open it before naming the head after it. */
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t head = body->block_count;
    if (!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT,.targets={head}},NULL) ||
        !begin_block(ctx)) return false;
    SourceValue received, tag, value_tag, has_value;
    if (!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CHANNEL_RECV,.type=recv_type,.args={receiver.id}},&received) ||
        !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_ENUM_TAG,.type=XR_XIR_I64,.args={received.id}},&tag) ||
        !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},&value_tag) ||
        !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_EQ_INT,.type=XR_XIR_BOOL,
            .args={tag.id,value_tag.id}},&has_value)) return false;
    uint32_t branch = body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_BRANCH,.type=XR_XIR_UNIT,
            .args={has_value.id},.targets={body->block_count}},NULL) || !begin_block(ctx)) return false;
    SourceValue element = {.id=UINT32_MAX,.type=XR_XIR_UNIT};
    if (element_type != XR_XIR_UNIT && !source_hir_nominal_get(ctx,node,received,0,0,&element)) return false;
    SourceLoop loop = {.parent=ctx->loop,.frontier=body->frontier,.lexical_scope=body->typed_scope,
        .label=source_for_in_stmt_form(ctx, node).label};
    ctx->loop = &loop;
    bool ok = source_for_in_body(ctx,node,(SourceValue){0},element);
    ctx->loop = loop.parent;
    if (!ok || (!ctx->returned && !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_JUMP,
            .type=XR_XIR_UNIT,.targets={head}},NULL)) || !patch_exits(ctx,loop.continues,head)) return false;
    uint32_t exit = body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[1] = exit;
    return patch_exits(ctx,loop.breaks,exit);
}

/* A counting loop over [first, bound) or [first, bound] on an i64 cursor cell. The emitter is left in the
 * body block with the loop registered for break and continue; the body reads `index` once per iteration. */
static bool source_counter_open(SourceContext *ctx, SourceValue first, SourceValue bound, bool inclusive,
    SourceCounter *counter) {
    SourceValue condition;
    if (!source_binding_new(ctx,first,&counter->cursor)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    counter->head = body->block_count; counter->bound = bound; counter->inclusive = inclusive; counter->last_branch = 0;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{counter->head},0,{0}},NULL) || !begin_block(ctx)) return false;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,XR_XIR_I64,{counter->cursor.id},{0},0,{0}},&counter->index) ||
        !source_recipe_record(ctx,(XrXirInstruction){inclusive ? XR_XIR_LE_INT : XR_XIR_LT_INT,XR_XIR_BOOL,{counter->index.id,bound.id},{0},0,{0}},&condition))
        return false;
    uint32_t entry = body->block_count;
    counter->branch = body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_BRANCH,XR_XIR_UNIT,{condition.id},{entry,0},0,{0}},NULL) || !begin_block(ctx)) return false;
    counter->loop = (SourceLoop){.parent=ctx->loop,.frontier=body->frontier,.lexical_scope=body->typed_scope};
    ctx->loop = &counter->loop;
    return true;
}
/* Leaves the loop through the exit block that continue-free paths, breaks and the bound test all reach. */
static bool source_counter_close(SourceContext *ctx, SourceCounter *counter) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    ctx->loop = counter->loop.parent;
    if (!ctx->returned || counter->loop.continues) {
        uint32_t step = body->block_count;
        if ((!ctx->returned && !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{step},0,{0}},NULL)) ||
            !patch_exits(ctx,counter->loop.continues,step) || !begin_block(ctx)) return false;
        if (counter->inclusive) {
            /* The end bound itself may be the largest i64, so stop before stepping past it. */
            SourceValue more;
            if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_LT_INT,XR_XIR_BOOL,{counter->index.id,counter->bound.id},{0},0,{0}},&more)) return false;
            counter->last_branch = body->count;
            uint32_t next_block = body->block_count;
            if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_BRANCH,XR_XIR_UNIT,{more.id},{next_block,0},0,{0}},NULL) || !begin_block(ctx)) return false;
        }
        SourceValue one, next;
        if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},1,{0}},&one) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ADD_INT,XR_XIR_I64,{counter->index.id,one.id},{0},0,{0}},&next) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{counter->cursor.id,next.id},{0},0,{0}},NULL) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{counter->head},0,{0}},NULL)) return false;
    }
    uint32_t exit = body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[counter->branch].instruction.targets[1] = exit;
    if (counter->last_branch) body->recipes[counter->last_branch].instruction.targets[1] = exit;
    return patch_exits(ctx,counter->loop.breaks,exit);
}
/* A break out of the innermost counter loop; the emitter must start a new block afterwards. */
static bool source_counter_break(SourceContext *ctx) {
    SourcePatch *patch = source_alloc(ctx, 1, sizeof(*patch));
    if (!patch) return false;
    *patch = (SourcePatch) {ctx->loop->breaks, ctx->bodies[ctx->function].count}; ctx->loop->breaks = patch;
    ctx->returned = true;
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL);
}
static bool source_map_iteration_types(SourceContext *ctx, SourceNode *node,
    SourceValue receiver, XrXirType *key, XrXirType *element) {
    const XrXirTypeNode *map=xr_xir_type_node(&ctx->types,receiver.type);
    if(!map || map->kind!=XR_XIR_TYPE_MAP || !source_for_in_stmt_form(ctx, node).is_keyvalue)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Map for-in requires a direct key/value binding");
    XrXirType first=map->element,second=map->result;
    const XrNativeTypeDeclaration *native=source_hash_native(ctx,receiver.type);
    uint32_t declaration=0;
    if(!native || native->id!=XR_NATIVE_DECLARATION_MAP)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Map iteration requires its governed declaration");
    if(!source_native_hash_declaration(ctx,native,&declaration)) return false;
    *key=first;*element=second;return true;
}
static bool source_map_iteration(SourceContext *ctx, SourceNode *node, SourceValue receiver) {
    XrXirType key_type,element_type;
    SourceValue length,zero,key,element;
    if(!source_map_iteration_types(ctx,node,receiver,&key_type,&element_type) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_HASH_LEN,XR_XIR_I64,{receiver.id},{0},0,{0}},&length) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}},&zero)) return false;
    SourceCounter counter;
    if(!source_counter_open(ctx,zero,length,false,&counter)) return false;
    counter.loop.label = source_loop_label(ctx, node);
    bool ok=source_recipe_record(ctx,(XrXirInstruction){XR_XIR_HASH_KEY_AT,key_type,
        {receiver.id,counter.index.id},{0},0,{0}},&key) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_MAP_VALUE_AT,element_type,
        {receiver.id,counter.index.id},{0},0,{0}},&element) && source_for_in_body(ctx,node,key,element);
    ctx->loop=counter.loop.parent;
    return ok && source_counter_close(ctx,&counter);
}
/* `a..b` and `a..=b` count an i64 cursor; both endpoints are evaluated once, start first. */
static bool source_range_bounds(SourceContext *ctx, SourceNode *node, SourceValue *start, SourceValue *end) {
    SourceRangeForm range = source_range_form(ctx, source_for_in_stmt_form(ctx, node).collection);
    if (!range.start || !range.end) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"range requires both endpoints");
    SourceExpectedType expected = {true,XR_XIR_I64, false};
    if (!source_expression(ctx,range.start,expected,start) || !source_expression(ctx,range.end,expected,end)) return false;
    if (start->type != XR_XIR_I64 || end->type != XR_XIR_I64)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"range endpoints must be i64");
    return true;
}
/* The stored Range is one evaluated snapshot. Its public fields and
 * contains(end) distinguish the two endpoint conventions without using the
 * private flag, a saturating count, or arithmetic past either i64 limit. */
static bool source_stored_range_loop(SourceContext *ctx,SourceNode *node,SourceValue range) {
    if(source_for_in_stmt_form(ctx, node).is_keyvalue)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"a range for-in binds one name");
    uint32_t declaration=xr_xir_type_node(&ctx->types,range.type)->nominal.declaration;
    XrXirStatus status=library_range_record(&ctx->nominals.declarations[declaration]);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"canonical Range fields are invalid");
    SourceValue first,bound,inclusive,at_end;
    SourceCounter counter;
    if(!source_hir_nominal_get(ctx,node,range,0,0,&first) ||
        !source_hir_nominal_get(ctx,node,range,1,0,&bound) ||
        !source_range_query(ctx,node,range,"contains",&bound,XR_XIR_BOOL,&inclusive) ||
        !source_counter_open(ctx,first,bound,true,&counter))return false;
    counter.loop.label=source_loop_label(ctx, node);
    SourceGuard final,excluded;
    bool ok=source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_EQ_INT,.type=XR_XIR_BOOL,
        .args={counter.index.id,bound.id}},&at_end) &&
        source_guard_open(ctx,at_end,false,&final) && source_guard_open(ctx,inclusive,true,&excluded) &&
        source_counter_break(ctx) && source_guard_close(ctx,&excluded) && source_guard_close(ctx,&final) &&
        source_for_in_body(ctx,node,counter.index,counter.index);
    ctx->loop=counter.loop.parent;
    return ok && source_counter_close(ctx,&counter);
}
static bool source_iteration_tuple_head(SourceContext *ctx,SourceNode *node) {
    SourceForInStmtForm loop = source_for_in_stmt_form(ctx, node);
    if (!loop.is_tuple_head) return true;
    const SourceNode *block=loop.body;
    if (!block || !source_is_block(block) || source_block_form(ctx, block).count<1 || !source_block_form(ctx, block).statements)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple loop body is missing its declaration");
    const SourceNode *binding=source_block_form(ctx, block).statements[0];
    if (!binding || !source_is_destructure_binding(binding) || !source_destructure_decl_form(ctx, binding).is_const)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple loop needs its readonly declaration");
    const SourceDestructure *pattern=source_destructure_decl_form(ctx, binding).pattern;
    if (!pattern || !source_takes_tuple(pattern) || source_destructure_form(ctx, pattern).as.array.element_count<0 ||
        (source_destructure_form(ctx, pattern).as.array.element_count && !source_destructure_form(ctx, pattern).as.array.elements))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple loop needs a flat Tuple pattern");
    for (int i=0;i<source_destructure_form(ctx, pattern).as.array.element_count;++i) {
        const SourceDestructure *field=source_destructure_form(ctx, pattern).as.array.elements[i];
        if (!source_request_poll(ctx,node)) return false;
        if (!field || (!source_takes_name(field) && !source_takes_nothing(field)))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple loop requires names or discards");
    }
    return true;
}
static bool source_for_in(SourceContext *ctx, SourceNode *node) {
    SourceForInStmtForm syntax = source_for_in_stmt_form(ctx, node);
    if (!source_loop_label_allowed(ctx,node,ctx->loop,syntax.label) ||
        !source_iteration_tuple_head(ctx,node)) return false;
    if (syntax.is_typed || (syntax.is_tuple_head && syntax.is_keyvalue))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,syntax.label ?
            "for-in requires a single or direct pair binding without annotation" :
            "for-in requires an unlabelled single or direct pair binding without annotation");
    if (!syntax.item_name || (syntax.is_keyvalue && !syntax.value_name) || !syntax.body)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"for-in binding shape is invalid");
    if (syntax.is_keyvalue && !source_text_same(ctx, NULL, syntax.item_name, "_") && source_text_same(ctx, NULL, syntax.item_name, syntax.value_name))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"for-in binding names must be distinct");
    bool counting = syntax.collection && source_is(syntax.collection, XR_HIR_NODE_RANGE);
    bool inclusive = counting && source_range_form(ctx, syntax.collection).inclusive_end;
    if (counting && syntax.is_keyvalue)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"a range for-in binds one name");
    SourceValue array = {0}, bound, first;
    XrXirType element_type = XR_XIR_I64;
    if (counting) {
        if (!source_range_bounds(ctx,node,&first,&bound)) return false;
    } else {
        if (!source_iteration_receiver(ctx,node,&array)) return false;
        const XrXirTypeNode *iter=xr_xir_type_node(&ctx->types,array.type);
        if(iter && iter->kind==XR_XIR_TYPE_ITERATOR) return source_iterator_loop(ctx,node,array,false);
        if(iter && iter->kind==XR_XIR_TYPE_RECEIVER) return source_receiver_loop(ctx,node,array);
        if(iter && iter->kind==XR_XIR_TYPE_MAP && syntax.is_keyvalue)
            return source_map_iteration(ctx,node,array);
        if (iter && iter->kind==XR_XIR_TYPE_NOMINAL && source_range_is(ctx,array.type))
            return source_stored_range_loop(ctx,node,array);
        if (!xr_xir_type_is_array(&ctx->types,array.type)) {
            SourceValue iterator;
            return source_iteration_factory(ctx,node,array,&iterator) &&
                source_iterator_loop(ctx,node,iterator,array.type==XR_XIR_STRING);
        }
        element_type = xr_xir_array_element(&ctx->types,array.type);
        if (!source_native_array_declaration(ctx) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_LEN,XR_XIR_I64,{array.id},{0},0,{0}},&bound) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}},&first)) return false;
    }
    SourceCounter counter;
    if (!source_counter_open(ctx,first,bound,inclusive,&counter)) return false;
    counter.loop.label = syntax.label;
    SourceValue element = counter.index;
    if (!counting && !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_GET,element_type,{array.id,counter.index.id},{0},0,{0}},&element)) return false;
    bool ok = source_for_in_body(ctx,node,counter.index,element);
    ctx->loop = counter.loop.parent;
    return ok && source_counter_close(ctx,&counter);
}
