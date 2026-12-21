/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_dispatch.inc.c - Shared switch and computed-goto instruction bodies.
 *
 * KEY CONCEPT:
 *   Unsigned operations implement wrapping arithmetic without C undefined
 *   behavior. Comparisons consume their following jump as one operation.
 */

#define XR_RBC_FETCH() \
    do { \
        instruction = code[pc++]; \
        op = instruction & 255; \
    } while (0)

/* Decode only operands used by the selected handler. Keeping all three live
 * through every dispatch needlessly consumes registers and instruction bytes. */
#define XR_RBC_A() ((instruction >> 8) & 255u)
#define XR_RBC_B() ((instruction >> 16) & 255u)
#define XR_RBC_C() (instruction >> 24)
#define XR_RBC_SLOT(index) registers[index]
#define XR_RBC_REG(index) XR_RBC_SLOT(index).bits
#define XR_RBC_STRING(index) XR_RBC_SLOT(index).string
#define XR_RBC_SOURCE() (function->source_ids ? function->source_ids[pc - 1] : 0)
#define XR_RBC_BINARY(expression) (XR_RBC_REG(XR_RBC_A()) = (expression))
#define XR_RBC_AGGREGATE_EXECUTE() do { \
    uint32_t aggregate_index = instruction >> 16; \
    XrRbcAggregateOperation aggregate_operation = function->aggregate_accesses[aggregate_index].operation; \
    bool aggregate_control = aggregate_operation >= XR_RBC_AGGREGATE_CALL && \
        aggregate_operation <= XR_RBC_BOXED_STATE_INITIALIZE; \
    XrRbcStatus aggregate_status = aggregate_control ? \
        xr_rbc_aggregate_control(module, stack, function, aggregate_index, XR_RBC_SOURCE(), pc) : \
        xr_rbc_aggregate_step(module, stack, frame, function, aggregate_index, XR_RBC_SOURCE()); \
    if (aggregate_status != XR_RBC_OK) return aggregate_status; \
    if (aggregate_control) { \
        if (!stack->depth) { *result = stack->slots[0]; return XR_RBC_OK; } \
        frame = &stack->frames[stack->depth - 1]; \
        function = &module->functions[frame->function]; \
        registers = stack->slots + frame->base; \
        code = function->code; \
        constants = function->constants; \
        pc = frame->pc; \
    } \
} while (0)

/* Value words that may enter or leave a frame reload the current frame. */
#define XR_RBC_VALUE_EXECUTE() do { \
    XrRbcStatus status = xr_rbc_values_step(module, stack, instruction >> 16, pc, XR_RBC_SOURCE()); \
    if (status != XR_RBC_OK) return status; \
    if (XR_UNLIKELY(stack->task_wait)) return XR_RBC_OK; \
    XR_RBC_FRAME_RELOAD(); \
} while (0)
#define XR_RBC_FRAME_STEP(step) do { \
    XrRbcStatus status = step(module, stack, instruction >> 16, pc); \
    if (status != XR_RBC_OK) return status; \
    XR_RBC_FRAME_RELOAD(); \
} while (0)
#define XR_RBC_FRAME_RELOAD() do { \
    if (!stack->depth) { \
        if (function->result_kind == XR_RBC_BITS) *result = stack->slots[0]; \
        return XR_RBC_OK; \
    } \
    frame = &stack->frames[stack->depth - 1]; \
    function = &module->functions[frame->function]; \
    registers = stack->slots + frame->base; \
    code = function->code; \
    constants = function->constants; \
    pc = frame->pc; \
} while (0)

#if defined(__clang__) || defined(__GNUC__)
static const void *const dispatch[] = {
#define XR_RBC_LABEL(name, format) &&xr_rbc_##name,
    XR_RBC_OPS(XR_RBC_LABEL)
#undef XR_RBC_LABEL
#define XR_RBC_REPLICA_LABELS(name) &&xr_rbc_##name##_R1, &&xr_rbc_##name##_R2, &&xr_rbc_##name##_R3,
    XR_RBC_REPLICATED(XR_RBC_REPLICA_LABELS)
#undef XR_RBC_REPLICA_LABELS
};
#define XR_RBC_CASE(name) xr_rbc_##name:
/* Copies of one handler are otherwise identical, and the compiler would fold
 * them back into one block with one indirect jump. Each copy marks its
 * dispatch with its own copy number; the mark emits no instruction. */
#define XR_RBC_NEXT()                                                                              \
    do {                                                                                           \
        XR_RBC_COPY_MARK();                                                                        \
        XR_RBC_FETCH();                                                                            \
        goto *dispatch[op];                                                                        \
    } while (0)
#else
#define XR_RBC_CASE(name) case XR_RBC_##name:
#define XR_RBC_NEXT() goto xr_rbc_next
#endif
#define XR_RBC_COPY_MARK() do { } while (0)

#ifdef XR_RBC_CTFE_METERED
#define XR_RBC_ARITHMETIC_FAULT(code, source) return rbc_ctfe_arithmetic(run, code, source)
#define XR_RBC_BACKEDGE_CHARGE(offset) \
    do { if ((offset) < 0 && !rbc_ctfe_charge(run, XR_RBC_SOURCE())) return XR_RBC_INVALID; } while (0)
#else
#define XR_RBC_ARITHMETIC_FAULT(code, source) xrt_fatal_typed(xrt_exec_current(), code, source)
#define XR_RBC_BACKEDGE_CHARGE(offset) do { } while (0)
#endif
/* Follow the jump word in `instruction` and dispatch from this handler. */
#define XR_RBC_TAKE_JUMP() \
    do { \
        uint32_t jump_bits = instruction >> 8; \
        int32_t jump = jump_bits <= XR_RBC_JUMP_MAX ? (int32_t)jump_bits : (int32_t)jump_bits - 16777216; \
        XR_RBC_BACKEDGE_CHARGE(jump); \
        pc += (size_t)jump; \
        XR_RBC_NEXT(); \
    } while (0)
#define XR_RBC_BRANCH(take) \
    do { \
        bool taken = (take); \
        instruction = code[pc++]; \
        if (taken) XR_RBC_TAKE_JUMP(); \
        XR_RBC_NEXT(); \
    } while (0)
#define XR_RBC_IMMEDIATE_RHS() \
    ((instruction >> 16) <= INT16_MAX ? (int64_t)(instruction >> 16) : (int64_t)(instruction >> 16) - 65536)
/* A float comparison followed by `EQI A, 0` and its jump pair branches on the
 * result in place. Admission guarantees the successor exists, and EQI retains
 * its complete jump/skip pair. The boolean register stays set for any later
 * independent use. Every comparison expands its own copy so each dispatches
 * from its own jump. */
#define XR_RBC_FLOAT_COMPARE_TAIL() \
    do { \
        uint32_t fused = code[pc]; \
        if (xr_rbc_word_op(fused) == XR_RBC_EQI && (fused >> 8) == XR_RBC_A()) { \
            bool take = XR_RBC_REG(XR_RBC_A()) == 0; \
            ++pc; \
            instruction = code[pc++]; \
            if (take) XR_RBC_TAKE_JUMP(); \
        } \
        XR_RBC_NEXT(); \
    } while (0)

