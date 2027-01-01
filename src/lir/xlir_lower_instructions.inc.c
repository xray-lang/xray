/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_instructions.inc.c - Calls, module accesses and block bodies
 *
 * KEY CONCEPT:
 *   Emit instructions in source order while accounting for borrowed and owned values.
 */
static bool lower_array_borrow(LowerFunction *f, uint32_t b, XrLirValue *value) {
    Lower *c = f->owner;
    const XrLirValueData *input = &c->module->functions[f->function.id - 1].values[value->id - 1];
    XrLirType type = input->type;
    if (type == XR_LIR_ARRAY_REF) return true;
    XrLirInstruction borrow = {.op=XR_LIR_ARRAY_BORROW, .type=XR_LIR_ARRAY_REF,
        .operands=value, .operand_count=1, .source=lower_source(c)};
    XrLirValue output = {0};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &borrow, &output))) return false;
    *value = output;
    return true;
}

static bool lower_value_ref_borrow(LowerFunction *f, uint32_t b, XrLirType reference, XrLirValue *argument,
    XrLirValue *arguments, uint32_t count) {
    Lower *c = f->owner;
    const XrLirValueData *actual = &c->module->functions[f->function.id - 1].values[argument->id - 1];
    if (actual->type == reference) return true;
    if (actual->type != XR_LIR_STATE_REF || !actual->state_reference.mutable ||
        actual->state_reference.payload != xr_lir_value_ref_payload(c->module, reference))
        return lower_unsupported(c, "ref requires the original mutable State binding");
    XrLirValue state = *argument;
    XrLirInstruction borrow = {.op=XR_LIR_VALUE_REF_STATE, .type=reference,
        .operands=&state, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &borrow, argument)) &&
        lower_fail_runtime_forward(f, b, arguments, count);
}

static bool lower_map_borrow(LowerFunction *f, uint32_t b, XrLirValue *value) {
    Lower *c = f->owner;
    XrLirType type = c->module->functions[f->function.id - 1].values[value->id - 1].type;
    if (type == XR_LIR_MAP_STRING_I64_REF) return true;
    XrLirInstruction borrow = {.op=XR_LIR_MAP_BORROW, .type=XR_LIR_MAP_STRING_I64_REF,
        .operands=value, .operand_count=1, .source=lower_source(c)};
    XrLirValue output = {0};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &borrow, &output))) return false;
    *value = output; return true;
}

/* The type that argument A of a call reaches: of the function CALLEE, or of a
 * function value of type SIGNATURE. */
static XrLirType lower_call_formal(const Lower *c, XrLirFunction callee, XrLirType signature, uint32_t a) {
    if (!signature) return c->module->functions[callee.id - 1].parameter_types[a];
    XrLirCallableType type;
    XR_CHECK(xr_lir_callable_type_view(c->module, signature, &type) == XR_LIR_OK && a < type.parameter_count,
        "a call through a value passes what its signature names");
    return type.parameters[a].type;
}
/* A binding with a carrier of its own lends that carrier's reference. */
static bool lower_borrow(LowerFunction *f, uint32_t b, XrLirType formal, XrLirValue *argument) {
    switch (formal) {
    case XR_LIR_ARRAY_REF: return lower_array_borrow(f, b, argument);
    case XR_LIR_MAP_STRING_I64_REF: return lower_map_borrow(f, b, argument);
    case XR_LIR_STRING_REF: return lower_string_borrow(f, b, argument);
    default: return true;
    }
}

/* A function of no parameters whose whole body returns one String literal,
 * which is the shape of a literal parameter default. Its result is a fresh
 * owner of that literal, exactly what the literal itself produces. */
static bool lower_literal_thunk(const Lower *c, uint32_t callee, uint32_t *literal) {
    if (!c->source || callee >= c->source->function_count || !c->source->declarations) return false;
    const XrXirFunction *body = &c->source->functions[callee];
    if (body->parameter_count || body->result != XR_XIR_STRING || body->block_count != 1 ||
        body->instruction_count != 2 || !body->blocks || !body->instructions ||
        body->blocks[0].first || body->blocks[0].count != 2 ||
        lower_hidden_state(c, callee) || lower_core_builtin(c, callee)) return false;
    const XrXirInstruction *value = &body->instructions[0], *ret = &body->instructions[1];
    if (value->op != XR_XIR_CONST_STRING || ret->op != XR_XIR_RETURN || ret->args[0] != 0 ||
        value->immediate < 0 || (uint64_t)value->immediate >= c->source->declarations->literal_count) return false;
    *literal = (uint32_t)value->immediate;
    return true;
}

/* One PRINT writes the whole line. A value without a PRINT format first
 * becomes its display String, which PRINT borrows like any other String. */
static bool lower_print(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    XrLirValue *operands = lower_alloc(c, op->args[1], sizeof(*operands));
    if (!operands) return false;
    bool good = true;
    for (uint32_t a = 0; a < op->args[1] && good; ++a) {
        uint32_t value = f->source->operands[op->args[0] + a];
        good = lower_value(f, value, &operands[a]);
        if (!good) break;
        XrXirType type = xr_xir_operand_type(f->source, value);
        if (lower_widen_for_text(type)) good = lower_widen_integer(f, b, &operands[a]);
        else if (!xr_xir_type_prints_directly(type)) {
            XrLirValue text = {0};
            good = lower_display(f, b, operands[a], &text);
            operands[a] = text;
        }
    }
    XrLirInstruction print = {.op=XR_LIR_PRINT, .type=XR_LIR_UNIT,
        .operands=operands, .operand_count=op->args[1], .source=lower_source(c)};
    good = good && lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &print));
    xr_free(operands);
    return good;
}

