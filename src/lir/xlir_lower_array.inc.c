/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_array.inc.c - Closed Array values and binding-preserving mutations
 *
 * KEY CONCEPT:
 *   A place keeps its real binding through argument evaluation. Module writes
 *   use a temporary Cell only at the mutation point, then replace that binding.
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

/* Elide the snapshots only when the read and repeated value are private
 * to this uninterrupted write-back. The exact Class field is the binding. */
static bool lower_class_byte_repeat(LowerFunction *f, uint32_t b, uint32_t first, bool *handled) {
    const XrXirFunction *body = f->source;
    const XrXirBlock *block = &body->blocks[b];
    const XrXirInstruction *read = &body->instructions[first];
    *handled = false;
    if (read->op != XR_XIR_PLACE_READ || block->frontier ||
        block->first + block->count - first <= 3) return true;
    const XrXirInstruction *repeat = read + 1, *write = repeat + 1;
    if (repeat->op != XR_XIR_BYTE_ARRAY_REPEAT || write->op != XR_XIR_PLACE_WRITE ||
        write->args[0] != read->args[0] || write->args[1] != body->parameter_count + first + 1 ||
        repeat->args[1] != 3 || body->operands[repeat->args[0]] != body->parameter_count + first) return true;
    const XrXirInstruction *intermediate = NULL;
    const XrXirInstruction *root = lower_class_place_root(body, read->args[0], &intermediate);
    if (!root || intermediate) return true;
    for (uint32_t i = first; i <= first + 2; ++i) {
        if (f->lexical.count && ((i != first && f->lexical.before[i] != UINT32_MAX) ||
            f->lexical.after[i] != UINT32_MAX)) return true;
        if (f->array_task_release && f->array_task_release[i]) return true;
        if (f->array_values && f->array_values[body->parameter_count + i] != UINT32_MAX) return true;
    }
    if (!lower_scope_reference_uses(f->owner, body, &f->scope_reference_uses)) return false;
    if (f->scope_reference_uses[first] != 1 || f->scope_reference_uses[first + 1] != 1) return true;

    Lower *c = f->owner;
    const XrXirInstruction *field = lower_place_definition(body, read->args[0]);
    const uint32_t *inputs = body->operands + repeat->args[0];
    XrLirValue operands[3];
    c->instruction = first + 1;
    if (!lower_value(f, root->args[0], &operands[0]) ||
        !lower_value(f, inputs[1], &operands[1]) || !lower_value(f, inputs[2], &operands[2])) return false;
    XrLirInstruction effect = {.op=XR_LIR_CLASS_ARRAY_REPEAT_BYTES,.type=XR_LIR_UNIT,
        .operands=operands,.operand_count=3,.bits=(uint64_t)field->immediate,.source=lower_source(c)};
    *handled = true;
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &effect)) && lower_fail_runtime(f, b);
}

/* A private status body stops at the first failed append. Only the
 * successful edge can execute the next source mutation or normal return. */
static bool lower_managed_append_edit(LowerFunction *f, uint32_t b, XrLirInstruction append) {
    Lower *c = f->owner;
    if (!f->exits) {
        f->exits = lower_alloc(c, f->source->block_count, sizeof(*f->exits));
        if (!f->exits) return false;
    }
    XrLirBlock entry = f->blocks[b], success, failure;
    XrLirValue operands[2], passed;
    append.op = XR_LIR_CLASS_ARRAY_PUSH_STATUS;
    append.type = XR_LIR_U64;
    XrLirInstruction zero = {.op=XR_LIR_CONST,.type=XR_LIR_U64};
    XrLirInstruction compare = {.op=XR_LIR_ICMP,.type=XR_LIR_I1,.predicate=XR_LIR_EQ,
        .operands=operands,.operand_count=2};
    if (!lower_build(c, xr_lir_emit_value(c->module, entry, &append, &operands[0])) ||
        !lower_build(c, xr_lir_emit_value(c->module, entry, &zero, &operands[1])) ||
        !lower_build(c, xr_lir_emit_value(c->module, entry, &compare, &passed)) ||
        !lower_build(c, xr_lir_add_block(c->module, f->function, NULL, 0, &success)) ||
        !lower_build(c, xr_lir_add_block(c->module, f->function, NULL, 0, &failure))) return false;
    XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&passed,.operand_count=1,
        .edge_count=2,.edges={{.target=success},{.target=failure}}};
    XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=operands,.operand_count=1};
    if (!lower_build(c, xr_lir_set_terminator(c->module, entry, &branch)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, failure, &ret))) return false;
    f->blocks[b] = success;
    return true;
}

