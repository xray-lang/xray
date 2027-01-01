/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_test_plan_internal.h - Source-owned test role storage
 */
#ifndef XLIR_TEST_PLAN_INTERNAL_H
#define XLIR_TEST_PLAN_INTERNAL_H

#include "xlir_test_plan.h"

struct XrLirTestPlan {
    XrLirLowered lowered;
    uint32_t role_count;
    XrLirTestBinding *roles;
};

_Static_assert(_Alignof(XrLirTestPlan) >= _Alignof(XrLirTestBinding),
    "test role records follow their plan at natural alignment");

#endif // XLIR_TEST_PLAN_INTERNAL_H
