/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_integer_bits.inc.c - Ordinary exact-width integer bit recipes
 *
 * KEY CONCEPT: Unsigned intermediate values preserve all two's-complement bits.
 */
#include "xxir_source_integer_bit_contract.h"
static bool source_bits_constant(SourceContext *ctx,XrXirType type,int64_t bits,SourceValue *value) {
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,type,{0},{0},bits,{0}},value);
}
static bool source_bits_binary(SourceContext *ctx,XrXirOp operation,
    SourceValue left,SourceValue right,SourceValue *value) {
    return source_recipe_record(ctx,(XrXirInstruction){operation,left.type,{left.id,right.id},{0},0,{0}},value);
}
static bool source_bits_shift(SourceContext *ctx,SourceValue bits,int64_t count,SourceValue *value) {
    SourceValue amount;
    return source_bits_constant(ctx,XR_XIR_I64,count,&amount) &&
        source_bits_binary(ctx,XR_XIR_SHR_INT,bits,amount,value);
}
static bool source_bits_mask(SourceContext *ctx,XrXirType type,uint64_t pattern,SourceValue *mask) {
    uint32_t width=xr_xir_integer_bits(type);
    if (!width) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"bit mask requires an integer");
    return source_bits_constant(ctx,type,(int64_t)(pattern & (UINT64_MAX>>(64-width))),mask);
}
static bool source_bits_popcount(SourceContext *ctx,SourceValue bits,SourceValue *value) {
    SourceValue shifted,mask,left,right;
    uint32_t width=xr_xir_integer_bits(bits.type);
    /* Each lane counts its original bits before the wider lanes are added.
     * Unsigned multiplication extracts the sum without signed overflow. */
    if (!(source_bits_shift(ctx,bits,1,&shifted) &&
        source_bits_mask(ctx,bits.type,UINT64_C(0x5555555555555555),&mask) &&
        source_bits_binary(ctx,XR_XIR_AND_INT,shifted,mask,&right) &&
        source_bits_binary(ctx,XR_XIR_SUB_INT,bits,right,&bits) &&
        source_bits_mask(ctx,bits.type,UINT64_C(0x3333333333333333),&mask) &&
        source_bits_binary(ctx,XR_XIR_AND_INT,bits,mask,&left) &&
        source_bits_shift(ctx,bits,2,&shifted) &&
        source_bits_binary(ctx,XR_XIR_AND_INT,shifted,mask,&right) &&
        source_bits_binary(ctx,XR_XIR_ADD_INT,left,right,&bits) &&
        source_bits_shift(ctx,bits,4,&shifted) &&
        source_bits_binary(ctx,XR_XIR_ADD_INT,bits,shifted,&bits) &&
        source_bits_mask(ctx,bits.type,UINT64_C(0x0f0f0f0f0f0f0f0f),&mask) &&
        source_bits_binary(ctx,XR_XIR_AND_INT,bits,mask,&bits))) return false;
    if (width>8 && (!source_bits_mask(ctx,bits.type,UINT64_C(0x0101010101010101),&mask) ||
        !source_bits_binary(ctx,XR_XIR_MUL_INT,bits,mask,&bits) ||
        !source_bits_shift(ctx,bits,width-8,&bits))) return false;
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONVERT_NUMBER,XR_XIR_I64,{bits.id,0},{0},0,{0}},value);
}
static bool source_bits_byteswap(SourceContext *ctx,SourceValue bits,SourceValue *value) {
    const uint64_t masks[]={UINT64_C(0x00ff00ff00ff00ff),UINT64_C(0x0000ffff0000ffff),UINT64_C(0xffffffff)};
    uint32_t width=xr_xir_integer_bits(bits.type);
    for (unsigned stage=0;(8u<<stage)<width;++stage) {
        SourceValue mask,amount,left,right;
        if (ctx->diagnostic.status!=XR_XIR_OK ||
            !source_bits_mask(ctx,bits.type,masks[stage],&mask) ||
            !source_bits_constant(ctx,XR_XIR_I64,(int64_t)(8u<<stage),&amount) ||
            !source_bits_binary(ctx,XR_XIR_SHR_INT,bits,amount,&right) ||
            !source_bits_binary(ctx,XR_XIR_AND_INT,right,mask,&right) ||
            !source_bits_binary(ctx,XR_XIR_AND_INT,bits,mask,&left) ||
            !source_bits_binary(ctx,XR_XIR_SHL_INT,left,amount,&left) ||
            !source_bits_binary(ctx,XR_XIR_OR_INT,left,right,&bits)) return false;
    }
    *value=bits;return true;
}
static bool source_integer_bits(SourceContext *ctx,XrNativeOperation operation,
    SourceValue receiver,SourceValue amount,SourceValue *value) {
    uint32_t width=xr_xir_integer_bits(receiver.type);
    if (!width) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"bit method requires an integer");
    if (width==8 && operation==XR_NATIVE_OPERATION_INTEGER_BYTESWAP) {
        *value=(SourceValue){.id=receiver.id,.type=receiver.type};
        return true;
    }
    XrXirType pattern=width==8 ? XR_XIR_U8 : width==16 ? XR_XIR_U16 : width==32 ? XR_XIR_U32 : XR_XIR_U64;
    SourceValue bits=receiver;
    if (pattern!=receiver.type && !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONVERT_NUMBER,pattern,
        {receiver.id,0},{0},0,{0}},&bits)) return false;
    if (operation==XR_NATIVE_OPERATION_INTEGER_LEADING_ZEROS) {
        for (uint32_t count=1;count<width;count*=2) {
            SourceValue shifted;
            if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_bits_shift(ctx,bits,count,&shifted) ||
                !source_bits_binary(ctx,XR_XIR_OR_INT,bits,shifted,&bits)) return false;
        }
        SourceValue total,popcount;
        return source_bits_popcount(ctx,bits,&popcount) && source_bits_constant(ctx,XR_XIR_I64,width,&total) &&
            source_bits_binary(ctx,XR_XIR_SUB_INT,total,popcount,value);
    }
    if (operation==XR_NATIVE_OPERATION_INTEGER_TRAILING_ZEROS) {
        SourceValue zero,one,negative;
        /* For zero, the isolated low bit is zero and its predecessor is all
         * ones, so the same identity returns the whole width for zero. */
        if (!source_bits_constant(ctx,pattern,0,&zero) || !source_bits_constant(ctx,pattern,1,&one) ||
            !source_bits_binary(ctx,XR_XIR_SUB_INT,zero,bits,&negative) ||
            !source_bits_binary(ctx,XR_XIR_AND_INT,bits,negative,&bits) ||
            !source_bits_binary(ctx,XR_XIR_SUB_INT,bits,one,&bits)) return false;
        return source_bits_popcount(ctx,bits,value);
    }
    if (operation==XR_NATIVE_OPERATION_INTEGER_POPCOUNT) return source_bits_popcount(ctx,bits,value);
    if (operation==XR_NATIVE_OPERATION_INTEGER_BYTESWAP) {
        if (!source_bits_byteswap(ctx,bits,&bits)) return false;
    } else {
        bool left=operation==XR_NATIVE_OPERATION_INTEGER_ROTATE_LEFT;
        if (!left && operation!=XR_NATIVE_OPERATION_INTEGER_ROTATE_RIGHT)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"integer bit recipe is not admitted");
        SourceValue zero,mask,opposite,a,b;
        /* Mask both counts, including the opposite of zero, so each shift
         * stays below the receiver width even for negative counts. */
        if (!source_bits_constant(ctx,XR_XIR_I64,0,&zero) || !source_bits_constant(ctx,XR_XIR_I64,width-1,&mask) ||
            !source_bits_binary(ctx,XR_XIR_AND_INT,amount,mask,&amount) ||
            !source_bits_binary(ctx,XR_XIR_SUB_INT,zero,amount,&opposite) ||
            !source_bits_binary(ctx,XR_XIR_AND_INT,opposite,mask,&opposite) ||
            !source_bits_binary(ctx,left ? XR_XIR_SHL_INT : XR_XIR_SHR_INT,bits,amount,&a) ||
            !source_bits_binary(ctx,left ? XR_XIR_SHR_INT : XR_XIR_SHL_INT,bits,opposite,&b) ||
            !source_bits_binary(ctx,XR_XIR_OR_INT,a,b,&bits)) return false;
    }
    if (pattern==receiver.type) { *value=bits; return true; }
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONVERT_NUMBER,receiver.type,
        {bits.id,0},{0},0,{0}},value);
}
