/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef LIR_VIEW_END_H
#define LIR_VIEW_END_H
#include "lir/xlir_internal.h"
/* Ends the loan of VIEW. The caller of a function keeps what a formal names,
 * so that end releases nothing. */
static inline XrLirStatus lir_view_end(XrLirBlock block, XrLirValue view) {
    XrLirModule *module = (XrLirModule *)block.module;
    const XrLirValueData *value = &module->functions[view.function - 1].values[view.id - 1];
    return xr_lir_emit_effect(module, block, &(XrLirInstruction){.type=XR_LIR_UNIT, .bits=view.id,
        .op=value->parameter && !value->block ? XR_LIR_SLICE_FORMAL_CLEANUP : XR_LIR_SLICE_CLEANUP});
}
#endif // LIR_VIEW_END_H
