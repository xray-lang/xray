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

XR_FUNC bool xr_lir_scope_isolated(const XrLirFunctionData *f, uint32_t group) {
    const XrLirInstructionView *begin = xr_lir_internal_value_definition(f, group);
    return begin && begin->op == XR_LIR_SCOPE_BEGIN && begin->bits;
}

XR_FUNC XrLirType xr_lir_scope_thrown(const XrLirModule *m, const XrLirFunctionData *f, uint32_t group, XrLirType passed) {
    if (!passed || !xr_lir_scope_isolated(f, group)) return passed;
    const XrLirRecordField *fields;
    const XrLirSumVariant *variants;
    uint32_t count, variant_count;
    /* TaskFailures<E> has one variant, whose Array holds a name, a position and
     * an E for each member that failed. */
    if (!xr_lir_sum_variants(m, passed, &fields, &count, &variants, &variant_count) || variant_count != 1 ||
        count != 1 || fields[0].type != XR_LIR_ARRAY ||
        xr_lir_aggregate_fields(m, fields[0].array_element, &fields, &count) != XR_LIR_OK || count != 3 ||
        fields[0].type != XR_LIR_STRING || fields[1].type != XR_LIR_I64) return XR_LIR_TYPE_INVALID;
    return fields[2].type;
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
    const XrLirType thrown = xr_lir_scope_thrown(m, f, join->operands[0], passed);
    if (passed && !thrown) return false;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (v->op == XR_LIR_SCOPED_GO && v->operand_count && v->operands[0] == join->operands[0] && v->callee &&
                v->callee <= m->function_count && !scope_error_fits(m, m->functions[v->callee - 1].error, thrown))
                return false;
        }
    return true;
}

XR_FUNC bool xr_lir_scope_join_described(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *join) {
    const uint32_t group = join->operands[0], literal = xr_lir_received_error_literal(join);
    XrLirType error = xr_lir_scope_thrown(m, f, group, xr_lir_scope_join_error(f, join));
    return error && (xr_lir_scope_isolated(f, group) || !xr_lir_fieldless_error(m, error, NULL)) ?
        xr_lir_error_literal_matches(m, error, literal) : !literal;
}

XR_FUNC uint32_t xr_lir_scope_member_error(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *spawn) {
    const uint32_t group = spawn->operands[0];
    XrLirType thrown = m->functions[spawn->callee - 1].error;
    uint32_t member = 0;
    if (!xr_lir_fieldless_error(m, thrown, NULL) || !xr_lir_sum_widen_variant(m, thrown,
            xr_lir_scope_thrown(m, f, group, xr_lir_scope_error(f, group)), 0, &member)) return 0;
    return member;
}

XR_FUNC XrLirType xr_lir_function_scope_thrown(const XrLirModule *m, XrLirFunction f,
    uint32_t group, XrLirType passed) {
    if (!xr_lir_module_is_readable(m) || f.module != m || !f.id || f.id > m->function_count)
        return XR_LIR_TYPE_INVALID;
    return xr_lir_scope_thrown(m, &m->functions[f.id - 1], group, passed);
}

XR_FUNC uint32_t xr_lir_function_scope_member_error(const XrLirModule *m, XrLirFunction f,
    const XrLirInstructionView *spawn) {
    if (!spawn || !xr_lir_module_is_readable(m) || f.module != m || !f.id || f.id > m->function_count)
        return 0;
    return xr_lir_scope_member_error(m, &m->functions[f.id - 1], spawn);
}