static bool lower_native_call(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    XrLirValue arguments[XR_NATIVE_ENTRY_PARAMETERS];
    for (uint32_t p = 0; p < op->args[1]; ++p)
        if (!lower_value(f, f->source->operands[op->args[0] + p], &arguments[p])) return false;
    XrLirInstruction call = {.op=XR_LIR_CALL_NATIVE, .type=lower_type(c, op->type), .operands=arguments,
        .operand_count=op->args[1], .source=lower_source_at(c,true),
        .bits=c->source->declarations->functions[op->immediate].native_callable};
    return lower_build(c, call.type == XR_LIR_UNIT ? xr_lir_emit_effect(c->module, f->blocks[b], &call) :
        xr_lir_emit_value(c->module, f->blocks[b], &call, &f->values[f->source->parameter_count + i]));
}

/* The selected entry can be an adapter. Its declaration supplies the same
 * suspension contract to a spawn as to an ordinary call. */
static bool lower_spawn_bits(Lower *c, const XrXirInstruction *op, XrLirInstruction *call) {
    const XrLirFunction worker = call->callee;
    if (worker.module != c->module || !worker.id || worker.id > c->module->function_count) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid task worker");
        return false;
    }
    XrLirLiteral name = {0};
    if (xr_xir_spawn_name(op)) {
        const XrXirLiteral *text = &c->source->declarations->literals[xr_xir_spawn_name(op) - 1];
        if (!lower_build(c, xr_lir_add_literal(c->module, text->bytes, text->length, &name))) return false;
    }
    call->bits = (uint64_t)name.id << XR_LIR_GO_NAME_SHIFT |
        (c->module->functions[worker.id - 1].may_suspend ? XR_LIR_GO_MAY_SUSPEND : XR_LIR_GO_SYNC) |
        (xr_xir_op_is_main_spawn(op->op) ? XR_LIR_GO_MAIN : 0) |
        (xr_xir_op_is_background_spawn(op->op) ? XR_LIR_GO_BACKGROUND : 0) |
        (xr_xir_op_is_pinned_spawn(op->op) ? XR_LIR_GO_PINNED : 0) |
        (xr_xir_type_is_thread(c->source->types, op->type) ? XR_LIR_GO_THREAD : 0);
    return true;
}