XR_DCHECK(stack->depth > 0, "interpreter requires an active frame");
frame = &stack->frames[stack->depth - 1];
function = &module->functions[frame->function];
code = function->code;
constants = function->constants;
registers = stack->slots + frame->base;
pc = frame->pc;
#if defined(__clang__) || defined(__GNUC__)
XR_RBC_NEXT();
#else
xr_rbc_next : XR_RBC_FETCH();
switch (op) {
#endif
#if defined(__clang__) || defined(__GNUC__)
XR_RBC_CASE(AGGREGATE_ACCESS) {
    XR_RBC_AGGREGATE_EXECUTE();
    XR_RBC_NEXT();
}
#endif
/* A Map read that finds the same entry on every iteration of one entry
 * into its loop keeps its first result: register A is set once register
 * A + 1 holds it. A kept result goes to register B and the C words that read
 * and keep it are skipped. */
XR_RBC_CASE(MAP_MEMO) {
    if (XR_RBC_REG(XR_RBC_A())) {
        XR_RBC_REG(XR_RBC_B()) = XR_RBC_REG(XR_RBC_A() + 1u);
        pc += XR_RBC_C();
    }
    XR_RBC_NEXT();
}
XR_RBC_CASE(MAP_MEMO_KEEP) {
    XR_RBC_REG(XR_RBC_A() + 1u) = XR_RBC_REG(XR_RBC_B());
    XR_RBC_REG(XR_RBC_A()) = 1;
    XR_RBC_NEXT();
}
XR_RBC_CASE(SPILL) {
    size_t index = frame->spill_base + (instruction >> 16);
    stack->spills[index] = XR_RBC_SLOT(XR_RBC_A());
    XR_RBC_SLOT(XR_RBC_A()) = (XrRbcRegister){0};
    XR_RBC_NEXT();
}
XR_RBC_CASE(RELOAD) {
    size_t index = frame->spill_base + (instruction >> 16);
    XR_RBC_SLOT(XR_RBC_A()) = stack->spills[index];
    // Scalar reloads copy bits. Reference reloads transfer the sole owner.
    if ((instruction >> 16) < function->reference_spill_count)
        stack->spills[index] = (XrRbcRegister){0};
    XR_RBC_NEXT();
}
XR_RBC_CASE(CELL_NEW) {
    uint32_t ordinal = instruction >> 16;
    if (ordinal>=function->cell_count) return XR_RBC_INVALID;
    size_t index = frame->cell_base + ordinal;
    if (stack->cell_ready[index]) return XR_RBC_INVALID;
    stack->cells[index].bits = XR_RBC_REG(XR_RBC_A());
    stack->cell_ready[index]=1;
    ++frame->initialized_cells;
    XR_RBC_REG(XR_RBC_A()) = (uint64_t)index + 1;
    XR_RBC_NEXT();
}
XR_RBC_CASE(CELL_READ) {
    XrRbcRegister *cell = xr_rbc_cell(stack,module,XR_RBC_REG(XR_RBC_B()),XR_RBC_BITS);
    if (!cell) return XR_RBC_INVALID;
    XR_RBC_REG(XR_RBC_A()) = cell->bits;
    XR_RBC_NEXT();
}
XR_RBC_CASE(CELL_WRITE) {
    XrRbcRegister *cell = xr_rbc_cell(stack,module,XR_RBC_REG(XR_RBC_A()),XR_RBC_BITS);
    if (!cell) return XR_RBC_INVALID;
    cell->bits = XR_RBC_REG(XR_RBC_B());
    XR_RBC_NEXT();
}
XR_RBC_CASE(NEG) {
    XR_RBC_REG(XR_RBC_A()) = 0 - XR_RBC_REG(XR_RBC_B());
    XR_RBC_NEXT();
}
XR_RBC_CASE(FNEG) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float_bits(-xr_rbc_float(XR_RBC_REG(XR_RBC_B())));
    XR_RBC_NEXT();
}
XR_RBC_CASE(FADD) {
    double left = xr_rbc_float(XR_RBC_REG(XR_RBC_B())), right = xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float_bits(left + right);
    XR_RBC_NEXT();
}
XR_RBC_CASE(FSUB) {
    double left = xr_rbc_float(XR_RBC_REG(XR_RBC_B())), right = xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float_bits(left - right);
    XR_RBC_NEXT();
}
XR_RBC_CASE(FMUL) {
    double left = xr_rbc_float(XR_RBC_REG(XR_RBC_B())), right = xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float_bits(left * right);
    XR_RBC_NEXT();
}
XR_RBC_CASE(FDIV) {
    double left = xr_rbc_float(XR_RBC_REG(XR_RBC_B())), right = xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float_bits(left / right);
    XR_RBC_NEXT();
}
XR_RBC_CASE(FEQ) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float(XR_RBC_REG(XR_RBC_B())) == xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(FNE) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float(XR_RBC_REG(XR_RBC_B())) != xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(FLT) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float(XR_RBC_REG(XR_RBC_B())) < xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(FLE) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float(XR_RBC_REG(XR_RBC_B())) <= xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(FLEK) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float(XR_RBC_REG(XR_RBC_B())) <= xr_rbc_float(constants[XR_RBC_C()]);
    XR_RBC_FLOAT_COMPARE_TAIL();
}
#if defined(__clang__) || defined(__GNUC__)
#include "xrbc_state_dispatch.inc.c"
#endif
XR_RBC_CASE(FGT) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float(XR_RBC_REG(XR_RBC_B())) > xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(FGE) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float(XR_RBC_REG(XR_RBC_B())) >= xr_rbc_float(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(F32_TO_F64) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float_bits((double)xr_rbc_f32(XR_RBC_REG(XR_RBC_B())));
    XR_RBC_NEXT();
}
XR_RBC_CASE(F32_NEG) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32_bits(-xr_rbc_f32(XR_RBC_REG(XR_RBC_B())));
    XR_RBC_NEXT();
}
XR_RBC_CASE(F32_ADD) {
    float left = xr_rbc_f32(XR_RBC_REG(XR_RBC_B())), right = xr_rbc_f32(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32_bits(left + right);
    XR_RBC_NEXT();
}
XR_RBC_CASE(F32_SUB) {
    float left = xr_rbc_f32(XR_RBC_REG(XR_RBC_B())), right = xr_rbc_f32(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32_bits(left - right);
    XR_RBC_NEXT();
}
XR_RBC_CASE(F32_MUL) {
    float left = xr_rbc_f32(XR_RBC_REG(XR_RBC_B())), right = xr_rbc_f32(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32_bits(left * right);
    XR_RBC_NEXT();
}
XR_RBC_CASE(F32_DIV) {
    float left = xr_rbc_f32(XR_RBC_REG(XR_RBC_B())), right = xr_rbc_f32(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32_bits(left / right);
    XR_RBC_NEXT();
}
XR_RBC_CASE(F32_EQ) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32(XR_RBC_REG(XR_RBC_B())) == xr_rbc_f32(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(F32_NE) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32(XR_RBC_REG(XR_RBC_B())) != xr_rbc_f32(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(F32_LT) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32(XR_RBC_REG(XR_RBC_B())) < xr_rbc_f32(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(F32_LE) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32(XR_RBC_REG(XR_RBC_B())) <= xr_rbc_f32(XR_RBC_REG(XR_RBC_C()));
    XR_RBC_FLOAT_COMPARE_TAIL();
}
XR_RBC_CASE(F64_TO_F32) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_narrow_f32(XR_RBC_REG(XR_RBC_B()));
    XR_RBC_NEXT();
}
XR_RBC_CASE(I64_TO_F32) {
    int64_t source = xr_rbc_signed(XR_RBC_REG(XR_RBC_B()));
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32_bits((float)source);
    XR_RBC_NEXT();
}
XR_RBC_CASE(U64_TO_F32) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_f32_bits((float)XR_RBC_REG(XR_RBC_B()));
    XR_RBC_NEXT();
}
XR_RBC_CASE(U64_TO_F64) {
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_float_bits((double)XR_RBC_REG(XR_RBC_B()));
    XR_RBC_NEXT();
}
XR_RBC_CASE(ITOF) {
    int64_t source = xr_rbc_signed(XR_RBC_REG(XR_RBC_B()));
    XR_RBC_REG(XR_RBC_A()) = xrt_i64_to_f64(source);
    XR_RBC_NEXT();
}
XR_RBC_CASE(RUNE_FROM_I64) {
    int64_t value = xr_rbc_signed(XR_RBC_REG(XR_RBC_B()));
    XR_RBC_REG(XR_RBC_A()) = xrt_native_rune_from_i64(xrt_exec_current(), value, XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(RUNE_IS_LETTER) {
    XR_RBC_REG(XR_RBC_A()) = xrt_native_rune_is_letter(xrt_exec_current(),
        XR_RBC_REG(XR_RBC_B()), XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(RUNE_IS_NUMBER) {
    XR_RBC_REG(XR_RBC_A()) = xrt_native_rune_is_number(xrt_exec_current(),
        XR_RBC_REG(XR_RBC_B()), XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(RUNE_IS_ALPHANUMERIC) {
    XR_RBC_REG(XR_RBC_A()) = xrt_native_rune_is_alphanumeric(xrt_exec_current(),
        XR_RBC_REG(XR_RBC_B()), XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(RUNE_IS_WHITESPACE) {
    XR_RBC_REG(XR_RBC_A()) = xrt_native_rune_is_whitespace(xrt_exec_current(),
        XR_RBC_REG(XR_RBC_B()), XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(FTOI) {
    uint64_t source = XR_RBC_REG(XR_RBC_B());
    XR_RBC_REG(XR_RBC_A()) = (uint64_t)xrt_f64_to_i64(xrt_exec_current(), source, XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(DIV)
XR_RBC_CASE(REM)
XR_RBC_CASE(REMI) {
    int64_t lhs = xr_rbc_signed(XR_RBC_REG(XR_RBC_B()));
    int64_t rhs = op == XR_RBC_REMI ?
        (XR_RBC_C() <= INT8_MAX ? (int64_t)XR_RBC_C() : (int64_t)XR_RBC_C() - 256) : xr_rbc_signed(XR_RBC_REG(XR_RBC_C()));
    if (!rhs) {
        uint32_t source_id = function->source_ids ? function->source_ids[pc - 1] : 0;
        XR_RBC_ARITHMETIC_FAULT(op == XR_RBC_DIV ? 420u : 421u, source_id);
    }
    if (lhs == INT64_MIN && rhs == -1)
        XR_RBC_REG(XR_RBC_A()) = op == XR_RBC_DIV ? (uint64_t) INT64_MIN : 0;
    else
        XR_RBC_REG(XR_RBC_A()) = (uint64_t) (op == XR_RBC_DIV ? lhs / rhs : lhs % rhs);
    XR_RBC_NEXT();
}
XR_RBC_CASE(ARITHMETIC_PANIC) {
    XR_CHECK((instruction >> 16) >= 420u && (instruction >> 16) <= 422u,
        "arithmetic operations use their admitted panic codes");
    XR_RBC_ARITHMETIC_FAULT(instruction >> 16, XR_RBC_SOURCE());
}
XR_RBC_CASE(ZEXT) {
    // Admission restricts the width to 8, 16 or 32, so both shifts are in range.
    XR_RBC_REG(XR_RBC_A()) = XR_RBC_REG(XR_RBC_B()) & (UINT64_MAX >> (64u - XR_RBC_C()));
    XR_RBC_NEXT();
}
XR_RBC_CASE(SPILL_ARG) {
    // The caller is the top activation, so its spill bank ends at spill_count.
    size_t index = stack->spill_count + (instruction >> 16);
    void *storage = stack->spills;
    if (!xr_rbc_grow(&storage, &stack->spill_capacity, index + 1, sizeof(*stack->spills)))
        return XR_RBC_OUT_OF_MEMORY;
    stack->spills = storage;
    stack->spills[index] = XR_RBC_SLOT(XR_RBC_A());
    XR_RBC_NEXT();
}
XR_RBC_CASE(SEXT) {
    unsigned shift = 64u - XR_RBC_C();
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_shift_right(XR_RBC_REG(XR_RBC_B()) << shift, shift);
    XR_RBC_NEXT();
}
/* Admission proved that each view register holds the borrowed backing of the
 * owner in its Frame home, whose length is current. An unsigned comparison
 * rejects negative indices. A write that cannot complete in place runs the
 * following completion word, which keeps ordinary copy-on-write semantics. */
XR_RBC_CASE(ARRAY_HELD_GET_U8) {
    const XrtArrayBacking *array = (const XrtArrayBacking *)XR_RBC_SLOT(XR_RBC_B()).array;
    uint64_t index = XR_RBC_REG(XR_RBC_C());
    if (XR_UNLIKELY(index >= array->length))
        xrt_fatal_index(xrt_exec_current(), XR_RBC_SOURCE(), xr_rbc_signed(index), array->length);
    XR_RBC_REG(XR_RBC_A()) = array->elements[index];
    XR_RBC_NEXT();
}
XR_RBC_CASE(ARRAY_HELD_SET) {
    XrtArrayBacking *array = (XrtArrayBacking *)XR_RBC_SLOT(XR_RBC_A()).array;
    uint64_t index = XR_RBC_REG(XR_RBC_B());
    if (XR_LIKELY(index < array->length &&
            atomic_load_explicit(&array->managed.references, memory_order_relaxed) == 1)) {
        memcpy(array->elements + (size_t)index * sizeof(uint64_t), &XR_RBC_REG(XR_RBC_C()), sizeof(uint64_t));
        ++pc;
    }
    XR_RBC_NEXT();
}
XR_RBC_CASE(ARRAY_HELD_SET_U8) {
    XrtArrayBacking *array = (XrtArrayBacking *)XR_RBC_SLOT(XR_RBC_A()).array;
    uint64_t index = XR_RBC_REG(XR_RBC_B());
    if (XR_LIKELY(index < array->length &&
            atomic_load_explicit(&array->managed.references, memory_order_relaxed) == 1)) {
        array->elements[index] = (unsigned char)XR_RBC_REG(XR_RBC_C());
        ++pc;
    }
    XR_RBC_NEXT();
}
XR_RBC_CASE(ARRAY_HELD_PUSH) {
    XrtArrayBacking *array = (XrtArrayBacking *)XR_RBC_SLOT(XR_RBC_A()).array;
    size_t length = array->length;
    if (XR_LIKELY(length < array->capacity &&
            atomic_load_explicit(&array->managed.references, memory_order_relaxed) == 1)) {
        memcpy(array->elements + length * sizeof(uint64_t), &XR_RBC_REG(XR_RBC_B()), sizeof(uint64_t));
        array->length = length + 1;
        ++pc;
    }
    XR_RBC_NEXT();
}
XR_RBC_CASE(ARRAY_HELD_PUSH_U8) {
    XrtArrayBacking *array = (XrtArrayBacking *)XR_RBC_SLOT(XR_RBC_A()).array;
    size_t length = array->length;
    if (XR_LIKELY(length < array->capacity &&
            atomic_load_explicit(&array->managed.references, memory_order_relaxed) == 1)) {
        array->elements[length] = (unsigned char)XR_RBC_REG(XR_RBC_B());
        array->length = length + 1;
        ++pc;
    }
    XR_RBC_NEXT();
}
XR_RBC_CASE(AND) {
    XR_RBC_BINARY(XR_RBC_REG(XR_RBC_B()) & XR_RBC_REG(XR_RBC_C()));
    XR_RBC_NEXT();
}
XR_RBC_CASE(OR) {
    XR_RBC_BINARY(XR_RBC_REG(XR_RBC_B()) | XR_RBC_REG(XR_RBC_C()));
    XR_RBC_NEXT();
}
XR_RBC_CASE(XOR) {
    XR_RBC_BINARY(XR_RBC_REG(XR_RBC_B()) ^ XR_RBC_REG(XR_RBC_C()));
    XR_RBC_NEXT();
}
XR_RBC_CASE(SHL) {
    XR_RBC_BINARY(XR_RBC_REG(XR_RBC_B()) << (XR_RBC_REG(XR_RBC_C()) & 63));
    XR_RBC_NEXT();
}
XR_RBC_CASE(SHR) {
    XR_RBC_BINARY(xr_rbc_shift_right(XR_RBC_REG(XR_RBC_B()), XR_RBC_REG(XR_RBC_C())));
    XR_RBC_NEXT();
}
XR_RBC_CASE(USHR) {
    XR_RBC_BINARY(XR_RBC_REG(XR_RBC_B()) >> (XR_RBC_REG(XR_RBC_C()) & 63));
    XR_RBC_NEXT();
}
#undef XR_RBC_COPY_MARK
#if defined(__clang__) || defined(__GNUC__)
#define XR_RBC_COPY_MARK() __asm__ volatile("" : : "i"(0))
#else
#define XR_RBC_COPY_MARK() do { } while (0)
#endif
#define XR_RBC_RCASE(name) XR_RBC_CASE(name)
#include "xrbc_dispatch_replicated.inc.c"
#undef XR_RBC_RCASE
#undef XR_RBC_COPY_MARK
#if defined(__clang__) || defined(__GNUC__)
#define XR_RBC_COPY_MARK() __asm__ volatile("" : : "i"(1))
#else
#define XR_RBC_COPY_MARK() do { } while (0)
#endif
#define XR_RBC_RCASE(name) XR_RBC_CASE(name##_R1)
#include "xrbc_dispatch_replicated.inc.c"
#undef XR_RBC_RCASE
#undef XR_RBC_COPY_MARK
#if defined(__clang__) || defined(__GNUC__)
#define XR_RBC_COPY_MARK() __asm__ volatile("" : : "i"(2))
#else
#define XR_RBC_COPY_MARK() do { } while (0)
#endif
#define XR_RBC_RCASE(name) XR_RBC_CASE(name##_R2)
#include "xrbc_dispatch_replicated.inc.c"
#undef XR_RBC_RCASE
#undef XR_RBC_COPY_MARK
#if defined(__clang__) || defined(__GNUC__)
#define XR_RBC_COPY_MARK() __asm__ volatile("" : : "i"(3))
#else
#define XR_RBC_COPY_MARK() do { } while (0)
#endif
#define XR_RBC_RCASE(name) XR_RBC_CASE(name##_R3)
#include "xrbc_dispatch_replicated.inc.c"
#undef XR_RBC_RCASE
#undef XR_RBC_COPY_MARK
#define XR_RBC_COPY_MARK() do { } while (0)
XR_RBC_CASE(SCOPE_BEGIN) {
    XrtManagedStatus status = rbc_scope_begin(stack, XR_RBC_A(), XR_RBC_B() != 0);
    if (XR_RBC_B()) stack->scope_open_status = status;
    else rbc_check_task(status, XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(SCOPE_OPEN_FAILED) {
    XR_RBC_REG(XR_RBC_B()) = stack->scope_open_status != XRT_MANAGED_OK;
    XR_RBC_NEXT();
}
XR_RBC_CASE(SCOPE_SUBMIT_FAILED) {
    RbcTaskGroup *group = stack->group;
    if (!group || !group->checked || group->depth != stack->depth || group->slot != XR_RBC_A()) return XR_RBC_INVALID;
    XR_RBC_REG(XR_RBC_B()) = xrt_native_scope_body_failed(group->handle);
    XR_RBC_NEXT();
}
XR_RBC_CASE(SCOPE_OPEN_STATUS) {
    XR_RBC_REG(XR_RBC_B()) = stack->scope_open_status;
    stack->scope_open_status = XRT_MANAGED_OK;
    XR_RBC_NEXT();
}
XR_RBC_CASE(SCOPE_RAISE_OPEN) {
    XrtManagedStatus status = (XrtManagedStatus)XR_RBC_REG(XR_RBC_B());
    if (status == XRT_MANAGED_OK) return XR_RBC_INVALID;
    xrt_native_scope_open_fail(status, XR_RBC_SOURCE());
    return rbc_failure_pending;
}
XR_RBC_CASE(SCOPE_CAPTURE_OPEN) {
    XrtManagedStatus status = (XrtManagedStatus)XR_RBC_REG(XR_RBC_B());
    if (status == XRT_MANAGED_OK || (stack->group && stack->group->depth == stack->depth))
        return XR_RBC_INVALID;
    xrt_native_scope_capture_open(status, XR_RBC_SOURCE());
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    XR_RBC_NEXT();
}
XR_RBC_CASE(SCOPE_PROPAGATE_PENDING) {
    (void)xrt_fail_pipe_call(1);
    return rbc_failure_pending;
}
XR_RBC_CASE(SCOPE_MEMBER) {
    /* The spawn before this word consumes it; reaching it on its own means
     * control entered between a spawn and its group. */
    return XR_RBC_INVALID;
}
XR_RBC_CASE(SCOPE_JOIN)
XR_RBC_CASE(SCOPE_JOIN_ERROR) {
    if (!stack->group || stack->group->depth != stack->depth || stack->group->slot != XR_RBC_A())
        return XR_RBC_INVALID;
    XrtExecutionFailure failure = {0};
    bool typed = xr_rbc_word_op(instruction) == XR_RBC_SCOPE_JOIN_ERROR;
    uint64_t error = 0;
    /* A scoped channel operation landed here with its failure pending: the scope
     * leaves with it as the body's, which cancels the members. */
    XrtExecutionFailure body_failure = {0};
    XrtTaskResult body = {0};
    if (!stack->group->join && xrt_exec_current()->status != XRT_STATUS_OK) {
        xrt_exec_take(xrt_exec_current(), &body_failure);
        body = xrt_task_failure_result(&body_failure);
    }
    bool joined = rbc_scope_poll_error(stack, body, XR_RBC_SOURCE(), &failure, typed ? &error : NULL);
    xrt_execution_failure_drop(&body_failure);
    if (!joined) {
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        frame->pc = pc - 1;
        return XR_RBC_OK;
    }
    if (failure.kind) {
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
        return rbc_failure_pending;
    }
    if (typed) XR_RBC_REG(XR_RBC_B()) = error;
    frame->landing = 0;
    XR_RBC_NEXT();
}
XR_RBC_CASE(SCOPE_WATCH_UNIT)
XR_RBC_CASE(SCOPE_WATCH_RESULT) {
    RbcTaskGroup *group = stack->group;
    if (!group || group->depth != stack->depth || group->slot != XR_RBC_A() || !group->checked)
        return XR_RBC_INVALID;
    XrtTaskHandle task = xr_rbc_task(XR_RBC_REG(XR_RBC_B()));
    if (task && !rbc_take_frame_task(stack, XR_RBC_B(), task)) return XR_RBC_INVALID;
    if (xr_rbc_word_op(instruction) == XR_RBC_SCOPE_WATCH_RESULT) xrt_native_scope_watch_result(group->handle,XR_RBC_C(),task);
    else xrt_native_scope_watch_unit(group->handle,task);
    XR_RBC_REG(XR_RBC_B()) = 0;
    XR_RBC_NEXT();
}
XR_RBC_CASE(SCOPE_AWAIT_UNIT) {
    RbcTaskGroup *group = stack->group;
    if (!group || group->depth != stack->depth || group->slot != XR_RBC_A() || !group->checked)
        return XR_RBC_INVALID;
    uint32_t source = XR_RBC_SOURCE();
    XrtTaskResult result = {0};
    if (stack->guarded_wait) {
        result = stack->guarded_dependency;
        stack->guarded_wait = stack->resuming_wait = false;
        stack->guarded_dependency = (XrtTaskResult){0};
    } else {
        XrtTaskHandle task = xrt_native_scope_await_unit(group->handle,&result,source);
        if (task) {
            stack->task_wait = task;
            stack->task_wait_source = source;
            stack->guarded_wait = true;
            frame->pc = pc - 1;
            return XR_RBC_OK;
        }
    }
    bool finished = xrt_native_scope_finish_unit(group->handle,result,source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    XR_RBC_REG(XR_RBC_B()) = !finished;
    XR_RBC_NEXT();
}
XR_RBC_CASE(SCOPE_DRAIN_SLEEP)
XR_RBC_CASE(SCOPE_DRAIN_SUBMIT)
XR_RBC_CASE(SCOPE_DRAIN_PENDING)
XR_RBC_CASE(SCOPE_JOIN_CHECK) {
    RbcTaskGroup *group = stack->group;
    if (!group || group->depth != stack->depth || group->slot != XR_RBC_A()) return XR_RBC_INVALID;
    uint32_t source = XR_RBC_SOURCE();
    XrRbcOp op = xr_rbc_word_op(instruction);
    bool checking = op == XR_RBC_SCOPE_JOIN_CHECK;
    if (!group->join) {
        if (op == XR_RBC_SCOPE_DRAIN_SLEEP) {
            XrtSleepFailure failure = {0};
            size_t slot = frame->spill_base + (function->spill_count - XR_RBC_SLEEP_FAILURE_SLOTS);
            memcpy(&failure, &stack->spills[slot], sizeof(failure));
            xrt_native_scope_sleep_failure(group->handle, failure);
        }
        if (op == XR_RBC_SCOPE_DRAIN_PENDING && !xrt_native_scope_accept_pipe_failure(group->handle))
            return XR_RBC_INVALID;
        group->join = xrt_native_scope_join_handle(group->handle, source);
        if (!group->join) return rbc_failure_pending;
    }
    bool ready = false;
    XrtTaskResult result = {0};
    rbc_check_task(xrt_sched_poll(stack->scheduler, group->join, &ready, &result), source);
    if (!ready) {
        stack->task_wait = group->join;
        stack->task_wait_source = source;
        stack->group_wait = true;
        frame->pc = pc - 1;
        return XR_RBC_OK;
    }
    stack->group_wait = false;
    if (checking) XR_RBC_REG(XR_RBC_B()) = result.kind != XRT_TASK_VALUE || result.failure;
    XR_RBC_NEXT();
}
XR_RBC_CASE(SCOPE_RAISE_DRAINED)
XR_RBC_CASE(SCOPE_CAPTURE_DRAINED)
XR_RBC_CASE(SCOPE_FINISH_OK) {
    RbcTaskGroup *group = stack->group;
    if (!group || group->depth != stack->depth || group->slot != XR_RBC_A() || !group->join)
        return XR_RBC_INVALID;
    uint32_t source = XR_RBC_SOURCE();
    if (xr_rbc_word_op(instruction) == XR_RBC_SCOPE_FINISH_OK) {
        xrt_native_scope_finish_ready(rbc_scope_take(stack), source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        XR_RBC_NEXT();
    }
    if (xr_rbc_word_op(instruction) == XR_RBC_SCOPE_CAPTURE_DRAINED) {
        xrt_native_scope_capture_drained(rbc_scope_take(stack), source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        XR_RBC_NEXT();
    }
    xrt_native_scope_drained_fail(rbc_scope_take(stack), source);
    return rbc_failure_pending;
}
XR_RBC_CASE(TASK_SPAWN)
XR_RBC_CASE(TASK_SPAWN_MAIN)
XR_RBC_CASE(TASK_SPAWN_BACKGROUND)
XR_RBC_CASE(TASK_SPAWN_MAIN_BACKGROUND)
XR_RBC_CASE(TASK_SPAWN_PINNED)
XR_RBC_CASE(TASK_SPAWN_PINNED_BACKGROUND) {
    uint32_t worker = instruction >> 16;
    uint32_t count = rbc_worker_arguments(&module->functions[worker]);
    int64_t arguments[XR_RBC_REGISTER_PARAMETER_MAX];
    for (uint32_t n = 0; n < count; ++n)
        memcpy(&arguments[n], &XR_RBC_REG(function->register_count - count + n), sizeof(arguments[n]));
    if (!stack->scheduler) stack->scheduler = xrt_execution_tasks();
    XrtTaskHandle id = 0;
    uint32_t source = XR_RBC_SOURCE();
    RbcTaskGroup *group = NULL;
    if (!rbc_spawn_group(stack,function,pc,&group)) return XR_RBC_INVALID;
    XrtManagedStatus status = rbc_reserve_task_owners(stack,function,pc);
    if (status == XRT_MANAGED_OK) status = rbc_value_publish_worker_plans(module,stack);
    XrRbcOp spawn = xr_rbc_word_op(instruction);
    bool main = spawn == XR_RBC_TASK_SPAWN_MAIN || spawn == XR_RBC_TASK_SPAWN_MAIN_BACKGROUND;
    bool background = spawn == XR_RBC_TASK_SPAWN_BACKGROUND || spawn == XR_RBC_TASK_SPAWN_MAIN_BACKGROUND ||
        spawn == XR_RBC_TASK_SPAWN_PINNED_BACKGROUND;
    bool pinned = spawn == XR_RBC_TASK_SPAWN_PINNED || spawn == XR_RBC_TASK_SPAWN_PINNED_BACKGROUND;
    /* The scheduler reads a background or pinned spawn's marks from its source. */
    uint32_t site = source | (background ? XRT_TASK_SITE_BACKGROUND : 0u) | (pinned ? XRT_TASK_SITE_PINNED : 0u);
    if (status == XRT_MANAGED_OK)
        status = rbc_submit_scalar_task(module,stack,worker,arguments,count,site,group ? group->handle : NULL,&id,main);
    if (status == XRT_MANAGED_OK)
        rbc_record_frame_task(stack, xr_rbc_module_value_code(module, (uint32_t)frame->function), XR_RBC_A(), id);
    if (rbc_scope_submit_status(group,status,source)) return rbc_failure_pending;
    XR_RBC_REG(XR_RBC_A()) = xr_rbc_task_bits(id);
    if (group) ++pc;
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_TRACK) {
    XrtTaskHandle task = xr_rbc_task(XR_RBC_REG(XR_RBC_A()));
    if (!rbc_take_frame_task(stack, XR_RBC_A(), task)) return XR_RBC_INVALID;
    xrt_native_task_local_owner_store(stack->task_owners,XR_RBC_B(),task);
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_AWAIT) {
    bool owned = xr_rbc_consuming_await(XR_RBC_C());
    XrtTaskHandle id = xr_rbc_task(XR_RBC_REG(XR_RBC_B()));
    uint32_t slot = owned ? rbc_tracked_task_slot(stack,id) : XRT_TASK_LOCAL_OWNER_MAX;
    if (owned && slot == XRT_TASK_LOCAL_OWNER_MAX) return XR_RBC_INVALID;
    if (rbc_cancel_point(module, stack, XR_RBC_SOURCE())) return rbc_failure_pending;
    XrtTaskResult value = {0};
    bool ready = false;
    XrtManagedStatus status = xrt_sched_poll(stack->scheduler, id, &ready, &value);
    if (status != XRT_MANAGED_OK && owned)
        xrt_sched_local_owners_drop(stack->scheduler, stack->task_owners);
    rbc_check_task(status, XR_RBC_SOURCE());
    if (!ready) {
        stack->task_wait = id;
        stack->await_result = XR_RBC_C() == XR_RBC_AWAIT_COMPLETION;
        stack->task_wait_source = XR_RBC_SOURCE();
        frame->pc = pc - 1;
        return XR_RBC_OK;
    }
    /* A business-error probe and the value await can share a mark. The
     * completion probe alone must not retire it before the value is read. */
    if (XR_RBC_C() == XR_RBC_AWAIT_COMPLETION) XR_RBC_NEXT();
    if (XR_RBC_C() == XR_RBC_AWAIT_OWNED_CAPTURE ||
        (XR_RBC_C() == XR_RBC_AWAIT_MANAGED && function->register_kinds[XR_RBC_B()] == XR_RBC_TASK_CAPTURE)) {
        if (xrt_native_task_result_status(value, XR_RBC_SOURCE())) return rbc_failure_pending;
        RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
        if (!activation || activation->depth != stack->depth || activation->awaited_kind != XRT_TASK_VALUE ||
            value.kind != XRT_TASK_NULLABLE_CAPTURE) return XR_RBC_INVALID;
        if (value.managed && !xrt_managed_retain(value.managed))
            xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, XR_RBC_SOURCE());
        activation->awaited_owner = value.managed;
        activation->awaited_kind = value.kind;
        if (owned) {
            XR_RBC_REG(XR_RBC_B()) = 0;
            if (xrt_native_task_await_complete_capture(xrt_native_task_local_owner_take(&stack->task_owners, slot),
                    value, XR_RBC_SOURCE())) return rbc_failure_pending;
        }
        frame->landing = 0;
        XR_RBC_NEXT();
    }
    if (owned) {
        XR_RBC_REG(XR_RBC_B()) = 0;
        if (xrt_native_task_await_complete_owned(xrt_native_task_local_owner_take(&stack->task_owners, slot),
                value, XR_RBC_SOURCE())) return rbc_failure_pending;
        if (XR_RBC_C() == XR_RBC_AWAIT_OWNED_I64)
            memcpy(&XR_RBC_REG(XR_RBC_A()), &value.value, sizeof(value.value));
        frame->landing = 0;
        XR_RBC_NEXT();
    }
    if (xrt_native_task_result_status(value, XR_RBC_SOURCE())) return rbc_failure_pending;
    frame->landing = 0;
    if (XR_RBC_C() == XR_RBC_AWAIT_MANAGED) {
        XrtTaskResultKind expected = function->register_kinds[XR_RBC_B()] == XR_RBC_TASK_STRING ? XRT_TASK_STRING : XRT_TASK_ARRAY_I64;
        RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
        if (!activation || activation->depth != stack->depth || activation->awaited_owner ||
            value.kind != expected || !value.managed) return XR_RBC_INVALID;
        if (!xrt_managed_retain(value.managed)) xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, XR_RBC_SOURCE());
        activation->awaited_owner = value.managed;
        activation->awaited_kind = value.kind;
        XR_RBC_NEXT();
    }
    if (value.kind != XRT_TASK_VALUE) return XR_RBC_INVALID;
    if (!XR_RBC_C()) memcpy(&XR_RBC_REG(XR_RBC_A()), &value.value, sizeof(value.value));
    XR_RBC_NEXT();
}
/* A Thread is joined without suspending: the runtime lends this worker's
 * place to another thread while the caller blocks. The joined owner is
 * transferred to the receiver or retired here on malformed bytecode. */
XR_RBC_CASE(THREAD_JOIN) {
    XrtTaskResult value = xrt_native_thread_join(xr_rbc_task(XR_RBC_REG(XR_RBC_B())), XR_RBC_SOURCE());
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    if (XR_RBC_C() == XR_RBC_AWAIT_MANAGED) {
        XrtTaskResultKind expected = function->register_kinds[XR_RBC_B()] == XR_RBC_TASK_STRING ? XRT_TASK_STRING : XRT_TASK_ARRAY_I64;
        RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
        if (!activation || activation->depth != stack->depth || activation->awaited_owner ||
            value.kind != expected || !value.managed) {
            if (xrt_task_managed_kind(value.kind)) xrt_managed_drop(value.managed);
            return XR_RBC_INVALID;
        }
        activation->awaited_owner = value.managed;
        activation->awaited_kind = value.kind;
        XR_RBC_NEXT();
    }
    if (value.kind != XRT_TASK_VALUE) {
        if (xrt_task_managed_kind(value.kind)) xrt_managed_drop(value.managed);
        return XR_RBC_INVALID;
    }
    if (!XR_RBC_C()) memcpy(&XR_RBC_REG(XR_RBC_A()), &value.value, sizeof(value.value));
    XR_RBC_NEXT();
}
XR_RBC_CASE(THREAD_DONE) {
    XR_RBC_REG(XR_RBC_A()) = xrt_native_thread_done(xr_rbc_task(XR_RBC_REG(XR_RBC_B())), XR_RBC_SOURCE());
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_TIMEOUT_UNIT) {
    uint32_t source = XR_RBC_SOURCE();
    XrtTaskResult result = {0};
    if (rbc_cancel_point(module, stack, source)) return rbc_failure_pending;
    if (!rbc_timeout_poll(stack,xr_rbc_task(XR_RBC_REG(XR_RBC_B())),XR_RBC_REG(XR_RBC_C()),source,&result)) {
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        frame->pc = pc - 1;
        return XR_RBC_OK;
    }
    XrtTaskHandle observation = stack->timeout_wait;
    stack->timeout_wait = 0;
    XR_RBC_REG(XR_RBC_A()) = xrt_native_task_timeout_unit_finish(observation,result,source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_AWAIT_DISCARD_GUARD) {
    uint32_t source = XR_RBC_SOURCE();
    XrtTaskHandle task = xr_rbc_task(XR_RBC_REG(XR_RBC_B()));
    XrtTaskResult result = {0};
    if (stack->guarded_wait) {
        result = stack->guarded_dependency;
        stack->guarded_wait = stack->resuming_wait = false;
    } else {
        bool ready = false;
        XrtManagedStatus status = xrt_native_task_probe(task, true, &ready, &result, source);
        if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
        if (!ready) {
            stack->task_wait = task;
            stack->task_wait_source = source;
            stack->guarded_wait = true;
            frame->pc = pc - 1;
            return XR_RBC_OK;
        }
    }
    XrRbcRegisterKind kind = function->register_kinds[XR_RBC_B()];
    XrtTaskResultKind expected = kind == XR_RBC_TASK_STRING ? XRT_TASK_STRING :
        kind == XR_RBC_TASK_ARRAY_I64 ? XRT_TASK_ARRAY_I64 :
        kind == XR_RBC_TASK_AGGREGATE ? XRT_TASK_AGGREGATE :
        kind == XR_RBC_TASK_CAPTURE ? XRT_TASK_NULLABLE_CAPTURE : XRT_TASK_VALUE;
    bool failed = result.kind != expected || result.failure;
    XR_RBC_REG(XR_RBC_A()) = failed;
    /* A scalar result stays for TASK_GUARDED_I64; it owns nothing. */
    stack->guarded_dependency = failed || expected == XRT_TASK_VALUE ? result : (XrtTaskResult){0};
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_GUARDED_I64) {
    XR_RBC_REG(XR_RBC_A()) = (uint64_t)stack->guarded_dependency.value;
    stack->guarded_dependency = (XrtTaskResult){0};
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_AWAIT_RAISE) {
    XrtTaskHandle task = xr_rbc_task(XR_RBC_REG(XR_RBC_A()));
    XrtTaskResult result = stack->guarded_dependency;
    if (!result.failure && result.kind != XRT_TASK_CANCELLED)
        xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, XR_RBC_SOURCE());
    if (!rbc_take_frame_task(stack, XR_RBC_A(), task)) return XR_RBC_INVALID;
    stack->guarded_dependency = (XrtTaskResult){0};
    XR_RBC_REG(XR_RBC_A()) = 0;
    xrt_native_task_await_fail(task, result, XR_RBC_SOURCE());
    return rbc_failure_pending;
}
/* A borrowed parameter's handle stays with the caller's owner. */
XR_RBC_CASE(TASK_AWAIT_RAISE_BORROWED) {
    XrtTaskResult guarded = stack->guarded_dependency;
    stack->guarded_dependency = (XrtTaskResult){0};
    xrt_native_task_await_fail_borrowed(guarded, XR_RBC_SOURCE());
    return rbc_failure_pending;
}
XR_RBC_CASE(SLEEP) {
    uint32_t source = XR_RBC_SOURCE();
    if (rbc_cancel_point(module, stack, source)) return rbc_failure_pending;
    if (stack->sleep.ready) {
        if (xrt_native_sleep_finish(&stack->sleep, source)) return rbc_failure_pending;
    } else {
        if (XR_RBC_B()) {
            if (xrt_native_yield_begin(&stack->sleep, source)) return rbc_failure_pending;
        } else {
            int64_t milliseconds;
            memcpy(&milliseconds, &XR_RBC_REG(XR_RBC_A()), sizeof(milliseconds));
            if (xrt_native_sleep_park_begin(milliseconds, &stack->sleep, source)) return rbc_failure_pending;
        }
        if (stack->sleep.ready) {
            stack->scheduler = xrt_execution_tasks();
            stack->task_wait = stack->sleep.ready;
            stack->task_wait_source = source;
            frame->pc = pc - 1;
            return XR_RBC_OK;
        }
    }
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_YIELD) {
    uint32_t source = XR_RBC_SOURCE();
    if (rbc_cancel_point(module,stack,source)) return rbc_failure_pending;
    stack->task_wait = XRT_TASK_YIELD;
    stack->task_wait_source = source;
    frame->pc = pc;
    return XR_RBC_OK;
}
XR_RBC_CASE(SLEEP_GUARD) {
    uint32_t source = XR_RBC_SOURCE();
    XrtSleepFailure failure = {0};
    bool failed;
    if (stack->guarded_wait) {
        failed = xrt_native_sleep_guard_resume(&stack->sleep, stack->guarded_dependency, &failure, source);
        stack->guarded_wait = stack->resuming_wait = false;
        stack->guarded_dependency = (XrtTaskResult){0};
    } else {
        bool masked = rbc_task_cancel_masked(module, stack);
        if (XR_RBC_C()) failed = xrt_native_yield_guard_begin(&stack->sleep, &failure, masked, source);
        else {
            int64_t milliseconds;
            memcpy(&milliseconds, &XR_RBC_REG(XR_RBC_B()), sizeof(milliseconds));
            failed = xrt_native_sleep_guard_park_begin(milliseconds, &stack->sleep, &failure, masked, source);
        }
        if (stack->sleep.ready) {
            stack->scheduler = xrt_execution_tasks();
            stack->task_wait = stack->sleep.ready;
            stack->task_wait_source = source;
            stack->guarded_wait = true;
            frame->pc = pc - 1;
            return XR_RBC_OK;
        }
    }
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    if (failed) {
        size_t slot = frame->spill_base + (function->spill_count - XR_RBC_SLEEP_FAILURE_SLOTS);
        memcpy(&stack->spills[slot], &failure, sizeof(failure));
    }
    XR_RBC_REG(XR_RBC_A()) = failed;
    XR_RBC_NEXT();
}
XR_RBC_CASE(SLEEP_RAISE) {
    XrtSleepFailure failure;
    size_t slot = frame->spill_base + (function->spill_count - XR_RBC_SLEEP_FAILURE_SLOTS);
    memcpy(&failure, &stack->spills[slot], sizeof(failure));
    xrt_native_sleep_fail(failure);
    return rbc_failure_pending;
}
XR_RBC_CASE(TASK_BEGIN_CANCEL_UNWIND) {
    XR_RBC_REG(XR_RBC_A()) = !rbc_task_cancel_masked(module, stack) && xrt_native_task_begin_cancel_unwind(XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(TEST_BEGIN_DEADLINE_UNWIND)
XR_RBC_CASE(TEST_RAISE_DEADLINE) {
    /* The selected error boundary invokes the test body exactly once. */
    const XrRbcCodeOwner *owner = xr_rbc_module_code_owner(module);
    if (stack->depth != 2 || !owner || !owner->uncaught_error_roots ||
        !owner->uncaught_error_roots[stack->frames[0].function]) return XR_RBC_INVALID;
    if (op == XR_RBC_TEST_BEGIN_DEADLINE_UNWIND) {
        XR_RBC_REG(XR_RBC_A()) = xrt_test_action_deadline_begin_unwind(XR_RBC_SOURCE());
        XR_RBC_NEXT();
    }
    (void)xrt_test_action_deadline_fail(xrt_exec_current());
    return rbc_failure_pending;
}
XR_RBC_CASE(CHANNEL_SEND_RAISE) {
    if (!stack->values || !stack->values->top || stack->values->top->depth != stack->depth) return XR_RBC_INVALID;
    xrt_native_channel_send_fail(stack->values->top->send_failure);
    return rbc_failure_pending;
}
XR_RBC_CASE(TASK_RAISE_CANCEL) {
    xrt_native_task_cancel_fail(XR_RBC_SOURCE());
    return rbc_failure_pending;
}
XR_RBC_CASE(TASK_CHECK_CANCELLED) {
    if (rbc_cancel_point(module, stack, XR_RBC_SOURCE())) return rbc_failure_pending;
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_MASK_CLEANUP) {
    (void)xrt_native_task_mask_cleanup();
    XR_RBC_NEXT();
}
XR_RBC_CASE(REPLACED_ERROR_LEAVE) {
    xrt_replaced_error_leave();
    XR_RBC_NEXT();
}
XR_RBC_CASE(CANCEL_MARK) {
    uint32_t jump_bits = code[pc] >> 8;
    int32_t jump = jump_bits <= XR_RBC_JUMP_MAX ? (int32_t)jump_bits : (int32_t)jump_bits - 16777216;
    frame->landing = (uint32_t)(pc + 1 + (size_t)jump);
    ++pc;
    XR_RBC_NEXT();
}
XR_RBC_CASE(CANCEL_CLEAR) {
    frame->landing = 0;
    XR_RBC_NEXT();
}
XR_RBC_CASE(FAIL_STATUS) {
    XR_RBC_REG(XR_RBC_A()) = (uint64_t)xrt_exec_current()->status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(FAIL_RETURN) {
    if (xrt_exec_current()->status != XRT_STATUS_CANCEL) return XR_RBC_INVALID;
    rbc_drop_frame_tasks_after(stack, stack->depth - 1);
    stack->cell_count = frame->cell_base;
    stack->spill_count = frame->spill_base;
    --stack->depth;
    return rbc_failure_pending;
}
XR_RBC_CASE(UNWIND_BEGIN) {
    frame->unwind_open = true;
    XR_RBC_BRANCH(!xrt_unwind_begin(xrt_exec_current()));
}
XR_RBC_CASE(UNWIND_END) {
    frame->unwind_open = false;
    xrt_unwind_end(xrt_exec_current());
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_RESTORE_CLEANUP) {
    xrt_native_task_restore_cleanup_mask(rbc_task_cancel_masked(module, stack));
    XR_RBC_NEXT();
}
/* Borrowed chain head for the prelude Context constructor, which retains it. */
XR_RBC_CASE(CONTEXT_CAPTURE) {
    XR_RBC_REG(XR_RBC_A()) = xrt_sched_context_capture(stack->scheduler);
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_IS_MAIN) {
    XR_RBC_REG(XR_RBC_A()) = xrt_native_task_is_main();
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_CANCEL) {
    rbc_check_task(xrt_sched_cancel(stack->scheduler,xr_rbc_task(XR_RBC_REG(XR_RBC_A())),XR_RBC_SOURCE()),
        XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_RELEASE) {
    if (!XR_RBC_REG(XR_RBC_A()) && stack->group && stack->group->checked && stack->group->depth == stack->depth &&
        pc >= 2 && xr_rbc_word_op(code[pc - 2]) == XR_RBC_SCOPE_MEMBER && xrt_native_scope_body_failed(stack->group->handle))
        XR_RBC_NEXT();
    XrtTaskHandle task = xr_rbc_task(XR_RBC_REG(XR_RBC_A()));
    if (!rbc_take_frame_task(stack, XR_RBC_A(), task)) return XR_RBC_INVALID;
    XR_RBC_REG(XR_RBC_A()) = 0;
    rbc_check_task(xrt_sched_release(stack->scheduler, task), XR_RBC_SOURCE());
    if (!stack->scheduler->disposing) xrt_sched_drain_releases(stack->scheduler);
    XR_RBC_NEXT();
}
XR_RBC_CASE(TASK_UNWIND_RELEASE) {
    XrtTaskHandle task = xr_rbc_task(XR_RBC_REG(XR_RBC_A()));
    if (!rbc_take_frame_task(stack, XR_RBC_A(), task)) return XR_RBC_INVALID;
    XR_RBC_REG(XR_RBC_A()) = 0;
    rbc_check_task(xrt_sched_unwind_release(stack->scheduler, task), XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(CALL) {
    uint32_t target = instruction >> 16;
    const XrRbcFunction *callee = &module->functions[target];
    size_t base = frame->base + XR_RBC_A() + 1;
#ifdef XR_RBC_CTFE_METERED
    uint32_t source = XR_RBC_SOURCE();
    if (!rbc_ctfe_charge(run, source) || !rbc_ctfe_call_reserve(run, base, callee, source))
        return XR_RBC_INVALID;
    stack->frames[stack->depth - 1].pc = pc;
#else
    frame->pc = pc;
    if (callee->cleanup_only && callee->parameter_count == 2 && !callee->spill_parameter_count) {
        const XrRbcValueCode *cleanup = xr_rbc_module_value_code(module, target);
        bool references[2];
        uint32_t cleanup_source = rbc_pipe_cleanup_source(module, callee, cleanup, references);
        if (cleanup_source && !references[0] && !references[1]) {
            xrt_native_exec_pipe_cleanup_close(xr_rbc_signed(XR_RBC_REG(XR_RBC_A() + 1)),
                    xr_rbc_signed(XR_RBC_REG(XR_RBC_A() + 2)), cleanup_source);
            XR_RBC_SLOT(XR_RBC_A()) = (XrRbcRegister){0};
            XR_RBC_NEXT();
        }
    }
    // Admission places the complete argument window at the caller's top.
    // Its end already fits the allocated stack, so this base cannot overflow.
    XR_DCHECK(base <= stack->slot_capacity, "call base belongs to the allocated register stack");
    if ((callee->register_count > stack->slot_capacity - base ||
         stack->depth == stack->frame_capacity ||
         callee->cell_count > stack->cell_capacity - stack->cell_count ||
         callee->spill_count > stack->spill_capacity - stack->spill_count) &&
        !xr_rbc_call_reserve(module, stack, base, callee)) return XR_RBC_OUT_OF_MEMORY;
#endif
    // Reserve may move every stack array. Rebind both cached pointers before
    // touching the new frame or its arguments, including on partial growth.
    frame = &stack->frames[stack->depth++];
    *frame = (XrRbcFrame){.function=target, .base=base, .destination=XR_RBC_A(),
        .cell_base=stack->cell_count, .spill_base=stack->spill_count};
    xr_rbc_cells_begin(stack,frame->cell_base,callee->cell_count);
    registers = stack->slots + base;
#ifdef XR_RBC_CTFE_METERED
    rbc_ctfe_clear(registers, callee);
#else
    xr_rbc_entry_clear(registers, &entries[target]);
#endif
    // Outgoing spill arguments sit at the callee's spill base. Move them past
    // its reference prefix before that prefix is cleared.
    if (callee->spill_parameter_count)
        memmove(stack->spills + stack->spill_count + callee->reference_spill_count,
            stack->spills + stack->spill_count, callee->spill_parameter_count * sizeof(*stack->spills));
    if (callee->reference_spill_count)
        memset(stack->spills + stack->spill_count, 0, callee->reference_spill_count * sizeof(*stack->spills));
    stack->cell_count += callee->cell_count;
    stack->spill_count += callee->spill_count;
    function = callee;
    code = function->code;
    constants = function->constants;
    pc = 0;
    XR_RBC_NEXT();
}
XR_RBC_CASE(CALLN) {
    uint32_t target = instruction >> 16;
    XrRbcNativeKind kind = module->natives[target];
    XrRbcNativeShape shape = xr_rbc_native_shape(kind);
    if (!shape.window_inputs) return XR_RBC_INVALID;
    uint64_t id = XR_RBC_REG(XR_RBC_A() + shape.window_inputs);
    if (id > UINT32_MAX || id > xrt_locations_count(stack->call_locations))
        return XR_RBC_INVALID;
    switch (kind) {
    case XR_RBC_NATIVE_CLOCK_REALTIME:
    case XR_RBC_NATIVE_CLOCK_CPU:
    case XR_RBC_NATIVE_CLOCK_MONOTONIC:
    case XR_RBC_NATIVE_UTC_OFFSET_AT: {
        uint32_t site = (uint32_t)id;
        int64_t result = kind == XR_RBC_NATIVE_CLOCK_REALTIME ? xrt_clock_realtime_nanos(site) :
            kind == XR_RBC_NATIVE_CLOCK_CPU ? xrt_clock_process_cpu_nanos(site) :
            kind == XR_RBC_NATIVE_CLOCK_MONOTONIC ? xrt_clock_monotonic_nanos(site) :
            xrt_clock_utc_offset_at(xr_rbc_signed(XR_RBC_REG(XR_RBC_A() + 1)), site);
        if (XR_UNLIKELY(xrt_exec_current()->status != XRT_STATUS_OK)) return rbc_failure_pending;
        XR_RBC_REG(XR_RBC_A()) = (uint64_t)result;
        break;
    }
    case XR_RBC_NATIVE_SYS_THREAD_YIELD:
        xrt_sys_thread_yield((uint32_t)id); break;
    case XR_RBC_NATIVE_OS_CPU_COUNT:
        XR_RBC_REG(XR_RBC_A()) = (uint64_t)xrt_os_cpu_count((uint32_t)id); break;
    case XR_RBC_NATIVE_OS_GETPID:
        XR_RBC_REG(XR_RBC_A()) = (uint64_t)xrt_os_getpid((uint32_t)id); break;
    case XR_RBC_NATIVE_OS_TOTAL_MEMORY:
    case XR_RBC_NATIVE_OS_FREE_MEMORY:
    case XR_RBC_NATIVE_OS_PPID:
    case XR_RBC_NATIVE_OS_UPTIME: {
        uint32_t site = (uint32_t)id;
        uint64_t result = kind == XR_RBC_NATIVE_OS_TOTAL_MEMORY ? (uint64_t)xrt_os_total_memory(site) :
            kind == XR_RBC_NATIVE_OS_FREE_MEMORY ? (uint64_t)xrt_os_free_memory(site) :
            kind == XR_RBC_NATIVE_OS_PPID ? (uint64_t)xrt_os_ppid(site) : xr_rbc_float_bits(xrt_os_uptime(site));
        if (XR_UNLIKELY(xrt_exec_current()->status != XRT_STATUS_OK)) return rbc_failure_pending;
        XR_RBC_REG(XR_RBC_A()) = result;
        break;
    }
    case XR_RBC_NATIVE_RUNTIME_LIVE_HANDLES:
        XR_RBC_REG(XR_RBC_A()) = (uint64_t)xrt_runtime_live_handles((uint32_t)id); break;
    case XR_RBC_NATIVE_RUNTIME_LIVE_BYTES:
    case XR_RBC_NATIVE_RUNTIME_LIVE_OBJECTS: {
        int64_t count = kind == XR_RBC_NATIVE_RUNTIME_LIVE_BYTES ?
            xrt_runtime_live_bytes((uint32_t)id) : xrt_runtime_live_objects((uint32_t)id);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        XR_RBC_REG(XR_RBC_A()) = (uint64_t)count;
        break;
    }
    case XR_RBC_NATIVE_RUNTIME_SHARED_BYTES:
        XR_RBC_REG(XR_RBC_A()) = (uint64_t)xrt_runtime_shared_bytes((uint32_t)id); break;
#define XR_MATH_RBC_INVOKE_1(name, base) \
    xrt_f64_##name(xr_rbc_float(XR_RBC_REG((base) + 1)), (uint32_t)id)
#define XR_MATH_RBC_INVOKE_2(name, base) \
    xrt_f64_##name(xr_rbc_float(XR_RBC_REG((base) + 1)), xr_rbc_float(XR_RBC_REG((base) + 2)), (uint32_t)id)
#define XR_MATH_RBC_INVOKE(tag, name, arity) \
    case XR_RBC_NATIVE_MATH_##tag: { \
        uint32_t base = XR_RBC_A(); \
        XR_RBC_REG(base) = xr_rbc_float_bits(XR_MATH_RBC_INVOKE_##arity(name, base)); \
        break; \
    }
    XR_MATH_HOST_OPERATIONS(XR_MATH_RBC_INVOKE)
#undef XR_MATH_RBC_INVOKE
#undef XR_MATH_RBC_INVOKE_2
#undef XR_MATH_RBC_INVOKE_1
    case XR_RBC_NATIVE_MATH_RANDOM:
        XR_RBC_REG(XR_RBC_A()) = xr_rbc_float_bits(xrt_math_random((uint32_t)id));
        break;
    case XR_RBC_NATIVE_MATH_RANDOM_INT: {
        uint32_t base = XR_RBC_A();
        int64_t minimum = xr_rbc_signed(XR_RBC_REG(base + 1));
        int64_t maximum = xr_rbc_signed(XR_RBC_REG(base + 2));
        XR_RBC_REG(base) = (uint64_t)xrt_math_random_int(minimum, maximum, (uint32_t)id);
        break;
    }
#if defined(XR_RBC_LINKED_MATH_LERP)
    case XR_RBC_NATIVE_MATH_LERP: {
        uint32_t base = XR_RBC_A();
        double a = xr_rbc_float(XR_RBC_REG(base + 1));
        double b = xr_rbc_float(XR_RBC_REG(base + 2));
        double t = xr_rbc_float(XR_RBC_REG(base + 3));
        XR_RBC_REG(base) = xr_rbc_float_bits(xray_stdlib_math_lerp(a, b, t));
        break;
    }
#endif
    default: return XR_RBC_INVALID;
    }
    XR_RBC_NEXT();
}
XR_RBC_CASE(PACKAGE_CALL_I64) {
    const XrRbcPackageI64Entry *binding = xr_rbc_package_i64_binding(xr_rbc_module_code_owner(module), instruction >> 16);
    if (XR_UNLIKELY(!binding || (binding->main_only && !xrt_native_task_is_main()) ||
        (binding->pinned_only && !xrt_native_task_is_main() && !xrt_native_task_is_pinned()))) return XR_RBC_INVALID;
    uint32_t slot = XR_RBC_A();
    int64_t input = xr_rbc_signed(XR_RBC_REG(slot));
    XR_RBC_REG(slot) = (uint64_t)(binding->blocks ?
        xrt_package_call_blocking_i64(binding->bridge, input, XR_RBC_SOURCE()) :
        xrt_package_call_i64(binding->bridge, input, XR_RBC_SOURCE()));
    XR_RBC_NEXT();
}
XR_RBC_CASE(PRINT) {
    rbc_print_registers(function, registers, instruction >> 16, XR_RBC_SOURCE());
    XR_RBC_NEXT();
}
XR_RBC_CASE(RET)
XR_RBC_CASE(RET0) {
    XrRbcRegister value = {0};
    if (op == XR_RBC_RET) {
        value = XR_RBC_SLOT(XR_RBC_A());
        if (rbc_direct_managed_kind(function->result_kind)) XR_RBC_SLOT(XR_RBC_A()) = (XrRbcRegister){0};
    }
    uint32_t destination = frame->destination;
    stack->cell_count = frame->cell_base;
    stack->spill_count = frame->spill_base;
    rbc_drop_frame_tasks_after(stack, stack->depth - 1);
    if (!--stack->depth) {
        *result = value;
        return XR_RBC_OK;
    }
    --frame;
    registers = stack->slots + frame->base;
    XR_RBC_SLOT(destination) = value;
    function = &module->functions[frame->function];
    code = function->code;
    constants = function->constants;
    pc = frame->pc;
    XR_RBC_NEXT();
}
#if defined(__clang__) || defined(__GNUC__)
XR_RBC_CASE(VALUE_ACCESS) {
    XR_RBC_VALUE_EXECUTE();
    XR_RBC_NEXT();
}
XR_RBC_CASE(STRING_LITERAL_BORROW) {
    if (XR_LIKELY(xr_rbc_literal_borrow_inline(stack, instruction >> 16))) XR_RBC_NEXT();
    XrRbcStatus status = xr_rbc_string_literal_borrow_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(STRING_LITERAL_MAP_READ) {
    uint32_t read = code[pc++];
    if (xr_rbc_word_op(read) == XR_RBC_OWNER_MAP_INDEX && XR_LIKELY(xr_rbc_map_index_inline(stack, read >> 16, registers)))
        XR_RBC_NEXT();
    XrRbcStatus status = xr_rbc_map_read_step(module, stack, read >> 16, pc, instruction >> 16);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(MAP_EDIT) {
    XrRbcStatus status = xr_rbc_map_edit_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(MAP_READ) {
    XrRbcStatus status = xr_rbc_map_read_step(module, stack, instruction >> 16, pc, UINT32_MAX);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_DROP) {
    XrRbcStatus status = xr_rbc_owner_drop_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_COPY) {
    XrRbcStatus status = xr_rbc_owner_copy_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_EDGE) {
    XrRbcStatus status = xr_rbc_owner_edge_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(VALUE_BYTE_EDGE) {
    XrRbcStatus status = xr_rbc_byte_edge_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(VALUE_BYTE_COPY) {
    XrRbcStatus status = xr_rbc_byte_copy_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(VALUE_BYTE_DROP) {
    XrRbcStatus status = xr_rbc_byte_drop_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_ARRAY_GET) {
    XrRbcStatus status = xr_rbc_array_get_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_MAP_INDEX) {
    if (XR_LIKELY(xr_rbc_map_index_inline(stack, instruction >> 16, registers))) XR_RBC_NEXT();
    XrRbcStatus status = xr_rbc_map_index_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_ARRAY_HOLD) {
    if (XR_LIKELY(xr_rbc_array_view_inline(stack, instruction >> 16, registers, true))) XR_RBC_NEXT();
    XrRbcStatus status = xr_rbc_array_view_step(module, stack, instruction >> 16, pc, true);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_ARRAY_UNHOLD) {
    if (XR_LIKELY(xr_rbc_array_view_inline(stack, instruction >> 16, registers, false))) XR_RBC_NEXT();
    XrRbcStatus status = xr_rbc_array_view_step(module, stack, instruction >> 16, pc, false);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_ADOPT) {
    XrRbcStatus status = xr_rbc_owner_adopt_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_STRING_APPEND) {
    XrRbcStatus status = xr_rbc_string_append_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_ARRAY_LEN) {
    XrRbcStatus status = xr_rbc_array_len_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_CELL_READ) {
    XrRbcStatus status = xr_rbc_binding_copy_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_STRING_EQUAL) {
    XrRbcStatus status = xr_rbc_string_equal_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_STRING_LENGTH) {
    XrRbcStatus status = xr_rbc_string_length_step(module, stack, instruction >> 16, pc);
    if (status != XR_RBC_OK) return status;
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_BINDING_MOVE) {
    XR_RBC_FRAME_STEP(xr_rbc_binding_move_step);
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_CALL) {
    XR_RBC_FRAME_STEP(xr_rbc_owner_call_step);
    XR_RBC_NEXT();
}
XR_RBC_CASE(OWNER_RETURN) {
    XR_RBC_FRAME_STEP(xr_rbc_owner_return_step);
    XR_RBC_NEXT();
}
#endif
#if !defined(__clang__) && !defined(__GNUC__)
default:
    if (op == XR_RBC_VALUE_ACCESS) {
        XR_RBC_VALUE_EXECUTE();
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_STRING_LITERAL_BORROW) {
        XrRbcStatus status = xr_rbc_string_literal_borrow_step(module, stack, instruction >> 16, pc);
        if (status != XR_RBC_OK) return status;
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_MAP_EDIT) {
        XrRbcStatus status = xr_rbc_map_edit_step(module, stack, instruction >> 16, pc);
        if (status != XR_RBC_OK) return status;
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_OWNER_DROP || op == XR_RBC_OWNER_COPY || op == XR_RBC_OWNER_EDGE) {
        uint32_t index = instruction >> 16;
        XrRbcStatus status = op == XR_RBC_OWNER_DROP ? xr_rbc_owner_drop_step(module, stack, index, pc) :
            op == XR_RBC_OWNER_COPY ? xr_rbc_owner_copy_step(module, stack, index, pc) :
            xr_rbc_owner_edge_step(module, stack, index, pc);
        if (status != XR_RBC_OK) return status;
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_VALUE_BYTE_EDGE || op == XR_RBC_VALUE_BYTE_COPY || op == XR_RBC_VALUE_BYTE_DROP) {
        uint32_t index = instruction >> 16;
        XrRbcStatus status = op == XR_RBC_VALUE_BYTE_EDGE ? xr_rbc_byte_edge_step(module, stack, index, pc) :
            op == XR_RBC_VALUE_BYTE_COPY ? xr_rbc_byte_copy_step(module, stack, index, pc) :
            xr_rbc_byte_drop_step(module, stack, index, pc);
        if (status != XR_RBC_OK) return status;
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_OWNER_ARRAY_GET || op == XR_RBC_OWNER_ARRAY_LEN || op == XR_RBC_OWNER_CELL_READ ||
        op == XR_RBC_OWNER_MAP_INDEX || op == XR_RBC_OWNER_ARRAY_HOLD || op == XR_RBC_OWNER_ARRAY_UNHOLD ||
        op == XR_RBC_OWNER_ADOPT || op == XR_RBC_OWNER_STRING_APPEND) {
        uint32_t index = instruction >> 16;
        XrRbcStatus status = op == XR_RBC_OWNER_ARRAY_GET ? xr_rbc_array_get_step(module, stack, index, pc) :
            op == XR_RBC_OWNER_MAP_INDEX ? xr_rbc_map_index_step(module, stack, index, pc) :
            op == XR_RBC_OWNER_ARRAY_HOLD ? xr_rbc_array_view_step(module, stack, index, pc, true) :
            op == XR_RBC_OWNER_ARRAY_UNHOLD ? xr_rbc_array_view_step(module, stack, index, pc, false) :
            op == XR_RBC_OWNER_ADOPT ? xr_rbc_owner_adopt_step(module, stack, index, pc) :
            op == XR_RBC_OWNER_STRING_APPEND ? xr_rbc_string_append_step(module, stack, index, pc) :
            op == XR_RBC_OWNER_ARRAY_LEN ? xr_rbc_array_len_step(module, stack, index, pc) :
            xr_rbc_binding_copy_step(module, stack, index, pc);
        if (status != XR_RBC_OK) return status;
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_OWNER_STRING_EQUAL || op == XR_RBC_OWNER_STRING_LENGTH) {
        uint32_t index = instruction >> 16;
        XrRbcStatus status = op == XR_RBC_OWNER_STRING_EQUAL ? xr_rbc_string_equal_step(module, stack, index, pc) :
            xr_rbc_string_length_step(module, stack, index, pc);
        if (status != XR_RBC_OK) return status;
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_OWNER_BINDING_MOVE) {
        XR_RBC_FRAME_STEP(xr_rbc_binding_move_step);
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_OWNER_CALL) {
        XR_RBC_FRAME_STEP(xr_rbc_owner_call_step);
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_OWNER_RETURN) {
        XR_RBC_FRAME_STEP(xr_rbc_owner_return_step);
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_MAP_READ || op == XR_RBC_STRING_LITERAL_MAP_READ) {
        uint32_t literal = UINT32_MAX;
        if (op == XR_RBC_STRING_LITERAL_MAP_READ) {
            literal = instruction >> 16;
            instruction = code[pc++];
        }
        XrRbcStatus status = xr_rbc_map_read_step(module, stack, instruction >> 16, pc, literal);
        if (status != XR_RBC_OK) return status;
        XR_RBC_NEXT();
    }
    if (op == XR_RBC_AGGREGATE_ACCESS) {
        XR_RBC_AGGREGATE_EXECUTE();
        XR_RBC_NEXT();
    }
    if (op >= XR_RBC_MODULE_BEGIN && op <= XR_RBC_STATE_WRITE) {
        XrRbcStatus status;
        if (op >= XR_RBC_STATE_REFERENCE) {
            size_t next_pc = pc;
            status = xr_rbc_state_access(function, registers, stack->module_accesses,
                instruction, XR_RBC_SOURCE(), &next_pc);
            pc = next_pc;
        } else {
            status = xr_rbc_state_step(function, registers, stack->module_accesses,
                instruction, XR_RBC_SOURCE());
        }
        if (status != XR_RBC_OK) return status;
        XR_RBC_NEXT();
    }
}
return XR_RBC_INVALID;
#endif

#undef XR_RBC_A
#undef XR_RBC_B
#undef XR_RBC_C
#undef XR_RBC_FETCH
#undef XR_RBC_REG
#undef XR_RBC_SLOT
#undef XR_RBC_STRING
#undef XR_RBC_SOURCE
#undef XR_RBC_BINARY
#undef XR_RBC_VALUE_EXECUTE
#undef XR_RBC_FRAME_STEP
#undef XR_RBC_FRAME_RELOAD
#undef XR_RBC_AGGREGATE_EXECUTE
#undef XR_RBC_CASE
#undef XR_RBC_NEXT
#undef XR_RBC_COPY_MARK
#undef XR_RBC_ARITHMETIC_FAULT
#undef XR_RBC_BACKEDGE_CHARGE
#undef XR_RBC_TAKE_JUMP
#undef XR_RBC_BRANCH
#undef XR_RBC_IMMEDIATE_RHS
#undef XR_RBC_FLOAT_COMPARE_TAIL