static bool lower_class_field_instruction(LowerFunction *f, uint32_t b, uint32_t i, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    *handled = true;
    if (op->op == XR_XIR_OBJECT_PLACE || op->op == XR_XIR_FIELD_PLACE) return true;
    if (op->op == XR_XIR_CELL_PROJECT)
        return lower_class_i64_projection(c, f->source, op, NULL) != NULL;
    if (op->op == XR_XIR_ARRAY_SET) {
        if (op->args[1] != 3 || op->args[0] > f->source->operand_count ||
            f->source->operand_count - op->args[0] < 3)
            return lower_unsupported(c, "invalid checked Array indexed assignment operands");
        const uint32_t *operands = f->source->operands + op->args[0];
        const XrXirInstruction *intermediate = NULL;
        const XrXirInstruction *root = lower_class_place_root(f->source, operands[0], &intermediate);
        if (!root || intermediate) { *handled = false; return true; }
        const XrXirInstruction *field = lower_place_definition(f->source, operands[0]);
        XrLirType element = lower_array_element(c, field->type);
        if (!xr_lir_class_array_set_element_supported(element) && !xr_lir_class_record_array_element(c->module, element))
            return lower_unsupported(c, "indexed assignment requires a writable Class array of i64, f64, string or supported records");
        XrLirValue arguments[3];
        if (!lower_value(f, root->args[0], &arguments[0]) || !lower_value(f, operands[1], &arguments[1]) ||
            !lower_value(f, operands[2], &arguments[2])) return false;
        XrLirInstruction update = {.op=XR_LIR_CLASS_ARRAY_SET, .type=XR_LIR_UNIT, .operands=arguments,
            .operand_count=3, .bits=(uint64_t)field->immediate, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &update));
    }
    if (lower_class_reference_clear(c, f->source, op)) {
        XrLirValue receiver;
        if (!lower_value(f, op->args[0], &receiver)) return false;
        XrLirInstruction clear = {.op=XR_LIR_CLASS_REFERENCE_CLEAR, .type=XR_LIR_UNIT,
            .operands=&receiver, .operand_count=1, .bits=(uint64_t)op->immediate, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &clear));
    }
    bool whole = op->op == XR_XIR_CLASS_SET;
    bool shift = op->op == XR_XIR_CLASS_ARRAY_SHIFT;
    if (!whole && !shift && op->op != XR_XIR_PLACE_READ && op->op != XR_XIR_PLACE_WRITE && op->op != XR_XIR_ARRAY_PUSH) {
        *handled = false;
        return true;
    }
    const XrXirInstruction *intermediate = NULL;
    const XrXirInstruction *root = whole ? NULL : lower_class_place_root(f->source, op->args[0], &intermediate);
    if (!whole && !root) { *handled = false; return true; }
    bool read = op->op == XR_XIR_PLACE_READ;
    const XrXirInstruction *field = whole ? op : lower_place_definition(f->source,op->args[0]);
    XrLirValue args[2];
    bool checked = lower_cleanup_class_array_edit(c, f->source, f->source->blocks[b].frontier, op);
    if (shift && !checked)
        return lower_unsupported(c, "Class Array shift without its exact owning receiver and no-allocation cleanup");
    bool borrow_receiver = whole && f->source->blocks[b].frontier &&
        lower_cleanup_class_i64_field(c, f->source, op);
    bool receiver = borrow_receiver ? lower_build(c, xr_lir_function_parameter(c->module, f->function, 0, &args[0])) :
        lower_value(f, root ? root->args[0] : op->args[0], &args[0]);
    if (!receiver || (!read && !shift && !lower_value(f, op->args[1], &args[1]))) return false;
    /* Bind the object root once. Resolve the current child only at the
     * consumer, after the Checked RHS and before the guarded leaf operation. */
    XrLirValue child = {0};
    if (intermediate) {
        XrLirInstruction follow = {.op=XR_LIR_CLASS_FIELD,.type=lower_type(c, intermediate->type),
            .operands=args,.operand_count=1,.bits=(uint64_t)intermediate->immediate,.source=lower_source(c)};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &follow, &child))) return false;
        args[0] = child;
    }
    XrLirOp operation = read ? XR_LIR_CLASS_FIELD : XR_LIR_CLASS_ARRAY_WRITE;
    if (op->op == XR_XIR_ARRAY_PUSH) operation = XR_LIR_CLASS_ARRAY_PUSH;
    if (!read && !shift) {
        XrLirType type = lower_value_type(f, args[1]);
        if ((whole && xr_lir_class_scalar_field_supported(c->module, type)) ||
            (op->op != XR_XIR_ARRAY_PUSH && xr_lir_writable_class_map(c->module, type)))
            operation = XR_LIR_CLASS_SCALAR_WRITE;
        if (whole && xr_lir_class_string_field_supported(c->module, type)) operation = XR_LIR_CLASS_STRING_WRITE;
    }
    XrLirInstruction lowered = {.op=operation,.type=read ? lower_type(c, field->type) : shift ? lower_type(c, op->type) : XR_LIR_UNIT,
        .operands=args,.operand_count=read || shift ? 1u : 2u,.bits=(uint64_t)field->immediate,.source=lower_source(c)};
    if (f->managed_append && op->op == XR_XIR_ARRAY_PUSH)
        return lower_managed_append_edit(f, b, lowered);
    if (shift && lower_task_recovered(f)) {
        if (child.id || !lower_build(c, xr_lir_function_parameter(c->module, f->function, 0, &args[0]))) return false;
        lowered.op = XR_LIR_CLASS_ARRAY_SHIFT_I64;
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &lowered,
            &f->values[f->source->parameter_count + i]));
    }
    if (checked && !lower_task_recovered(f)) {
        if (child.id || f->local_tasks) return lower_unsupported(c, "guarded Class Array mutation with transient owners");
        lowered.op = shift ? XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64 : XR_LIR_CHECKED_CLASS_ARRAY_PUSH;
        LowerGuardOwners owners = {.class_receiver=args[0].id};
        bool ok = lower_build(c, xr_lir_function_parameter(c->module, f->function, 0, &args[0])) &&
            lower_guard_owners(f, f->blocks[b], &owners) &&
            lower_checked_managed(f, b, shift ? f->source->parameter_count + i : 0, lowered, &owners);
        xr_free(owners.types);
        xr_free(owners.values);
        xr_free(owners.forward);
        return ok;
    }
    bool success = lower_build(c, read ? xr_lir_emit_value(c->module, f->blocks[b], &lowered,
        &f->values[f->source->parameter_count + i]) : xr_lir_emit_effect(c->module, f->blocks[b], &lowered));
    if (success && child.id) {
        /* A nested edit owns its projected child across the mutation. On
         * failure the landing retires it, on success drop the forwarded owner. */
        if (!lower_fail_runtime_forward(f, b, &child, 1)) return false;
        XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
            .operands=&child,.operand_count=1,.source=lower_source(c)};
        success = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &drop));
    }
    return success;
}