static bool lower_call(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    if (op->args[0] > f->source->operand_count ||
        op->args[1] > f->source->operand_count - op->args[0]) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked call argument range");
        return false;
    }
    XrLirTaskGather gather;
    if (lower_task_gather(c, op, &gather)) {
        XrLirValue tasks={0};
        if (!lower_value(f,f->source->operands[op->args[0]],&tasks)) return false;
        const XrLirInstruction begin={.op=XR_LIR_TASK_GATHER,.bits=gather,.type=lower_type(c,op->type),
            .operands=&tasks,.operand_count=1,.source=lower_source(c)};
        return lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&begin,&f->values[f->source->parameter_count+i]));
    }
    if (op->op == XR_XIR_PRINT) return lower_print(f, b, op);
    if (op->op == XR_XIR_CALL && lower_native_direct(c, (uint32_t)op->immediate)) return lower_native_call(f, b, i);
    const LowerClassCall *method = lower_class_call(c,c->function,i);
    uint32_t thunk = 0;
    if (op->op == XR_XIR_CALL && !method && !op->args[1] && op->type == XR_XIR_STRING &&
        lower_literal_thunk(c, (uint32_t)op->immediate, &thunk)) {
        const XrXirLiteral *input = &c->source->declarations->literals[thunk];
        XrLirLiteral literal = {0};
        if (!lower_build(c, xr_lir_add_literal(c->module, input->bytes, input->length, &literal))) return false;
        XrLirInstruction owned = {.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
            .bits=literal.id, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &owned,
            &f->values[f->source->parameter_count + i]));
    }
    uint32_t reference = op->op == XR_XIR_CALL_INDIRECT && !method ?
        lower_direct_binding(c, f->source, (uint32_t)op->immediate) : 0;
    bool indirect = op->op == XR_XIR_CALL_INDIRECT && !method && !reference;
    bool spawn = xr_xir_op_is_spawn(op->op);
    bool scoped = xr_xir_op_is_scoped_spawn(op->op);
    bool direct = op->op == XR_XIR_CALL || spawn || method || reference;
    uint32_t callee_index = method ? method->callee - 1 :
        (uint32_t)(reference ? f->source->instructions[reference - 1].immediate : op->immediate);
    uint32_t parameters = op->args[1] + (method ? 1u : 0u);
    XrLirFunction selected = direct ? c->functions[callee_index] : (XrLirFunction){0};
    uint32_t hidden = direct && !spawn ? lower_hidden_state(c,callee_index) : 0;
    if (method && !lower_class_dispatch(f, &c->class_calls[c->function].calls[i], op, &selected, &hidden)) return false;
    if (hidden > UINT32_MAX - parameters) return lower_unsupported(c, "module argument count");
    if (indirect && parameters == UINT32_MAX) return lower_unsupported(c, "indirect argument count");
    uint32_t count = parameters + hidden + indirect;
    const uint32_t first = lower_keeps(c, op);
    XrLirValue *taken = lower_alloc(c, (size_t)count + first, sizeof(*taken)), *arguments = lower_values_after(taken, first);
    if (count + first && !taken)
        return false;
    bool good = true;
    if (method) good = lower_value(f,method->receiver,&arguments[0]);
    else if (indirect) good = lower_value(f, (uint32_t)op->immediate, &arguments[0]);
    for (uint32_t a = 0; good && a < op->args[1]; ++a)
        good = lower_value(f, lower_operand_at(f->source, op, a), &arguments[a + (indirect || method)]);
    const XrLirType signature = good && indirect ? lower_value_type(f, arguments[0]) : XR_LIR_TYPE_INVALID;
    for (uint32_t a = 0; !spawn && a < parameters && good; ++a)
        good = lower_borrow(f, b, lower_call_formal(c, selected, signature, a), &arguments[a + indirect]);
    if (good && (method || indirect || spawn || lower_direct_call(c, c->function, i)))
        good = lower_consuming_call(f, b, op, method, arguments, count, &selected);
    if (hidden && good) {
        arguments[parameters] = f->state;
        if (!f->state.id) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "stateful call lacks its execution capability");
            good = false;
        }
    }
    for (uint32_t a = 0; !spawn && a < parameters && good; ++a) {
        const XrLirType formal = lower_call_formal(c, selected, signature, a);
        if (xr_lir_value_ref_payload(c->module, formal))
            good = lower_value_ref_borrow(f, b, formal, &arguments[a + indirect], arguments, count);
    }
    if (good && spawn && lower_task_adapts(c, op)) {
        good = lower_task_arguments(f, b, op, arguments);
        selected = *lower_task_worker(c, op);
    }
    if (good && first) good = lower_keeper_new(f, b, callee_index, &taken[0]);
    XrLirInstruction call = {
        .op = scoped ? XR_LIR_SCOPED_GO : spawn ? XR_LIR_GO : indirect ? XR_LIR_CALL_INDIRECT : XR_LIR_CALL,
        .type = lower_type(c, op->type),
        .operands = taken,
        .operand_count = first + count,
        .source = lower_source(c),
        .bits = indirect ? lower_call_wait(c, f->source, op) : 0,
        .callee = indirect ? (XrLirFunction){0} : selected};
    if (good && spawn) good = lower_spawn_bits(c, op, &call);
    if (op->op == XR_XIR_CALL && c->library_call.id && !hidden && callee_index == c->library.function)
        call.callee = c->library_call;
    if (op->op == XR_XIR_CALL && lower_core_assertion(c, (uint32_t)op->immediate)) {
        call.op = XR_LIR_ASSERT_CONDITION;
        call.callee = (XrLirFunction){0};
    }
    if (direct && call.op == XR_LIR_CALL) call.source = lower_source_at(c,true);
    uint32_t returned;
    if (good && op->op == XR_XIR_CALL && !method && !hidden &&
        call.op == XR_LIR_CALL && call.type == XR_LIR_STRING &&
        lower_returned_string_argument(c, callee_index, &call, &returned)) {
        f->values[f->source->parameter_count + i] = arguments[returned];
        xr_free(taken);
        return true;
    }
    if (good)
        good = lower_build(c, call.type == XR_LIR_UNIT
                                  ? xr_lir_emit_effect(c->module, f->blocks[b], &call)
                                  : xr_lir_emit_value(c->module, f->blocks[b], &call,
                                                      &f->values[f->source->parameter_count + i]));
    if (good && lower_fail_call(f, b, &call))
        good = lower_fail_edge(f, b, xr_lir_block_owner_type(c->module, call.type) ?
            f->values[f->source->parameter_count + i].id : 0);
    xr_free(taken);
    return good;
}

/* A reference to an Array, a Map or a String has a form of its own to read or
 * write the whole value behind it. */
