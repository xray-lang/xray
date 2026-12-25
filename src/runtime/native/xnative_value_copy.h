/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_value_copy.h - Storage that one value alone holds
 *
 * KEY CONCEPT:
 *   Arrays, Maps and Sets share their storage until one of their values
 *   changes. A copy that the program asks for has storage of its own at once,
 *   however deep the value goes. Strings never change, and an object or a
 *   handle is one identity whoever names it, so those stay shared.
 */
#ifndef XNATIVE_VALUE_COPY_H
#define XNATIVE_VALUE_COPY_H
#include "xnative_backing_types.h"
#include "xnative_value_plan.h"

/* The slot or the value holds references of its own, which the caller took.
 * Storage that nothing else holds stays where it is. A failure leaves a whole
 * value, part of which may still share. TYPES makes Arrays without inline rows
 * and the Map of Strings to i64; any other storage repeats its source's type. */
XR_FUNC XrtManagedStatus xrt_owner_separate(const XrtBackingTypes *types, XrtManagedHeader **slot);
XR_FUNC XrtManagedStatus xrt_value_separate(const XrtBackingTypes *types, const XrtValuePlan *, void *value);
#endif // XNATIVE_VALUE_COPY_H
