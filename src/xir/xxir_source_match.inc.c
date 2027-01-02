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
    SourceMatchPattern **rows; // the alternatives of all arms, in order
    uint32_t count, row_count;
    bool exhaustive, flat;
} SourceMatchPlan;
/* More general arms may reject their input after binding a payload. They need
 * separate exit edges before we can publish lexical facts. */
static bool source_match_arm_flat(SourceContext *ctx, SourceNode *node, const SourceMatchArm *pattern) {
    const SourceMatchArmForm arm = source_match_arm_form(ctx, node);
    return !arm.guard && !source_is_block(arm.body) && source_pattern_flat_variant(pattern);
}
static bool source_match_prepare(SourceContext *ctx, SourceNode *node, XrXirType type, SourceMatchPlan *output) {
    SourceMatchExprForm match = source_match_expr_form(ctx, node);
    if (match.arm_count<=0 || (uint32_t)match.arm_count>UINT32_MAX/2)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"match requires arms and a scrutinee");
    if(source_interface_value(ctx,type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"interface value does not expose a variant");
    if (source_pattern_product_kind(ctx,type)==XR_XIR_OP_COUNT && !xr_xir_type_is_enum(&ctx->types,type) &&
        !xr_xir_data_union_shape(&ctx->types,type) &&
        type!=XR_XIR_BOOL && type!=XR_XIR_RUNE && type!=XR_XIR_STRING &&
        !xr_xir_type_is_number(type) && !xr_xir_type_is_array(&ctx->types,type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"`match` does not take a value of this type");
    *output=(SourceMatchPlan){.count=(uint32_t)match.arm_count,.flat=xr_xir_type_is_enum(&ctx->types,type)};
    if (!source_match_normalize_arms(ctx,node,type,&output->arms,&output->exhaustive)) return false;
    for (uint32_t i=0;i<output->count && output->flat;++i)
        output->flat=source_match_arm_flat(ctx,match.arms[i],&output->arms[i]);
    for (uint32_t i=0;i<output->count;++i) output->row_count+=output->arms[i].count;
    output->rows=source_alloc(ctx,output->row_count,sizeof(*output->rows));
    if (!output->rows) return false;
    for (uint32_t i=0,r=0;i<output->count;++i)
        for (uint32_t j=0;j<output->arms[i].count;++j) output->rows[r++]=&output->arms[i].patterns[j];
    return ctx->diagnostic.status == XR_XIR_OK;
}
/* `const b = a` gives both names one value. When either name is moved away, the
 * new one gets a copy. `name` is the row that declares it. */
static bool source_value_apart(SourceContext *ctx, const XrHirNode *name, XrHirId source, SourceValue *value) {
    if (value->type==XR_XIR_UNIT || !xr_hir_tree_shares_moved(&ctx->tree->view,name->data,source)) return true;
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_COPY,value->type,{value->id,0},{0},0,{0}},value);
}
static bool source_match_bind(SourceContext *ctx, SourceName *symbol, SourceValue value) {
    if(!symbol)return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"pattern binding type is inconsistent");
    XrXirTypedBodyBinding declaration={0};if(!source_hir_binding_receive(ctx,symbol->node,symbol,&declaration))return false;
    SourceName *binding=source_alloc(ctx,1,sizeof(*binding));if(!binding)return false;
    *binding=*symbol;binding->next=ctx->locals;
    XrXirStatus status=xr_xir_typed_body_binding_instance(ctx->typed_body,declaration,ctx->bodies[ctx->function].typed_scope,
        ctx->request,&binding->typed_binding);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"pattern binding has no actual declaration instance");
    XrXirTypedBindingUseInput input={.types=&ctx->types,.scope=ctx->bodies[ctx->function].typed_scope,.origin=source_hir_origin(ctx,symbol->node,symbol->declaration),
        .kind=XR_XIR_TYPED_BINDING_INITIALIZE,.value=value.type,.value_id=value.id,.type_failure="pattern binding type is inconsistent"};
    XrXirTypedBindingAction action;const char *reason=NULL;
    status=xr_xir_typed_body_binding_use(ctx->typed_body,binding->typed_binding,&input,ctx->request,&action,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,reason?reason:"pattern binding type is inconsistent");
    if(!source_hir_binding_emitted(ctx,&action,&value,ctx->bodies[ctx->function].count))return false;
    binding->kind=value.type==XR_XIR_UNIT ? SOURCE_UNIT_LOCAL : SOURCE_LOCAL;
    binding->index=value.type==XR_XIR_UNIT ? UINT32_MAX : value.id;ctx->locals=binding;
    return true;
}