static bool lower_reference_access(Lower *c, XrLirType reference, bool read, XrLirInstruction *access) {
    if (reference == XR_LIR_ARRAY_REF) access->op = read ? XR_LIR_ARRAY_REF_READ : XR_LIR_ARRAY_REF_WRITE;
    if (reference == XR_LIR_MAP_STRING_I64_REF) access->op = read ? XR_LIR_MAP_REF_READ : XR_LIR_MAP_REF_WRITE;
    if (reference != XR_LIR_STRING_REF) return true;
    access->op = XR_LIR_CALL_INTRINSIC;
    return lower_build(c, xr_lir_string_operation(c->module, read ? XR_LIR_STRING_OP_READ_REF : XR_LIR_STRING_OP_WRITE_REF,
        &access->intrinsic));
}
static bool lower_read_takes(const LowerFunction *, uint32_t, uint32_t);
static bool lower_storage_make(LowerFunction *, uint32_t, const XrXirInstruction *, XrLirType);
static XrLirType lower_storage_type(const LowerFunction *, const XrXirInstruction *);
/* A place through which the slot gets its first value stands for nothing. */
static bool lower_slot_place(LowerFunction *f, uint32_t b, const XrXirInstruction *op, uint32_t result) {
    Lower *c = f->owner;
    uint32_t slot = (uint32_t)op->immediate;
    if (c->slot_places[slot] == result &&
        c->initializer_owner[c->function] == c->source->declarations->slots[slot].module) return true;
    XrLirInstruction reference = {.op=XR_LIR_STATE_REFERENCE, .type=XR_LIR_STATE_REF, .bits=c->state_slots[slot],
        .operands=&f->state, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &reference, &f->values[result]));
}
static bool lower_slot_initialize(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    uint32_t slot = lower_module_slot(c, c->function, op->args[0]);
    const XrXirSlot *declared = &c->source->declarations->slots[slot];
    XrLirValue args[2] = {f->state, {0}}, reference = {0};
    if (declared->type != XR_XIR_UNIT && !lower_stored_owner(f, b, op, 1, &args[1])) return false;
    XrLirInstruction initialize = {.op=declared->mutable ? XR_LIR_STATE_CONSTRUCT : XR_LIR_STATE_INITIALIZE,
        .type=declared->mutable ? XR_LIR_STATE_REF : XR_LIR_UNIT, .bits=c->state_slots[slot],
        .operands=args, .operand_count=declared->type == XR_XIR_UNIT ? 1u : 2u, .source=lower_source(c)};
    XrLirInstruction publish = {.op=XR_LIR_STATE_PUBLISH, .type=XR_LIR_UNIT,
        .operands=&reference, .operand_count=1, .source=initialize.source};
    return lower_build(c, declared->mutable ?
            xr_lir_emit_value(c->module, f->blocks[b], &initialize, &reference) :
            xr_lir_emit_effect(c->module, f->blocks[b], &initialize)) &&
        lower_stored_release(f, b, op, args[1]) &&
        (!declared->mutable || lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &publish)));
}
static bool lower_module_operation(LowerFunction *f, uint32_t b, uint32_t i, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    uint32_t result = f->source->parameter_count + i;
    *handled = op->op == XR_XIR_SLOT_PLACE || op->op == XR_XIR_PLACE_INIT;
    if (*handled) return op->op == XR_XIR_SLOT_PLACE ? lower_slot_place(f, b, op, result) :
        lower_slot_initialize(f, b, op);
    bool create = op->op == XR_XIR_LOCAL_NEW, read = lower_state_read(f->source, op),
        write = lower_state_write(f->source, op);
    if (!create && !read && !write) return true;
    if (lower_boxed_operation(c, f->source, op)) {
        *handled = create;
        return !create || lower_storage_make(f, b, op, lower_owned_cell_type(c, op->type));
    }
    if (lower_lent_reference(c, f->source, op)) {
        *handled = true;
        XrLirValue arguments[2] = {{0}};
        if (!lower_value(f, op->args[0], &arguments[0]) ||
            (!read && !lower_value(f, op->args[1], &arguments[1]))) return false;
        if (lower_fixed_stays(f, i, arguments[0], arguments[1])) return true;
        XrLirInstruction access = {.op=read ? XR_LIR_CELL_READ : XR_LIR_CELL_WRITE,
            .type=lower_type(c, op->type), .operands=arguments, .operand_count=read ? 1u : 2u,
            .source=lower_source(c)};
        return lower_build(c, read ? xr_lir_emit_value(c->module, f->blocks[b], &access, &f->values[result]) :
            xr_lir_emit_effect(c->module, f->blocks[b], &access));
    }
    uint32_t slot = create ? UINT32_MAX : lower_module_slot(c, c->function, op->args[0]);
    if (slot == UINT32_MAX && lower_unit_cell_access(c, f->source, op)) {
        *handled = true;
        return true;
    }
    bool managed = lower_managed_storage(f, op);
    if (slot == UINT32_MAX && !managed) return true;
    *handled = true;
    XrLirValue args[2] = {{0}};
    XrLirInstruction instruction = {.type = lower_type(c, op->type), .operands = args,
        .operand_count = write ? 2u : 1u, .source = lower_source(c)};
    if (slot != UINT32_MAX) {
        XrXirType payload = c->source->declarations->slots[slot].type;
        instruction.op = read ? XR_LIR_STATE_READ : XR_LIR_STATE_WRITE;
        if (!lower_value(f, op->args[0], &args[0])) return false;
        if (write && payload != XR_XIR_UNIT &&
            !lower_stored_owner(f, b, op, 1, &args[1])) return false;
        if (payload == XR_XIR_UNIT) instruction.operand_count = 1;
    } else if (create) {
        return lower_storage_make(f, b, op, lower_storage_type(f, op));
    } else {
        instruction.op = read && lower_read_takes(f, b, i) ? XR_LIR_CELL_TAKE : read ? XR_LIR_CELL_READ : XR_LIR_CELL_WRITE;
        if (!lower_value(f, op->args[0], &args[0]) || (write && !lower_stored_owner(f, b, op, 1, &args[1]))) return false;
        if (!lower_reference_access(c, lower_value_type(f, args[0]), read, &instruction)) return false;
    }
    if (!lower_build(c, instruction.type == XR_LIR_UNIT
        ? xr_lir_emit_effect(c->module, f->blocks[b], &instruction)
        : xr_lir_emit_value(c->module, f->blocks[b], &instruction, &f->values[result]))) return false;
    return lower_stored_release(f, b, op, args[1]);
}

static bool lower_release(LowerFunction *, uint32_t, uint32_t);
static bool lower_release_owner(LowerFunction *, uint32_t, uint32_t, bool);
#include "xlir_lower_string.inc.c"
static bool lower_fail_runtime_forward(LowerFunction *, uint32_t, XrLirValue *, uint32_t);
#include "xlir_lower_release.inc.c"
#include "xlir_lower_array.inc.c"
#include "xlir_lower_map.inc.c"
#include "xlir_lower_thread.inc.c"
#include "xlir_lower_paths.inc.c"
#include "xlir_lower_view.inc.c"

