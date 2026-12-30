/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_conditional.c - Check both arm types before publishing a result
 */
#include "xxir_typed_conditional.h"
#include "../types/xty_pool.h"

XR_FUNC XrXirStatus xr_xir_typed_conditional_check(const XrXirTypedConversionContext *context,
    const XrXirTypedConditionalInput *input,XrXirTypedConditional *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!context || !context->compile || !context->types || !input || !output) {
        if(reason)*reason="conditional input is missing";
        return XR_XIR_BAD_STRUCTURE;
    }
    XrXirType yes=input->yes,no=input->no;
    XrXirType common=input->has_expected?input->expected:yes;
    if(!input->has_expected && yes!=no) {
        if(xr_xir_float_bits(yes) && xr_xir_float_bits(no))common=XR_XIR_F64;
        else if(xr_xir_type_is_integer(yes) && xr_xir_type_is_integer(no) &&
            xr_xir_integer_signed(yes)==xr_xir_integer_signed(no)) {
            if(xr_xir_integer_bits(no)>xr_xir_integer_bits(yes))common=no;
        } else {
            if(reason)*reason="both branches need one type";
            return XR_XIR_BAD_TYPE;
        }
    }
    XrXirTypedConditional node={.result=common};
    /* Distinct callback inputs must first form one typed join. Its copies
     * can refine together. Only the joined result is the actual argument. */
    bool join=input->argument_bound && yes!=no && xr_xir_type_is_callable(context->types,yes) &&
        xr_xir_type_is_callable(context->types,no) && xr_xir_type_is_callable(context->types,common);
    XrXirTypedConversionInput conversion={.origin=input->origin,.actual=yes,.expected=common,
        .has_expected=true,.inferred=join || !input->has_expected || input->inferred,
        .argument_bound=input->argument_bound && !join,.interface_view=input->has_expected?input->interface_view:NULL};
    XrXirStatus status=xr_xir_typed_conversion_check(context,&conversion,&node.yes,reason);
    if(status!=XR_XIR_OK)return status;
    conversion.actual=no;
    status=xr_xir_typed_conversion_check(context,&conversion,&node.no,reason);
    if(status==XR_XIR_OK) {
        if (node.yes.root==XR_XIR_TYPED_CONVERSION_ROOT_ARGUMENT) node.result=node.yes.target;
        *output=node;
    }
    return status;
}
