/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_fixed.inc.c - Fixed arrays as values and behind a reference
 *
 * KEY CONCEPT:
 *   A fixed array is a value, and Checked XIR reads and writes it whole. Where
 *   a parameter refers to one, a read of the whole that serves one element
 *   operation names the array where it is, so only that element moves. The
 *   read has no other user, and nothing between the two changes the array.
 */
enum { LOWER_FIXED_REACH = 32 };

static bool lower_fixed_reference_type(const Lower *c, XrLirType type) {
    XrLirTypeView shape;
    XrLirType payload = xr_lir_inline_ref_payload(c->module, type);
    return payload && xr_lir_type_view(c->module, payload, &shape) == XR_LIR_OK && shape.kind == XR_LIR_TYPE_FIXED_ARRAY;
}
static bool lower_fixed_reference(const LowerFunction *f, XrLirValue value) {
    return value.id && lower_fixed_reference_type(f->owner, lower_value_type(f, value));
}

/* Finds the one user that each value has in its own block, counted from one.
 * A value with several users, or one elsewhere, has UINT32_MAX. */
static bool lower_sole_users(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    bool lent = false;
    for (uint32_t p = 0; p < source->parameter_count && !lent; ++p)
        lent = lower_fixed_reference_type(c, lower_type(c, xr_xir_operand_type(source, p)));
    if (!lent) return true;
    f->sole_users = lower_alloc(c, source->instruction_count, sizeof(*f->sole_users));
    if (!f->sole_users) return false;
    for (uint32_t b = 0; b < source->block_count; ++b) {
        const XrXirBlock *block = &source->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &source->instructions[i];
            for (uint32_t a = 0, count = lower_read_count(c, source, op); a < count; ++a) {
                uint32_t value = lower_read_at(c, source, op, a), at = value - source->parameter_count;
                if (value < source->parameter_count || at >= source->instruction_count) continue;
                f->sole_users[at] = !f->sole_users[at] && at >= block->first && at < i ? i + 1 : UINT32_MAX;
            }
        }
    }
    return true;
}

/* The element operation that the read at I serves alone, or NULL. */
static const XrXirInstruction *lower_fixed_served(const LowerFunction *f, uint32_t i) {
    const XrXirFunction *source = f->source;
    const XrXirInstruction *read = &source->instructions[i];
    if (!f->sole_users || !f->sole_users[i] || f->sole_users[i] == UINT32_MAX) return NULL;
    uint32_t at = f->sole_users[i] - 1, value = source->parameter_count + i;
    const XrXirInstruction *user = &source->instructions[at];
    if (at - i > LOWER_FIXED_REACH) return NULL;
    for (uint32_t n = i + 1; n < at; ++n) {
        const XrXirInstruction *between = &source->instructions[n];
        if (between->op == XR_XIR_PLACE_READ) continue;
        for (uint32_t a = 0, count = lower_read_count(f->owner, source, between); a < count; ++a)
            if (lower_read_at(f->owner, source, between, a) == read->args[0]) return NULL;
    }
    if (user->op == XR_XIR_FIXED_ARRAY_GET || user->op == XR_XIR_FIXED_ARRAY_LEN) return user;
    if (user->op != XR_XIR_FIXED_ARRAY_UPDATE || source->operands[user->args[0]] != value) return NULL;
    const XrXirInstruction *write = user + 1;
    return f->sole_users[at] == at + 2 && write->op == XR_XIR_PLACE_WRITE && write->args[0] == read->args[0] &&
        write->args[1] == value + (at - i) ? user : NULL;
}

/* The access at I through REFERENCE moves no array: a read that serves one
 * element, or a write of the array whose element is in place already. */
static bool lower_fixed_stays(LowerFunction *f, uint32_t i, XrLirValue reference, XrLirValue written) {
    if (!lower_fixed_reference(f, reference)) return false;
    if (written.id) return lower_fixed_reference(f, written);
    if (!lower_fixed_served(f, i)) return false;
    f->values[f->source->parameter_count + i] = reference;
    return true;
}

static bool lower_fixed_instruction(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    XrLirValue *result = &f->values[f->source->parameter_count + i];
    XrLirValue operands[2] = {{0}};
    if (op->op == XR_XIR_FIXED_ARRAY_LEN) {
        if (!lower_value(f, op->args[0], &operands[0])) return false;
        XrXirType type = xr_xir_operand_type(f->source, op->args[0]);
        XrLirInstruction length = {.op=XR_LIR_CONST, .type=XR_LIR_I64,
            .bits=xr_xir_fixed_array_length(c->source->types, type), .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &length, result));
    }
    if (op->op == XR_XIR_FIXED_ARRAY_GET) {
        if (!lower_value(f, op->args[0], &operands[0]) ||
            !lower_value(f, op->args[1], &operands[1])) return false;
        XrXirType array = xr_xir_operand_type(f->source, op->args[0]);
        XrXirType element = xr_xir_fixed_array_element(c->source->types, array);
        if (!xr_xir_fixed_array_element_admitted(element) && !xr_lir_fixed_record_array(c->module, lower_type(c, array))) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "fixed array read lost its admitted element");
            return false;
        }
        XrLirInstruction get = {.op=XR_LIR_FIXED_ARRAY_GET, .type=lower_type(c, element),
            .operands=operands, .operand_count=2, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, result));
    }
    if (op->args[0] > f->source->operand_count ||
        op->args[1] > f->source->operand_count - op->args[0]) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked fixed array operand range");
        return false;
    }
    if (op->op == XR_XIR_FIXED_ARRAY_UPDATE) {
        XrLirValue args[3] = {{0}};
        for (uint32_t a = 0; a < 3; ++a)
            if (!lower_value(f, f->source->operands[op->args[0] + a], &args[a])) return false;
        XrLirInstruction update = {.op=XR_LIR_FIXED_ARRAY_UPDATE, .type=lower_type(c, op->type),
            .operands=args, .operand_count=3, .source=lower_source(c)};
        if (!lower_fixed_reference(f, args[0]))
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &update, result));
        /* The write of the whole array that follows finds the element there. */
        update.type = XR_LIR_UNIT;
        *result = args[0];
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &update));
    }
    XrLirValue *elements = lower_alloc(c, op->args[1], sizeof(*elements));
    if (!elements) return false;
    bool good = true;
    for (uint32_t a = 0; a < op->args[1] && good; ++a)
        good = lower_value(f, f->source->operands[op->args[0] + a], &elements[a]);
    XrLirInstruction construct = {.op=XR_LIR_FIXED_ARRAY_NEW,
        .type=lower_type(c, op->type),
        .operands=elements, .operand_count=op->args[1], .source=lower_source(c)};
    if (good) good = lower_build(c,
        xr_lir_emit_value(c->module, f->blocks[b], &construct, result));
    xr_free(elements);
    return good;
}
