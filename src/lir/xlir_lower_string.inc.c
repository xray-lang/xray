/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_string.inc.c - Appends through the current String binding
 */
enum LowerStringUpdate {
    LOWER_STRING_KEEP,
    LOWER_STRING_APPEND,
    LOWER_STRING_SKIP
};

/* A call may rebind the Strings that it borrows. */
static void lower_string_lent(const LowerFunction *f, const XrXirInstruction *op, uint32_t *last_write, uint32_t at) {
    uint32_t value;
    for (uint32_t a = 0; xr_xir_op_uses_operand_table(op->op) && a < op->args[1]; ++a) {
        uint32_t cell = lower_lent_state(f, op, a, &value);
        if (cell != UINT32_MAX) last_write[cell] = at;
    }
}
/* Whether OP leaves every place that this function can name as it is. */
static bool lower_string_still(const XrXirFunction *source, const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT: case XR_XIR_CONST_FLOAT: case XR_XIR_CONST_STRING: case XR_XIR_CONST_RUNE:
    case XR_XIR_ADD_INT: case XR_XIR_SUB_INT: case XR_XIR_MUL_INT: case XR_XIR_CONVERT_NUMBER:
    case XR_XIR_CONCAT_STRING: case XR_XIR_STRING_LEN: case XR_XIR_ARRAY_LEN: case XR_XIR_ARRAY_GET:
    case XR_XIR_SLOT_PLACE: case XR_XIR_OBJECT_PLACE: case XR_XIR_FIELD_PLACE: case XR_XIR_UNWRAP_PLACE:
    case XR_XIR_PLACE_READ:
    case XR_XIR_CLASS_GET: case XR_XIR_STRUCT_GET: case XR_XIR_COPY: case XR_XIR_RELEASE: case XR_XIR_BORROW_END:
        return true;
    case XR_XIR_TO_STRING: {
        XrXirType type = xr_xir_operand_type(source, op->args[0]);
        return type == XR_XIR_STRING || type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type);
    }
    default: return false;
    }
}
/* Whether two places name one module binding or are one value. */
static bool lower_string_same_place(const XrXirFunction *source, uint32_t a, uint32_t b) {
    const XrXirInstruction *left = lower_place_definition(source, a), *right = lower_place_definition(source, b);
    return a == b || (left && right && left->op == XR_XIR_SLOT_PLACE && right->op == XR_XIR_SLOT_PLACE &&
        left->immediate == right->immediate);
}
/* Whether another name of this function reaches the place of PARAMETER. The
 * caller keeps every name of its own away from what it lends with ref, but a
 * closure and its creator share a captured variable. */
static bool lower_string_shared(const LowerFunction *f, uint32_t parameter) {
    const XrXirFunction *source = f->source;
    if (parameter < f->owner->source->declarations->functions[f->owner->function].capture_count) return true;
    for (uint32_t i = 0; i < source->instruction_count; ++i) {
        const XrXirInstruction *op = &source->instructions[i];
        if (op->op != XR_XIR_FUNCTION_REF) continue;
        for (uint32_t a = 0; a < op->args[1]; ++a)
            if (xr_xir_borrowed_binding(source, source->operands[op->args[0] + a]) == parameter) return true;
    }
    return false;
}
/* Whether WRITE stores a text that starts with what READ found in the same
 * place, and nothing between that read and the concat at AT writes there. A
 * ref parameter that no closure shares belongs to this call alone, so only a
 * use of its name can. */
