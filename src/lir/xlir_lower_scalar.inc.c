/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_scalar.inc.c - Scalar operations and value emission
 *
 * KEY CONCEPT:
 *   Use the operand representation to choose the operation and result type.
 */
static XrLirPredicate lower_predicate(const XrXirInstruction *op) {
    switch (op->op) {
        case XR_XIR_EQ_INT:
        case XR_XIR_EQ_FLOAT:
            return XR_LIR_EQ;
        case XR_XIR_EQUAL:
            return op->immediate ? XR_LIR_NE : XR_LIR_EQ;
        case XR_XIR_NE_INT:
        case XR_XIR_NE_FLOAT:
            return XR_LIR_NE;
        case XR_XIR_LT_INT:
        case XR_XIR_LT_FLOAT:
            return XR_LIR_LT;
        case XR_XIR_LE_INT:
        case XR_XIR_LE_FLOAT:
            return XR_LIR_LE;
        case XR_XIR_GT_INT:
        case XR_XIR_GT_FLOAT:
            return XR_LIR_GT;
        case XR_XIR_GE_INT:
        case XR_XIR_GE_FLOAT:
            return XR_LIR_GE;
        case XR_XIR_LT_STRING:
            return XR_LIR_LT;
        case XR_XIR_LE_STRING:
            return XR_LIR_LE;
        case XR_XIR_GT_STRING:
            return XR_LIR_GT;
        case XR_XIR_GE_STRING:
            return XR_LIR_GE;
        default:
            return XR_LIR_PREDICATE_NONE;
    }
}
static XrLirOp lower_comparison_operation(XrXirType operand) {
    if (operand == XR_XIR_F32 || operand == XR_XIR_F64) return XR_LIR_FCMP;
    if (operand == XR_XIR_STRING) return XR_LIR_STRING_EQUAL;
    return XR_LIR_ICMP;
}
static XrLirRuneProperty lower_rune_property(XrXirOp op) {
    return op == XR_XIR_RUNE_IS_LETTER ? XR_LIR_RUNE_LETTER : op == XR_XIR_RUNE_IS_NUMBER ? XR_LIR_RUNE_NUMBER :
        op == XR_XIR_RUNE_IS_ALPHANUMERIC ? XR_LIR_RUNE_ALPHANUMERIC : XR_LIR_RUNE_WHITESPACE;
}
static XrLirOp lower_operation(const LowerFunction *f, const XrXirInstruction *op) {
    switch (op->op) {
        case XR_XIR_CONST_BOOL:
        case XR_XIR_CONST_INT:
        case XR_XIR_CONST_FLOAT:
        case XR_XIR_CONST_RUNE:
            return XR_LIR_CONST;
        case XR_XIR_INTEGER_TO_RUNE:
            return XR_LIR_RUNE_FROM_I64;
        case XR_XIR_RUNE_IS_LETTER:
        case XR_XIR_RUNE_IS_NUMBER:
        case XR_XIR_RUNE_IS_ALPHANUMERIC:
        case XR_XIR_RUNE_IS_WHITESPACE:
            return XR_LIR_RUNE_IS;
        case XR_XIR_RUNE_TO_INTEGER:
            return XR_LIR_RUNE_ORDINAL;
        case XR_XIR_ADD_INT:
            return XR_LIR_ADD;
        case XR_XIR_SUB_INT:
            return XR_LIR_SUB;
        case XR_XIR_MUL_INT:
            return XR_LIR_MUL;
        case XR_XIR_DIV_INT:
            return XR_LIR_DIV;
        case XR_XIR_REM_INT:
            return XR_LIR_REM;
        case XR_XIR_AND_INT:
            return XR_LIR_BIT_AND;
        case XR_XIR_OR_INT:
            return XR_LIR_BIT_OR;
        case XR_XIR_XOR_INT:
            return XR_LIR_BIT_XOR;
        case XR_XIR_SHL_INT:
            return XR_LIR_SHL;
        case XR_XIR_SHR_INT:
            return XR_LIR_SHR;
        case XR_XIR_ADD_FLOAT:
            return XR_LIR_FADD;
        case XR_XIR_SUB_FLOAT:
            return XR_LIR_FSUB;
        case XR_XIR_MUL_FLOAT:
            return XR_LIR_FMUL;
        case XR_XIR_DIV_FLOAT:
            return XR_LIR_FDIV;
        case XR_XIR_NEG_FLOAT:
            return XR_LIR_FNEG;
        case XR_XIR_CONVERT_NUMBER: {
            XrLirType from = lower_type(f->owner, xr_xir_operand_type(f->source, op->args[0]));
            XrLirType to = lower_type(f->owner, op->type);
            if (from >= XR_LIR_I8 && from <= XR_LIR_U64 && to >= XR_LIR_I8 && to <= XR_LIR_U64)
                return XR_LIR_INTCAST;
            if ((from == XR_LIR_F32 || from == XR_LIR_F64) && to >= XR_LIR_I8 && to <= XR_LIR_U64)
                return XR_LIR_FTOI;
            if (from >= XR_LIR_I8 && from <= XR_LIR_U64 && (to == XR_LIR_F32 || to == XR_LIR_F64))
                return XR_LIR_ITOF;
            return XR_LIR_FCAST;
        }
        default:
            if (op->op == XR_XIR_EQUAL &&
                xr_xir_type_is_array(f->owner->source->types, xr_xir_operand_type(f->source, op->args[0])))
                return XR_LIR_ARRAY_EQUAL;
            if (lower_predicate(op))
                return lower_comparison_operation(xr_xir_operand_type(f->source, op->args[0]));
            return XR_LIR_OP_INVALID;
    }
}
#include "xlir_lower_temporaries.inc.c"

static bool lower_value(LowerFunction *f, uint32_t id, XrLirValue *out) {
    id = xr_xir_borrowed_binding(f->source, id);
    if (lower_literal(f, id)) return lower_literal_value(f, f->blocks[f->owner->block], id, out);
    if (id >= f->value_count || !f->values[id].id) {
        lower_error(f->owner, XR_LIR_VERIFY_ERROR,
                    "Checked value is unavailable during SSA construction");
        return false;
    }
    *out = f->values[id];
    const XrLirValueData *value = &f->owner->module->functions[f->function.id - 1].values[out->id - 1];
    if (lower_managed_type(f->owner, value->type) && value->block &&
        value->block != f->blocks[f->owner->block].id && !lower_unowned_value(f, *out)) {
        uint32_t cell = f->array_values ? f->array_values[id] : UINT32_MAX;
        if (cell == UINT32_MAX || !f->current[cell].id)
            return lower_unsupported(f->owner, value->type == XR_LIR_STRING ?
                "String alias across blocks without owned parameters" :
                "managed alias across blocks without owned parameters");
        *out = f->current[cell];
    }
    XR_DCHECK(out->module == f->owner->module && out->function == f->function.id,
              "SSA values remain in their defining output function");
    return true;
}
#include "xlir_lower_fixed.inc.c"

