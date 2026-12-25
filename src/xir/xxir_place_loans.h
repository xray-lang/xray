/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_place_loans.h - Checked programs without the loans of their places
 *
 * KEY CONCEPT:
 *   A loan of a place keeps two uses of the place apart. That is settled when
 *   the program is checked, and nothing of it is left to run. In the same way
 *   nothing reads a variable again after its value was taken.
 *
 * RELATED MODULES:
 *   - xxir_operand_roles.h: which operations name a place
 */
#ifndef XXIR_PLACE_LOANS_H
#define XXIR_PLACE_LOANS_H
#include "xxir.h"

/* Whether a name in the function was given `ref place`. */
XR_FUNC bool xir_function_lends_places(const XrXirFunction *function);
/* Make each such name the place itself. The caller owns the instructions and
 * the operands of the function. Values keep their numbers: what made and named
 * a loan leaves a value that nobody reads. The operand table gets shorter. */
XR_FUNC void xir_function_settle_loans(XrXirFunction *function);
/* The operation that OP becomes in the lowered form. A copy retains a value
 * that has an owner. Taking is only reading. */
XR_FUNC XrXirOp xir_lowered_op(const XrXirTypes *types, const XrXirInstruction *op);
/* The immediate of the operation above. An evaluated program cannot tell a
 * copy with storage of its own from one that shares until a write. */
static inline int64_t xir_lowered_immediate(const XrXirInstruction *op) {
    return op->op == XR_XIR_COPY ? XR_XIR_COPY_SHARED : op->immediate;
}
#endif
