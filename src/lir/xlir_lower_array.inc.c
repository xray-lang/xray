/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_array.inc.c - Closed Array values and binding-preserving mutations
 *
 * KEY CONCEPT:
 *   A place keeps its real binding through argument evaluation. An edit goes
 *   through that binding, also when it belongs to a module or to a caller.
 */
static XrLirType lower_value_type(const LowerFunction *f, XrLirValue value) {
    return f->owner->module->functions[f->function.id - 1].values[value.id - 1].type;
}

static bool lower_array_read(LowerFunction *f, uint32_t b, XrLirValue receiver,
    XrLirValue *output) {
    XrLirType type = lower_value_type(f, receiver);
    if (type == XR_LIR_ARRAY) { *output = receiver; return true; }
    if (type != XR_LIR_ARRAY_CELL && type != XR_LIR_STATE_REF && type != XR_LIR_ARRAY_REF)
        return lower_unsupported(f->owner, "Array receiver without a typed binding");
    XrLirInstruction read = {.op = type == XR_LIR_ARRAY_CELL ? XR_LIR_CELL_READ :
        type == XR_LIR_ARRAY_REF ? XR_LIR_ARRAY_REF_READ : XR_LIR_STATE_READ,
        .type = XR_LIR_ARRAY, .operands = &receiver, .operand_count = 1,
        .source = lower_source(f->owner)};
    *output = (XrLirValue){0};
    return lower_build(f->owner, xr_lir_emit_value(f->owner->module, f->blocks[b], &read, output));
}

/* A place names a part of an object. What works on the part finds it. */
static bool lower_object_instruction(LowerFunction *f, uint32_t b, uint32_t i, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    XrLirValue operands[2] = {{0}};
    *handled = true;
    if (op->op == XR_XIR_OBJECT_PLACE || xr_xir_op_is_projection(op->op) || op->op == XR_XIR_PLACE_BORROW) return true;
    if (op->op == XR_XIR_CLASS_SET) {
        if (!lower_value(f, op->args[0], &operands[0]) || !lower_value(f, op->args[1], &operands[1])) return false;
        XrLirInstruction write = {.op=XR_LIR_CLASS_WRITE, .type=XR_LIR_UNIT, .operands=operands, .operand_count=2,
            .bits=(uint64_t)op->immediate, .source=lower_source(c)};
        const bool marked = lower_edit_closes(c, xr_xir_operand_type(f->source, op->args[1]));
        return lower_edit_mark(f, f->blocks[b], marked, true) &&
            lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &write)) &&
            lower_edit_mark(f, f->blocks[b], marked, false);
    }
    *handled = xr_xir_op_reads_object(f->source, op);
    if (!*handled) return true;
    if (!lower_value(f, lower_place_definition(f->source, op->args[0])->args[0], &operands[0])) return false;
    XrLirInstruction read = {.op=XR_LIR_PROTECTED_SLOT_READ, .type=lower_type(c, op->type),
        .operands=operands, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read,
        &f->values[f->source->parameter_count + i]));
}

/* A private owner stays held throughout the update. The chain pass can
 * join adjacent held regions across loop edges. */
static bool lower_array_held_write(LowerFunction *f, uint32_t b, XrLirValue *args,
    uint32_t count, bool push, XrLirValue *result) {
    Lower *c = f->owner;
    XrLirValue owner = args[0];
    XrLirInstruction hold = {.op=XR_LIR_ARRAY_HOLD, .type=XR_LIR_ARRAY, .bits=1,
        .operands=&owner, .operand_count=1, .source=lower_source(c)};
    XrLirInstruction update = {.op=push ? XR_LIR_ARRAY_HELD_PUSH : XR_LIR_ARRAY_HELD_SET,
        .type=XR_LIR_UNIT, .operands=args, .operand_count=count, .source=lower_source(c)};
    XrLirInstruction unhold = {.op=XR_LIR_ARRAY_UNHOLD, .type=XR_LIR_ARRAY,
        .operands=args, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &hold, args)) &&
        lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &update)) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &unhold, result));
}

/* Text made from a binding reads it in place when nothing else reads that snapshot. */
static bool lower_array_display_read(LowerFunction *f, uint32_t b, uint32_t i, uint32_t cell, uint32_t result) {
    const XrXirBlock *block = &f->source->blocks[b];
    if (f->cell_types[cell] == XR_LIR_ARRAY && i + 1 < block->first + block->count) {
        uint32_t next = xr_xir_next_operation(f->source, i + 1);
        const XrXirInstruction *reader = &f->source->instructions[next];
        if (reader->op == XR_XIR_TO_STRING && reader->args[0] == result && lower_ends_behind(f, b, next, result)) {
            f->values[result] = f->current[cell];
            return true;
        }
    }
    return lower_managed_copy(f, b, f->current[cell], &f->values[result]);
}