static bool lower_body_cell(LowerFunction *f,uint32_t block,uint32_t cell,uint32_t *position) {
    Lower *c=f->owner;
    uint32_t predecessor=lower_invoke_failure_predecessor(c,f->source,block);
    if (lower_block_state_parameter(f,block,cell))
        return lower_build(c,xr_lir_block_parameter(c->module,f->blocks[block],(*position)++,
            &f->current[cell]));
    /* The Checked invoke predecessor dominates its exclusive landing.
     * Plain values in the landing can still reuse that dominating SSA value. */
    XR_DCHECK(f->next[predecessor-1]<f->next[block], "the invoke precedes its exclusive landing");
    XrLirValue state=f->states[(size_t)(predecessor-1)*f->cell_count+cell];
    if (!state.id || xr_lir_block_owner_type(c->module,f->cell_types[cell]))
        return lower_unsupported(c,lower_optional_error_predecessor(c,block) ?
            "non-scalar state across an optional error successor" : "non-scalar state across a catch predecessor");
    f->current[cell]=state;
    return true;
}

static bool lower_invoke_forward(LowerFunction *, uint32_t, uint32_t, XrLirValue, XrLirEdge *);
/* A query makes no owner. One of two edges leaves an owner that this way gave
 * up without a value, and the block made for that edge supplies an empty one. */
typedef enum { LOWER_EDGE_QUERY, LOWER_EDGE_WHOLE, LOWER_EDGE_SPLIT } LowerEdgeForm;
static bool lower_edge_arguments(LowerFunction *, uint32_t from, uint32_t target, XrLirEdge *, LowerEdgeForm);
#include "xlir_lower_generator.inc.c"

static bool lower_buffer_pointer_instruction(LowerFunction *f, uint32_t block, uint32_t index, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[index];
    XrLirOp operation = lower_buffer_pointer_operation(op->op);
    *handled = operation != XR_LIR_OP_INVALID;
    if (!*handled) return true;

    bool writes = operation == XR_LIR_BUFFER_PTR_STORE || operation == XR_LIR_BUFFER_PTR_COPY;
    uint32_t count = writes ? 3u : operation == XR_LIR_BUFFER_PTR_READONLY ? 1u : 2u;
    const uint32_t *inputs = xr_xir_op_uses_operand_table(op->op) ? f->source->operands + op->args[0] : op->args;
    XrLirValue operands[3] = {{0}};
    for (uint32_t n = 0; n < count; ++n)
        if (!lower_value(f, inputs[n], &operands[n])) return false;
    const XrLirInstruction instruction = {.op=operation,.type=lower_type(c, op->type),.operands=operands,
        .operand_count=count,.source=lower_source(c)};
    return lower_build(c, writes ? xr_lir_emit_effect(c->module, f->blocks[block], &instruction) :
        xr_lir_emit_value(c->module, f->blocks[block], &instruction, &f->values[f->source->parameter_count + index]));
}

static bool lower_emit_text_call(LowerFunction *f, uint32_t b, uint32_t origin, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *ref = &f->source->instructions[origin - 1];
    XrLirValue capture;
    if (!lower_value(f, f->source->operands[ref->args[0]], &capture)) return false;
    if (lower_value_type(f, capture) == XR_LIR_STRING_CELL && !lower_string_borrow(f, b, &capture)) return false;
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_STRING, .callee=c->functions[ref->immediate],
        .operands=&capture, .operand_count=1, .source=lower_call_point(c)};
    XrLirValue *result = &f->values[f->source->parameter_count + i];
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call, result))) return false;
    /* A synchronous callee can still return a cancellation. */
    return !lower_fail_call(f, b, &call) || lower_fail_edge(f, b, result->id);
}

/* `object.method` without a call: a closure that keeps the object. */
static bool lower_method_value(LowerFunction *f, uint32_t b, uint32_t i, uint32_t result) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    LowerClassCall *method = &c->class_calls[c->function].calls[i];
    XrLirFunction selected = c->functions[method->callee - 1];
    uint32_t hidden = lower_hidden_state(c, method->callee - 1);
    XrLirValue captures[2] = {{0}, f->state};
    if (!lower_class_dispatch(f, method, op, &selected, &hidden) || !lower_value(f, method->receiver, &captures[0])) return false;
    const bool heap = lower_heap_closure(c, c->function, i);
    XrLirInstruction reference = {.op=XR_LIR_FUNCTION_REF, .type=lower_type(c, op->type), .callee=selected,
        .operands=captures, .operand_count=heap ? 1 : 1 + hidden,
        .bits=heap ? XR_LIR_CLOSURE_OWNED : XR_LIR_CLOSURE_FRAME, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &reference, &f->values[result]));
}
/* Lowers instruction *AT of block B, or a run of them that forms one
 * operation; *AT is then the last one. */
