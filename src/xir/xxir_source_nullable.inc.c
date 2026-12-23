/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_nullable.inc.c - Presence tests, force unwrap and null coalescing
 *
 * KEY CONCEPT:
 *   Each form inspects only the outermost Nullable layer; none requires the element to be
 *   comparable, and only the unwrapping forms can fail, with the null-unwrap panic.
 */
static bool source_nullable_prepare(SourceContext *ctx,SourceNode *site,XrXirTypedNullableInput input,
    XrXirTypedNullablePlan *output) {
    XrXirSourceRange range=source_query_range(ctx,site,NULL);
    input.origin=(XrXirTypedNullableOrigin){site?source_origin(ctx, site):0,range.module,range.line,range.column,range.end_line,range.end_column};
    XrXirTypedNullableContext context={&ctx->types,ctx->request,ctx,source_conversion_intern};
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_nullable_prepare(&context,&input,output,&reason);
    return status==XR_XIR_OK || source_fail(ctx,site,status,reason);
}
static bool source_nullable_check(SourceContext *ctx,SourceNode *site,const XrXirTypedNullablePlan *plan,
    XrXirType actual_default,XrXirTypedNullable *output) {
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_nullable_check(plan,actual_default,ctx->request,output,&reason);
    return status==XR_XIR_OK || source_fail(ctx,site,status,reason);
}
static bool source_nullable_value(SourceContext *ctx,SourceNode *site,XrXirTypedNullableInput input,
    uint32_t operand,SourceValue *value) {
    XrXirTypedNullablePlan plan;XrXirTypedNullable typed;
    return source_nullable_prepare(ctx,site,input,&plan) && source_nullable_check(ctx,site,&plan,XR_XIR_UNIT,&typed) &&
        source_recipe_record(ctx,xr_xir_typed_nullable_instruction(&typed,operand),value);
}
static bool source_null_syntax(SourceContext *ctx,const SourceNode *node) {
    uint32_t depth=0;
    while (node && source_form(ctx, node)==AST_GROUPING) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (++depth>=128) return source_fail(ctx,(SourceNode *)node,XR_XIR_BUDGET,"null grouping depth exhausted");
        node=source_grouping_form(ctx, node);
    }
    return node && source_form(ctx, node)==AST_LITERAL_NULL;
}
/* Grouping preserves the null literal's exact nullable context. */
static bool source_null_literal(SourceContext *ctx,const SourceExpressionPlan *plan) {
    return plan && source_null_syntax(ctx,plan->syntax);
}
static bool source_null_discard(SourceContext *ctx,SourceExpressionPlan *plan) {
    uint32_t depth=0;
    while (plan) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        plan->state=SOURCE_TERM_DISCARDED;
        if (source_form(ctx, plan->syntax)!=AST_GROUPING) return source_form(ctx, plan->syntax)==AST_LITERAL_NULL;
        if (++depth>=128) return source_fail(ctx,plan->syntax,XR_XIR_BUDGET,"null grouping depth exhausted");
        plan=plan->left;
    }
    return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"null grouping has no collected child");
}
/* Presence does not require an equality contract for the element. */
static bool source_null_comparison(SourceContext *ctx,const SourceExpressionPlan *plan) {
    return plan && plan->left && plan->right &&
        (source_null_literal(ctx,plan->left) != source_null_literal(ctx,plan->right));
}
static bool source_null_test(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceExpressionPlan *plan = ctx->active_expression;
    bool null_on_left = source_null_literal(ctx,plan->left);
    SourceExpressionPlan *subject = null_on_left ? plan->right : plan->left;
    if (!source_null_discard(ctx,null_on_left?plan->left:plan->right)) return false;
    SourceValue operand;
    if (!source_plan_complete(ctx, subject, &operand)) return false;
    /* JSON.Value? still compares its outer presence, even when its payload is JSON null. */
    if (operand.type == XR_XIR_JSON_VALUE)
        return source_json_compare_arm(ctx, operand, XR_XIR_JSON_NULL_ARM, source_form(ctx, node) == AST_BINARY_EQ, value);
    return source_nullable_value(ctx,node,(XrXirTypedNullableInput){.role=source_form(ctx, node)==AST_BINARY_EQ?
        XR_XIR_TYPED_NULLABLE_EQUAL_NULL:XR_XIR_TYPED_NULLABLE_UNEQUAL_NULL,.source=operand.type},operand.id,value);
}
static bool source_unwrap_value(SourceContext *ctx, SourceNode *node, SourceValue nullable, SourceValue *value) {
    return source_nullable_value(ctx,node,(XrXirTypedNullableInput){.role=XR_XIR_TYPED_NULLABLE_UNWRAP,
        .source=nullable.type},nullable.id,value);
}
/* Explicit consumption first claims the matching layer of this read. */
static bool source_force_unwrap(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    SourceExpressionPlan *plan=ctx->active_expression;SourceValue operand;
    if (!plan->left || !source_plan_complete(ctx,plan->left,&operand)) return false;
    source_read_forward(plan,plan->left);
    if (plan->read_claims) {--plan->read_claims;*value=operand;return true;}
    XrXirTypedNullablePlan types;XrXirTypedNullable typed;
    if(!source_nullable_prepare(ctx,node,(XrXirTypedNullableInput){.role=XR_XIR_TYPED_NULLABLE_FORCE,.source=operand.type},&types) ||
        !source_nullable_check(ctx,node,&types,XR_XIR_UNIT,&typed))return false;
    if (typed.kind==XR_XIR_TYPED_NULLABLE_IDENTITY) {*value=operand;return true;}
    if (plan->present_prefix) --plan->present_prefix;
    return source_recipe_record(ctx,xr_xir_typed_nullable_instruction(&typed,operand.id),value);
}
/* The unreachable alternative is still a real member of the same Built /
 * Checked program: ordinary planning checks its contracts and effects once.
 * Its result never participates in the already narrowed read's SSA value. */
