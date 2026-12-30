/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_conditional.h - Conditional result selection and owned arm conversions
 */
#ifndef XXIR_TYPED_CONDITIONAL_H
#define XXIR_TYPED_CONDITIONAL_H
#include "xxir_typed_conversion.h"

typedef struct XrXirTypedConditionalInput {
    XrXirTypedConversionOrigin origin;
    XrXirType yes,no,expected;
    bool has_expected,inferred;
    XrXirTypedArgument argument;
    /* The caller authenticates the expected interface for this expression. */
    const XrXirTypedInterfaceView *interface_view;
} XrXirTypedConditionalInput;

/* Both conversions own their origin, including for identity arms. */
typedef struct XrXirTypedConditional {
    XrXirTypedConversion yes,no;
    XrXirType result;
} XrXirTypedConditional;

/* The condition has a separate Bool check. Failure leaves output unchanged. */
XR_FUNC XrXirStatus xr_xir_typed_conditional_check(const XrXirTypedConversionContext *,
    const XrXirTypedConditionalInput *,XrXirTypedConditional *,const char **reason);
#endif // XXIR_TYPED_CONDITIONAL_H
