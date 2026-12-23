/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_literal_operand.inc.c - Operands made of numeric literals only
 */
/* Such an operand has no type of its own and takes the type of the operand
 * beside it. Conditions and shift counts inside it keep their own type. */
static bool source_literal_operand(const SourceContext *ctx, const SourceNode *node,uint32_t depth) {
    if (!node || depth>=128) return false;
    switch (source_form(ctx, node)) {
    case AST_LITERAL_INT:case AST_LITERAL_FLOAT:return true;
    case AST_GROUPING:return source_literal_operand(ctx, source_grouping_form(ctx, node),depth+1);
    case AST_UNARY_NEG:case AST_UNARY_BNOT:return source_literal_operand(ctx, source_unary_form(ctx, node).operand,depth+1);
    case AST_BINARY_LSHIFT:case AST_BINARY_RSHIFT:return source_literal_operand(ctx, source_binary_form(ctx, node).left,depth+1);
    case AST_BINARY_ADD:case AST_BINARY_SUB:case AST_BINARY_MUL:case AST_BINARY_DIV:case AST_BINARY_MOD:
    case AST_BINARY_BAND:case AST_BINARY_BOR:case AST_BINARY_BXOR:
        return source_literal_operand(ctx, source_binary_form(ctx, node).right,depth+1) && source_literal_operand(ctx, source_binary_form(ctx, node).left,depth+1);
    case AST_TERNARY:
        return source_literal_operand(ctx, source_ternary_form(ctx, node).true_expr,depth+1) &&
            source_literal_operand(ctx, source_ternary_form(ctx, node).false_expr,depth+1);
    default:return false;
    }
}
/* When the operand beside it is typed only by being checked, an operand of
 * literals is emitted after it. Evaluation order stays as written: what the
 * literals depend on, their conditions and shift counts, is completed first
 * and kept in its plan. Those plans are the reads of the operand. */