static bool lower_body_instruction(LowerFunction *f, uint32_t b, uint32_t *at) {
    Lower *c = f->owner;
    const uint32_t *reference_plan = c->direct_refs ? c->direct_refs[c->function] : NULL;
    uint32_t i = *at;
    c->instruction = i;
    const XrXirInstruction *op = &f->source->instructions[i];
    if (op->op == XR_XIR_RELEASE) {
        const LowerByteLength *lengths = lower_byte_length_plan(c);
        uint32_t ends = lower_direct_release(reference_plan, f->source, i);
        bool made = (!lengths || !lengths[i].omit) && ends != UINT32_MAX;
        return !made || lower_release(f, b, ends);
    }
    if (reference_plan && reference_plan[i]) {
        if (op->op == XR_XIR_CALL_INDIRECT && !lower_emit_text_call(f, b, reference_plan[i], i)) return false;
        return true;
    }
    uint32_t result = f->source->parameter_count + i;
    if (lower_literal(f, result)) return true;
    if (lower_stores_copy(c, f->source, i)) return lower_value(f, op->args[0], &f->values[result]);
    if (op->op == XR_XIR_GENERATOR_NEW || op->op == XR_XIR_GENERATOR_YIELD) {
        if (!(op->op == XR_XIR_GENERATOR_NEW ? lower_generator_new(f, b, op, result) :
                lower_generator_yield(f, b, op))) return false;
        if (f->array_values && f->array_values[result] != UINT32_MAX)
            f->current[f->array_values[result]] = f->values[result];
        return true;
    }
    if (op->op == XR_XIR_CLASS_METHOD_REF)
        return lower_class_call(c, c->function, i) ? lower_method_value(f, b, i, result) :
            lower_class_direct(c, c->function, i) || lower_unsupported(c,xr_xir_op_name(op->op));
    if (op->op == XR_XIR_INVOKE_RESULT || op->op == XR_XIR_INVOKE_ERROR || op->op == XR_XIR_INVOKE_DISCARD) {
        bool discarded = lower_discard_received(f,b);
        if (discarded) {
            XrLirType type = lower_invoke_parameter(f,b);
            if (lower_managed_type(c,type)) {
                XrLirInstruction drop = {.op=lower_drop_operation(type), .type=XR_LIR_UNIT,
                    .operands=&f->values[result], .operand_count=1, .source=lower_source(c)};
                if (!lower_build(c,xr_lir_emit_effect(c->module,f->blocks[b],&drop))) return false;
            }
        }
        if (op->op == XR_XIR_INVOKE_RESULT && f->source->instructions[op->immediate].op == XR_XIR_TASK_AWAIT_RESULT) {
            XrLirValue task = {0}, observation = {0};
            XrLirType sum = lower_type(c, op->type), optional = XR_LIR_TYPE_INVALID;
            if (!lower_value(f, f->source->instructions[op->immediate].args[0], &task) ||
                !lower_build(c, xr_lir_nullable_type(c->module, sum, &optional))) return false;
            XrLirInstruction poll = {.op=XR_LIR_TASK_POLL, .type=optional, .source=lower_call_point(c),
                .operand_count=1, .operands=&task};
            XrXirType handle = xr_xir_operand_type(f->source, f->source->instructions[op->immediate].args[0]);
            XrXirType error = lower_task_error(c, handle);
            if (error != XR_XIR_NEVER) poll.bits = lower_type(c, error);
            /* A finished task always has its observation. */
            XrLirInstruction unwrap = {.op=XR_LIR_NULLABLE_UNWRAP, .type=sum, .source=lower_call_point(c),
                .operand_count=1, .operands=&observation, .bits=XR_LIR_UNWRAP_PRESENT};
            /* The poll is a failure point; its normal edge renames the
             * observation, which the result slot carries over it. */
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &poll, &f->values[result])) ||
                !lower_fail_runtime(f, b)) return false;
            observation = f->values[result];
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &unwrap, &f->values[result]))) return false;
        }
        /* A cleanup can run between the landing and the use of its value. */
        if (!discarded && op->op != XR_XIR_INVOKE_DISCARD && f->array_values && f->array_values[result] != UINT32_MAX)
            f->current[f->array_values[result]] = f->values[result];
        return true;
    }
    if (op->op == XR_XIR_ERROR_IS || op->op == XR_XIR_ERROR_NARROW || op->op == XR_XIR_ERROR_ERASE) {
        if (!lower_catch_value(f,b,op,&f->values[result])) return false;
        /* A member read from an error union has a state of its own. */
        if (f->array_values && f->array_values[result] != UINT32_MAX)
            f->current[f->array_values[result]] = f->values[result];
        return true;
    }
    bool handled;
    if (!lower_string_append(f, b, i, &handled)) return false;
    if (!handled && !lower_buffer_pointer_instruction(f, b, i, &handled)) return false;
    if (!handled && !lower_view_instruction(f, b, i, &handled)) return false;
    if (!handled && !lower_module_operation(f, b, i, &handled)) return false;
    if (!handled && !lower_path_instruction(f, b, i, &handled)) return false;
    if (!handled && !lower_object_instruction(f, b, i, &handled)) return false;
    if (!handled && !lower_map_instruction(f, b, i, &handled)) return false;
    if (!handled && !lower_array_instruction(f, b, i, &handled)) return false;
    if (!handled && !lower_thread_instruction(f, b, i, &handled)) return false;
    if (!handled && lower_binding_storage(f, op) && op->op == XR_XIR_LOCAL_NEW) {
        if (!lower_storage_make(f, b, op, lower_storage_type(f, op))) return false;
        handled = true;
    } else if (!handled && lower_binding_storage(f, op)) {
        XrLirValue arguments[2] = {{0}};
        bool read = lower_state_read(f->source, op);
        if (!lower_value(f, op->args[0], &arguments[0]) ||
            (!read && !lower_stored_owner(f, b, op, 1, &arguments[1]))) return false;
        XrLirType type = lower_type(c, op->type);
        bool take = read && lower_read_takes(f, b, i) && lower_managed_type(c, type);
        XrLirInstruction binding = {.op=take ? XR_LIR_CELL_TAKE : read ? XR_LIR_CELL_READ : XR_LIR_CELL_WRITE,
            .type=read ? type : XR_LIR_UNIT, .operands=arguments, .operand_count=read ? 1u : 2u, .source=lower_source(c)};
        if (!lower_build(c, read ? xr_lir_emit_value(c->module, f->blocks[b], &binding, &f->values[result]) :
            xr_lir_emit_effect(c->module, f->blocks[b], &binding)) ||
            !lower_stored_release(f, b, op, arguments[1])) return false;
        handled = true;
    }
    if (!handled && (xr_xir_op_is_binding(op->op) || lower_state_read(f->source, op) || lower_state_write(f->source, op))) {
        uint32_t cell = 0;
        if (!lower_cell_index(f, xr_xir_op_is_binding(op->op) ? result : op->args[0], &cell))
            return false;
        if (op->op == XR_XIR_LOCAL_UNINIT) {
            /* The Checked initialization proof allows SSA transport without an
             * initial value. A later write must supply any observed state. */
            f->current[cell] = (XrLirValue){0};
        } else if (lower_state_read(f->source, op)) {
            if (!f->current[cell].id) {
                lower_error(c, XR_LIR_VERIFY_ERROR, "Cell read has no SSA state");
                return false;
            }
            const bool managed = lower_managed_type(c, f->cell_types[cell]);
            if (lower_read_takes(f, b, i)) {
                /* A number stays where it was: the binding owns nothing that
                 * an edge behind it would have to tell apart. */
                f->values[result] = f->current[cell];
                if (managed) f->current[cell] = (XrLirValue){0};
            } else if (managed) {
                if (!lower_array_display_read(f, b, i, cell, result)) return false;
            } else f->values[result] = f->current[cell];
        } else {
            XrLirValue input = {0}, next = {0};
            uint32_t stored = op->args[xr_xir_op_is_binding(op->op) ? 0 : 1];
            if (!lower_value(f, stored, &input)) return false;
            if (lower_store_takes(f, op)) {
                if (!lower_taken_owner(f, b, stored, &next)) return false;
            } else if (lower_ends_behind(f, b, i, stored)) {
                /* The binding receives the owner instead of one more. */
                if (!lower_taken_owner(f, b, stored, &next)) return false;
                *lower_owner_slot(f, stored) = (XrLirValue){0};
            } else if (lower_managed_type(f->owner, f->cell_types[cell])) {
                /* The binding changes only after the new owner crossed
                 * the success edge. A landing still sees the old owner. */
                if (!lower_managed_copy(f, b, input, &next) ||
                    !lower_fail_runtime_forward(f, b, &next, 1)) return false;
            } else next = input;
            if (lower_state_write(f->source, op) && !lower_state_replace(f, b, cell,
                xr_xir_operand_type(f->source, stored), next)) return false;
            f->current[cell] = next;
        }
    } else if (!handled && op->op == XR_XIR_VALUE_TAKE) {
        if (!lower_taken_owner(f, b, op->args[0], &f->values[result])) return false;
    } else if (!handled && op->op >= XR_XIR_TASK_LOCAL_LOOKUP && op->op <= XR_XIR_TASK_LOCAL_POP) {
        bool lookup = op->op == XR_XIR_TASK_LOCAL_LOOKUP;
        uint32_t count = lookup ? 1u : op->op == XR_XIR_TASK_LOCAL_PUSH ? 2u : 0u;
        XrLirValue inputs[2];
        for(uint32_t a=0;a<count;++a) if(!lower_value(f,op->args[a],&inputs[a])) return false;
        XrLirInstruction access = {.op=lookup ? XR_LIR_TASK_LOCAL_LOOKUP :
            count ? XR_LIR_TASK_LOCAL_PUSH : XR_LIR_TASK_LOCAL_POP,.type=lower_type(c,op->type),
            .operands=count?inputs:NULL,.operand_count=count,.source=lower_source(c)};
        if (!lower_build(c,lookup ? xr_lir_emit_value(c->module,f->blocks[b],&access,&f->values[result]) :
            xr_lir_emit_effect(c->module,f->blocks[b],&access))) return false;
    } else if (!handled && !lower_unwind_instruction(f, b, i, &handled)) {
        return false;
    } else if (!handled && op->op == XR_XIR_CONTEXT_CAPTURE) {
        XrLirInstruction capture = {.op=XR_LIR_CONTEXT_CAPTURE,.type=XR_LIR_I64,.source=lower_source(c)};
        if (!lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&capture,&f->values[result]))) return false;
    } else if (!handled && op->op == XR_XIR_CONTEXT_SPREAD) {
        XrLirValue input;
        if (!lower_value(f,op->args[0],&input)) return false;
        XrLirInstruction spread = {.op=XR_LIR_CONTEXT_SPREAD,.type=XR_LIR_UNIT,.operands=&input,.operand_count=1,
            .source=lower_source(c)};
        if (!lower_build(c,xr_lir_emit_effect(c->module,f->blocks[b],&spread))) return false;
    } else if (!handled && op->op == XR_XIR_WEAK_UPGRADE) {
        XrLirValue weak;
        if (!lower_value(f, op->args[0], &weak)) return false;
        XrLirInstruction upgrade = {.op=XR_LIR_WEAK_UPGRADE, .type=lower_type(c, op->type), .operands=&weak,
            .operand_count=1, .source=lower_source(c)};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &upgrade, &f->values[result]))) return false;
    } else if (!handled && op->op == XR_XIR_TASK_QUERY) {
        XrLirInstruction query = {.op=XR_LIR_TASK_QUERY, .type=XR_LIR_I1,
            .bits=(uint64_t)op->immediate, .source=lower_call_point(c)};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &query, &f->values[result]))) return false;
    } else if (!handled && op->op == XR_XIR_TASK_POLL) {
        XrLirValue task;
        if (!lower_value(f, op->args[0], &task)) return false;
        XrLirInstruction poll = {.op=XR_LIR_TASK_POLL, .type=lower_type(c, op->type),
            .operands=&task, .operand_count=1, .source=lower_call_point(c)};
        XrXirType error = lower_task_error(c, xr_xir_operand_type(f->source, op->args[0]));
        if (error != XR_XIR_NEVER) poll.bits = lower_type(c, error);
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &poll, &f->values[result]))) return false;
    } else if (!handled && op->op == XR_XIR_TASK_TIMEOUT) {
        XrLirValue inputs[2];
        if (!lower_value(f, op->args[0], &inputs[0]) || !lower_value(f, op->args[1], &inputs[1])) return false;
        XrLirInstruction wait = {.op=XR_LIR_TASK_TIMEOUT, .type=XR_LIR_I1,
            .operands=inputs, .operand_count=2, .source=lower_source_at(c, true)};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &wait, &f->values[result]))) return false;
    } else if (!handled && op->op == XR_XIR_TASK_CANCEL) {
        XrLirValue task;
        if (!lower_value(f, op->args[0], &task)) return false;
        XrLirInstruction cancel = {.op=XR_LIR_TASK_CANCEL, .type=XR_LIR_UNIT,
            .operands=&task, .operand_count=1, .source=lower_source(c)};
        if (!lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &cancel))) return false;
    } else if (!handled && op->op == XR_XIR_SCOPE_BEGIN) {
        XrLirInstruction begin = {.op = XR_LIR_SCOPE_BEGIN, .type = XR_LIR_TASK_GROUP,
            .bits = op->immediate != 0, .source = lower_source(c)};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &begin, &f->values[result]))) return false;
    } else if (!handled && (xr_xir_op_is_spawn(op->op) || op->op == XR_XIR_CALL || op->op == XR_XIR_PRINT || op->op == XR_XIR_CALL_INDIRECT)) {
        if (!lower_call(f, b, i)) return false;
    } else if (!handled && !lower_emit_scalar(f, b, i)) return false;
    if (!lower_fail_runtime(f, b)) return false;
    /* A timer may be shortened to this action's remaining budget. Check
     * immediately on normal resume, before any more guest instructions. */
    if (f->deadline_checks && lower_sleep_call(c->source, op) && !lower_deadline_check(f, b)) return false;
    if (f->array_values && f->array_values[result] != UINT32_MAX) {
        uint32_t cell = f->array_values[result];
        f->current[cell] = f->values[result];
    }
    return true;
}

