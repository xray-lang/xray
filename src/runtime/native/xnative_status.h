/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_status.h - One boundary translation for managed storage failures
 *
 * KEY CONCEPT:
 *   Storage and diagnostic enums are different domains, never integer aliases.
 */
#ifndef XNATIVE_STATUS_H
#define XNATIVE_STATUS_H
#include "xnative_managed.h"
#include "shared/xr_value_status.h"
#include "base/xchecks.h"

/* A fact that generated code, the verifier or the runtime's own callers
 * already guarantee. Only XR_XIR_PARANOID builds test it again; product
 * builds neither test nor report it. The condition must have no effects. */
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
#define XRT_PROVEN(cond, message) XR_CHECK(cond, message)
#else
#define XRT_PROVEN(cond, message) ((void)sizeof(!(cond)))
#endif

XR_FUNC XrXirValueStatus xrt_managed_value_status(XrtManagedStatus);
#endif // XNATIVE_STATUS_H