static bool lower_string_updates_place(const LowerFunction *f, uint32_t read, uint32_t at, const XrXirInstruction *write) {
    const XrXirFunction *source = f->source;
    const XrXirTypes *types = f->owner->source->types;
    const XrXirInstruction *left = &source->instructions[read];
    if (left->type != XR_XIR_STRING) return false;
    bool alone = false;
    if (write->op == XR_XIR_CLASS_SET) {
        if (left->op != XR_XIR_CLASS_GET || left->args[0] != write->args[0] || left->immediate != write->immediate) return false;
    } else {
        const bool formal = write->args[0] < source->parameter_count;
        if (left->op != XR_XIR_PLACE_READ || !lower_string_same_place(source, left->args[0], write->args[0]) ||
            !(formal ? xr_xir_type_is_cell(types, source->parameters[write->args[0]]) :
                xr_xir_is_root(types, source, write->args[0]))) return false;
        alone = formal && !lower_string_shared(f, write->args[0]);
    }
    for (uint32_t i = read + 1; i < at; ++i) {
        const XrXirInstruction *op = &source->instructions[i];
        if (!alone && !lower_string_still(source, op)) return false;
        for (uint32_t a = 0, count = alone && op->op != XR_XIR_PLACE_READ ? lower_operand_count(f->owner, source, op) : 0; a < count; ++a)
            if (lower_operand_at(source, op, a) == write->args[0]) return false;
    }
    return true;
}
static void lower_string_update_block(LowerFunction *f, uint32_t b, const uint8_t *uses,
    uint32_t *last_write) {
    const XrXirFunction *source = f->source;
    const XrXirBlock *block = &source->blocks[b];
    uint32_t parameters = source->parameter_count;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &source->instructions[i];
        lower_string_lent(f, op, last_write, i + 1);
        if (op->op != XR_XIR_PLACE_WRITE && op->op != XR_XIR_STRING_APPEND && op->op != XR_XIR_CLASS_SET &&
            op->op != XR_XIR_PLACE_TAKE) continue;
        uint32_t binding = op->args[0], previous = 0;
        uint32_t cell = op->op == XR_XIR_CLASS_SET || lower_boxed(f->owner, source, binding) ? UINT32_MAX : f->cell_for[binding];
        bool state = cell != UINT32_MAX;
        if (state) {
            if (!f->promoted_arrays[binding] || f->cell_types[cell] != XR_LIR_STRING) continue;
            previous = last_write[cell];
            last_write[cell] = i + 1;
        }
        /* A binding that was moved out has no text to grow. */
        if (op->op == XR_XIR_PLACE_TAKE || op->op == XR_XIR_STRING_APPEND ||
            op->args[1] < parameters + block->first || op->args[1] >= parameters + i) continue;
        uint32_t at = op->args[1] - parameters;
        const XrXirInstruction *concat = &source->instructions[at];
        if (concat->op != XR_XIR_CONCAT_STRING || uses[parameters + at] != 1 || xr_xir_next_operation(source, at + 1) != i ||
            concat->args[0] < parameters + block->first || concat->args[0] >= parameters + at) continue;
        uint32_t read = concat->args[0] - parameters;
        const XrXirInstruction *left = &source->instructions[read];
        if (uses[concat->args[0]] != 1 || (state ? left->op != XR_XIR_PLACE_READ || left->args[0] != binding || previous > read :
            !lower_string_updates_place(f, read, at, op))) continue;
        /* Nothing rebinds this String between its read and the write.
         * Reuse its owner at the original concat, after the suffix ran. */
        f->string_updates[read] = LOWER_STRING_SKIP;
        f->string_updates[at] = LOWER_STRING_APPEND;
        f->string_updates[i] = LOWER_STRING_SKIP;
    }
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &source->instructions[i];
        lower_string_lent(f, op, last_write, 0);
        if (op->op != XR_XIR_PLACE_WRITE && op->op != XR_XIR_STRING_APPEND && op->op != XR_XIR_PLACE_TAKE) continue;
        uint32_t cell = f->cell_for[op->args[0]];
        if (cell != UINT32_MAX) last_write[cell] = 0;
    }
}

static bool lower_string_updates(LowerFunction *f) {
    if (!f->promoted_arrays) return true;
    const XrXirFunction *source = f->source;
    bool concat = false;
    for (uint32_t i = 0; i < source->instruction_count && !concat; ++i)
        concat = source->instructions[i].op == XR_XIR_CONCAT_STRING;
    if (!concat) return true;
    f->string_updates = lower_alloc(f->owner, source->instruction_count, 1);
    uint8_t *uses = lower_alloc(f->owner, f->value_count, 1);
    uint32_t *last_write = lower_alloc(f->owner, (size_t)f->cell_count + 1, sizeof(*last_write));
    bool ready = f->string_updates && uses && last_write;
    if (ready) {
        for (uint32_t b = 0; b < source->block_count; ++b) if (f->reachable[b]) {
            const XrXirBlock *block = &source->blocks[b];
            for (uint32_t i = block->first; i < block->first + block->count; ++i) {
                const XrXirInstruction *op = &source->instructions[i];
                uint32_t count = op->op == XR_XIR_RELEASE ? 0 : lower_operand_count(f->owner, source, op);
                uint32_t stride = op->op == XR_XIR_PHI ? 2u : 1u;
                for (uint32_t a = stride - 1; a < count; a += stride) {
                    uint32_t value = lower_operand_at(source, op, a);
                    if (uses[value] < 2) ++uses[value];
                }
            }
        }
        for (uint32_t b = 0; b < source->block_count; ++b)
            if (f->reachable[b]) lower_string_update_block(f, b, uses, last_write);
    }
    xr_free(last_write);
    xr_free(uses);
    return ready;
}

/* TEXT grows by SUFFIX. What nobody else holds keeps its bytes in place. */
static bool lower_string_owner_append(LowerFunction *f, uint32_t b, XrLirValue text, XrLirValue suffix, XrLirValue *output) {
    Lower *c = f->owner;
    XrLirSource source = lower_source(c);
    XrLirValue arguments[2] = {{0}, suffix};
    XrLirInstruction hold = {.op=XR_LIR_STRING_HOLD,.type=XR_LIR_STRING,.bits=1,
        .operands=&text,.operand_count=1,.source=source};
    XrLirInstruction append = {.op=XR_LIR_STRING_HELD_APPEND,.type=XR_LIR_UNIT,
        .operands=arguments,.operand_count=2,.source=source};
    XrLirInstruction unhold = {.op=XR_LIR_STRING_UNHOLD,.type=XR_LIR_STRING,
        .operands=arguments,.operand_count=1,.source=source};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &hold, arguments)) &&
        lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &append)) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &unhold, output));
}
/* The object gives its text away for the time of the append. Nothing runs that
 * could see it: an append that fails ends the program. */
