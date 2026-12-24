/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_iterator_loop.inc.c - Lexical Iterator loops and authenticated cleanup
 */
static bool source_iterator_cleanup(SourceContext *ctx,SourceNode *node,SourceValue iterator) {
    SourceCleanupBody saved;SourceValue ignored;
    return source_cleanup_begin(ctx,node,&saved) &&
        source_iterator_consume(ctx,node,iterator,(SourceValue){0},XR_XIR_ITERATOR_CLOSE,&ignored) &&
        source_cleanup_end(ctx,&saved);
}
static bool source_iterator_loop(SourceContext *ctx,SourceNode *node,SourceValue iterator,bool direct_string) {
    SourceForInStmtForm syntax = source_for_in_stmt_form(ctx, node);
    if(syntax.is_keyvalue && !direct_string)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Iterator for-in binds its single produced value");
    bool indexed=syntax.is_keyvalue && !source_text_same(ctx,NULL,syntax.item_name,"_");
    SourceValue ordinal={0},index={0};
    if(indexed) {
        XrXirType cell;
        SourceValue zero;
        if(!source_cell_type(ctx,XR_XIR_I64,&cell) ||
            !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},&zero) ||
            !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CELL_NEW,.type=cell,.args={zero.id}},&ordinal)) return false;
    }
    SourceFunction *body=&ctx->bodies[ctx->function];uint32_t frontier=body->frontier;
    if(!source_iterator_cleanup(ctx,node,iterator)) return false;
    uint32_t head=body->block_count;
    if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{head},0,{0}},NULL) || !begin_block(ctx)) return false;
    SourceValue more;
    if(!source_iterator_consume(ctx,node,iterator,(SourceValue){0},XR_XIR_ITERATOR_HAS_NEXT,&more)) return false;
    uint32_t branch=body->count,entry=body->block_count;
    if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_BRANCH,XR_XIR_UNIT,{more.id},{entry},0,{0}},NULL) || !begin_block(ctx)) return false;
    SourceValue element;
    if(!source_iterator_consume(ctx,node,iterator,(SourceValue){0},XR_XIR_ITERATOR_NEXT,&element)) return false;
    /* The cursor advances by UTF-8 bytes. Count its yielded scalars before
     * entering the body so even a labelled continue consumes one ordinal. */
    if(indexed) {
        SourceValue one,next;
        if(!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_PLACE_READ,.type=XR_XIR_I64,.args={ordinal.id}},&index) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},1,{0}},&one) ||
            !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_ADD_INT,.type=XR_XIR_I64,.args={index.id,one.id}},&next) ||
            !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_PLACE_WRITE,.type=XR_XIR_UNIT,
                .args={ordinal.id,next.id}},NULL)) return false;
    }
    SourceLoop loop={.parent=ctx->loop,.frontier=body->frontier,.lexical_scope=body->typed_scope,
        .label=source_for_in_stmt_form(ctx, node).label};
    ctx->loop=&loop;
    bool ok=source_for_in_body(ctx,node,index,element);ctx->loop=loop.parent;
    if(!ok || (!ctx->returned && !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{head},0,{0}},NULL)) ||
        !patch_exits(ctx,loop.continues,head)) return false;
    uint32_t exit=body->block_count;if(!begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[1]=exit;
    if(!patch_exits(ctx,loop.breaks,exit) || !source_leave(ctx,body->block_count,frontier)) return false;
    body->frontier=frontier;return begin_block(ctx);
}