static bool lower_nullable_instruction(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    XrLirValue *result = &f->values[f->source->parameter_count + i];
    XrLirValue input = {0};
    XrLirOp code = op->op == XR_XIR_NULLABLE_NONE ? XR_LIR_NULLABLE_NONE :
        op->op == XR_XIR_NULLABLE_SOME ? XR_LIR_NULLABLE_SOME :
        op->op == XR_XIR_NULLABLE_IS_SOME ? XR_LIR_NULLABLE_IS_SOME : XR_LIR_NULLABLE_UNWRAP;
    bool operand = op->op != XR_XIR_NULLABLE_NONE && !(op->op == XR_XIR_NULLABLE_SOME &&
        xr_xir_nullable_element(c->source->types, op->type) == XR_XIR_UNIT);
    if (operand && !lower_value(f, op->args[0], &input)) return false;
    const bool lent = lower_lends_nullable(c, f->source, op) && lower_unowned_function(f, input);
    XR_DCHECK(!xr_xir_op_same_function(c->source->types, op) || lent == lower_borrowed_callable(f, f->source->parameter_count + i),
        "every block agrees on whether a nullable function has an owner");
    XrLirInstruction instruction = {.op=code, .type=lower_type(c, op->type), .bits=lent ? XR_LIR_NULLABLE_LENT : 0,
        .operands=operand ? &input : NULL, .operand_count=operand, .source=lower_source(c)};
    bool good = lower_build(c, instruction.type == XR_LIR_UNIT ?
        xr_lir_emit_effect(c->module, f->blocks[b], &instruction) :
        xr_lir_emit_value(c->module, f->blocks[b], &instruction, result));
    if (!good || op->op != XR_XIR_NULLABLE_IS_SOME || !op->immediate) return good;
    XrLirValue args[2] = {*result, {0}};
    XrLirInstruction zero = {.op=XR_LIR_CONST, .type=XR_LIR_I1};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &zero, &args[1]))) return false;
    XrLirInstruction invert = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_EQ,
        .operands=args, .operand_count=2, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &invert, result));
}

static bool lower_widen_integer(LowerFunction *f, uint32_t block, XrLirValue *value) {
    Lower *c = f->owner;
    XrLirValue input = *value;
    XrLirInstruction cast = {.op=XR_LIR_INTCAST, .type=XR_LIR_I64,
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &cast, value));
}
static bool lower_overflow_check(LowerFunction *f, uint32_t block, const XrXirInstruction *op,
    const XrLirValue operands[2]) {
    Lower *c = f->owner;
    const XrOverflowChecks checks = c->request->overflow_checks;
    if (checks == XR_OVERFLOW_CHECKS_OFF || !xr_xir_op_can_overflow(op->op)) return true;
    const int64_t code = xr_xir_overflow_code(op, xr_xir_operand_type(f->source, op->args[0]),
        xr_xir_operand_type(f->source, op->args[op->op == XR_XIR_CONVERT_NUMBER ? 0 : 1]),
        checks == XR_OVERFLOW_CHECKS_PANIC);
    if (code < 0) return true;
    XrLirInstruction constant = {.op=XR_LIR_CONST, .type=XR_LIR_I64, .bits=(uint64_t)code, .source=lower_source(c)};
    XrLirValue arguments[3] = {{0}, operands[0], op->op == XR_XIR_CONVERT_NUMBER ? operands[0] : operands[1]};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &constant, &arguments[0]))) return false;
    for (uint32_t a = 0; a < 2; ++a)
        if (xr_xir_operand_type(f->source, op->args[op->op == XR_XIR_CONVERT_NUMBER ? 0 : a]) != XR_XIR_I64 &&
            !lower_widen_integer(f, block, &arguments[a + 1])) return false;
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_UNIT, .callee=c->overflow_check,
        .operands=arguments, .operand_count=3, .source=lower_source_at(c, true)};
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &call));
}
static bool lower_display(LowerFunction *f, uint32_t block, XrLirValue argument, XrLirValue *output) {
    Lower *c = f->owner;
    uint32_t intrinsic = 0;
    if (!lower_build(c, xr_lir_display_operation(c->module, &intrinsic))) return false;
    XrLirInstruction call = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_STRING,
        .intrinsic=intrinsic, .operands=&argument, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call, output));
}
/* Decimal numbers have dedicated formatters. Other admitted values use
 * the ordinary display operation selected during admission. */
static bool lower_formatted_value(LowerFunction *f, uint32_t block, XrLirValue input, XrLirValue *output) {
    const XrLirType type = lower_value_type(f, input);
    if (type != XR_LIR_I64 && type != XR_LIR_F64) return lower_display(f, block, input, output);
    Lower *c = f->owner;
    XrLirInstruction format = {.op=type == XR_LIR_I64 ? XR_LIR_STRING_I64 : XR_LIR_STRING_F64,
        .type=XR_LIR_STRING, .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &format, output));
}
static bool lower_enum_tag(LowerFunction *f, uint32_t block, XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    XrLirInstruction tag = {.op=XR_LIR_SUM_TAG, .type=XR_LIR_I64,
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &tag, output));
}

static bool lower_enum_equality_type(const Lower *c, XrXirType type) {
    const XrXirTypes *types = c->source->types;
    if (!xr_xir_type_is_enum(types, type)) return false;
    XrXirTypeDescription description = {0};
    return xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),
        types, type, &description) == XR_XIR_OK && !description.field_count;
}

static bool lower_payloadless_enum_equality(const LowerFunction *f, const XrXirInstruction *op) {
    XrXirType type = xr_xir_operand_type(f->source, op->args[0]);
    /* Different nominal enums can have the same physical sum shape. */
    return type == xr_xir_operand_type(f->source, op->args[1]) && lower_enum_equality_type(f->owner, type);
}

#include "xlir_lower_nullable_equality.inc.c"

