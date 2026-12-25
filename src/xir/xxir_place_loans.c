/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_place_loans.c - Checked programs without the loans of their places
 */
#include "xxir_place_loans.h"
#include "xxir_operand_roles.h"

XR_FUNC bool xir_function_lends_places(const XrXirFunction *function) {
    for (uint32_t i = 0; i < function->instruction_count; ++i)
        if (function->instructions[i].op == XR_XIR_PLACE_LOAN || function->instructions[i].op == XR_XIR_LOAN_OWNER) return true;
    return false;
}

/* How many arguments of an operation name values. */
static const uint8_t value_counts[XR_XIR_OP_COUNT] = {
    0,
#define XR_XIR_OP(name, stages, result, operands, edges, terminal) operands,
#include "xxir_ops.def"
#undef XR_XIR_OP
};

static bool is_loan(const XrXirFunction *function, uint32_t value) {
    return value >= function->parameter_count &&
        function->instructions[value - function->parameter_count].op == XR_XIR_PLACE_LOAN;
}

/* What VALUE names without loans. A reference to all of a `ref` parameter that
 * was reached through one is that parameter. */
static uint32_t settled_value(const XrXirFunction *function, uint32_t value) {
    value = xr_xir_lent_place(function, value);
    if (value < function->parameter_count) return value;
    const XrXirInstruction *op = &function->instructions[value - function->parameter_count];
    if (op->op != XR_XIR_PLACE_BORROW) return value;
    const uint32_t place = xr_xir_lent_place(function, op->args[0]);
    return xr_xir_operand_type(function, place) == op->type ? place : value;
}

XR_FUNC void xir_function_settle_loans(XrXirFunction *function) {
    XrXirInstruction *instructions = (XrXirInstruction *)function->instructions;
    uint32_t *operands = (uint32_t *)function->operands;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        XrXirInstruction *op = &instructions[i];
        if (op->op == XR_XIR_BORROW_END) {
            uint32_t kept = 0;
            for (uint32_t p = 0; p < op->args[1]; ++p)
                if (!is_loan(function, operands[op->args[0] + p]))
                    operands[op->args[0] + kept++] = operands[op->args[0] + p];
            op->args[1] = kept;
            if (!kept) op->args[0] = 0;
        } else if (op->op == XR_XIR_PHI) {
            continue; /* No place flows through a join. */
        } else if (xr_xir_op_uses_operand_table(op->op)) {
            for (uint32_t p = 0; p < op->args[1]; ++p)
                operands[op->args[0] + p] = settled_value(function, operands[op->args[0] + p]);
        } else if (op->op != XR_XIR_LOAN_PLACE) {
            for (uint32_t p = 0; p < value_counts[op->op]; ++p) op->args[p] = settled_value(function, op->args[p]);
        }
    }
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        const XrXirOp op = instructions[i].op;
        const uint32_t value = function->parameter_count + i;
        if (op == XR_XIR_PLACE_LOAN || op == XR_XIR_LOAN_PLACE || op == XR_XIR_LOAN_OWNER ||
            settled_value(function, value) != value)
            instructions[i] = (XrXirInstruction){.op = XR_XIR_CONST_BOOL, .type = XR_XIR_BOOL};
    }
}