#include "xxir_source_pattern_array.inc.c"
static bool source_pattern_integer_value(SourceContext *ctx, XrXirType type, uint64_t key, SourceValue *value) {
    uint64_t bias=source_pattern_integer_bias(type), bits=key^bias;
    if (bits&bias) bits|=~source_pattern_integer_max(type);
    int64_t payload=bits<=INT64_MAX?(int64_t)bits:-1-(int64_t)(UINT64_MAX-bits);
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,type,{0},{0},payload, {0}},value);
}
/* The tags that the arms of one match have read. An arm takes the tag of an
 * earlier one instead of reading it again. */
typedef struct SourceMatchTags {
    struct SourceMatchTags *fields; // one for each element of a tuple, or NULL
    SourceValue tag;
    bool known;
} SourceMatchTags;
static bool source_match_tag(SourceContext *ctx, SourceValue receiver, SourceMatchTags *tags) {
    if (tags->known) return true;
    tags->known=source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ENUM_TAG,XR_XIR_I64,{receiver.id,0},{0},0,{0}},&tags->tag);
    return tags->known;
}
/* `tags` is NULL for a value that only this arm takes apart. */
static bool source_match_variant_test(SourceContext *ctx, uint32_t variant,
    SourceValue receiver, SourceMatchTags *tags, SourceBranchEnd **failures) {
    SourceMatchTags own={0};
    SourceValue ordinal,condition;
    if (!tags) tags=&own;
    return source_match_tag(ctx,receiver,tags) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},variant,{0}},&ordinal) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_EQ_INT,XR_XIR_BOOL,{tags->tag.id,ordinal.id},{0},0,{0}},&condition) &&
        source_branch_test(ctx,condition,true,failures);
}
/* An arm looks at an element only after the elements before it have matched, so
 * no arm reads one for the arms behind it. The tags that several arms need are
 * therefore read before the first arm. */
