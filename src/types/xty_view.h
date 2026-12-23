/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_view.h - Which types carry a borrowed view, and how many
 *
 * KEY CONCEPT:
 *   A shape restricts storage but never proves a live borrow or its origin.
 */
#ifndef XTY_VIEW_H
#define XTY_VIEW_H
#include "xcompile_context.h"
#include "xcompile_status.h"
#include "xty_node.h"

#define XR_XIR_VIEW_SHARED 1u
#define XR_XIR_VIEW_MUTABLE 2u
/* The admitted ascending descriptor DAG is shared by compiler and arena caches.
 * The owned packed table uses the caller's finite metadata ledger. */
XR_FUNC XrXirStatus xir_compile_view_flags_new(const XrXirCompileContext *context,
    const XrXirTypes *types, uint8_t **output);
/* Raw pointers add copyable static demand only. This table is not a runtime
 * view layout, affine grant or scope authority and is never cached in an arena. */
XR_FUNC XrXirStatus xir_compile_view_static_flags_new(const XrXirCompileContext *context,
    const XrXirTypes *types,uint8_t **output);

/* Requires an admitted descriptor pool. Tuple and Optional preserve every
 * borrowed leaf; an owned callable's signature is not its capture storage.
 * Output is assigned only after the finite traversal succeeds. */
XR_FUNC XrXirStatus xr_xir_compile_view_type_flags(const XrXirCompileContext *context,
    const XrXirTypes *types, XrXirType type, uint32_t *output);
/* Declared callable parameters exclude physical hidden captures. This returns
 * the parameter of the unique signature candidate, not proof that any returned
 * leaf uses it. Each borrowed input leaf counts, including Tuple and Optional.
 * An ordinary result has the canonical UINT32_MAX candidate. */
XR_FUNC XrXirStatus xr_xir_compile_view_return_candidate(const XrXirCompileContext *context,
    const XrXirTypes *types, XrXirType callable, uint32_t *output);
#endif // XTY_VIEW_H
