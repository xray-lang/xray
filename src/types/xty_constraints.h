/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_constraints.h - Independent ownership of verified constraint records
 */
#ifndef XTY_CONSTRAINTS_H
#define XTY_CONSTRAINTS_H
#include "xty_interface.h"

/* Copies preserve declaration and type identities within the same verified pool.
 * These helpers allocate ownership; they confer no semantic proof or authority.
 * Optional control is synchronously borrowed and never enters an owned array. */
XR_FUNC XrXirStatus xr_xir_compile_interface_applications_copy_verified(const XrXirCompileContext *compile_context, const XrXirInterfaceApplication *source, uint32_t count, XrCompileRequestControl *control, XrXirInterfaceApplication **output);
XR_FUNC void xr_xir_compile_interface_applications_free(XrXirInterfaceApplication *applications, uint32_t count);
XR_FUNC XrXirStatus xr_xir_compile_constraint_array_copy_verified(const XrXirCompileContext *compile_context, const XrXirConstraint *source, uint32_t count, XrCompileRequestControl *control, XrXirConstraint **output);
XR_FUNC void xr_xir_compile_constraint_array_free(XrXirConstraint *constraints, uint32_t count);
/* Requires verified pools sharing nominal declaration identities. Ordered record
 * equality preserves canonical interface identity and declaration-local parameter
 * ordinals while matching argument structure across those type pools. */
XR_FUNC XrXirStatus xr_xir_compile_constraint_records_match(const XrXirCompileContext *compile_context, const XrXirTypes *from_types, XrXirConstraint from, const XrXirTypes *to_types, XrXirConstraint to, uint32_t parameter_count);
/* Structural admission grants no proof authority. */
XR_FUNC XrXirStatus xr_xir_compile_constraint_structure(const XrXirCompileContext *compile_context, const XrXirTypes *types, XrXirConstraint constraint, uint32_t parameter_count);
/* A type that may stand as an argument under `count` type parameters. */
XR_FUNC bool xr_xir_constraint_argument_shape(const XrXirTypes *types, XrXirType type, uint32_t count);
#endif // XTY_CONSTRAINTS_H
