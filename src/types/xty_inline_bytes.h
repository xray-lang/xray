/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_inline_bytes.h - What a copy of a value costs, by the rules of the language
 *
 * KEY CONCEPT:
 *   Whether a program may copy a value without a word depends on this number,
 *   so it is the same on every target. No back end is asked how it lays a value
 *   out, and padding does not count.
 */
#ifndef XTY_INLINE_BYTES_H
#define XTY_INLINE_BYTES_H
#include "base/xdefs.h"
#include "xty_node.h"

/* A value of more bytes than this is only copied where the program says so. */
#define XR_XIR_COPY_BYTES 128u

/* Numbers count their width, and a bool one byte. A struct and a tuple count
 * the sum of their fields, a fixed array its elements, and an enum, a union and
 * a value that can be null one byte more than their largest case. A struct with
 * `align(n)` counts a multiple of n. Everything else is a reference to what it
 * holds and counts 8. A type parameter counts nothing: its values are never
 * copied without a word. The result stops at UINT32_MAX. */
XR_FUNC uint32_t xr_xir_type_inline_bytes(const XrXirTypes *types, XrXirType type);
#endif // XTY_INLINE_BYTES_H