/* A promoted owner with no observable old binding needs no temporary
 * Cell or read-back. The status splits the write, never the hold itself.
 * The chain pass can later join adjacent held regions across loop edges. */
static bool lower_array_held_write(LowerFunction *f, uint32_t b, XrLirValue *saved,
    uint32_t enclosing, uint32_t count, bool push, XrLirValue *result) {
    Lower *c = f->owner;
    XrLirValue *args = saved + enclosing;
    XrLirValue owner = args[0];
    XrLirInstruction hold = {.op=XR_LIR_ARRAY_HOLD, .type=XR_LIR_ARRAY, .bits=1,
        .operands=&owner, .operand_count=1, .source=lower_source(c)};
    XrLirInstruction update = {.op=push ? XR_LIR_ARRAY_HELD_PUSH : XR_LIR_ARRAY_HELD_SET,
        .type=XR_LIR_UNIT, .operands=args, .operand_count=count, .source=lower_source(c)};
    XrLirInstruction unhold = {.op=XR_LIR_ARRAY_UNHOLD, .type=XR_LIR_ARRAY,
        .operands=args, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &hold, args)) &&
        lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &update)) &&
        lower_fail_runtime_forward(f, b, saved, enclosing + 1) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &unhold, result));
}

/* A sole local use either transfers a fresh constructor into its binding
 * or displays an immediately preceding read without publishing an alias. */