static bool lower_data_union_test(LowerFunction *f, uint32_t block, XrXirType type, XrXirType member,
    XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    if (!lower_type(c, type)) return lower_unsupported(c, "data-union test has no physical carrier");
    XrLirSource source = lower_source(c);
    uint32_t variant = 0;
    if (!xr_xir_data_union_member_index(c->source->types, type, member, &variant))
        return lower_unsupported(c, "data-union test target is not a member");
    XrLirValue args[2] = {{0}};
    const XrLirInstruction ordinal = {.op=XR_LIR_CONST, .type=XR_LIR_I64, .bits=variant, .source=source};
    const XrLirInstruction test = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_EQ,
        .operands=args, .operand_count=2, .source=source};
    return lower_enum_tag(f, block, input, &args[0]) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &ordinal, &args[1])) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &test, output));
}

/* Read the member a proven `is T` selected. The union keeps the member in its
 * variant's single field: the field is borrowed for this block, and a managed
 * member takes its own owner because the Checked value can outlive the block
 * and the union. */
static bool lower_data_union_project(LowerFunction *f, uint32_t b, XrXirType union_type,
    XrXirType member_type, XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    XrLirType carrier = lower_type(c, union_type), member = lower_type(c, member_type);
    if (!carrier || !member) return lower_unsupported(c, "data-union read has no physical carrier");
    uint32_t variant = 0;
    const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
    const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
    if (!xr_xir_data_union_member_index(c->source->types, union_type, member_type, &variant) ||
        !xr_lir_sum_variants(c->module, carrier, &fields, &field_count, &variants, &variant_count) ||
        variant >= variant_count || variants[variant].field_count != 1)
        return lower_unsupported(c, "data-union read has no single-field member variant");
    uint32_t at = variants[variant].field_begin;
    if (at >= field_count || fields[at].type != member)
        return lower_unsupported(c, "data-union member differs from its physical carrier");
    XrLirInstruction get = {.op=XR_LIR_SUM_GET, .type=fields[at].type, .bits=at,
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    if (!lower_managed_type(c, fields[at].type))
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, output));
    XrLirValue borrowed = {0};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, &borrowed)) &&
        lower_managed_copy(f, b, borrowed, output);
}

static XrLirOp lower_atomic_op(XrXirOp op) {
    switch (op) {
    case XR_XIR_ATOMIC_NEW: return XR_LIR_ATOMIC_NEW;
    case XR_XIR_ATOMIC_LOAD: case XR_XIR_ATOMIC_TO_STRING: return XR_LIR_ATOMIC_LOAD;
    case XR_XIR_ATOMIC_STORE: return XR_LIR_ATOMIC_STORE;
    case XR_XIR_ATOMIC_ADD: case XR_XIR_ATOMIC_FETCH_ADD:
    case XR_XIR_ATOMIC_SUB: case XR_XIR_ATOMIC_FETCH_SUB: return XR_LIR_ATOMIC_FETCH_ADD;
    case XR_XIR_ATOMIC_SWAP: return XR_LIR_ATOMIC_SWAP;
    case XR_XIR_ATOMIC_TOGGLE: return XR_LIR_ATOMIC_TOGGLE;
    case XR_XIR_ATOMIC_COMPARE_EXCHANGE: return XR_LIR_ATOMIC_COMPARE_EXCHANGE;
    default: return XR_LIR_OP_INVALID;
    }
}

static bool lower_atomic(LowerFunction *f, uint32_t block, uint32_t instruction,
    const XrXirInstruction *op, XrLirOp physical) {
    Lower *c = f->owner;
    bool create = physical == XR_LIR_ATOMIC_NEW;
    uint32_t count = create ? 1 : xr_xir_atomic_required_operands(op->op);
    const uint32_t *operands = create ? op->args : f->source->operands + op->args[0];
    XrXirType atomic = create ? op->type : xr_xir_operand_type(f->source, operands[0]);
    if (!xr_lir_atomic_handle(lower_type(c, atomic))) return lower_unsupported(c, "atomic element type");
    if (!xr_atomic_i64_lock_free()) return lower_unsupported(c, "target has no lock-free i64 atomic");
    int order = create ? 0 : XR_ORDER_SEQ_CST;
    if (!create && op->args[1] > count) {
        uint32_t last = operands[count];
        if (xr_xir_atomic_known_ordering(f->source, c->source->types, xr_xir_operand_type(f->source, last), last, &order) != XR_XIR_OK ||
            order < 0) return lower_unsupported(c, "dynamic atomic memory order");
    }
    XrLirValue args[3];
    uint64_t bits = (uint32_t)order;
    for (uint32_t a = 0; a < count; ++a)
        if (!lower_value(f, operands[a], &args[a])) return false;
    if (op->op == XR_XIR_ATOMIC_SUB || op->op == XR_XIR_ATOMIC_FETCH_SUB) {
        const XrLirType number = lower_value_type(f, args[1]);
        const XrLirInstruction negate = {.op=number == XR_LIR_F64 ? XR_LIR_FNEG : XR_LIR_NEG, .type=number,
            .operands=&args[1], .operand_count=1, .source=lower_source(c)};
        XrLirValue negated = {0};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &negate, &negated))) return false;
        args[1] = negated;
    }
    XrLirInstruction call = {.op=physical, .type=lower_type(c,op->type), .operands=args,
        .operand_count=count, .bits=bits, .source=lower_source(c)};
    if (op->op == XR_XIR_ATOMIC_TO_STRING) {
        /* One SeqCst snapshot. Formatting never sees the shared cell. */
        XrLirValue snapshot = {0};
        call.type = xr_lir_atomic_payload(lower_type(c, atomic));
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call, &snapshot)) &&
            lower_formatted_value(f, block, snapshot, &f->values[f->source->parameter_count + instruction]);
    }
    if (call.type == XR_LIR_UNIT) return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &call));
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call,
        &f->values[f->source->parameter_count + instruction]));
}


/* SUM_NEW moves its owner operands. Each copy retains its own owner
 * before the sum can take it. Copies already made follow the next copy's
 * normal edge and retire with the other live owners if that copy fails. */
static bool lower_sum_operand(LowerFunction *f, uint32_t b, XrLirValue *arguments, uint32_t index) {
    XrLirValue *operand = &arguments[index];
    if (!lower_managed_type(f->owner, lower_value_type(f, *operand))) return true;
    XrLirValue copy = {0};
    if (!lower_managed_copy(f, b, *operand, &copy)) return false;
    *operand = copy;
    return lower_fail_runtime_forward(f, b, arguments, index + 1);
}

