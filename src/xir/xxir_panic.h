/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_panic.h - Intrinsic fault diagnostic text
 */
#ifndef XXIR_PANIC_H
#define XXIR_PANIC_H
#include "xxir_value.h"
#include "xxir_fault.h"
#include "../shared/xr_error_messages.h"
#define XR_XIR_TRY_ASSERT_MESSAGE "try! failed: "
/* Enough for the bounds text with two full-width i64 operands. */
#define XR_XIR_PANIC_MESSAGE_CAPACITY 96u
/* Returns the message length, or zero for an invalid detail or buffer. */
XR_FUNC size_t xr_xir_panic_message_format(XrXirFaultDetail detail, char *buffer, size_t capacity);
#endif // XXIR_PANIC_H
