/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_integer_methods.inc.c - Definition-owned integer value recipes
 *
 * KEY CONCEPT: Governed member identities select ordinary verified arithmetic.
 */
static bool source_overflowing_type(SourceContext *ctx,XrXirType element,XrXirType *type) {
    XrXirCallableParameter *fields=source_alloc(ctx,2,sizeof(*fields));
    if (!fields) return false;
    fields[0]=(XrXirCallableParameter){.type=element};
    fields[1]=(XrXirCallableParameter){.type=XR_XIR_BOOL};
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_TUPLE,.parameters=fields,.parameter_count=2},type);
}
static bool source_integer_abs(SourceContext *ctx,SourceValue receiver,SourceValue *value) {
    SourceValue count, sign, folded;
    /* Arithmetic right shift yields zero or all ones. The modular identity
     * preserves MIN rather than invoking a signed host negation overflow. */
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},63,{0}},&count) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_SHR_INT,XR_XIR_I64,{receiver.id,count.id},{0},0,{0}},&sign) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_XOR_INT,XR_XIR_I64,{receiver.id,sign.id},{0},0,{0}},&folded) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_SUB_INT,XR_XIR_I64,{folded.id,sign.id},{0},0,{0}},value);
}
static bool source_integer_extreme(SourceContext *ctx,SourceValue left,
    SourceValue right,bool maximum,SourceValue *value) {
    SourceValue shift,a,b,difference,sign,different,mix,mask,bits;
    /* Select by the left sign when signs differ, otherwise by the wrapped
     * difference sign. This handles both endpoint overflow cases. */
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},63,{0}},&shift) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_SHR_INT,XR_XIR_I64,{left.id,shift.id},{0},0,{0}},&a) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_SHR_INT,XR_XIR_I64,{right.id,shift.id},{0},0,{0}},&b) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_SUB_INT,XR_XIR_I64,{left.id,right.id},{0},0,{0}},&difference) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_SHR_INT,XR_XIR_I64,{difference.id,shift.id},{0},0,{0}},&sign) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_XOR_INT,XR_XIR_I64,{a.id,b.id},{0},0,{0}},&different) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_XOR_INT,XR_XIR_I64,{sign.id,a.id},{0},0,{0}},&mix) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_AND_INT,XR_XIR_I64,{mix.id,different.id},{0},0,{0}},&mix) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_XOR_INT,XR_XIR_I64,{sign.id,mix.id},{0},0,{0}},&mask) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_XOR_INT,XR_XIR_I64,{left.id,right.id},{0},0,{0}},&bits) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_AND_INT,XR_XIR_I64,{bits.id,mask.id},{0},0,{0}},&bits) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_XOR_INT,XR_XIR_I64,{bits.id,maximum ? left.id : right.id},{0},0,{0}},value);
}
static bool source_integer_pick(SourceContext *ctx,SourceValue condition,
    SourceValue yes,SourceValue no,SourceValue *value) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (yes.type != no.type || condition.type != XR_XIR_BOOL)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"integer recipe selection shape is invalid");
    uint32_t branch = body->count, yes_block = body->block_count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_BRANCH,XR_XIR_UNIT,{condition.id},{0},0,{0}},NULL) ||
        !begin_block(ctx)) return false;
    uint32_t yes_end = body->current_block.identity, yes_jump = body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL)) return false;
    uint32_t no_block = body->block_count;
    if (!begin_block(ctx)) return false;
    uint32_t no_end = body->current_block.identity, no_jump = body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL)) return false;
    uint32_t join = body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[0] = yes_block;
    body->recipes[branch].instruction.targets[1] = no_block;
    body->recipes[yes_jump].instruction.targets[0] = join;
    body->recipes[no_jump].instruction.targets[0] = join;
    SourceValue inputs[] = {{.id=yes_end,.type=XR_XIR_UNIT,.place={0}}, yes, {.id=no_end,.type=XR_XIR_UNIT,.place={0}}, no};
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_PHI,yes.type,{0},{0},0,{0}},inputs,4,value);
}
#include "xxir_source_integer_bits.inc.c"
static bool source_integer_convert(SourceContext *ctx,SourceValue input,XrXirType type,SourceValue *value) {
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONVERT_NUMBER,type,{input.id,0},{0},0,{0}},value);
}
static bool source_integer_compare(SourceContext *ctx,XrXirOp operation,
    SourceValue left,SourceValue right,SourceValue *value) {
    return source_recipe_record(ctx,(XrXirInstruction){operation,XR_XIR_BOOL,{left.id,right.id},{0},0,{0}},value);
}
/* Two u64 factors overflow exactly when the upper 64 bits of the product are
 * not zero. When both upper halves are nonzero their product already says so,
 * otherwise one cross product is zero and the sum below is exact. */