static bool lower_array_private_use(LowerFunction *f, uint32_t b, uint32_t result, bool *private_use) {
    *private_use = false;
    if (result < f->source->parameter_count || (f->array_values && f->array_values[result] != UINT32_MAX))
        return true;
    uint32_t i = result - f->source->parameter_count;
    const XrXirBlock *block = &f->source->blocks[b];
    if (i < block->first || i - block->first >= block->count || !lower_task_recovered(f)) return true;
    if (!lower_scope_reference_uses(f->owner, f->source, &f->scope_reference_uses)) return false;
    *private_use = f->scope_reference_uses[i] == 1;
    return true;
}

static bool lower_array_display_read(LowerFunction *f, uint32_t b, uint32_t i, uint32_t cell, uint32_t result) {
    const XrXirBlock *block = &f->source->blocks[b];
    if (f->cell_types[cell] == XR_LIR_ARRAY && i + 1 < block->first + block->count) {
        const XrXirInstruction *next = &f->source->instructions[i + 1];
        if (next->op == XR_XIR_TO_STRING && next->args[0] == result) {
            bool direct;
            if (!lower_array_private_use(f, b, result, &direct)) return false;
            if (direct) {
                f->values[result] = f->current[cell];
                return true;
            }
        }
    }
    return lower_managed_copy(f, b, f->current[cell], &f->values[result]);
}