static bool lower_array_instruction(LowerFunction *f, uint32_t b, uint32_t i, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    uint32_t result = f->source->parameter_count + i;
    *handled = true;
    if ((op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE) &&
        !lower_state_read(f->source, op) && !lower_state_write(f->source, op)) {
        XrLirValue args[2] = {{0}};
        uint32_t cell = f->array_places ? f->array_places[op->args[0]] : UINT32_MAX;
        if (cell != UINT32_MAX) {
            if (op->op == XR_XIR_PLACE_READ)
                return lower_array_display_read(f, b, i, cell, result);
            return lower_state_assign(f, b, cell, op->args[1]);
        }
        if (!lower_value(f, op->args[0], &args[0])) return false;
        bool read = op->op == XR_XIR_PLACE_READ;
        XrLirType type = lower_value_type(f, args[0]);
        if (type != XR_LIR_STATE_REF && type != XR_LIR_ARRAY_CELL && type != XR_LIR_ARRAY_REF)
            return lower_unsupported(c, "Array place without a typed binding");
        if (read) return lower_array_read(f, b, args[0], &f->values[result]);
        if (!lower_value(f, op->args[1], &args[1])) return false;
        XrLirInstruction write = {.op = type == XR_LIR_STATE_REF ? XR_LIR_STATE_WRITE :
            type == XR_LIR_ARRAY_REF ? XR_LIR_ARRAY_REF_WRITE : XR_LIR_CELL_WRITE,
            .type = XR_LIR_UNIT, .operands = args, .operand_count = 2, .source = lower_source(c)};
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &write));
    }
    XrLirArrayOperation operation;
    switch (op->op) {
        case XR_XIR_ARRAY_NEW: operation = XR_LIR_ARRAY_OP_NEW; break;
        case XR_XIR_ARRAY_REPEAT: operation = XR_LIR_ARRAY_OP_REPEAT; break;
        case XR_XIR_ARRAY_WITH_CAPACITY: operation = XR_LIR_ARRAY_OP_WITH_CAPACITY; break;
        case XR_XIR_ARRAY_LEN: operation = XR_LIR_ARRAY_OP_LEN; break;
        case XR_XIR_ARRAY_CAPACITY: operation = XR_LIR_ARRAY_OP_CAPACITY; break;
        case XR_XIR_ARRAY_RESERVE: operation = XR_LIR_ARRAY_OP_RESERVE; break;
        case XR_XIR_BYTE_ARRAY_APPEND: operation = XR_LIR_ARRAY_OP_APPEND_BYTES; break;
        case XR_XIR_BYTE_ARRAY_REPEAT: operation = XR_LIR_ARRAY_OP_REPEAT_BYTES; break;
        case XR_XIR_ARRAY_CUT: operation = XR_LIR_ARRAY_OP_CUT; break;
        case XR_XIR_STRING_COPY_BYTES: operation = XR_LIR_ARRAY_OP_COPY_STRING_BYTES; break;
        case XR_XIR_ARRAY_GET: operation = XR_LIR_ARRAY_OP_GET; break;
        case XR_XIR_ARRAY_SET: operation = XR_LIR_ARRAY_OP_SET; break;
        case XR_XIR_ARRAY_PUSH: operation = XR_LIR_ARRAY_OP_PUSH; break;
        case XR_XIR_TO_STRING:
            if (!lower_array_element(c, xr_xir_operand_type(f->source, op->args[0])) ||
                lower_display_type(c, xr_xir_operand_type(f->source, op->args[0]))) {
                *handled = false;
                return true;
            }
            operation = XR_LIR_ARRAY_OP_DISPLAY;
            break;
        default: *handled = false; return true;
    }
    bool grouped = op->op == XR_XIR_ARRAY_NEW || op->op == XR_XIR_ARRAY_SET || op->op == XR_XIR_BYTE_ARRAY_REPEAT ||
        op->op == XR_XIR_ARRAY_CUT;
    if (grouped && !xr_xir_operand_table_range_valid(f->source, op)) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked Array operands");
        return false;
    }
    bool single = operation == XR_LIR_ARRAY_OP_LEN || operation == XR_LIR_ARRAY_OP_CAPACITY ||
        operation == XR_LIR_ARRAY_OP_DISPLAY || operation == XR_LIR_ARRAY_OP_COPY_STRING_BYTES ||
        operation == XR_LIR_ARRAY_OP_WITH_CAPACITY;
    uint32_t count = grouped ? op->args[1] : single ? 1u : 2u;
    XrLirValue *args = lower_alloc(c, count, sizeof(*args));
    if (count && !args) return false;
    bool good = true;
    bool constructor = operation == XR_LIR_ARRAY_OP_NEW || operation == XR_LIR_ARRAY_OP_REPEAT ||
        operation == XR_LIR_ARRAY_OP_COPY_STRING_BYTES || operation == XR_LIR_ARRAY_OP_WITH_CAPACITY;
    uint32_t receiver = constructor ? UINT32_MAX :
        grouped ? f->source->operands[op->args[0]] : op->args[0];
    uint32_t cell = receiver != UINT32_MAX ? lower_receiver_state(f, receiver) : UINT32_MAX;
    for (uint32_t a = 0; a < count && good; ++a) {
        if (!a && cell != UINT32_MAX) args[a] = f->current[cell];
        else good = lower_value(f, grouped ? f->source->operands[op->args[0] + a] : op->args[a], &args[a]);
    }
    XrXirType array = op->type;
    if (!constructor)
        array = xr_xir_place_type(c->source->types, f->source, receiver);
    uint32_t intrinsic = 0;
    bool mutation = xr_lir_array_binding_update(operation);
    XrLirType element = lower_array_element(c, array);
    const bool cut = operation == XR_LIR_ARRAY_OP_CUT;
    XrLirValue binding = count ? args[0] : (XrLirValue){0};
    if (good && !constructor) {
        XrLirType type = lower_value_type(f, args[0]);
        if (!mutation) good = lower_array_read(f, b, args[0], &args[0]);
        else if (type == XR_LIR_STATE_REF) good = lower_array_borrow(f, b, &args[0]);
        else if (cell != UINT32_MAX) {
            if (type == XR_LIR_ARRAY && xr_lir_array_holdable(element) &&
                operation != XR_LIR_ARRAY_OP_APPEND_BYTES && operation != XR_LIR_ARRAY_OP_REPEAT_BYTES && !cut) {
                good = lower_array_held_write(f, b, args, count, operation == XR_LIR_ARRAY_OP_PUSH,
                    &f->current[cell]);
                xr_free(args);
                return good;
            }
            good = lower_array_read(f, b, args[0], &args[0]);
            XrLirInstruction construct = {.op = XR_LIR_CELL_NEW, .type = XR_LIR_ARRAY_CELL,
                .operands = args, .operand_count = 1, .source = lower_source(c)};
            XrLirValue local = {0};
            if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &construct, &local));
            if (good && type == XR_LIR_ARRAY) {
                XrLirInstruction drop = {.op = XR_LIR_ARRAY_DROP, .type = XR_LIR_UNIT,
                    .operands = args, .operand_count = 1, .source = lower_source(c)};
                good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &drop));
            }
            args[0] = local;
        } else if (type != XR_LIR_ARRAY_CELL && type != XR_LIR_ARRAY_REF)
            good = lower_unsupported(c, "Array mutation without a mutable binding");
    }
    if (good) {
        XrLirStatus query = mutation ? xr_lir_array_mutator(c->module,
            element, lower_value_type(f, args[0]), operation, &intrinsic) :
            xr_lir_array_operation(c->module, element, operation, &intrinsic);
        /* A missing intrinsic row is a capability gap. Finishing the partially
         * lowered block instead would diagnose a missing terminator. */
        if (query == XR_LIR_UNSUPPORTED)
            good = lower_unsupported(c, element == XR_LIR_RUNE ? "Array<rune> operation" :
                operation == XR_LIR_ARRAY_OP_SET ? "indexed assignment for this Array element" :
                "this Array operation for this element");
        else good = lower_build(c, query);
    }
    XrLirInstruction call = {.op = cut ? XR_LIR_ARRAY_CUT : XR_LIR_CALL_INTRINSIC, .type = lower_type(c, op->type),
        .intrinsic = intrinsic, .operands = args, .operand_count = count, .source = lower_source(c)};
    if (good) good = lower_build(c, call.type == XR_LIR_UNIT
        ? xr_lir_emit_effect(c->module, f->blocks[b], &call)
        : xr_lir_emit_value(c->module, f->blocks[b], &call, &f->values[result]));
    if (good && !constructor && !mutation) good = lower_snapshot_end(f, b, binding, args[0]);
    if (good && mutation && cell != UINT32_MAX) {
        XrLirValue updated = {0};
        good = lower_array_read(f, b, args[0], &updated);
        if (good) f->current[cell] = updated;
        XrLirInstruction drop = {.op = XR_LIR_ARRAY_CELL_DROP, .type = XR_LIR_UNIT,
            .operands = args, .operand_count = 1, .source = lower_source(c)};
        if (good) good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &drop));
    }
    xr_free(args);
    return good;
}
