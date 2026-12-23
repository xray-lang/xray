/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_match.inc.c - Ordered enum tests and owned arm bindings
 */
#include "xxir_source_pattern.inc.c"
#include "xxir_source_pattern_coverage.inc.c"
#include "xxir_source_pattern_bindings.inc.c"
typedef struct SourceMatchPlan {
    SourceMatchArm *arms;
    SourceExpressionPlan **guards, **values;
    uint32_t count;
    bool exhaustive, flat;
} SourceMatchPlan;
/* An arm whose only pattern is `is T` narrows a scrutinee binding to member T for
 * its guard and body. The fact is pushed before the arm and neutralized after it
 * unless the arm already replaced or invalidated it. */
static bool source_match_arm_narrow(SourceContext *ctx,const SourceExpressionPlan *scrutinee,
    const SourceMatchArm *arm,const SourceFact **pushed) {
    *pushed=NULL;
    if (arm->count!=1 || !arm->patterns[0].node || arm->patterns[0].node->type!=AST_PATTERN_TYPE) return true;
    const SourceExpressionPlan *read=scrutinee;
    for (uint32_t depth=0;read && read->syntax->type==AST_GROUPING;++depth) {
        if (depth>=128) return source_fail(ctx,read->syntax,XR_XIR_BUDGET,"match scrutinee grouping depth exhausted");
        read=read->left;
    }
    SourceFactEvidence matched={0};SourceFact *before=ctx->facts;
    if (!source_member_fact_collect(ctx,read,arm->patterns[0].type,&matched,NULL) ||
        !source_fact_apply(ctx,&matched)) return false;
    if (ctx->facts!=before) *pushed=ctx->facts;
    return true;
}
static bool source_match_arm_unnarrow(SourceContext *ctx,const SourceFact *pushed) {
    if (!pushed) return true;
    for (const SourceFact *fact=ctx->facts;fact;fact=fact->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (fact->binding!=pushed->binding) continue;
        if (fact!=pushed || fact->epoch!=source_epoch(ctx,ctx->epochs,fact->binding)) return true;
        return source_fact_push_member(ctx,pushed->binding,pushed->prefix,XR_XIR_UNIT);
    }
    return true;
}
/* Pattern declarations own lexical identity before any runtime payload exists. */
static bool source_match_prepare(SourceContext *ctx, SourceExpressionPlan *plan) {
    if (plan->match || !plan->left->type_ready) return true;
    AstNode *node=plan->syntax;MatchExprNode *match=&node->as.match_expr;
    if (match->arm_count<=0 || (uint32_t)match->arm_count>UINT32_MAX/2)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"match requires arms and a scrutinee");
    XrXirType type=plan->left->ground_type;
    if(source_interface_value(ctx,type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface value does not expose a variant");
    if (source_pattern_product_kind(ctx,type)==XR_XIR_OP_COUNT && !xr_xir_type_is_enum(&ctx->types,type) &&
        !xr_xir_data_union_shape(&ctx->types,type) &&
        type!=XR_XIR_BOOL && type!=XR_XIR_RUNE && type!=XR_XIR_STRING &&
        !xr_xir_type_is_number(type) && !xr_xir_type_is_array(&ctx->types,type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"match scrutinee family is not admitted");
    SourceMatchPlan *prepared=source_recipe_storage(ctx,1,sizeof(*prepared));
    if (!prepared) return false;
    prepared->count=(uint32_t)match->arm_count;
    prepared->flat=xr_xir_type_is_enum(&ctx->types,type);
    if (!source_match_normalize_arms(ctx,node,type,&prepared->arms,&prepared->exhaustive)) return false;
    prepared->guards=source_recipe_storage(ctx,prepared->count,sizeof(*prepared->guards));
    prepared->values=source_recipe_storage(ctx,prepared->count,sizeof(*prepared->values));
    if (!prepared->guards || !prepared->values) return false;
    SourceName *saved=ctx->locals,*scope=ctx->scope;bool ready=true;XrXirType result=XR_XIR_UNIT;
    XrHirBodyScope typed_scope=ctx->bodies[ctx->function].typed_scope;
    for (uint32_t i=0;i<prepared->count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        ctx->locals=saved;ctx->scope=saved;ctx->bodies[ctx->function].typed_scope=prepared->arms[i].typed_scope;
        for (SourceName *symbol=prepared->arms[i].bindings;symbol;symbol=symbol->next) {
            if (prepared->flat && source_root_type(ctx,symbol->type)) prepared->flat=false;
            if (ctx->diagnostic.status!=XR_XIR_OK) return false;
            SourceName *bound=source_recipe_storage(ctx,1,sizeof(*bound));
            if (!bound) return false;
            *bound=*symbol;bound->next=ctx->locals;ctx->locals=bound;
        }
        MatchArmNode *arm=&match->arms[i]->as.match_arm;
        /* More general arms may reject their input after binding a payload.
         * They need separate exit edges before we can publish lexical facts. */
        if (arm->guard || arm->body->type==AST_BLOCK || !source_pattern_flat_variant(&prepared->arms[i]))
            prepared->flat=false;
        const SourceFact *narrowed=NULL;
        if (!source_match_arm_narrow(ctx,plan->left,&prepared->arms[i],&narrowed)) return false;
        if (arm->guard && !(prepared->guards[i]=source_plan_collect(ctx,arm->guard,(SourceExpectedType){false,XR_XIR_UNIT, false, false}))) return false;
        /* A block introduces declarations in sequence; collect it at that lexical event. */
        if (arm->body->type!=AST_BLOCK) {
            prepared->values[i]=source_plan_collect(ctx,arm->body,(SourceExpectedType){false,XR_XIR_UNIT, false, false});
            if (!prepared->values[i]) return false;
            if (!prepared->values[i]->type_ready) ready=false;
            else if (!i) result=prepared->values[i]->ground_type;
            else if (result!=prepared->values[i]->ground_type) ready=false;
        } else ready=false;
        if (!source_match_arm_unnarrow(ctx,narrowed)) return false;
    }
    if (!prepared->flat) ctx->bodies[ctx->function].lexical_unresolved=true;
    ctx->locals=saved;ctx->scope=scope;
    ctx->bodies[ctx->function].typed_scope=typed_scope;plan->match=prepared;
    if (ready) {plan->type_ready=true;plan->ground_type=result;}
    return true;
}
static bool source_match_bind(SourceContext *ctx, SourceName *symbol, SourceValue value) {
    if(!symbol)return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"pattern binding type is inconsistent");
    XrHirBodyBinding declaration={0};if(!source_hir_binding_receive(ctx,symbol,&declaration))return false;
    SourceName *binding=source_alloc(ctx,1,sizeof(*binding));if(!binding)return false;
    *binding=*symbol;binding->next=ctx->locals;
    XrXirStatus status=xr_hir_body_binding_instance(ctx->typed_body,declaration,ctx->bodies[ctx->function].typed_scope,
        ctx->request,&binding->typed_binding);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"pattern binding has no actual declaration instance");
    XrHirBindingUseInput input={.types=&ctx->types,.scope=ctx->bodies[ctx->function].typed_scope,.origin=source_hir_origin(ctx,symbol->node,symbol->declaration),
        .kind=XR_HIR_BINDING_INITIALIZE,.value=value.type,.value_id=value.id,.type_failure="pattern binding type is inconsistent"};
    XrHirBindingAction action;const char *reason=NULL;
    status=xr_hir_body_binding_use(ctx->typed_body,binding->typed_binding,&input,ctx->request,&action,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,reason?reason:"pattern binding type is inconsistent");
    if(!source_hir_binding_emitted(ctx,&action,&value,ctx->bodies[ctx->function].count))return false;
    binding->kind=value.type==XR_XIR_UNIT ? SOURCE_UNIT_LOCAL : SOURCE_LOCAL;
    binding->index=value.type==XR_XIR_UNIT ? UINT32_MAX : value.id;ctx->locals=binding;
    return true;
}

