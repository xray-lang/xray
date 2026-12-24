/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_scope_error.h - The business error that a task group passes on
 */
#ifndef XLIR_SCOPE_ERROR_H
#define XLIR_SCOPE_ERROR_H

#include "xlir_internal.h"

/* Whether a member of GROUP can return a business error. */
XR_FUNC bool xr_lir_scope_throws(const XrLirModule *, const XrLirFunctionData *, uint32_t group);
/* What the error edge of JOIN receives. Zero without one. */
XR_FUNC XrLirType xr_lir_scope_join_error(const XrLirFunctionData *, const XrLirInstructionView *join);
/* What the joins of GROUP pass on: the enum that its members throw, or the
 * union when they throw different ones. Zero without a join that has an error
 * edge. */
XR_FUNC XrLirType xr_lir_scope_error(const XrLirFunctionData *, uint32_t group);
/* Whether JOIN can pass on every error that a member of its group can return,
 * as the same type as the other joins of the group. */
XR_FUNC bool xr_lir_scope_join_covers(const XrLirModule *, const XrLirFunctionData *,
    const XrLirInstructionView *join);
/* Whether JOIN names a literal exactly when the ordinal of a variant is not all
 * of the error it passes on, and the literal describes that error. */
XR_FUNC bool xr_lir_scope_join_described(const XrLirModule *, const XrLirFunctionData *,
    const XrLirInstructionView *join);
/* Where the enum without fields that the worker of SPAWN throws stands in the
 * union that its group passes on. Zero when the group passes on that enum. */
XR_FUNC uint32_t xr_lir_scope_member_error(const XrLirModule *, const XrLirFunctionData *,
    const XrLirInstructionView *spawn);
/* The description of the error that the error edge of a TASK_AWAIT or a
 * SCOPE_JOIN receives. Zero when the ordinal of the variant is all of it. */
XR_FUNC uint32_t xr_lir_received_error_literal(const XrLirModule *, const XrLirFunctionData *,
    const XrLirInstructionView *);

#endif // XLIR_SCOPE_ERROR_H
