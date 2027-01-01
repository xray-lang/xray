/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_scalar_text.h - Text of one scalar value
 *
 * KEY CONCEPT:
 *   Interpolation and constant templates spell a scalar the same way.
 */
#ifndef XXIR_SCALAR_TEXT_H
#define XXIR_SCALAR_TEXT_H
#include "xxir_scalar.h"

/* Decimal, shortest round-trip float or true/false spelling of one scalar into a
 * caller buffer of at least XR_XIR_SCALAR_TEXT_BYTES bytes; false for any other type. */
#define XR_XIR_SCALAR_TEXT_BYTES 32
XR_FUNC bool xr_xir_scalar_text(const XrXirValue *value, char *buffer, const char **bytes, size_t *length);
#endif // XXIR_SCALAR_TEXT_H