static bool lower_string_field_append(LowerFunction *f, uint32_t b, const XrXirInstruction *write, uint64_t slot,
    XrLirValue suffix) {
    Lower *c = f->owner;
    XrLirSource source = lower_source(c);
    XrLirValue arguments[2] = {{0}}, text = {0};
    if (!lower_value(f, write->args[0], &arguments[0])) return false;
    const XrLirInstruction take = {.op=XR_LIR_CLASS_TAKE,.type=XR_LIR_STRING,.operands=arguments,.operand_count=1,
        .bits=slot,.source=source};
    const XrLirInstruction store = {.op=XR_LIR_CLASS_WRITE,.type=XR_LIR_UNIT,.operands=arguments,.operand_count=2,
        .bits=slot,.source=source};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &take, &text)) &&
        lower_string_owner_append(f, b, text, suffix, &arguments[1]) &&
        lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &store)) && lower_owner_drop(f, b, &arguments[1]);
}
static bool lower_string_append(LowerFunction *f, uint32_t b, uint32_t i, bool *handled) {
    const XrXirInstruction *op = &f->source->instructions[i];
    enum LowerStringUpdate update = f->string_updates ? f->string_updates[i] : LOWER_STRING_KEEP;
    *handled = update != LOWER_STRING_KEEP || op->op == XR_XIR_STRING_APPEND;
    if (!*handled || update == LOWER_STRING_SKIP) return true;
    Lower *c = f->owner;
    XrLirValue arguments[2];
    if (!lower_value(f, op->args[1], &arguments[1])) return false;
    if (update == LOWER_STRING_KEEP && op->immediate) {
        XrXirType source = xr_xir_operand_type(f->source, op->args[1]);
        XrLirType type = lower_type(c, source);
        if (lower_widen_for_text(source)) {
            if (!lower_widen_integer(f, b, &arguments[1])) return false;
            type = XR_LIR_I64;
        }
        if (type == XR_LIR_I64 || type == XR_LIR_F64) {
            XrLirValue input = arguments[1];
            XrLirInstruction format = {.op=type == XR_LIR_I64 ? XR_LIR_STRING_I64 : XR_LIR_STRING_F64,
                .type=XR_LIR_STRING, .operands=&input, .operand_count=1, .source=lower_source(c)};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &format, &arguments[1]))) return false;
        } else if (!lower_display(f, b, arguments[1], &arguments[1])) return false;
    }
    const XrXirInstruction *write = update == LOWER_STRING_APPEND ?
        &f->source->instructions[xr_xir_next_operation(f->source, i + 1)] : op;
    if (write->op == XR_XIR_CLASS_SET) return lower_string_field_append(f, b, write, (uint64_t)write->immediate, arguments[1]);
    if (write->op == XR_XIR_PLACE_WRITE && lower_boxed(c, f->source, write->args[0]))
        return lower_string_field_append(f, b, write, 0, arguments[1]);
    uint32_t binding = write->args[0], cell = f->cell_for[binding];
    bool promoted = cell != UINT32_MAX;
    if (promoted) arguments[0] = f->current[cell];
    else if (!lower_value(f, binding, &arguments[0])) return false;
    if (promoted) return lower_string_owner_append(f, b, arguments[0], arguments[1], &f->current[cell]);
    XrLirType receiver = lower_value_type(f, arguments[0]);
    XrLirStringOperation role = receiver == XR_LIR_STATE_REF ? XR_LIR_STRING_OP_APPEND_STATE :
        receiver == XR_LIR_STRING_REF ? XR_LIR_STRING_OP_APPEND_REF : XR_LIR_STRING_OP_APPEND_CELL;
    uint32_t intrinsic;
    if (!lower_build(c, xr_lir_string_operation(c->module, role, &intrinsic))) return false;
    XrLirInstruction call = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_UNIT,
        .intrinsic=intrinsic, .operands=arguments, .operand_count=2, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &call));
}

static bool lower_string_borrow(LowerFunction *f, uint32_t block, XrLirValue *argument) {
    Lower *c = f->owner;
    XrLirType type = c->module->functions[f->function.id - 1].values[argument->id - 1].type;
    if (type == XR_LIR_STRING_REF) return true;
    XrLirStringOperation role = type == XR_LIR_STATE_REF ?
        XR_LIR_STRING_OP_BORROW_STATE : XR_LIR_STRING_OP_BORROW_CELL;
    uint32_t intrinsic;
    if (!lower_build(c, xr_lir_string_operation(c->module, role, &intrinsic))) return false;
    XrLirValue input = *argument;
    XrLirInstruction call = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_STRING_REF,
        .intrinsic=intrinsic, .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call, argument));
}
