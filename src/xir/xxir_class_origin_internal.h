/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_class_origin_internal.h - Loan state of class objects
 *
 * KEY CONCEPT:
 *   An object is reserved while a loan is prepared and lent until it ends.
 */
#ifndef XXIR_CLASS_ORIGIN_INTERNAL_H
#define XXIR_CLASS_ORIGIN_INTERNAL_H
#include "xxir_value.h"

enum {
    XIR_CLASS_ORIGIN_PREPARED = 1u,
    XIR_CLASS_ORIGIN_BORROWED = 2u,
    XIR_CLASS_ORIGIN_VALID = 3u
};
/* Whether a part of the object is lent, so that nothing else reads it now. */
XR_FUNC bool xr_xir_class_lent(const XrXirValue *value);
#endif
