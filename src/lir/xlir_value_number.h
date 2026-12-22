/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_value_number.h - Block-local value numbering of pure integer work
 */
#ifndef XLIR_VALUE_NUMBER_H
#define XLIR_VALUE_NUMBER_H
#include "xlir.h"

/* Rebuild a verified module so that, inside each block, a pure integer
 * operation or held Array read that repeats an earlier one with the same
 * operands shares its result, two products of one factor that are added or
 * subtracted become one product, and pure integer results nothing reads any
 * more disappear. A checked held read can also repeat across its unique
 * success edge. Only pure arithmetic may intervene between reads. A block
 * parameter without an owner whose every edge passes one value, or the
 * parameter itself around a loop, disappears and its readers use that value.
 * Functions with cleanup blocks are copied unchanged. Output must be empty;
 * failure preserves input and any occupied output. */
XR_FUNC XrLirStatus xr_lir_value_number(const XrLirModule *input, XrLirModule **output);
#endif // XLIR_VALUE_NUMBER_H
