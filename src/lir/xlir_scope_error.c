/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_scope_error.c - The business error that a task group passes on
 *
 * KEY CONCEPT:
 *   The members of a group can throw different enums. Its joins name the one
 *   type that covers them all, and a member's error keeps its place in that.
 */
#include "xlir_scope_error.h"

XR_FUNC bool xr_lir_scope_throws(const XrLirModule *m, const XrLirFunctionData *f, uint32_t group) {
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (v->op == XR_LIR_SCOPED_GO && v->operand_count && v->operands[0] == group && v->callee &&
                v->callee <= m->function_count && m->functions[v->callee - 1].error) return true;
        }
    return false;
}

XR_FUNC XrLirType xr_lir_scope_join_error(const XrLirFunctionData *f, const XrLirInstructionView *join) {
    if (join->edge_count != 2 || !join->edges[1].target || join->edges[1].target > f->block_count)
        return XR_LIR_TYPE_INVALID;
    const XrLirBlockData *failed = &f->blocks[join->edges[1].target - 1];
    uint32_t formal = failed->parameter_count && failed->parameters ? failed->parameters[0] : 0;
    return formal && formal <= f->value_count ? f->values[formal - 1].type : XR_LIR_TYPE_INVALID;
}

XR_FUNC XrLirType xr_lir_scope_error(const XrLirFunctionData *f, uint32_t group) {
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (v->op == XR_LIR_SCOPE_JOIN && v->operand_count == 1 && v->operands[0] == group && v->edge_count == 2)
                return xr_lir_scope_join_error(f, v);
        }
    return XR_LIR_TYPE_INVALID;
}

static bool scope_error_fits(const XrLirModule *m, XrLirType thrown, XrLirType passed) {
    if (!thrown || thrown == passed) return true;
    const XrLirRecordField *fields;
    const XrLirSumVariant *variants;
    uint32_t field_count, count = 1, member;
    if (xr_lir_error_union(m, thrown) &&
        !xr_lir_sum_variants(m, thrown, &fields, &field_count, &variants, &count)) return false;
    for (uint32_t v = 0; v < count; ++v)
        if (!xr_lir_sum_widen_variant(m, thrown, passed, v, &member)) return false;
    return true;
}

XR_FUNC bool xr_lir_scope_join_covers(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *join) {
    XrLirType passed = xr_lir_scope_join_error(f, join), agreed = xr_lir_scope_error(f, join->operands[0]);
    if (agreed && agreed != passed) return false;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (v->op == XR_LIR_SCOPED_GO && v->operand_count && v->operands[0] == join->operands[0] && v->callee &&
                v->callee <= m->function_count && !scope_error_fits(m, m->functions[v->callee - 1].error, passed))
                return false;
        }
    return true;
}

XR_FUNC bool xr_lir_scope_join_described(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *join) {
    XrLirType error = xr_lir_scope_join_error(f, join);
    uint32_t literal = xr_lir_scope_error_literal(join);
    return error && !xr_lir_fieldless_error(m, error, NULL) ? xr_lir_error_literal_matches(m, error, literal) : !literal;
}

XR_FUNC uint32_t xr_lir_scope_member_error(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *spawn) {
    XrLirType thrown = m->functions[spawn->callee - 1].error;
    uint32_t member = 0;
    if (!xr_lir_fieldless_error(m, thrown, NULL) ||
        !xr_lir_sum_widen_variant(m, thrown, xr_lir_scope_error(f, spawn->operands[0]), 0, &member)) return 0;
    return member;
}

XR_FUNC uint32_t xr_lir_received_error_literal(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    if (v->op == XR_LIR_SCOPE_JOIN) return xr_lir_scope_error_literal(v);
    const XrLirInstructionView *spawn = xr_lir_internal_value_definition(f, v->operands[0]);
    return spawn && (spawn->op == XR_LIR_GO || spawn->op == XR_LIR_SCOPED_GO) ?
        m->functions[spawn->callee - 1].task_error_literal : 0;
}