#include "xlir_lower_channel_message.inc.c"

static bool lower_emit_scalar(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    if (op->op == XR_XIR_TASK_YIELD) {
        XrLirInstruction yield = {.op=XR_LIR_SLEEP, .type=XR_LIR_UNIT, .bits=(uint64_t)op->immediate,
            .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &yield));
    }
    if (op->op == XR_XIR_CHANNEL_SELECT) return lower_channel_select(f, b, i);
    XrLirOp atomic = lower_atomic_op(op->op);
    if (atomic != XR_LIR_OP_INVALID) return lower_atomic(f, b, i, op, atomic);
    if (op->op == XR_XIR_CHANNEL_PRODUCE || op->op == XR_XIR_CHANNEL_MERGE) {
        bool produce = op->op == XR_XIR_CHANNEL_PRODUCE;
        uint32_t count = produce ? 2u : op->args[1];
        if (count > (produce ? 2u : XR_LIR_STREAM_SOURCES))
            return lower_unsupported(c, "merge of more than 64 receivers");
        const uint32_t *inputs = produce ? op->args : &f->source->operands[op->args[0]];
        XrLirValue *args = lower_alloc(c, count, sizeof(*args));
        if (!args) return false;
        bool good = true;
        for (uint32_t a = 0; good && a < count; ++a) good = lower_value(f, inputs[a], &args[a]);
        XrLirInstruction stream = {.op=produce ? XR_LIR_CHANNEL_PRODUCE : XR_LIR_CHANNEL_MERGE,
            .type=lower_type(c, op->type), .operands=args, .operand_count=count, .source=lower_source(c)};
        if (good && !xr_lir_channel_element(c->module, stream.type, false)) good = lower_unsupported(c, "stream element type");
        if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &stream,
            &f->values[f->source->parameter_count + i]));
        xr_free(args);
        return good;
    }
    XrLirOp channel = XR_LIR_OP_INVALID;
    switch (op->op) {
    case XR_XIR_CHANNEL_NEW: channel = XR_LIR_CHANNEL_NEW; break;
    case XR_XIR_CHANNEL_SEND: channel = XR_LIR_CHANNEL_SEND; break;
    case XR_XIR_CHANNEL_RECV: channel = XR_LIR_CHANNEL_RECV; break;
    case XR_XIR_CHANNEL_RECV_OR: channel = XR_LIR_CHANNEL_RECV_OR; break;
    case XR_XIR_CHANNEL_RECV_TIMEOUT: channel = XR_LIR_CHANNEL_RECV_TIMEOUT; break;
    case XR_XIR_CHANNEL_SEND_TIMEOUT: channel = XR_LIR_CHANNEL_SEND_TIMEOUT; break;
    case XR_XIR_CHANNEL_TRY_SEND: channel = XR_LIR_CHANNEL_TRY_SEND; break;
    case XR_XIR_CHANNEL_TRY_RECV: channel = XR_LIR_CHANNEL_TRY_RECV; break;
    case XR_XIR_CHANNEL_CAPACITY: channel = XR_LIR_CHANNEL_CAPACITY; break;
    case XR_XIR_CHANNEL_IS_CLOSED: channel = XR_LIR_CHANNEL_IS_CLOSED; break;
    case XR_XIR_CHANNEL_CLOSE: channel = XR_LIR_CHANNEL_CLOSE; break;
    default: break;
    }
    if (channel) {
        XrLirValue args[3];
        uint32_t count = 1;
        if (channel == XR_LIR_CHANNEL_SEND_TIMEOUT) count = 3;
        else if (channel == XR_LIR_CHANNEL_TRY_SEND || channel == XR_LIR_CHANNEL_SEND ||
            channel == XR_LIR_CHANNEL_RECV_OR || channel == XR_LIR_CHANNEL_RECV_TIMEOUT) count = 2;
        const uint32_t *inputs = count > 1 ? &f->source->operands[op->args[0]] : op->args;
        if (count > 1 && op->args[1] != count) return lower_unsupported(c, "non-i64 channel argument");
        for (uint32_t n = 0; n < count; ++n)
            if (!lower_value(f, inputs[n], &args[n])) return false;
        XrLirType endpoint = lower_type(c, xr_xir_operand_type(f->source, inputs[0]));
        if (channel != XR_LIR_CHANNEL_NEW && !xr_lir_channel_endpoint(c->module, endpoint))
            return lower_unsupported(c, "channel endpoint element type");
        const bool sends = xr_lir_channel_send(channel), defaults = channel == XR_LIR_CHANNEL_RECV_OR &&
            xr_lir_channel_owner_message(c->module, endpoint, false);
        const XrXirType end = xr_xir_operand_type(f->source, inputs[0]);
        const XrXirType boxed = channel == XR_LIR_CHANNEL_NEW ? XR_XIR_UNIT : lower_channel_boxed(c, end);
        /* The channel takes a reference over: the one that ends here, or one more. */
        if (sends && xr_lir_channel_owner_message(c->module, endpoint, true)) {
            const bool ends = lower_ends_here(f, b, i, inputs[1], args[1]);
            if (boxed != XR_XIR_UNIT ? !lower_task_wrap(c, f->blocks[b], lower_array_row(c, boxed), lower_source(c), ends, &args[1]) :
                !ends && !lower_managed_copy(f, b, args[1], &args[1])) return false;
        }
        bool dropped = false;
        if (sends && !lower_result_dropped(f, b, i, &dropped)) return false;
        XrLirInstruction call = {.op=channel, .type=dropped ? XR_LIR_UNIT : lower_type(c, op->type),
            .operands=args, .operand_count=count, .source=lower_source(c)};
        if (channel == XR_LIR_CHANNEL_CLOSE || dropped)
            return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &call));
        XrLirValue *result = &f->values[f->source->parameter_count + i];
        const bool moves = sends || defaults || channel == XR_LIR_CHANNEL_RECV || channel == XR_LIR_CHANNEL_RECV_TIMEOUT ||
            channel == XR_LIR_CHANNEL_TRY_RECV;
        if (moves && (boxed != XR_XIR_UNIT || defaults)) {
            if (defaults) {
                call.op = XR_LIR_CHANNEL_RECV;
                call.operand_count = 1;
            }
            return lower_channel_converted(f, b, &call, end, op->type, defaults ? &args[1] : NULL, result);
        }
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call, result));
    }
    if (op->op == XR_XIR_ASSERT_CONDITION) {
        XrLirValue arguments[2];
        if (!lower_value(f, op->args[0], &arguments[0]) || !lower_value(f, op->args[1], &arguments[1]))
            return false;
        XrLirInstruction assertion = {.op=XR_LIR_ASSERT_CONDITION, .type=XR_LIR_UNIT,
            .operands=arguments, .operand_count=2, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &assertion));
    }
    if (op->op == XR_XIR_COPY && lower_owned_cell(c, c->function, f->source->parameter_count + i))
        return lower_value(f, op->args[0], &f->values[f->source->parameter_count + i]);
    uint32_t result = f->source->parameter_count + i;
    if (op->op == XR_XIR_JSON_NULL || op->op == XR_XIR_JSON_VALUE_INJECT) {
        bool inject = op->op == XR_XIR_JSON_VALUE_INJECT;
        XrLirValue payload = {0};
        if (inject && !lower_value(f, op->args[0], &payload)) return false;
        XrXirJsonArm arm = inject ?
            xr_xir_json_inject_arm(c->source->types, xr_xir_operand_type(f->source, op->args[0])) : XR_XIR_JSON_NULL_ARM;
        if (inject && !lower_sum_operand(f, b, &payload, 0)) return false;
        XrLirInstruction construct = {.op = XR_LIR_SUM_NEW, .type = c->json_scalar, .bits = arm,
            .operands = inject ? &payload : NULL, .operand_count = inject, .source = lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &construct, &f->values[result]));
    }
    if (op->op == XR_XIR_ENUM_NEW) {
        XrXirType enum_type = op->type;
        if (!lower_receive_type(c, enum_type)) return false;
        XrLirType sum = lower_type(c, enum_type);
        if (!sum) return lower_unsupported(c, "enum construction has no tagged-sum carrier");
        if (op->immediate < 0 || op->args[0] > f->source->operand_count ||
            op->args[1] > f->source->operand_count - op->args[0]) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid enum construction operands");
            return false;
        }
        uint32_t count = op->args[1];
        XrLirValue *arguments = count ? lower_alloc(c, count, sizeof(*arguments)) : NULL;
        if (count && !arguments) return false;
        bool good = true;
        for (uint32_t n = 0; n < count && good; ++n) {
            good = lower_value(f, f->source->operands[op->args[0] + n], &arguments[n]) &&
                lower_sum_operand(f, b, arguments, n);
            if (good && op->immediate == XR_XIR_TASK_RESULT_ERROR &&
                xr_lir_internal_task_result(c->module, sum) && lower_value_type(f, arguments[n]) != XR_LIR_ERASED_ERROR) {
                XrLirLiteral metadata = {0};
                XrLirValue member = arguments[n];
                if (!lower_build(c, xr_lir_error_literal(c->module, lower_value_type(f, member), &metadata))) {
                    good = false;
                    break;
                }
                XrLirInstruction pack = {.op=XR_LIR_ERROR_SNAPSHOT,.type=XR_LIR_ERASED_ERROR,
                    .bits=metadata.id,.operands=&member,.operand_count=1,.source=lower_source(c)};
                arguments[n] = (XrLirValue){0};
                good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &pack, &arguments[n]));
            }
        }
        XrLirInstruction construct = {.op=XR_LIR_SUM_NEW, .type=sum,
            .bits=(uint64_t)op->immediate, .operands=arguments, .operand_count=count,
            .source=lower_source(c)};
        if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &construct, &f->values[result]));
        xr_free(arguments);
        return good;
    }
    if (op->op == XR_XIR_ENUM_TAG) {
        XrXirType enum_type = xr_xir_operand_type(f->source, op->args[0]);
        if (!lower_receive_type(c, enum_type)) return false;
        XrLirType sum = lower_type(c, enum_type);
        XrLirValue input = {0};
        if (!sum || !lower_value(f, op->args[0], &input)) return lower_unsupported(c, "enum tag has no tagged-sum carrier");
        return lower_enum_tag(f, b, input, &f->values[result]);
    }
    if (op->op == XR_XIR_ENUM_GET && op->type == XR_XIR_ERROR) {
        /* The Error field holds the worker's business error erased; the read
         * rebuilds the exact error its Task type names. */
        XrXirType error = lower_task_result_error(c, f->source, op);
        XrLirType sum = lower_type(c, xr_xir_operand_type(f->source, op->args[0]));
        const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
        const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
        XrLirValue input = {0}, borrowed = {0}, erased = {0};
        if (!error || !sum || !xr_lir_sum_variants(c->module, sum, &fields, &field_count, &variants, &variant_count) ||
            variant_count <= XR_XIR_TASK_RESULT_ERROR || !variants[XR_XIR_TASK_RESULT_ERROR].field_count)
            return lower_unsupported(c, "TaskResult error read has no erased error field");
        uint64_t at = variants[XR_XIR_TASK_RESULT_ERROR].field_begin;
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirInstruction get = {.op=XR_LIR_SUM_GET, .type=fields[at].type, .bits=at,
            .operands=&input, .operand_count=1, .source=lower_source(c)};
        XrLirInstruction exact = {.op=XR_LIR_TASK_ERROR_EXACT, .type=lower_type(c, error),
            .operands=&erased, .operand_count=1, .source=lower_call_point(c)};
        if (!xr_lir_fieldless_error(c->module, exact.type, NULL)) {
            XrLirLiteral metadata = {0};
            if (!lower_build(c, xr_lir_error_literal(c->module, exact.type, &metadata))) return false;
            exact.bits = metadata.id;
        }
        /* Hold the erased snapshot until the result owns its payload. */
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, &borrowed)) &&
            lower_managed_copy(f, b, borrowed, &erased) &&
            lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &exact, &f->values[result]));
    }
    if (op->op == XR_XIR_ENUM_GET) {
        XrXirType enum_type = xr_xir_operand_type(f->source, op->args[0]);
        if (!lower_receive_type(c, enum_type)) return false;
        XrLirType sum = lower_type(c, enum_type);
        const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
        const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
        if (!sum || !xr_lir_sum_variants(c->module, sum, &fields, &field_count, &variants, &variant_count) ||
            op->immediate < 0 || (uint64_t)op->immediate >= variant_count)
            return lower_unsupported(c, "enum payload read has no tagged-sum variant");
        const XrLirSumVariant *variant = &variants[(uint32_t)op->immediate];
        XrXirTaskResultType observation = {0};
        if (!variant->field_count && op->type == XR_XIR_UNIT && !op->args[1] &&
            op->immediate == XR_XIR_TASK_RESULT_SUCCESS &&
            xr_xir_task_result_type_info(c->source->types, enum_type, &observation) &&
            observation.element == XR_XIR_UNIT)
            return true;
        if (op->args[1] >= variant->field_count)
            return lower_unsupported(c, "enum payload field is not in its variant");
        uint64_t at = (uint64_t)variant->field_begin + (uint64_t)op->args[1];
        XrLirValue input = {0};
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirType field = fields[at].type == XR_LIR_JSON_CONTAINER ? lower_type(c, op->type) : fields[at].type;
        XrLirInstruction get = {.op=XR_LIR_SUM_GET, .type=field, .bits=at,
            .operands=&input, .operand_count=1, .source=lower_source(c)};
        if (!lower_managed_type(c, field))
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, &f->values[result]));
        /* The read borrows the field for this block only. The Checked value it
         * defines can outlive the block or the sum, so it takes its own owner. */
        XrLirValue borrowed = {0};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, &borrowed)) &&
            lower_managed_copy(f, b, borrowed, &f->values[result]);
    }
    if (op->op == XR_XIR_DATA_UNION_INJECT) {
        XrXirType union_type = op->type;
        XrXirType actual = xr_xir_operand_type(f->source, op->args[0]);
        XrLirValue input = {0};
        if (!lower_receive_type(c, union_type)) return false;
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirType carrier = lower_type(c, union_type);
        if (!carrier) return lower_unsupported(c, "data-union injection has no physical carrier");
        uint32_t variant = 0;
        if (!xr_xir_data_union_member_index(c->source->types, union_type, actual, &variant))
            return lower_unsupported(c, "data-union injection lost its exact member");
        if (!lower_sum_operand(f, b, &input, 0)) return false;
        XrLirInstruction construct = {.op=XR_LIR_SUM_NEW, .type=carrier,
            .bits=(uint64_t)variant, .operands=&input, .operand_count=1, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &construct, &f->values[result]));
    }
    if (op->op == XR_XIR_DATA_UNION_IS) {
        XrXirType union_type = xr_xir_operand_type(f->source, op->args[0]);
        XrXirType target = (XrXirType)op->immediate;
        XrLirValue input = {0};
        return lower_receive_type(c, union_type) && lower_value(f, op->args[0], &input) &&
            lower_data_union_test(f, b, union_type, target, input, &f->values[result]);
    }
    if (op->op == XR_XIR_DATA_UNION_GET) {
        XrXirType union_type = xr_xir_operand_type(f->source, op->args[0]);
        XrLirValue input = {0};
        return lower_receive_type(c, union_type) && lower_receive_type(c, op->type) &&
            lower_value(f, op->args[0], &input) &&
            lower_data_union_project(f, b, union_type, op->type, input, &f->values[result]);
    }
    bool class_new = op->op == XR_XIR_CLASS_NEW;
    bool class_field = op->op == XR_XIR_CLASS_GET;
    bool aggregate_new = class_new || op->op == XR_XIR_STRUCT_NEW || op->op == XR_XIR_TUPLE_NEW;
    if (aggregate_new || class_field || op->op == XR_XIR_STRUCT_GET || op->op == XR_XIR_TUPLE_FIELD) {
        uint32_t count = aggregate_new ? op->args[1] : 1;
        if (aggregate_new && (op->args[0] > f->source->operand_count ||
            count > f->source->operand_count - op->args[0])) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked aggregate operand range");
            return false;
        }
        XrLirValue *arguments = count ? lower_alloc(c, count, sizeof(*arguments)) : NULL;
        if (count && !arguments) return false;
        bool good = true;
        for (uint32_t n = 0; n < count && good; ++n)
            good = lower_value(f, aggregate_new ? f->source->operands[op->args[0] + n] : op->args[0], &arguments[n]);
        XrLirInstruction value = {.op=class_new ? XR_LIR_CLASS_NEW : class_field ? XR_LIR_CLASS_FIELD :
            aggregate_new ? XR_LIR_RECORD_NEW : XR_LIR_RECORD_FIELD,
            .type=lower_type(c, op->type), .operands=arguments, .operand_count=count,
            .bits=aggregate_new ? 0 : (uint64_t)op->immediate, .source=lower_source(c)};
        if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &value, &f->values[result]));
        xr_free(arguments);
        return good;
    }
    if (op->op == XR_XIR_RANGE_CHECK || op->op == XR_XIR_INDEX_CHECK) {
        const bool range = op->op == XR_XIR_RANGE_CHECK;
        XrLirValue operands[3] = {{0}};
        for (uint32_t p = 0; p < (range ? 3u : 2u); ++p)
            if (!lower_value(f, range ? f->source->operands[op->args[0] + p] : op->args[p], &operands[p])) return false;
        XrLirInstruction check = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_UNIT,
            .operands=operands, .operand_count=range ? 3u : 2u, .source=lower_source(c)};
        return lower_build(c, xr_lir_range_operation(c->module,
                range ? XR_LIR_RANGE_OP_CHECK : XR_LIR_RANGE_OP_INDEX, &check.intrinsic)) &&
            lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &check));
    }
    if (op->op == XR_XIR_NULLABLE_NONE || op->op == XR_XIR_NULLABLE_SOME ||
        op->op == XR_XIR_NULLABLE_IS_SOME || op->op == XR_XIR_NULLABLE_UNWRAP)
        return lower_nullable_instruction(f, b, i);
    if (op->op == XR_XIR_STRING_RUNES) {
        XrLirValue text = {0};
        if (!lower_value(f, op->args[0], &text)) return false;
        const XrLirInstruction cursor = {.op=XR_LIR_STRING_RUNES,.type=lower_type(c, op->type),
            .operands=&text,.operand_count=1,.source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &cursor, &f->values[result]));
    }
    if (op->op == XR_XIR_FIXED_ARRAY_NEW || op->op == XR_XIR_FIXED_ARRAY_GET ||
        op->op == XR_XIR_FIXED_ARRAY_LEN || op->op == XR_XIR_FIXED_ARRAY_UPDATE)
        return lower_fixed_instruction(f, b, i);
    const bool adapts = lower_adapts_callable(c, f->source, op);
    const uint32_t named = adapts || op->op == XR_XIR_FUNCTION_REF ? lower_named_callable(f->source, op) : UINT32_MAX;
    if (adapts && named == UINT32_MAX) {
        XrLirValue input = {0};
        XrLirInstruction reference = {.op=XR_LIR_FUNCTION_REF, .type=lower_type(c, lower_made_callable(c, f->source, op)),
            .operands=&input, .operand_count=1, .source=lower_source(c),
            .bits=lower_heap_closure(c, c->function, i) ? XR_LIR_CLOSURE_OWNED : XR_LIR_CLOSURE_FRAME};
        return lower_value(f, op->args[0], &input) && lower_error_adapter(c, f->source, op, &reference.callee) &&
            lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &reference, &f->values[result]));
    }
    if (op->op == XR_XIR_FUNCTION_WEAKEN && !adapts) {
        XrLirValue input = {0};
        if (!lower_value(f, op->args[0], &input)) return false;
        if (lower_value_type(f, input) == lower_type(c, op->type)) {
            return lower_same_value(f, b, i, op->args[0], input, result) ||
                lower_managed_copy(f, b, input, &f->values[result]);
        }
        XrLirInstruction weaken = {.op=XR_LIR_FUNCTION_WEAKEN, .type=lower_type(c, op->type),
            .operands=&input, .operand_count=1, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &weaken, &f->values[result]));
    }
    if (op->op == XR_XIR_COPY && !adapts &&
        !lower_managed_type(f->owner, lower_type(c, op->type)))
        return lower_value(f, op->args[0], &f->values[result]);
    if (op->op == XR_XIR_COPY && !adapts && !lower_separates(c, op) && op->type == xr_xir_operand_type(f->source, op->args[0])) {
        XrLirValue owner = {0};
        if (!lower_value(f, op->args[0], &owner)) return false;
        if (lower_same_value(f, b, i, op->args[0], owner, result)) return true;
    }
    if (named != UINT32_MAX) {
        bool omitted = false;
        if (!lower_reference_omitted(c, f->source, &f->source->blocks[b], i, &f->reference_uses, &omitted)) return false;
        if (omitted) return true;
        const bool heap = lower_heap_closure(c, c->function, i);
        const uint32_t hidden = heap ? 0 : lower_hidden_state(c, named), own = op->op == XR_XIR_FUNCTION_REF ? op->args[1] : 0,
            first = lower_reference_keeps(c, c->function, i);
        if (own > UINT32_MAX - hidden - first) return lower_unsupported(c, "function capture count");
        uint32_t count = first + own + hidden;
        XrLirValue *captures = lower_alloc(c, count, sizeof(*captures));
        if (count && !captures) return false;
        bool good = !first || lower_keeper_new(f, b, named, &captures[0]);
        for (uint32_t p = 0; p < own && good; ++p)
            good = lower_value(f, f->source->operands[op->args[0] + p], &captures[first + p]);
        if (hidden) captures[own] = f->state;
        XrLirInstruction reference = {.op=XR_LIR_FUNCTION_REF, .type=lower_type(c, lower_made_callable(c, f->source, op)),
            .callee=c->functions[named], .operands=captures, .operand_count=count, .source=lower_source(c)};
        reference.bits = heap ? XR_LIR_CLOSURE_OWNED : XR_LIR_CLOSURE_FRAME;
        if (good && (adapts || first)) good = lower_error_adapter(c, f->source, op, &reference.callee);
        if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &reference, &f->values[result]));
        /* The environment has a reference of its own. */
        if (good && first) good = lower_owner_drop(f, b, &captures[0]);
        xr_free(captures);
        return good;
    }
    if (op->op == XR_XIR_CALL_INTRINSIC) {
        XrLirOp operation = lower_intrinsic_operation(op);
        if (operation == XR_LIR_OP_INVALID || op->args[0] > f->source->operand_count ||
            op->args[1] > f->source->operand_count - op->args[0])
            return lower_unsupported(c, xr_xir_op_name(op->op));
        XrLirValue args[3] = {{0}};
        uint32_t operand_count = op->args[1];
        for (uint32_t a = 0; a < operand_count; ++a)
            if (!lower_value(f, f->source->operands[op->args[0] + a], &args[a])) return false;
        if (operation == XR_LIR_STRING_TEST) {
            XrLirInstruction test = {.op=operation, .type=XR_LIR_I1,
                .operands=args, .operand_count=operand_count, .bits=lower_string_test_selector(op->immediate),
                .source=lower_source(c)};
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &test, &f->values[result]));
        }
        XrLirInstruction slice = {.op=operation, .type=XR_LIR_STRING,
            .operands=args, .operand_count=3, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &slice, &f->values[result]));
    }
    if (op->op == XR_XIR_STRING_INDEX_OF || op->op == XR_XIR_STRING_REPLACE) {
        bool replace = op->op == XR_XIR_STRING_REPLACE;
        if (!xr_xir_operand_table_range_valid(f->source, op) ||
            (replace && (op->immediate < 0 || op->immediate > 1))) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked string operands or replacement mode");
            return false;
        }
        XrLirValue args[3] = {{0}};
        for (uint32_t a = 0; a < 3; ++a)
            if (!lower_value(f, f->source->operands[op->args[0] + a], &args[a])) return false;
        XrLirInstruction operation = {.op=replace ? XR_LIR_STRING_REPLACE : XR_LIR_STRING_INDEX_OF,
            .type=replace ? XR_LIR_STRING : XR_LIR_I64, .operands=args, .operand_count=3,
            .bits=replace ? (uint64_t)op->immediate : 0, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &operation, &f->values[result]));
    }
    if (op->op == XR_XIR_LT_STRING || op->op == XR_XIR_LE_STRING ||
        op->op == XR_XIR_GT_STRING || op->op == XR_XIR_GE_STRING) {
        XrLirValue args[2] = {{0}};
        for (uint32_t a = 0; a < 2; ++a)
            if (!lower_value(f, op->args[a], &args[a])) return false;
        XrLirInstruction order = {.op=XR_LIR_STRING_ORDER, .type=XR_LIR_I1,
            .operands=args, .operand_count=2, .predicate=lower_predicate(op), .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &order, &f->values[result]));
    }
    if (op->op == XR_XIR_STRING_LAST_INDEX_OF) {
        XrLirValue args[2] = {{0}};
        for (uint32_t a = 0; a < 2; ++a)
            if (!lower_value(f, op->args[a], &args[a])) return false;
        XrLirInstruction search = {.op=XR_LIR_STRING_LAST_INDEX_OF, .type=XR_LIR_I64,
            .operands=args, .operand_count=2, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &search, &f->values[result]));
    }
    if (op->op == XR_XIR_STRING_LEN || op->op == XR_XIR_I64_TRY_PARSE || op->op == XR_XIR_F64_TRY_PARSE ||
        op->op == XR_XIR_BOOL_TRY_PARSE) {
        XrLirValue input = {0};
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirInstruction instruction = {
            .op=op->op == XR_XIR_STRING_LEN ? XR_LIR_STRING_LEN : XR_LIR_STRING_TRY_PARSE,
            .type=lower_type(c, op->type), .operands=&input, .operand_count=1, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &instruction, &f->values[result]));
    }
    if ((op->op == XR_XIR_COPY && lower_managed_type(f->owner, lower_type(c, op->type))) ||
        op->op == XR_XIR_TO_STRING || op->op == XR_XIR_CONCAT_STRING) {
        XrLirValue args[2] = {{0}};
        uint32_t count = op->op == XR_XIR_CONCAT_STRING ? 2u : 1u;
        for (uint32_t a = 0; a < count; ++a) if (!lower_value(f, op->args[a], &args[a])) return false;
        XrLirType output = lower_type(c, op->type);
        XrXirType physical_input = xr_xir_operand_type(f->source, op->args[0]);
        if (op->op == XR_XIR_TO_STRING && lower_display_type(c, physical_input))
            return lower_display(f, b, args[0], &f->values[result]);
        if (op->op == XR_XIR_TO_STRING && lower_widen_for_text(physical_input)) {
            if (!lower_widen_integer(f, b, &args[0])) return false;
            physical_input = XR_XIR_I64;
        }
        if (op->op == XR_XIR_TO_STRING && (physical_input == XR_XIR_I64 || physical_input == XR_XIR_F64))
            return lower_formatted_value(f, b, args[0], &f->values[result]);
        bool ancestor_view = physical_input != op->type &&
            xr_xir_class_is_subtype(c->source->types, physical_input, op->type);
        XrLirInstruction owned = {.op = op->op == XR_XIR_COPY ?
            (ancestor_view ? XR_LIR_CLASS_ADOPT : lower_retain_operation(output)) :
            op->op == XR_XIR_CONCAT_STRING ? XR_LIR_STRING_CONCAT :
            physical_input == XR_XIR_RUNE ? XR_LIR_STRING_RUNE : XR_LIR_STRING_RETAIN,
            .type=lower_type(c, op->type), .bits=lower_separates(c, op) ? XR_LIR_RETAIN_SEPARATE : 0,
            .operands=args, .operand_count=count, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &owned, &f->values[result]));
    }
    const bool evaluated = xr_xir_op_can_overflow(op->op) && (op->immediate & XR_XIR_WRITTEN_EVALUATED);
    if (evaluated && c->request->overflow_checks == XR_OVERFLOW_CHECKS_OFF) return true;
    XrLirInstruction instruction = {.op = lower_operation(f, op),
                                    .type = lower_type(c, op->type),
                                    .predicate = lower_predicate(op),
                                    .source = lower_source(c)};
    XrLirValue operands[2] = {{0}};
    if (instruction.op == XR_LIR_CONST) {
        instruction.bits = (uint64_t) op->immediate;
        if (instruction.type >= XR_LIR_I8 && instruction.type < XR_LIR_I64) {
            /* Checked signed constants carry a sign-extended value. LIR
             * constants carry just the declared width's bits. */
            unsigned width = 8u << (unsigned)(instruction.type - XR_LIR_I8);
            instruction.bits &= (UINT64_C(1) << width) - 1;
        }
    } else {
        if (instruction.op == XR_LIR_RUNE_IS) instruction.bits = lower_rune_property(op->op);
        instruction.operand_count =
            op->op == XR_XIR_NEG_FLOAT || op->op == XR_XIR_CONVERT_NUMBER ||
            op->op == XR_XIR_INTEGER_TO_RUNE || op->op == XR_XIR_RUNE_TO_INTEGER ||
            instruction.op == XR_LIR_RUNE_IS ? 1u : 2u;
        for (uint32_t a = 0; a < instruction.operand_count; ++a)
            if (!lower_value(f, op->args[a], &operands[a]))
                return false;
        if (!lower_overflow_check(f, b, op, operands)) return false;
        if (evaluated) return true;
        if (op->op == XR_XIR_CONVERT_NUMBER && op->type == xr_xir_operand_type(f->source, op->args[0])) {
            f->values[result] = operands[0];
            return true;
        }
        if (instruction.op == XR_LIR_DIV || instruction.op == XR_LIR_REM) {
            /* Split at the division itself. The narrowing cast belongs only
             * to the success path, even if the caller discards the result. */
            bool narrow = instruction.type != XR_LIR_I64;
            if (narrow && (!lower_widen_integer(f, b, &operands[0]) || !lower_widen_integer(f, b, &operands[1])))
                return false;
            XrLirInstruction wide = {.op = instruction.op, .type = XR_LIR_I64,
                .operand_count = 2, .operands = operands, .source = instruction.source};
            XrLirValue value = {0};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &wide, &value)))
                return false;
            if (!narrow) {
                f->values[result] = value;
                return true;
            }
            /* Signed MIN / -1 wraps and MIN % -1 remains zero. */
            instruction.op = XR_LIR_INTCAST;
            instruction.operand_count = 1;
            operands[0] = value;
        }
        if (instruction.op == XR_LIR_FTOI && xr_xir_operand_type(f->source, op->args[0]) == XR_XIR_F32) {
            /* Every finite binary32 value widens exactly. Keep the checked
             * conversion and its failure location on the binary64 path. */
            XrLirInstruction widen = {.op = XR_LIR_FCAST, .type = XR_LIR_F64,
                .operand_count = 1, .operands = operands, .source = instruction.source};
            XrLirValue widened = {0};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &widen, &widened)))
                return false;
            operands[0] = widened;
        }
        XrXirType optional = lower_nullable_equality_type(f, op);
        if (optional != XR_XIR_UNIT)
            return lower_emit_nullable_equality(f, b, optional, operands, instruction.predicate, &f->values[result]);
        if (op->op == XR_XIR_EQUAL && lower_payloadless_enum_equality(f, op))
            for (uint32_t a = 0; a < 2; ++a)
                if (!lower_enum_tag(f, b, operands[a], &operands[a])) return false;
        instruction.operands = operands;
    }
    if (!instruction.op)
        return lower_unsupported(c, xr_xir_op_name(op->op));
    return lower_build(
        c, xr_lir_emit_value(c->module, f->blocks[b], &instruction, &f->values[result]));
}
