/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_conditional.h - Conditional result selection and owned arm conversions
 */
#ifndef XHIR_CONDITIONAL_H
#define XHIR_CONDITIONAL_H
#include "xhir_conversion.h"

typedef struct XrHirConditionalInput {
    XrHirConversionOrigin origin;
    XrXirType yes,no,expected;
    bool has_expected,inferred,argument_bound;
    /* The caller authenticates the expected interface for this expression. */
    const XrHirInterfaceView *interface_view;
} XrHirConditionalInput;

/* Both conversions own their origin, including for identity arms. */
typedef struct XrHirConditional {
    XrHirConversion yes,no;
    XrXirType result;
} XrHirConditional;

/* The condition has a separate Bool check. Failure leaves output unchanged. */
XR_FUNC XrXirStatus xr_hir_conditional_check(const XrHirConversionContext *,
    const XrHirConditionalInput *,XrHirConditional *,const char **reason);
#endif // XHIR_CONDITIONAL_H