typedef struct SourceMatchFailure {
    struct SourceMatchFailure *next;
    uint32_t instruction, target;
} SourceMatchFailure;
static bool source_match_test(SourceContext *ctx, SourceValue condition, bool truth, SourceMatchFailure **failures) {
    SourceMatchFailure *failure=source_alloc(ctx,1,sizeof(*failure));
    if (!failure) return false;
    SourceFunction *body=&ctx->bodies[ctx->function];
    *failure=(SourceMatchFailure){*failures,body->count,truth?1u:0u}; *failures=failure;
    XrXirInstruction branch={XR_XIR_BRANCH,XR_XIR_UNIT,{condition.id,0},{0},0, {0}};
    branch.targets[truth?0:1]=body->block_count;
    return source_recipe_record(ctx,branch,NULL) && begin_block(ctx);
}
#include "xxir_source_pattern_array.inc.c"
static bool source_pattern_integer_value(SourceContext *ctx, XrXirType type, uint64_t key, SourceValue *value) {
    uint64_t bias=source_pattern_integer_bias(type), bits=key^bias;
    if (bits&bias) bits|=~source_pattern_integer_max(type);
    int64_t payload=bits<=INT64_MAX?(int64_t)bits:-1-(int64_t)(UINT64_MAX-bits);
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,type,{0},{0},payload, {0}},value);
}
static bool source_match_variant_test(SourceContext *ctx, uint32_t variant,
    SourceValue receiver, SourceMatchFailure **failures) {
    SourceValue tag,ordinal,condition;
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ENUM_TAG,XR_XIR_I64,{receiver.id,0},{0},0,{0}},&tag) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},variant,{0}},&ordinal) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_EQ_INT,XR_XIR_BOOL,{tag.id,ordinal.id},{0},0,{0}},&condition) &&
        source_match_test(ctx,condition,true,failures);
}
static bool source_match_payload(SourceContext *ctx, SourceMatchPattern *pattern,
    SourceValue receiver, bool test, SourceMatchFailure **failures, uint32_t depth) {
    if (!pattern) return true;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (depth>=128) return source_fail(ctx,pattern->node,XR_XIR_BUDGET,"pattern generation depth exhausted");
    if (pattern->binding) return source_match_bind(ctx,pattern->symbol,receiver);
    if (pattern->any) return true;
    if (pattern->boolean) return !test || source_match_test(ctx,receiver,pattern->truth,failures);
    if (pattern->node->type==AST_PATTERN_RANGE) {
        if (!test) return true;
        SourceValue low,high,condition;
        if (pattern->empty) return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_BOOL,XR_XIR_BOOL,{0},{0},0, {0}},&condition) &&
            source_match_test(ctx,condition,true,failures);
        return source_pattern_integer_value(ctx,pattern->type,pattern->low,&low) &&
            source_binary_apply(ctx,pattern->node,AST_BINARY_GE,receiver,low,&condition) &&
            source_match_test(ctx,condition,true,failures) &&
            source_pattern_integer_value(ctx,pattern->type,pattern->high,&high) &&
            source_binary_apply(ctx,pattern->node,AST_BINARY_LE,receiver,high,&condition) &&
            source_match_test(ctx,condition,true,failures);
    }
    if (pattern->literal) {
        SourceValue literal,condition;
        if (pattern->type==XR_XIR_STRING || pattern->type==XR_XIR_RUNE) {
            if (!source_literal(ctx,pattern->literal,&literal)) return false;
        } else if (!source_recipe_record(ctx,(XrXirInstruction){xr_xir_float_bits(pattern->type)?XR_XIR_CONST_FLOAT:XR_XIR_CONST_INT,
            pattern->type,{0},{0},pattern->literal_payload, {0}},&literal)) return false;
        return !test || (source_binary_apply(ctx,pattern->node,AST_BINARY_EQ,receiver,literal,&condition) &&
            source_match_test(ctx,condition,true,failures));
    }
    if (pattern->array) return source_match_array_payload(ctx,pattern,receiver,test,failures);
    if (pattern->product) {
        for (uint32_t i=0;i<pattern->count;++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            SourceMatchPattern *child=pattern->fields[i];
            if (!child || (child->any && !child->binding)) continue;
            SourceValue value;
            if (!source_pattern_product_value(ctx,pattern,i,receiver,&value) ||
                !source_match_payload(ctx,child,value,test,failures,depth+1)) return false;
        }
        return true;
    }
    /* A synthesized-enum member test is one tag comparison; a Class-only member
     * set lowers to one nominal identity read. Both are XR_XIR_DATA_UNION_IS. */
    if (pattern->node && pattern->node->type==AST_PATTERN_TYPE) {
        SourceValue condition;
        if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_DATA_UNION_IS,XR_XIR_BOOL,
            {receiver.id,0},{0},(int64_t)pattern->type,{0}},&condition) ||
            (test && !source_match_test(ctx,condition,true,failures))) return false;
        SourceMatchPattern *child=pattern->count==1?pattern->fields[0]:NULL;
        if (!child) return true;
        /* The arm is reached only on the tested variant, so the member read is proven. */
        SourceValue member;
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_DATA_UNION_GET,pattern->type,
            {receiver.id,0},{0},0,{0}},&member) && source_match_payload(ctx,child,member,test,failures,depth+1);
    }
    SourceEnumSelection *selected=&pattern->selection;
    if (test && !source_match_variant_test(ctx,selected->variant,receiver,failures)) return false;
    for (uint32_t i=0;i<pattern->count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        SourceMatchPattern *child=pattern->fields[i];
        if (!child || (child->any && !child->binding)) continue;
        SourceValue value;
        if (!source_hir_nominal_get(ctx,child->node,receiver,i,selected->variant,&value) ||
            !source_match_payload(ctx,child,value,test,failures,depth+1)) return false;
    }
    return true;
}
#include "xxir_source_match_alternatives.inc.c"
static bool source_match_body(SourceContext *ctx, AstNode *node, SourceExpectedType expected,
    SourceExpectedType task_context, SourceValue *value) {
    if (node->type != AST_BLOCK) return source_task_expression(ctx, node, expected, task_context, value);
    *value=(SourceValue){.id=0,.type=XR_XIR_UNIT,.place={0}};
    for (int i=0;i<node->as.block.count;++i) {
        AstNode *part=node->as.block.statements[i];
        if (i+1==node->as.block.count && part->type==AST_EXPR_STMT)
            return source_task_expression(ctx, part->as.expr_stmt, expected, task_context, value);
        if (!statement(ctx,part,false)) return false;
        if (ctx->returned) {
            if (i+1!=node->as.block.count) return source_fail(ctx,part,XR_XIR_BAD_STRUCTURE,"unreachable match statements are not admitted");
            return true;
        }
    }
    return true;
}
static bool source_match(SourceContext *ctx, AstNode *node, SourceExpectedType expected, bool result_required, SourceValue *value) {
    MatchExprNode *match=&node->as.match_expr; SourceValue receiver;
    SourceExpressionPlan *plan=ctx->active_expression;
    if (!plan || plan->syntax!=node || !plan->left || !source_plan_complete(ctx,plan->left,&receiver)) return false;
    if (!source_match_prepare(ctx,plan)) return false;
    SourceMatchPlan *prepared=plan->match;
    if (!prepared) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"match scrutinee type is not ready");
    uint32_t count=prepared->count;SourceMatchArm *patterns=prepared->arms;bool exhaustive=prepared->exhaustive;
    SourceValue *inputs=source_recipe_storage(ctx,count*2,sizeof(*inputs)); uint32_t *jumps=source_recipe_storage(ctx,count,sizeof(*jumps));
    if (!inputs || !jumps) return false;
    SourceFunction *body=&ctx->bodies[ctx->function];
    SourceName *saved=ctx->locals,*scope=ctx->scope; XrXirType result=XR_XIR_UNIT;
    XrHirBodyScope typed_scope=body->typed_scope; uint32_t entry=body->frontier;
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t continuing=0;
    for (uint32_t i=0;i<count;++i) {
        MatchArmNode *arm=&match->arms[i]->as.match_arm; SourceMatchFailure *failures=NULL;
        ctx->locals=saved; ctx->scope=saved;
        bool test=i+1<count || !exhaustive;
        if (prepared->flat) {
            if (test && !source_match_variant_test(ctx,patterns[i].patterns->selection.variant,receiver,&failures))
                return false;
            test=false;
            if (!source_hir_scope_activate(ctx,patterns[i].typed_scope,typed_scope)) return false;
        } else body->typed_scope=patterns[i].typed_scope;
        if (!source_match_alternatives(ctx,&patterns[i],receiver,test,&failures)) return false;
        const SourceFact *narrowed=NULL;
        if (!source_match_arm_narrow(ctx,plan->left,&patterns[i],&narrowed)) return false;
        if (arm->guard) {
            SourceValue condition;
            if (!source_plan_complete(ctx,prepared->guards[i],&condition)) return false;
            if (condition.type!=XR_XIR_BOOL) return source_fail(ctx,arm->guard,XR_XIR_BAD_TYPE,"match guard requires bool");
            if (!source_match_test(ctx,condition,true,&failures)) return false;
        }
        SourceValue output;
        if (prepared->values[i]) {
            prepared->values[i]->expected=expected;
            if (!source_task_result_hint(ctx,prepared->values[i],plan->task_element_context,0) ||
                !source_plan_complete(ctx,prepared->values[i],&output)) return false;
        } else if (!source_match_body(ctx,arm->body,expected,plan->task_element_context,&output)) return false;
        if (prepared->flat || body->frontier!=entry) {
            if (!source_scope_end(ctx,typed_scope,entry)) return false;
        } else body->typed_scope=typed_scope;
        if (!ctx->returned) {
            if (!continuing) result=output.type;
            else if (result!=output.type) return source_fail(ctx,arm->body,XR_XIR_BAD_TYPE,"match arms need the same admitted type");
            inputs[continuing*2]=(SourceValue){.id=body->current_block.identity,.type=XR_XIR_UNIT,.place={0}};
            inputs[continuing*2+1]=output; jumps[continuing++]=body->count;
            if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0, {0}},NULL)) return false;
        }
        if (!source_match_arm_unnarrow(ctx,narrowed)) return false;
        uint32_t next=body->block_count;
        for (SourceMatchFailure *f=failures;f;f=f->next) body->recipes[f->instruction].instruction.targets[f->target]=next;
        if (i+1<count && !begin_block(ctx)) return false;
    }
    ctx->locals=saved; ctx->scope=scope;
    if (!exhaustive && (!begin_block(ctx) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_MATCH_FAIL,XR_XIR_UNIT,{0},{0},0, {0}},NULL))) return false;
    if (!continuing) {
        if (result_required) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"never-valued expression context is not admitted");
        ctx->returned=true; *value=(SourceValue){.id=0,.type=XR_XIR_UNIT,.place={0}}; return true;
    }
    uint32_t join=body->block_count;
    if (!begin_block(ctx)) return false;
    for (uint32_t i=0;i<continuing;++i) body->recipes[jumps[i]].instruction.targets[0]=join;
    if (result==XR_XIR_UNIT) { *value=(SourceValue){.id=0,.type=XR_XIR_UNIT,.place={0}}; return true; }
    /* The ordinary PHI does not transfer a callable owner across an arm
     * exit. Keep the same restriction for wrapped and nested callable roots. */
    if (prepared->flat && source_root_type(ctx,result)) body->lexical_unresolved=true;
    if (ctx->diagnostic.status!=XR_XIR_OK) return false;
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_PHI,result,{0},{0},0, {0}},inputs,continuing*2,value);
}
