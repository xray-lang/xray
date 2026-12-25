/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_move_only.h - Types whose values cannot be copied
 *
 * KEY CONCEPT:
 *   `move struct` and `move enum` stand for something that exists once. A
 *   value that has one in it exists once as well. An object is not copied
 *   with the references to it, and a container only takes elements that can
 *   be copied, so neither of them passes this on.
 */
#ifndef XTY_MOVE_ONLY_H
#define XTY_MOVE_ONLY_H
#include "xty_pool.h"

/* The declared type that makes values of `type` impossible to copy, or UNIT.
 * A type parameter is not one: whether it can be copied is a promise. */
XR_FUNC XrXirType xr_xir_type_move_only(const XrXirTypes *types, XrXirType type);

#endif // XTY_MOVE_ONLY_H