static bool lower_array_instruction(LowerFunction *f, uint32_t b, uint32_t i, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    uint32_t result = f->source->parameter_count + i;
    *handled = true;
    if (!lower_task_recovered(f) && lower_capture_byte(c, f->source, f->source->blocks[b].frontier, op)) {
        XrLirValue args[2];
        if (!lower_value(f, op->args[0], &args[0]) || !lower_value(f, op->args[1], &args[1])) return false;
        XrLirInstruction check = {.op=XR_LIR_CHECKED_CAPTURE_BYTE,.type=XR_LIR_U8,
            .operands=args,.operand_count=2,.source=lower_source(c)};
        LowerGuardOwners owners = {.byte_arrays=true,.pipe_class=true};
        bool good = lower_guard_owners(f, f->blocks[b], &owners) &&
            lower_checked_managed(f, b, result, check, &owners);
        xr_free(owners.types);
        xr_free(owners.values);
        xr_free(owners.forward);
        return good;
    }
    if (!lower_task_recovered(f) && lower_capture_append(c, f->source, f->source->blocks[b].frontier, op)) {
        XrLirValue args[2];
        if (!lower_value(f, op->args[0], &args[0]) || !lower_value(f, op->args[1], &args[1])) return false;
        XrLirInstruction check = {.op=XR_LIR_CHECKED_CAPTURE_PUSH,.type=XR_LIR_UNIT,
            .operands=args,.operand_count=2,.source=lower_source(c)};
        LowerGuardOwners owners = {.byte_arrays=true,.pipe_class=true};
        bool good = lower_guard_owners(f, f->blocks[b], &owners) &&
            lower_checked_managed(f, b, 0, check, &owners);
        xr_free(owners.types);
        xr_free(owners.values);
        xr_free(owners.forward);
        return good;
    }
    if (op->op == XR_XIR_CELL_PLACE && f->array_places && f->array_places[result] != UINT32_MAX)
        return true;
    if (op->op == XR_XIR_CELL_PLACE)
        return lower_value(f, op->args[0], &f->values[result]);
    if (op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE) {
        XrLirValue args[2] = {{0}};
        uint32_t cell = f->array_places ? f->array_places[op->args[0]] : UINT32_MAX;
        if (cell != UINT32_MAX) {
            if (op->op == XR_XIR_PLACE_READ)
                return lower_array_display_read(f, b, i, cell, result);
            if (!lower_value(f, op->args[1], &args[1])) return false;
            XrLirValue next = {0};
            if (!lower_managed_copy(f, b, args[1], &next) ||
                !lower_fail_runtime_forward(f, b, &next, 1)) return false;
            f->current[cell] = next;
            return true;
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
    if (op == f->directory_loop.push) {
        XrLirValue inputs[2] = {{0}};
        XrLirInstruction push = {.op=XR_LIR_CHECKED_ARRAY_PUSH,.type=XR_LIR_U64,.operands=inputs,
            .operand_count=2,.source=lower_source(c)};
        return lower_value(f,op->args[0],&inputs[0]) && lower_value(f,op->args[1],&inputs[1]) &&
            lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&push,&f->values[result]));
    }
    if (op->op == XR_XIR_ARRAY_NEW && f->capture_byte_cell && !op->args[1] &&
        lower_capture_defer(c, f->source, f->source->blocks[b].frontier)) {
        const XrXirInstruction *binding = lower_place_definition(f->source, f->capture_byte_cell - 1);
        if (binding && binding->args[0] == result && lower_array_element(c, op->type) == XR_LIR_U8) {
            XrLirInstruction check = {.op=XR_LIR_CHECKED_CAPTURE_EMPTY,.type=XR_LIR_ARRAY,.source=lower_source(c)};
            LowerGuardOwners owners = {.byte_arrays=true,.pipe_class=true};
            bool good = lower_guard_owners(f, f->blocks[b], &owners) &&
                lower_checked_managed(f, b, result, check, &owners);
            xr_free(owners.types);
            xr_free(owners.values);
            xr_free(owners.forward);
            return good;
        }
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
        case XR_XIR_STRING_COPY_BYTES: operation = XR_LIR_ARRAY_OP_COPY_STRING_BYTES; break;
        case XR_XIR_ARRAY_GET: operation = XR_LIR_ARRAY_OP_GET; break;
        case XR_XIR_ARRAY_SET: operation = XR_LIR_ARRAY_OP_SET; break;
        case XR_XIR_ARRAY_PUSH: operation = XR_LIR_ARRAY_OP_PUSH; break;
        case XR_XIR_TO_STRING:
            if (!lower_array_element(c, xr_xir_operand_type(f->source, op->args[0]))) {
                *handled = false;
                return true;
            }
            operation = XR_LIR_ARRAY_OP_DISPLAY;
            break;
        default: *handled = false; return true;
    }
    bool grouped = op->op == XR_XIR_ARRAY_NEW || op->op == XR_XIR_ARRAY_SET || op->op == XR_XIR_BYTE_ARRAY_REPEAT;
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
    uint32_t cell = f->array_places && receiver != UINT32_MAX ? f->array_places[receiver] : UINT32_MAX;
    for (uint32_t a = 0; a < count && good; ++a) {
        if (!a && cell != UINT32_MAX) args[a] = f->current[cell];
        else good = lower_value(f, grouped ? f->source->operands[op->args[0] + a] : op->args[a], &args[a]);
    }
    XrXirType array = op->type;
    if (!constructor)
        array = xr_xir_operand_type(f->source, grouped ? f->source->operands[op->args[0]] : op->args[0]);
    uint32_t intrinsic = 0;
    bool mutation = operation == XR_LIR_ARRAY_OP_SET || operation == XR_LIR_ARRAY_OP_PUSH;
    XrLirType element = lower_array_element(c, array);
    XrLirValue state = {0};
    bool preserve = false;
    if (good && !constructor) {
        XrLirType type = lower_value_type(f, args[0]);
        if (type == XR_LIR_STATE_REF && mutation) {
            /* Local-channel rows require the existing explicit State replacement. */
            bool inline_mutation = xr_lir_inline_array_mutation_element(c->module, element, operation) &&
                (operation == XR_LIR_ARRAY_OP_SET ||
                 !xr_lir_internal_local_channel_type(c->module, element));
            if (xr_lir_array_collection_backing(c->module, element) ||
                (xr_lir_nullable_array_row(c->module, element) && xr_lir_inline_array_ordinal(c->module, element)) ||
                inline_mutation) state = args[0];
        }
        if (!mutation) {
            good = lower_array_read(f, b, args[0], &args[0]);
            if (good && type != XR_LIR_ARRAY && lower_task_recovered(f))
                good = lower_fail_runtime_forward(f, b, args, count);
        }
        else if (type == XR_LIR_STATE_REF && !state.id) good = lower_array_borrow(f, b, &args[0]);
        else if (cell != UINT32_MAX || state.id) {
            /* A handler that can observe the old binding keeps its snapshot
             * until both the edit and the read-back have succeeded. */
            uint32_t handler = lower_recovery_handler(c, f->source, b);
            preserve = handler && cell != UINT32_MAX && lower_block_state_parameter(f, handler, cell);
            if (!preserve && type == XR_LIR_ARRAY && cell != UINT32_MAX && xr_lir_array_holdable(element) &&
                lower_task_recovered(f)) {
                good = lower_array_held_write(f, b, args, 0, count, operation == XR_LIR_ARRAY_OP_PUSH,
                    &f->current[cell]);
                xr_free(args);
                return good;
            }
            good = lower_array_read(f, b, args[0], &args[0]);
            if (good && type != XR_LIR_ARRAY && lower_task_recovered(f))
                good = lower_fail_runtime_forward(f, b, args, count);
            XrLirInstruction construct = {.op = XR_LIR_CELL_NEW, .type = XR_LIR_ARRAY_CELL,
                .operands = args, .operand_count = 1, .source = lower_source(c)};
            XrLirValue binding = {0};
            if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &construct, &binding)) &&
                lower_fail_runtime_forward(f, b, args, count);
            if (good && !preserve && (type == XR_LIR_ARRAY || state.id)) {
                XrLirInstruction drop = {.op = XR_LIR_ARRAY_DROP, .type = XR_LIR_UNIT,
                    .operands = args, .operand_count = 1, .source = lower_source(c)};
                good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &drop));
            }
            args[0] = binding;
        } else if (type != XR_LIR_ARRAY_CELL && type != XR_LIR_ARRAY_REF)
            good = lower_unsupported(c, "Array mutation without a mutable binding");
    }
    if (good) {
        XrLirStatus query = mutation ? xr_lir_array_mutator(c->module,
            element, lower_value_type(f, args[0]), operation, &intrinsic) :
            xr_lir_array_operation(c->module, element, operation, &intrinsic);
        /* A missing intrinsic row is a capability gap. Finishing the partially
         * lowered block instead would diagnose a missing terminator. */
        if (query == XR_LIR_UNSUPPORTED && element == XR_LIR_RUNE)
            good = lower_unsupported(c, "Array<rune> operation");
        else if (query == XR_LIR_UNSUPPORTED && operation == XR_LIR_ARRAY_OP_WITH_CAPACITY)
            good = lower_unsupported(c, "Array.withCapacity for an inline element");
        else if (query == XR_LIR_UNSUPPORTED && operation == XR_LIR_ARRAY_OP_REPEAT)
            good = lower_unsupported(c, "Array repetition for this element");
        else if (query == XR_LIR_UNSUPPORTED && operation == XR_LIR_ARRAY_OP_RESERVE)
            good = lower_unsupported(c, "Array.reserve for this element");
        else if (query == XR_LIR_UNSUPPORTED && operation == XR_LIR_ARRAY_OP_SET)
            good = lower_unsupported(c, "indexed assignment for this Array element");
        else good = lower_build(c, query);
    }
    if (good && op == f->checked_empty_array) {
        xr_free(args);
        return lower_checked_empty_array(f, b, result, lower_array_element(c, array), intrinsic);
    }
    XrLirInstruction call = {.op = XR_LIR_CALL_INTRINSIC, .type = lower_type(c, op->type),
        .intrinsic = intrinsic, .operands = args, .operand_count = count, .source = lower_source(c)};
    if (good) good = lower_build(c, call.type == XR_LIR_UNIT
        ? xr_lir_emit_effect(c->module, f->blocks[b], &call)
        : xr_lir_emit_value(c->module, f->blocks[b], &call, &f->values[result]));
    if (good && mutation && (cell != UINT32_MAX || state.id)) {
        XrLirValue updated = {0};
        /* The update fails before the binding reads it back; its failure
         * edge's pad drops the temporary Cell. */
        good = lower_fail_runtime(f, b) && lower_array_read(f, b, args[0], &updated) &&
            lower_fail_runtime_forward(f, b, &updated, 1);
        if (good && state.id) {
            XrLirValue write_args[] = {state, updated};
            XrLirInstruction write = {.op = XR_LIR_STATE_WRITE, .type = XR_LIR_UNIT,
                .operands = write_args, .operand_count = 2, .source = lower_source(c)};
            good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &write));
            if (good && lower_task_recovered(f) && lower_fail_point_blocks(f))
                good = lower_fail_edge_forward(f, b, 0, &updated, 1);
            XrLirInstruction drop = {.op = XR_LIR_ARRAY_DROP, .type = XR_LIR_UNIT,
                .operands = &updated, .operand_count = 1, .source = lower_source(c)};
            if (good) good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &drop));
        } else if (good) {
            if (preserve) {
                XrLirInstruction release = {.op = XR_LIR_ARRAY_DROP, .type = XR_LIR_UNIT,
                    .operands = &f->current[cell], .operand_count = 1, .source = lower_source(c)};
                good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &release));
            }
            f->current[cell] = updated;
        }
        XrLirInstruction drop = {.op = XR_LIR_ARRAY_CELL_DROP, .type = XR_LIR_UNIT,
            .operands = args, .operand_count = 1, .source = lower_source(c)};
        if (good) good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &drop));
    }
    xr_free(args);
    return good;
}