static bool source_literal_count_read(const SourceContext *ctx, const SourceExpressionPlan *plan) {
    AstNodeType type=source_form(ctx, plan->syntax);
    return (type==AST_BINARY_LSHIFT || type==AST_BINARY_RSHIFT) && !plan->right->integer.present;
}
static bool source_literal_reads(const SourceContext *ctx, const SourceExpressionPlan *plan) {
    if (!plan->left) return false;
    return source_form(ctx, plan->syntax)==AST_TERNARY || source_literal_count_read(ctx, plan) ||
        source_literal_reads(ctx, plan->left) || (plan->right && source_literal_reads(ctx, plan->right));
}
/* The value of integer literals computed in their final type. */
static bool source_literal_value(const SourceContext *ctx, const SourceExpressionPlan *plan,XrXirType type,int64_t *value) {
    AstNodeType kind=source_form(ctx, plan->syntax);
    XrXirIntegerFormat format=xr_xir_integer_format(type);
    int64_t left,right;
    if (plan->integer.present) {
        uint64_t bits=plan->integer.negative ? UINT64_C(0)-plan->integer.magnitude : plan->integer.magnitude;
        return xr_xir_integer_arithmetic(format,XR_XIR_ARITH_ADD,xr_integer_signed_from_bits(bits),0,value)==XR_XIR_RUN_OK;
    }
    if (!plan->left || kind==AST_TERNARY || !source_literal_value(ctx, plan->left,type,&left)) return false;
    if (kind==AST_GROUPING) {*value=left;return true;}
    if (kind==AST_UNARY_NEG || kind==AST_UNARY_BNOT) {
        /* ~x is -x - 1, which an unsigned format can represent at every step. */
        return xr_xir_integer_arithmetic(format,XR_XIR_ARITH_SUB,0,left,&right)==XR_XIR_RUN_OK &&
            xr_xir_integer_arithmetic(format,XR_XIR_ARITH_SUB,right,kind==AST_UNARY_BNOT,value)==XR_XIR_RUN_OK;
    }
    if (!plan->right) return false;
    bool shift=kind==AST_BINARY_LSHIFT || kind==AST_BINARY_RSHIFT;
    return source_literal_value(ctx, plan->right,shift ? XR_XIR_I64 : type,&right) &&
        xr_xir_integer_arithmetic(format,source_integer_operator(kind),left,right,value)==XR_XIR_RUN_OK;
}
static bool source_literal_nonzero(const SourceContext *ctx, const SourceExpressionPlan *plan,XrXirType type) {
    AstNodeType kind=source_form(ctx, plan->syntax);int64_t value;
    if (plan->left && kind==AST_GROUPING) return source_literal_nonzero(ctx, plan->left,type);
    if (plan->left && kind==AST_TERNARY)
        return source_literal_nonzero(ctx, plan->left,type) && source_literal_nonzero(ctx, plan->right,type);
    return source_literal_value(ctx, plan,type,&value) && value;
}
/* A division that traps has to trap where it is written, so it cannot wait. */
static bool source_literal_traps(const SourceContext *ctx, const SourceExpressionPlan *plan,XrXirType type) {
    if (!plan->left) return false;
    AstNodeType kind=source_form(ctx, plan->syntax);
    if ((kind==AST_BINARY_DIV || kind==AST_BINARY_MOD) && !source_literal_nonzero(ctx, plan->right,type)) return true;
    bool count=kind==AST_BINARY_LSHIFT || kind==AST_BINARY_RSHIFT;
    return source_literal_traps(ctx, plan->left,type) || (plan->right && !count && source_literal_traps(ctx, plan->right,type));
}
/* Gives every read of an arm a value on the path that skips the arm. */
static bool source_literal_defaults(SourceContext *ctx,const SourceExpressionPlan *plan,SourceValue **cursor,uint32_t *count) {
    if (!plan->left) return true;
    const SourceExpressionPlan *read=source_form(ctx, plan->syntax)==AST_TERNARY ? plan->condition :
        source_literal_count_read(ctx, plan) ? plan->right : NULL;
    if (read) {
        if (*cursor) {
            XrXirType type=read->value.type;
            if (!source_recipe_record(ctx,(XrXirInstruction){
                .op=type==XR_XIR_BOOL ? XR_XIR_CONST_BOOL : XR_XIR_CONST_INT,.type=type},(*cursor)++)) return false;
        }
        ++*count;
    }
    return source_literal_defaults(ctx,plan->left,cursor,count) &&
        (!plan->right || read==plan->right || source_literal_defaults(ctx,plan->right,cursor,count));
}
static bool source_literal_merge(SourceContext *ctx,SourceExpressionPlan *plan,uint32_t taken,uint32_t skipped,
    const SourceValue **cursor) {
    if (!plan->left) return true;
    SourceExpressionPlan *read=source_form(ctx, plan->syntax)==AST_TERNARY ? plan->condition :
        source_literal_count_read(ctx, plan) ? plan->right : NULL;
    if (read) {
        SourceValue inputs[]={{.id=taken,.type=XR_XIR_UNIT,.place={0}},read->value,
            {.id=skipped,.type=XR_XIR_UNIT,.place={0}},*(*cursor)++};
        if (taken>skipped) {
            SourceValue block=inputs[0],value=inputs[1];
            inputs[0]=inputs[2];inputs[1]=inputs[3];inputs[2]=block;inputs[3]=value;
        }
        if (!source_recipe_group(ctx,(XrXirInstruction){XR_XIR_PHI,read->value.type,{0},{0},0,{0}},inputs,4,&read->value)) return false;
    }
    return source_literal_merge(ctx,plan->left,taken,skipped,cursor) &&
        (!plan->right || read==plan->right || source_literal_merge(ctx,plan->right,taken,skipped,cursor));
}
static bool source_literal_hold(SourceContext *ctx,SourceExpressionPlan *plan);
static bool source_literal_jump(SourceContext *ctx,uint32_t *jump,uint32_t *end) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    *end=body->current_block.identity;*jump=body->count;
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL);
}
/* A read inside an arm runs only when the arm is chosen. */
static bool source_literal_hold_arms(SourceContext *ctx,SourceExpressionPlan *plan,SourceValue condition) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    uint32_t branch=body->count,yes_block=body->block_count,yes_jump,no_jump,yes_end,no_end,yes_count=0,no_count=0;
    SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_BRANCH,XR_XIR_UNIT,{condition.id},{0},0,{0}},NULL) ||
        !begin_block(ctx) || !source_condition_enter(ctx,plan->condition,true) || !source_literal_hold(ctx,plan->left)) return false;
    SourceFact *yes_facts=ctx->facts;SourceEpoch *yes_epochs=ctx->epochs;
    ctx->facts=facts;ctx->epochs=epochs;
    if (!source_literal_jump(ctx,&yes_jump,&yes_end)) return false;
    uint32_t no_block=body->block_count;
    if (!begin_block(ctx) || !source_condition_enter(ctx,plan->condition,false) || !source_literal_hold(ctx,plan->right)) return false;
    SourceFact *joined=NULL;
    if (!source_facts_join(ctx,yes_facts,yes_epochs,ctx->facts,ctx->epochs,&joined)) return false;
    ctx->facts=joined;
    SourceValue *none=NULL;
    if (!source_literal_defaults(ctx,plan->left,&none,&yes_count) ||
        !source_literal_defaults(ctx,plan->right,&none,&no_count)) return false;
    SourceValue *skipped=source_alloc(ctx,yes_count+no_count,sizeof(*skipped)),*cursor=skipped;
    uint32_t emitted=0;
    if (!skipped || !source_literal_defaults(ctx,plan->left,&cursor,&emitted) || !source_literal_jump(ctx,&no_jump,&no_end)) return false;
    if (no_count) {
        /* The types of these reads are known only after the other arm. */
        body->recipes[yes_jump].instruction.targets[0]=body->block_count;
        if (!begin_block(ctx) || !source_literal_defaults(ctx,plan->right,&cursor,&emitted) ||
            !source_literal_jump(ctx,&yes_jump,&yes_end)) return false;
    }
    uint32_t join=body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[0]=yes_block;body->recipes[branch].instruction.targets[1]=no_block;
    body->recipes[yes_jump].instruction.targets[0]=join;body->recipes[no_jump].instruction.targets[0]=join;
    const SourceValue *input=skipped;
    return source_literal_merge(ctx,plan->left,yes_end,no_end,&input) &&
        source_literal_merge(ctx,plan->right,no_end,yes_end,&input);
}
static bool source_literal_hold(SourceContext *ctx,SourceExpressionPlan *plan) {
    if (!plan->left) return true;
    if (source_form(ctx, plan->syntax)==AST_TERNARY) {
        SourceValue condition;XrXirTypedBoolean typed;
        if (!source_plan_complete(ctx,plan->condition,&condition) ||
            !source_boolean_check(ctx,plan->syntax,XR_XIR_TYPED_BOOLEAN_CONDITIONAL,&condition,&typed)) return false;
        return (!source_literal_reads(ctx, plan->left) && !source_literal_reads(ctx, plan->right)) ||
            source_literal_hold_arms(ctx,plan,condition);
    }
    if (!source_literal_hold(ctx,plan->left)) return false;
    if (source_literal_count_read(ctx, plan)) {
        SourceValue count;
        return source_plan_complete(ctx,plan->right,&count);
    }
    return !plan->right || source_literal_hold(ctx,plan->right);
}
/* Completes both operands when the first is made of literals and the second
 * is typed only by being checked. */
static bool source_literal_operand_first(SourceContext *ctx,SourceExpressionPlan *first,SourceExpressionPlan *second,
    SourceValue *left,SourceValue *right) {
    if (!source_literal_hold(ctx,first) || !source_plan_complete(ctx,second,right)) return false;
    /* The kept conditions carry facts from before the second operand ran. */
    SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;
    if (xr_xir_type_is_number(right->type)) first->expected=(SourceExpectedType){true,right->type,false,false};
    if (!source_plan_complete(ctx,first,left)) return false;
    ctx->facts=facts;ctx->epochs=epochs;
    if (!xr_xir_type_is_integer(left->type) || !source_literal_traps(ctx, first,left->type)) return true;
    SourceNode *syntax=first->syntax;
    while (source_form(ctx, syntax)==AST_GROUPING) syntax=source_grouping_form(ctx, syntax);
    return source_fail(ctx,syntax,XR_XIR_BAD_TYPE,
        "a literal divisor that may be zero needs an explicit type beside an operand typed later");
}