static bool source_match_tuple_tags(SourceContext *ctx, SourceMatchPattern *const *rows, uint32_t count,
    SourceValue receiver, SourceMatchTags *tags, uint32_t depth) {
    SourceMatchPattern *shape=NULL;
    for (uint32_t r=0;r<count && !shape;++r) if (rows[r] && rows[r]->product) shape=rows[r];
    if (!shape || shape->product->operation!=XR_XIR_TUPLE_FIELD || !shape->count) return true;
    if (depth>=128) return source_fail(ctx,shape->node,XR_XIR_BUDGET,"pattern generation depth exhausted");
    tags->fields=source_alloc(ctx,shape->count,sizeof(*tags->fields));
    SourceMatchPattern **column=source_alloc(ctx,count,sizeof(*column));
    if (!tags->fields || !column) return false;
    for (uint32_t f=0;f<shape->count;++f) {
        uint32_t variants=0,tuples=0;
        for (uint32_t r=0;r<count;++r) {
            if (ctx->diagnostic.status!=XR_XIR_OK) return false;
            column[r]=rows[r] && rows[r]->product ? rows[r]->fields[f] : NULL;
            variants+=column[r] && column[r]->selection.owner;
            tuples+=column[r] && column[r]->product;
        }
        if (variants<2 && tuples<2) continue;
        SourceValue value;
        if (!source_pattern_product_value(ctx,shape,f,receiver,&value)) return false;
        if (variants ? !source_match_tag(ctx,value,&tags->fields[f]) :
            !source_match_tuple_tags(ctx,column,count,value,&tags->fields[f],depth+1)) return false;
    }
    return true;
}
/* Whether an arm decides about this element without its value. */
static bool source_match_by_tag(const SourceMatchPattern *pattern, bool test, const SourceMatchTags *tags) {
    if (!pattern->selection.owner || (test && !(tags && tags->known))) return false;
    for (uint32_t i=0;i<pattern->count;++i)
        if (pattern->fields[i] && (!pattern->fields[i]->any || pattern->fields[i]->binding)) return false;
    return true;
}
static bool source_match_payload(SourceContext *ctx, SourceMatchPattern *pattern,
    SourceValue receiver, bool test, SourceMatchTags *tags, SourceBranchEnd **failures, uint32_t depth) {
    if (!pattern) return true;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (depth>=128) return source_fail(ctx,pattern->node,XR_XIR_BUDGET,"pattern generation depth exhausted");
    if (pattern->binding) {
        const XrHirDefinition *name=source_definition(ctx,pattern->node);
        return (depth || !name->whole || source_value_apart(ctx,&pattern->node->row,name->whole,&receiver)) &&
            source_match_bind(ctx,pattern->symbol,receiver);
    }
    if (pattern->any) return true;
    if (pattern->boolean) return !test || source_branch_test(ctx,receiver,pattern->truth,failures);
    if (source_is(pattern->node, XR_HIR_NODE_INTERVAL)) {
        if (!test) return true;
        SourceValue low,high,condition;
        if (pattern->empty) return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_BOOL,XR_XIR_BOOL,{0},{0},0, {0}},&condition) &&
            source_branch_test(ctx,condition,true,failures);
        return source_pattern_integer_value(ctx,pattern->type,pattern->low,&low) &&
            source_binary_apply(ctx,pattern->node,XR_HIR_GREATER_EQUAL,receiver,low,&condition) &&
            source_branch_test(ctx,condition,true,failures) &&
            source_pattern_integer_value(ctx,pattern->type,pattern->high,&high) &&
            source_binary_apply(ctx,pattern->node,XR_HIR_LESS_EQUAL,receiver,high,&condition) &&
            source_branch_test(ctx,condition,true,failures);
    }
    if (pattern->literal) {
        SourceValue literal,condition;
        if (pattern->type==XR_XIR_STRING || pattern->type==XR_XIR_RUNE) {
            if (!source_literal(ctx,pattern->literal,&literal)) return false;
        } else if (!source_recipe_record(ctx,(XrXirInstruction){xr_xir_float_bits(pattern->type)?XR_XIR_CONST_FLOAT:XR_XIR_CONST_INT,
            pattern->type,{0},{0},pattern->literal_payload, {0}},&literal)) return false;
        return !test || (source_binary_apply(ctx,pattern->node,XR_HIR_EQUAL,receiver,literal,&condition) &&
            source_branch_test(ctx,condition,true,failures));
    }
    if (pattern->array) return source_match_array_payload(ctx,pattern,receiver,test,failures);
    if (pattern->product) {
        for (uint32_t i=0;i<pattern->count;++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            SourceMatchPattern *child=pattern->fields[i];
            if (!child || (child->any && !child->binding)) continue;
            SourceMatchTags *known=tags && tags->fields ? &tags->fields[i] : NULL;
            SourceValue value={0};
            if ((!source_match_by_tag(child,test,known) &&
                 !source_pattern_product_value(ctx,pattern,i,receiver,&value)) ||
                !source_match_payload(ctx,child,value,test,known,failures,depth+1)) return false;
        }
        return true;
    }
    /* A synthesized-enum member test is one tag comparison; a Class-only member
     * set lowers to one nominal identity read. Both are XR_XIR_DATA_UNION_IS. */
    if (pattern->node && source_is(pattern->node, XR_HIR_NODE_TYPE_SHAPE)) {
        SourceValue condition;
        if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_DATA_UNION_IS,XR_XIR_BOOL,
            {receiver.id,0},{0},(int64_t)pattern->type,{0}},&condition) ||
            (test && !source_branch_test(ctx,condition,true,failures))) return false;
        SourceMatchPattern *child=pattern->count==1?pattern->fields[0]:NULL;
        if (!child) return true;
        /* The arm is reached only on the tested variant, so the member read is proven. */
        SourceValue member;
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_DATA_UNION_GET,pattern->type,
            {receiver.id,0},{0},0,{0}},&member) && source_match_payload(ctx,child,member,test,NULL,failures,depth+1);
    }
    SourceEnumSelection *selected=&pattern->selection;
    if (test && !source_match_variant_test(ctx,selected->variant,receiver,tags,failures)) return false;
    for (uint32_t i=0;i<pattern->count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        SourceMatchPattern *child=pattern->fields[i];
        if (!child || (child->any && !child->binding)) continue;
        SourceValue value;
        if (!source_hir_nominal_get(ctx,child->node,receiver,i,selected->variant,&value) ||
            !source_match_payload(ctx,child,value,test,NULL,failures,depth+1)) return false;
    }
    return true;
}
#include "xxir_source_match_alternatives.inc.c"
/* The arms of a match that stands as a statement are statements as well. */
static bool source_match_body(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, bool result_required,
    SourceValue *value) {
    if (source_is_unvalued(node) || (source_is(node, XR_HIR_NODE_POISON) && !result_required)) {
        *value=(SourceValue){.id=0,.type=XR_XIR_UNIT,.place={0}};
        if (result_required)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,source_is(node, XR_HIR_NODE_DISCARD) ?
                "E0207: `_ =` drops the value, and this arm of the `match` needs one" :
                "E0207: an assignment gives no value, and this arm of the `match` needs one");
        return statement(ctx,node,false);
    }
    if (!source_is_block(node)) {
        if (result_required) return source_expression(ctx, node, expected, value);
        if (!source_dropped(ctx, node, value)) return false;
        *value=(SourceValue){.id=0,.type=XR_XIR_UNIT,.place={0}};
        return true;
    }
    *value=(SourceValue){.id=0,.type=XR_XIR_UNIT,.place={0}};
    for (int i=0;i<source_block_form(ctx, node).count;++i) {
        SourceNode *part=source_block_form(ctx, node).statements[i];
        if (result_required && i+1==source_block_form(ctx, node).count && source_is(part, XR_HIR_NODE_EVALUATE))
            return source_expression(ctx, source_only(ctx, part), expected, value);
        if (!statement(ctx,part,false)) return false;
        if (ctx->returned) {
            if (i+1!=source_block_form(ctx, node).count) return source_fail(ctx,part,XR_XIR_BAD_STRUCTURE,"the statements after this `match` can never run");
            return true;
        }
    }
    return true;
}
static bool source_match(SourceContext *ctx, SourceNode *node, SourceExpectedType expected, bool result_required, SourceValue *value) {
    SourceMatchExprForm match = source_match_expr_form(ctx, node); SourceValue receiver;
    SourceMatchPlan plan;
    if (!expression(ctx,match.expr,&receiver) || !source_match_prepare(ctx,node,receiver.type,&plan)) return false;
    source_recipe_hold(ctx,receiver.id);
    uint32_t count=plan.count;SourceMatchArm *patterns=plan.arms;bool exhaustive=plan.exhaustive;
    SourceValue *inputs=source_recipe_storage(ctx,count*2,sizeof(*inputs)); uint32_t *jumps=source_recipe_storage(ctx,count,sizeof(*jumps));
    if (!inputs || !jumps) return false;
    SourceFunction *body=&ctx->bodies[ctx->function];
    SourceName *saved=ctx->locals,*scope=ctx->scope; XrXirType result=XR_XIR_UNIT;
    XrXirTypedBodyScope typed_scope=body->typed_scope; uint32_t entry=body->frontier;
    if (!body->block_count && !begin_block(ctx)) return false;
    SourceMatchTags tags={0};
    if (plan.row_count>1 && !source_match_tuple_tags(ctx,plan.rows,plan.row_count,receiver,&tags,0)) return false;
    uint32_t continuing=0;
    for (uint32_t i=0;i<count;++i) {
        SourceMatchArmForm arm = source_match_arm_form(ctx, match.arms[i]); SourceBranchEnd *failures=NULL;
        ctx->locals=saved; ctx->scope=saved;
        bool test=i+1<count || !exhaustive;
        if (plan.flat) {
            if (test && !source_match_variant_test(ctx,patterns[i].patterns->selection.variant,receiver,&tags,&failures))
                return false;
            test=false;
            if (!source_hir_scope_activate(ctx,patterns[i].typed_scope,typed_scope)) return false;
        } else body->typed_scope=patterns[i].typed_scope;
        if (!source_match_alternatives(ctx,&patterns[i],receiver,test,&tags,&failures)) return false;
        if (arm.guard && !source_condition(ctx,arm.guard,arm.guard,XR_XIR_TYPED_BOOLEAN_GUARD,&failures)) return false;
        SourceValue output;
        if (!source_match_body(ctx,arm.body,expected,result_required,&output)) return false;
        if (plan.flat || body->frontier!=entry) {
            if (!source_scope_end(ctx,typed_scope,entry)) return false;
        } else body->typed_scope=typed_scope;
        if (!ctx->returned) {
            if (!continuing) result=output.type;
            else if (result!=output.type) return source_fail(ctx,arm.body,XR_XIR_BAD_TYPE,"the arms of a `match` that gives a value need one type");
            inputs[continuing*2]=(SourceValue){.id=body->current_block.identity,.type=XR_XIR_UNIT,.place={0}};
            inputs[continuing*2+1]=output; jumps[continuing++]=body->count;
            if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0, {0}},NULL)) return false;
        }
        uint32_t next=body->block_count;
        source_branch_arrive(ctx,failures,next);
        if (i+1<count && !begin_block(ctx)) return false;
    }
    ctx->locals=saved; ctx->scope=scope;
    if (!exhaustive && (!begin_block(ctx) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_MATCH_FAIL,XR_XIR_UNIT,{0},{0},0, {0}},NULL))) return false;
    if (!continuing) {
        if (result_required) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"an expression that never gives a value cannot be used here");
        ctx->returned=true; *value=(SourceValue){.id=0,.type=XR_XIR_UNIT,.place={0}}; return true;
    }
    uint32_t join=body->block_count;
    if (!begin_block(ctx)) return false;
    for (uint32_t i=0;i<continuing;++i) body->recipes[jumps[i]].instruction.targets[0]=join;
    if (result==XR_XIR_UNIT) { *value=(SourceValue){.id=0,.type=XR_XIR_UNIT,.place={0}}; return true; }
    if (ctx->diagnostic.status!=XR_XIR_OK) return false;
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_PHI,result,{0},{0},0, {0}},inputs,continuing*2,value);
}
