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
    XrLirTestCatalogEntry *catalog;
    XrFingerprint source_sha256;
};

_Static_assert(_Alignof(XrLirTestPlan) >= _Alignof(XrLirTestBinding),
    "test role records follow their plan at natural alignment");
_Static_assert(_Alignof(XrLirTestBinding) >= _Alignof(XrLirTestCatalogEntry),
    "catalog entries follow role records at natural alignment");

#endif // XLIR_TEST_PLAN_INTERNAL_H