static bool source_integer_wide_product(SourceContext *ctx,SourceValue left,SourceValue right,SourceValue *overflow) {
    SourceValue mask,zero,lh,ll,rh,rl,high,a,b,low;
    return source_bits_mask(ctx,XR_XIR_U64,UINT64_C(0xffffffff),&mask) && source_bits_constant(ctx,XR_XIR_U64,0,&zero) &&
        source_bits_shift(ctx,left,32,&lh) && source_bits_binary(ctx,XR_XIR_AND_INT,left,mask,&ll) &&
        source_bits_shift(ctx,right,32,&rh) && source_bits_binary(ctx,XR_XIR_AND_INT,right,mask,&rl) &&
        source_bits_binary(ctx,XR_XIR_MUL_INT,lh,rh,&high) &&
        source_bits_binary(ctx,XR_XIR_MUL_INT,lh,rl,&a) && source_bits_binary(ctx,XR_XIR_MUL_INT,ll,rh,&b) &&
        source_bits_binary(ctx,XR_XIR_ADD_INT,a,b,&a) && source_bits_binary(ctx,XR_XIR_MUL_INT,ll,rl,&low) &&
        source_bits_shift(ctx,low,32,&low) && source_bits_binary(ctx,XR_XIR_ADD_INT,a,low,&a) &&
        source_bits_shift(ctx,a,32,&a) && source_bits_binary(ctx,XR_XIR_OR_INT,high,a,&high) &&
        source_integer_compare(ctx,XR_XIR_NE_INT,high,zero,overflow);
}
/* Records the wrapped result and whether the exact result lies outside the
 * operand type. */
static bool source_integer_overflowing(SourceContext *ctx,XrXirOp operation,
    SourceValue left,SourceValue right,SourceValue *result,SourceValue *overflow) {
    XrXirType type=left.type;
    bool is_signed=xr_xir_integer_signed(type);
    if (operation==XR_XIR_MUL_INT && xr_xir_integer_bits(type)<=32) {
        /* The product of two narrow operands is exact in 64 bits. */
        XrXirType wide=is_signed ? XR_XIR_I64 : XR_XIR_U64;
        SourceValue a,b,product,back;
        return source_integer_convert(ctx,left,wide,&a) && source_integer_convert(ctx,right,wide,&b) &&
            source_bits_binary(ctx,XR_XIR_MUL_INT,a,b,&product) &&
            source_integer_convert(ctx,product,type,result) && source_integer_convert(ctx,*result,wide,&back) &&
            source_integer_compare(ctx,XR_XIR_NE_INT,back,product,overflow);
    }
    if (!source_bits_binary(ctx,operation,left,right,result)) return false;
    if (operation!=XR_XIR_MUL_INT) {
        bool add=operation==XR_XIR_ADD_INT;
        SourceValue a,b,bits,zero;
        if (!is_signed) return add ? source_integer_compare(ctx,XR_XIR_LT_INT,*result,left,overflow) :
            source_integer_compare(ctx,XR_XIR_LT_INT,left,right,overflow);
        return source_bits_binary(ctx,XR_XIR_XOR_INT,add ? *result : left,add ? left : right,&a) &&
            source_bits_binary(ctx,XR_XIR_XOR_INT,add ? *result : left,add ? right : *result,&b) &&
            source_bits_binary(ctx,XR_XIR_AND_INT,a,b,&bits) && source_bits_constant(ctx,type,0,&zero) &&
            source_integer_compare(ctx,XR_XIR_LT_INT,bits,zero,overflow);
    }
    if (!is_signed) return source_integer_wide_product(ctx,left,right,overflow);
    /* Dividing the wrapped product by a nonzero factor returns the other
     * factor exactly when nothing was lost. MIN * -1 is the one exception,
     * because MIN / -1 wraps back to MIN. */
    SourceValue zero,one,is_zero,divisor,quotient,lost,never,negative,minimum,is_negative,special;
    if (!source_bits_constant(ctx,type,0,&zero) || !source_bits_constant(ctx,type,1,&one) ||
        !source_integer_compare(ctx,XR_XIR_EQ_INT,right,zero,&is_zero) ||
        !source_integer_pick(ctx,is_zero,one,right,&divisor) ||
        !source_bits_binary(ctx,XR_XIR_DIV_INT,*result,divisor,&quotient) ||
        !source_integer_compare(ctx,XR_XIR_NE_INT,quotient,left,&lost) ||
        !source_bits_constant(ctx,type,-1,&negative) || !source_bits_constant(ctx,type,INT64_MIN,&minimum) ||
        !source_integer_compare(ctx,XR_XIR_EQ_INT,right,negative,&is_negative) ||
        !source_integer_compare(ctx,XR_XIR_EQ_INT,left,minimum,&special) ||
        !source_integer_pick(ctx,is_negative,special,lost,&lost)) return false;
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_BOOL,XR_XIR_BOOL,{0},{0},0,{0}},&never) &&
        source_integer_pick(ctx,is_zero,never,lost,overflow);
}
static bool source_integer_checked_result(SourceContext *ctx,SourceValue overflow,
    SourceValue result,SourceValue *value) {
    XrXirType nullable;
    if (!source_nullable_type(ctx,result.type,&nullable)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t branch = body->count, yes_block = body->block_count;
    SourceValue yes,no;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_BRANCH,XR_XIR_UNIT,{overflow.id},{0},0,{0}},NULL) ||
        !begin_block(ctx) || !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_NULLABLE_NONE,nullable,{0},{0},0,{0}},&yes)) return false;
    uint32_t yes_end = body->current_block.identity, yes_jump = body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL)) return false;
    uint32_t no_block = body->block_count;
    if (!begin_block(ctx) || !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_NULLABLE_SOME,nullable,{result.id,0},{0},0,{0}},&no)) return false;
    uint32_t no_end = body->current_block.identity, no_jump = body->count;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{0},0,{0}},NULL)) return false;
    uint32_t join = body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[branch].instruction.targets[0] = yes_block; body->recipes[branch].instruction.targets[1] = no_block;
    body->recipes[yes_jump].instruction.targets[0] = join; body->recipes[no_jump].instruction.targets[0] = join;
    SourceValue inputs[] = {{.id=yes_end,.type=XR_XIR_UNIT,.place={0}}, yes, {.id=no_end,.type=XR_XIR_UNIT,.place={0}}, no};
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_PHI,nullable,{0},{0},0,{0}},inputs,4,value);
}
typedef enum SourceIntegerControl { SOURCE_INTEGER_ORDINARY, SOURCE_INTEGER_CHECKED,
    SOURCE_INTEGER_SATURATING, SOURCE_INTEGER_OVERFLOWING } SourceIntegerControl;
