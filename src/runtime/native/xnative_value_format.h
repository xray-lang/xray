/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_value_format.h - The text of a value that an image describes
 */
#ifndef XNATIVE_VALUE_FORMAT_H
#define XNATIVE_VALUE_FORMAT_H
#include "xnative_string_backing.h"

/* A number, a bool, a rune, a String, a JSON value, or a Tuple, Nullable,
 * Array, Map or Set of those. The value and everything it reaches stay live
 * and unchanged through the allocation. */
XR_FUNC XrtManagedStatus xrt_value_format_create(
    const XrtBackingTypes *, const XrtValueImage *, uint32_t type, const void *bytes, XrtManagedHeader **empty);
#endif // XNATIVE_VALUE_FORMAT_H
