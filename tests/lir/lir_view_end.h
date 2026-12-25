/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef LIR_VIEW_END_H
#define LIR_VIEW_END_H
#include "lir/xlir_internal.h"
/* Ends the loan of VIEW. The caller of a function keeps what a formal names,
 * so that end releases nothing. */
static inline XrLirStatus lir_view_end(XrLirBlock block, XrLirValue view) {
    return xr_lir_emit_effect((XrLirModule *)block.module, block, &(XrLirInstruction){.op=XR_LIR_SLICE_CLEANUP,
        .type=XR_LIR_UNIT, .bits=view.id});
}
#endif // LIR_VIEW_END_H