static bool source_nullable_dead_default(SourceContext *ctx,SourceExpressionPlan *plan,
    SourceExpectedType expected,XrXirType *actual_default) {
    SourceValue always,ignored;SourceFunction *body=&ctx->bodies[ctx->function];
    SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_BOOL,XR_XIR_BOOL,{0},{0},1,{0}},&always)) return false;
    uint32_t branch=body->count,yes=body->block_count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_BRANCH,XR_XIR_UNIT,{always.id},{0},0,{0}},NULL) || !begin_block(ctx)) return false;
    uint32_t yes_jump=body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL)) return false;
    uint32_t no=body->block_count;
    if (!begin_block(ctx)) return false;
    plan->right=source_plan_collect(ctx,source_binary_form(ctx, plan->syntax).right,expected);
    if (!plan->right || !source_plan_complete(ctx,plan->right,&ignored)) return false;
    ctx->facts=facts;ctx->epochs=epochs;
    uint32_t no_jump=body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL)) return false;
    uint32_t join=body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[0]=yes;body->recipes[branch].instruction.targets[1]=no;
    body->recipes[yes_jump].instruction.targets[0]=join;body->recipes[no_jump].instruction.targets[0]=join;
    *actual_default=ignored.type;
    return true;
}
static bool source_coalesce(SourceContext *ctx,SourceNode *node,SourceExpectedType expected,SourceValue *value) {
    SourceExpressionPlan *plan=ctx->active_expression;SourceValue subject,some;
    if (!plan->left || !source_plan_complete(ctx,plan->left,&subject)) return false;
    XrXirTypedNullablePlan types;XrXirTypedNullable typed;
    bool claimed=plan->left->read_claims!=0;
    if (claimed) {
        source_read_forward(plan,plan->left);
        XrXirType element=subject.type;
        if (plan->read_claims) {
            element=plan->read_declared;
            uint32_t consumed=plan->read_prefix-plan->read_claims;
            for (uint32_t layer=0;layer<=consumed;++layer) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                if (!xr_xir_type_is_nullable(&ctx->types,element))
                    return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"nullable claim has no declared layer");
                element=xr_xir_nullable_element(&ctx->types,element);
            }
            --plan->read_claims;
        }
        if(!source_nullable_prepare(ctx,node,(XrXirTypedNullableInput){.role=XR_XIR_TYPED_NULLABLE_DEAD_DEFAULT,
            .source=subject.type,.default_base=element,.null_default=source_null_syntax(ctx,source_binary_form(ctx, node).right)},&types))return false;
    } else if(!source_nullable_prepare(ctx,node,(XrXirTypedNullableInput){.role=XR_XIR_TYPED_NULLABLE_COALESCE,
        .source=subject.type,.has_expected=expected.present,.expected=expected.type,
        .null_default=source_null_syntax(ctx,source_binary_form(ctx, node).right)},&types))return false;
    if (types.kind==XR_XIR_TYPED_NULLABLE_IDENTITY) {
        if(!claimed)source_read_forward(plan,plan->left);
        XrXirType actual_default;
        if (!source_nullable_dead_default(ctx,plan,(SourceExpectedType){true,types.default_type,false, false},&actual_default) ||
            !source_nullable_check(ctx,node,&types,actual_default,&typed)) return false;
        *value=subject;return true;
    }
    XrXirType result=types.result;
    if (!source_nullable_value(ctx,node,(XrXirTypedNullableInput){.role=XR_XIR_TYPED_NULLABLE_UNEQUAL_NULL,
        .source=subject.type},subject.id,&some)) return false;
    SourceFunction *body=&ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t branch=body->count,yes_block=body->block_count;
    SourceValue yes=subject,no;SourceFact *entry_facts=ctx->facts;SourceEpoch *entry_epochs=ctx->epochs;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_BRANCH,XR_XIR_UNIT,{some.id},{0},0,{0}},NULL) || !begin_block(ctx)) return false;
    if (types.unwrap_present && !source_unwrap_value(ctx,node,subject,&yes)) return false;
    uint32_t yes_end=body->current_block.identity,yes_jump=body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL)) return false;
    uint32_t no_block=body->block_count;
    if (!begin_block(ctx)) return false;
    plan->right=source_plan_collect(ctx,source_binary_form(ctx, node).right,(SourceExpectedType){true,result,false, false});
    if (!plan->right || !source_plan_complete(ctx,plan->right,&no)) return false;
    SourceFact *no_facts=ctx->facts,*joined=NULL;
    if (!source_facts_join(ctx,entry_facts,entry_epochs,no_facts,ctx->epochs,&joined)) return false;
    ctx->facts=joined;
    if (!source_nullable_check(ctx,node,&types,no.type,&typed)) return false;
    result=typed.result;
    uint32_t no_end=body->current_block.identity,no_jump=body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL)) return false;
    uint32_t join=body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[0]=yes_block;body->recipes[branch].instruction.targets[1]=no_block;
    body->recipes[yes_jump].instruction.targets[0]=join;body->recipes[no_jump].instruction.targets[0]=join;
    if (result==XR_XIR_UNIT) { *value=(SourceValue){.id=UINT32_MAX,.type=XR_XIR_UNIT,.place={0}};return true; }
    SourceValue inputs[]={{.id=yes_end,.type=XR_XIR_UNIT,.place={0}}, yes, {.id=no_end,.type=XR_XIR_UNIT,.place={0}}, no};
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_PHI,result,{0},{0},0,{0}},inputs,4,value);
}