static bool lower_body(LowerFunction *f, uint32_t b) {
    Lower *c = f->owner;
    XR_DCHECK(f->reachable[b] && f->blocks[b].id, "only created reachable blocks receive bodies");
    const XrXirBlock *block = &f->source->blocks[b];
    c->block = b;
    c->instruction = block->first;
    if (f->unwind.resumed && f->unwind.resumed[b] && !lower_unwind_effect(f, b, XR_LIR_UNWIND_END, NULL, 0)) return false;
    uint32_t position = f->phis[b] + (lower_invoke_parameter(f,b) != XR_LIR_TYPE_INVALID);
    if (f->cell_count)
        memset(f->current, 0, (size_t) f->cell_count * sizeof(*f->current));
    lower_view_loans_enter(f, b, false);
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (f->live[(size_t) b * f->cell_count + cell] &&
            !lower_body_cell(f,b,cell,&position))
            return false;
    for (uint32_t p = 0; p < f->phis[b]; ++p) {
        uint32_t value = f->source->parameter_count + block->first + p;
        if (f->array_values && f->array_values[value] != UINT32_MAX)
            f->current[f->array_values[value]] = f->values[value];
    }
    if (!b && f->array_values)
        for (uint32_t p = 0; p < f->source->parameter_count; ++p)
            if (f->array_values[p] != UINT32_MAX) f->current[f->array_values[p]] = f->values[p];
    uint32_t first = block->first + f->phis[b] + lower_optional_error_join(c,b);
    for (uint32_t i = first; i < block->first + block->count - 1; ++i) {
        const XrXirInstruction *op = &f->source->instructions[i];
        bool lends = lower_lends(f, op);
        c->instruction = i;
        if (!lower_parts_open(f, b, op) || (lends && !lower_loans_open(f, b, op)) ||
            !lower_view_loan_open(f, b, op)) return false;
        uint32_t made = c->module->functions[f->function.id - 1].value_count;
        if (!lower_body_instruction(f, b, &i) || !lower_temporaries_end(f, b, made) ||
            (lends && !lower_loans_close(f, b, op, false)) || !lower_parts_close(f, b, op) ||
            !lower_view_loans_close(f, b, (uint32_t)(op - f->source->instructions), i)) return false;
    }
    /* The absent value replaces this error, so no merge behind the landing takes it. */
    if (lower_optional_error_predecessor(c, b) && lower_managed_type(c, lower_invoke_parameter(f, b)) &&
        !lower_release_owner(f, b, f->source->parameter_count + block->first, false)) return false;
    if (f->cell_count)
        memcpy(&f->states[(size_t) b * f->cell_count], f->current,
               (size_t) f->cell_count * sizeof(*f->current));
    return true;
}
