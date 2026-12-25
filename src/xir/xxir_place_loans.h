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
 *   the program is checked, and nothing of it is left to run.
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
 * the operands of the function, which keep their numbers: what made and named
 * a loan leaves a value that nobody reads. */
XR_FUNC void xir_function_settle_loans(XrXirFunction *function);
#endif