static XrXirOp source_integer_control_operation(XrNativeOperation operation,SourceIntegerControl *mode) {
    switch (operation) {
    case XR_NATIVE_OPERATION_INTEGER_CHECKED_ADD: *mode=SOURCE_INTEGER_CHECKED; return XR_XIR_ADD_INT;
    case XR_NATIVE_OPERATION_INTEGER_CHECKED_SUB: *mode=SOURCE_INTEGER_CHECKED; return XR_XIR_SUB_INT;
    case XR_NATIVE_OPERATION_INTEGER_CHECKED_MUL: *mode=SOURCE_INTEGER_CHECKED; return XR_XIR_MUL_INT;
    case XR_NATIVE_OPERATION_INTEGER_SATURATING_ADD: *mode=SOURCE_INTEGER_SATURATING; return XR_XIR_ADD_INT;
    case XR_NATIVE_OPERATION_INTEGER_SATURATING_SUB: *mode=SOURCE_INTEGER_SATURATING; return XR_XIR_SUB_INT;
    case XR_NATIVE_OPERATION_INTEGER_SATURATING_MUL: *mode=SOURCE_INTEGER_SATURATING; return XR_XIR_MUL_INT;
    case XR_NATIVE_OPERATION_INTEGER_OVERFLOWING_ADD: *mode=SOURCE_INTEGER_OVERFLOWING; return XR_XIR_ADD_INT;
    case XR_NATIVE_OPERATION_INTEGER_OVERFLOWING_SUB: *mode=SOURCE_INTEGER_OVERFLOWING; return XR_XIR_SUB_INT;
    case XR_NATIVE_OPERATION_INTEGER_OVERFLOWING_MUL: *mode=SOURCE_INTEGER_OVERFLOWING; return XR_XIR_MUL_INT;
    default: return XR_XIR_INVALID;
    }
}
static bool source_integer_saturating_result(SourceContext *ctx,XrXirOp operation,SourceValue left,
    SourceValue right,SourceValue overflow,SourceValue result,SourceValue *value) {
    XrXirType type=left.type;
    uint32_t width=xr_xir_integer_bits(type);
    SourceValue limit;
    if (!xr_xir_integer_signed(type)) {
        if (operation==XR_XIR_SUB_INT ? !source_bits_constant(ctx,type,0,&limit) :
            !source_bits_mask(ctx,type,UINT64_MAX,&limit)) return false;
    } else {
        /* The exact result has the sign of the left operand, or of the
         * product, and the limit is the end of the range on that side. */
        SourceValue sign=left,maximum;
        if ((operation==XR_XIR_MUL_INT && !source_bits_binary(ctx,XR_XIR_XOR_INT,left,right,&sign)) ||
            !source_bits_shift(ctx,sign,width-1,&sign) ||
            !source_bits_constant(ctx,type,(int64_t)(UINT64_MAX>>(65-width)),&maximum) ||
            !source_bits_binary(ctx,XR_XIR_XOR_INT,sign,maximum,&limit)) return false;
    }
    return source_integer_pick(ctx,overflow,limit,result,value);
}
static bool source_integer_call(SourceContext *ctx,SourceNode *node,
    SourceValue receiver,SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_INTEGER);
    if (!source_native_admit(ctx,native)) return false;
    const XrNativeMemberDeclaration *member = source_native_member(ctx,native,source_member_access_form(ctx, call.callee).name);
    if (!member || !member->is_public || member->is_static || !member->is_method ||
        member->receiver != XR_NATIVE_RECEIVER_READ)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0380: an integer has no such member");
    if (member->function && receiver.type != XR_XIR_I64)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "only an i64 has this member; convert the value first");
    if (member->function) return source_library_member_call(ctx, node, &receiver, (SourceSubstitution){0}, value);
    bool absolute = member->operation == XR_NATIVE_OPERATION_INTEGER_ABS;
    bool text = member->operation == XR_NATIVE_OPERATION_INTEGER_TO_STRING;
    bool extreme = member->operation == XR_NATIVE_OPERATION_INTEGER_MIN || member->operation == XR_NATIVE_OPERATION_INTEGER_MAX;
    bool bits=source_integer_bit_operation(member->operation);
    bool rotation=member->operation==XR_NATIVE_OPERATION_INTEGER_ROTATE_LEFT ||
        member->operation==XR_NATIVE_OPERATION_INTEGER_ROTATE_RIGHT;
    XrXirOp operation = member->operation == XR_NATIVE_OPERATION_INTEGER_WRAPPING_ADD ? XR_XIR_ADD_INT :
        member->operation == XR_NATIVE_OPERATION_INTEGER_WRAPPING_SUB ? XR_XIR_SUB_INT :
        member->operation == XR_NATIVE_OPERATION_INTEGER_WRAPPING_MUL ? XR_XIR_MUL_INT : XR_XIR_INVALID;
    SourceIntegerControl control=SOURCE_INTEGER_ORDINARY;
    XrXirOp controlled=source_integer_control_operation(member->operation,&control);
    if (controlled!=XR_XIR_INVALID) operation=controlled;
    bool unary = absolute || text || (bits && !rotation);
    /* These take an operand of the receiver's type and wrap at its width. */
    bool own=source_integer_own_operation(member->operation);
    if ((!unary && !extreme && !bits && operation == XR_XIR_INVALID) ||
        ((absolute || extreme) && receiver.type != XR_XIR_I64) ||
        call.type_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0355: this integer method does not take these arguments");
    XrXirType parameter=own ? receiver.type : XR_XIR_I64;SourceValue other={0};uint32_t supplied;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=unary ? 0u : 1u,.maximum=unary ? 0u : 1u,
        .values=&other,.supplied=&supplied,.diagnostic="E0355: this integer method does not take these arguments",
        .native_owner=native->id})) return false;
    if (bits) {
        if (rotation && other.type!=XR_XIR_I64)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"rotation count requires i64");
        return source_integer_bits(ctx,member->operation,receiver,other,value);
    }
    if (absolute) return source_integer_abs(ctx,receiver,value);
    if (text) return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_TO_STRING,XR_XIR_STRING,{receiver.id,0},{0},0,{0}},value);
    if (other.type != parameter)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"the argument must have the same integer type as the value it is called on");
    if (extreme) return source_integer_extreme(ctx,receiver,other,
        member->operation == XR_NATIVE_OPERATION_INTEGER_MAX,value);
    SourceValue computed,overflow;
    if (control==SOURCE_INTEGER_ORDINARY) {
        if (!source_bits_binary(ctx,operation,receiver,other,value)) return false;
    } else {
        if (!source_integer_overflowing(ctx,operation,receiver,other,&computed,&overflow)) return false;
        if (control==SOURCE_INTEGER_CHECKED) {
            if (!source_integer_checked_result(ctx,overflow,computed,value)) return false;
        } else if (control==SOURCE_INTEGER_OVERFLOWING) {
            XrXirType pair;
            SourceValue fields[]={computed,overflow};
            if (!source_overflowing_type(ctx,receiver.type,&pair) || !source_recipe_group(ctx,
                (XrXirInstruction){XR_XIR_TUPLE_NEW,pair,{0},{0},0,{0}},fields,2,value)) return false;
        } else if (!source_integer_saturating_result(ctx,operation,receiver,other,overflow,computed,value)) return false;
    }
    return true;
}
