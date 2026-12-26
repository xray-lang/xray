/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_ref_entries.inc.c - Closures that capture what a caller lent
 *
 * KEY CONCEPT:
 *   A `ref` formal is the address of a place of the caller. A closure shares a
 *   variable with its creator through a Cell or a hidden object, and neither
 *   can stand at that address. A function whose closures capture such a formal
 *   therefore has two parts. Its body takes the shared variable as a formal.
 *   Its entry, which callers name, moves the contents of the lent place into a
 *   new variable, calls the body, and moves the contents back on every way out:
 *   a return, a thrown error and a cancellation.
 *   No program can tell. While a place is lent, the borrow check refuses every
 *   other use of it, and a panic ends the program.
 */

/* An entry, or one way through it. The arrays go by formal. */
typedef struct LowerRefEntry {
    Lower *owner;
    XrLirFunction function;
    uint32_t index, count;
    XrLirValue *formals;
    XrLirValue *arguments; /* what the body receives */
    XrLirValue *variables; /* what the entry made, under the names of the current block */
} LowerRefEntry;

static XrLirType lower_ref_value_type(const LowerRefEntry *e, XrLirValue value) {
    return e->owner->module->functions[e->function.id - 1].values[value.id - 1].type;
}
static bool lower_ref_owned(const LowerRefEntry *e, XrLirValue value) {
    return xr_lir_block_owner_type(e->owner->module, lower_ref_value_type(e, value));
}
static bool lower_ref_drop(const LowerRefEntry *e, XrLirBlock block, XrLirValue value) {
    return !lower_ref_owned(e, value) || lower_path_effect(e->owner, block, (XrLirInstruction){
        .op=lower_drop_operation(lower_ref_value_type(e, value)), .operands=&value, .operand_count=1});
}
static bool lower_ref_store(const LowerRefEntry *e, XrLirBlock block, uint32_t p, XrLirValue value) {
    XrLirValue operands[2] = {e->formals[p], value};
    XrLirInstruction write = {.op=XR_LIR_CELL_WRITE, .operands=operands, .operand_count=2};
    return lower_reference_access(e->owner, lower_ref_value_type(e, e->formals[p]), false, &write) &&
        lower_path_effect(e->owner, block, write) && lower_ref_drop(e, block, value);
}

/* Moves the contents of the place behind formal P into a new variable. */
static bool lower_ref_take(LowerRefEntry *e, XrLirBlock block, uint32_t p) {
    Lower *c = e->owner;
    XrXirType contents = xr_xir_cell_element(c->source->types, c->source->functions[e->index].parameters[p]);
    XrLirType type = lower_type(c, contents);
    XrLirValue value = {0}, empty = {0};
    XrLirInstruction read = {.op=XR_LIR_CELL_READ, .type=type, .operands=&e->formals[p], .operand_count=1};
    if (!lower_reference_access(c, lower_ref_value_type(e, e->formals[p]), true, &read) ||
        !lower_path_value(c, block, read, &value)) return false;
    /* A second owner in the lent place would make the first edit copy an Array,
     * a Map or a String. A function and an object are never copied. */
    if (lower_ref_owned(e, value) && !xr_lir_function_owner_type(c->module, type) &&
        !xr_lir_class_payload(c->module, type, NULL) &&
        (!lower_empty_value(c, block, type, lower_array_element(c, contents), &empty) ||
            !lower_ref_store(e, block, p, empty))) return false;
    XrLirType variable = c->module->functions[c->bodies[e->index].id - 1].parameter_types[p];
    const XrLirInstruction make = {.op=xr_lir_class_payload(c->module, variable, NULL) ? XR_LIR_CLASS_NEW : XR_LIR_CELL_NEW,
        .type=variable, .operands=&value, .operand_count=1};
    if (!lower_path_value(c, block, make, &e->variables[p]) || !lower_ref_drop(e, block, value)) return false;
    e->arguments[p] = e->variables[p];
    return true;
}

/* Moves the contents of each variable back and ends the variable. */
static bool lower_ref_restore(const LowerRefEntry *e, XrLirBlock block) {
    Lower *c = e->owner;
    const XrXirFunction *source = &c->source->functions[e->index];
    for (uint32_t p = 0; p < source->parameter_count; ++p) {
        if (!e->variables[p].id) continue;
        XrLirType type = lower_type(c, xr_xir_cell_element(c->source->types, source->parameters[p]));
        const bool box = xr_lir_class_payload(c->module, lower_ref_value_type(e, e->variables[p]), NULL);
        XrLirValue value = {0};
        const XrLirInstruction take = {.op=!box ? XR_LIR_CELL_READ : lower_managed_type(c, type) ? XR_LIR_CLASS_TAKE :
            XR_LIR_CLASS_FIELD, .type=type, .operands=&e->variables[p], .operand_count=1};
        if (!lower_path_value(c, block, take, &value) || !lower_ref_store(e, block, p, value) ||
            !lower_ref_drop(e, block, e->variables[p])) return false;
    }
    return true;
}

/* Starts a way out in a block of its own. FIRST, when it is valid, is what the
 * edge brings by itself, and VALUE receives it. The variables with an owner
 * follow it as arguments of the edge. The caller frees what WAY holds. */
static bool lower_ref_way(const LowerRefEntry *e, XrLirType first, LowerRefEntry *way, XrLirBlock *block, XrLirValue *value) {
    Lower *c = e->owner;
    const uint32_t parameters = c->source->functions[e->index].parameter_count;
    const bool brings = first != XR_LIR_TYPE_INVALID && first != XR_LIR_UNIT;
    *way = *e;
    way->variables = lower_alloc(c, parameters, sizeof(*way->variables));
    XrLirType *types = lower_alloc(c, (size_t)parameters + 1, sizeof(*types));
    uint32_t count = 0;
    bool good = way->variables && types;
    if (good && brings) types[count++] = first;
    for (uint32_t p = 0; good && p < parameters; ++p)
        if (e->variables[p].id && lower_ref_owned(e, e->variables[p])) types[count++] = lower_ref_value_type(e, e->variables[p]);
    good = good && lower_build(c, xr_lir_add_block(c->module, e->function, count ? types : NULL, count, block)) &&
        (!brings || lower_build(c, xr_lir_block_parameter(c->module, *block, 0, value)));
    count = brings;
    for (uint32_t p = 0; good && p < parameters; ++p) {
        way->variables[p] = e->variables[p];
        if (e->variables[p].id && lower_ref_owned(e, e->variables[p]))
            good = lower_build(c, xr_lir_block_parameter(c->module, *block, count++, &way->variables[p]));
    }
    xr_free(types);
    return good;
}

/* The arguments of an edge: LEAD, unless it is empty, and what has an owner. */
static uint32_t lower_ref_forward(const LowerRefEntry *e, XrLirValue lead, XrLirValue *arguments) {
    uint32_t count = 0;
    if (lead.id) arguments[count++] = lead;
    for (uint32_t p = 0; p < e->owner->source->functions[e->index].parameter_count; ++p)
        if (e->variables[p].id && lower_ref_owned(e, e->variables[p])) arguments[count++] = e->variables[p];
    return count;
}

/* Ends a way out: the contents go back, and the entry leaves like its body. */
static bool lower_ref_leave(LowerRefEntry *way, XrLirBlock block, XrLirOp leave, XrLirValue value) {
    Lower *c = way->owner;
    const XrLirInstruction term = {.op=leave, .type=XR_LIR_UNIT, .operands=value.id ? &value : NULL,
        .operand_count=value.id ? 1u : 0u, .source=lower_source(c)};
    return lower_ref_restore(way, block) && lower_build(c, xr_lir_set_terminator(c->module, block, &term));
}

/* Parts a cancellation of the body from the way that goes on in BLOCK with
 * VALUE. VALUE is an argument of the edge there if it has an owner or FORWARD
 * says so. */
static bool lower_ref_cancelled(const LowerRefEntry *e, XrLirBlock block, XrLirType type, bool forward, XrLirOp leave,
    XrLirValue value) {
    Lower *c = e->owner;
    const uint32_t capacity = c->source->functions[e->index].parameter_count + 1;
    forward |= value.id && lower_ref_owned(e, value);
    LowerRefEntry normal = {0}, failed = {0};
    XrLirBlock next = {0}, landing = {0};
    XrLirValue status = {0}, delivered = {0}, received = {0};
    XrLirValue *arguments = lower_alloc(c, (size_t)capacity * 2, sizeof(*arguments));
    const XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS, .type=XR_LIR_U8};
    bool good = arguments && lower_path_value(c, block, read, &status) &&
        lower_ref_way(e, forward ? type : XR_LIR_TYPE_INVALID, &normal, &next, &received);
    if (good && forward && xr_lir_internal_array_type(type)) {
        const XrLirArrayShape shape = {c->module->functions[e->function.id - 1].values[value.id - 1].array_element};
        good = lower_build(c, xr_lir_set_array_shape(c->module, received, &shape));
    }
    good = good && lower_ref_way(e, XR_LIR_U8, &failed, &landing, &delivered);
    if (good) {
        XrLirInstruction branch = {.op=XR_LIR_FAIL_BR, .type=XR_LIR_UNIT, .operands=&status, .operand_count=1,
            .edge_count=2, .source=lower_source(c)};
        branch.edges[0] = (XrLirEdge){next, arguments, lower_ref_forward(e, forward ? value : (XrLirValue){0}, arguments)};
        branch.edges[1] = (XrLirEdge){landing, arguments + capacity,
            lower_ref_forward(e, (XrLirValue){0}, arguments + capacity)};
        good = lower_build(c, xr_lir_set_terminator(c->module, block, &branch)) &&
            lower_ref_leave(&normal, next, leave, forward ? received : value) &&
            lower_ref_leave(&failed, landing, XR_LIR_FAIL_RETURN, delivered);
    }
    xr_free(arguments);
    xr_free(normal.variables);
    xr_free(failed.variables);
    return good;
}

/* Calls the body and writes every way out. */
static bool lower_ref_call(const LowerRefEntry *e, XrLirBlock block) {
    Lower *c = e->owner;
    const XrLirFunctionData *body = &c->module->functions[c->bodies[e->index].id - 1];
    const bool suspends = body->may_suspend;
    const XrLirType result = body->result, error = body->error;
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=result, .callee=c->bodies[e->index], .operands=e->arguments,
        .operand_count=e->count, .source=lower_source(c)};
    XrLirValue value = {0};
    LowerRefEntry way = *e;
    if (!error) {
        if (!lower_build(c, result == XR_LIR_UNIT ? xr_lir_emit_effect(c->module, block, &call) :
                xr_lir_emit_value(c->module, block, &call, &value))) return false;
        return suspends ? lower_ref_cancelled(e, block, result, false, XR_LIR_RET, value) :
            lower_ref_leave(&way, block, XR_LIR_RET, value);
    }
    LowerRefEntry normal = {0}, thrown = {0};
    XrLirBlock returned = {0}, landing = {0};
    XrLirValue caught = {0};
    XrLirValue *arguments = lower_alloc(c, (size_t)c->source->functions[e->index].parameter_count + 1, sizeof(*arguments));
    bool good = arguments && lower_ref_way(e, result, &normal, &returned, &value) &&
        lower_ref_way(e, error, &thrown, &landing, &caught);
    if (good && result == XR_LIR_ARRAY) {
        const XrLirArrayShape shape = {lower_array_element(c, c->source->functions[e->index].result)};
        good = lower_build(c, xr_lir_set_array_shape(c->module, value, &shape));
    }
    if (good) {
        const uint32_t count = lower_ref_forward(e, (XrLirValue){0}, arguments);
        call.op = XR_LIR_INVOKE;
        call.edge_count = 2;
        call.edges[0] = (XrLirEdge){returned, arguments, count};
        call.edges[1] = (XrLirEdge){landing, arguments, count};
        good = lower_build(c, xr_lir_set_terminator(c->module, block, &call)) &&
            lower_ref_leave(&normal, returned, XR_LIR_RET, value) &&
            (suspends ? lower_ref_cancelled(&thrown, landing, error, true, XR_LIR_RETURN_ERROR, caught) :
                lower_ref_leave(&thrown, landing, XR_LIR_RETURN_ERROR, caught));
    }
    xr_free(arguments);
    xr_free(normal.variables);
    xr_free(thrown.variables);
    return good;
}

/* Defines what callers name for a function whose body has shared formals. */
static bool lower_ref_entry(Lower *c, uint32_t index) {
    const XrXirFunction *source = &c->source->functions[index];
    c->function = index;
    c->block = 0;
    c->instruction = UINT32_MAX;
    XR_DCHECK(c->functions[index].id != c->bodies[index].id, "an entry and its body are two functions");
    LowerRefEntry e = {.owner=c, .function=c->functions[index], .index=index,
        .count=source->parameter_count + lower_hidden_state(c, index)};
    XrLirBlock block = {0};
    e.formals = lower_alloc(c, e.count, sizeof(*e.formals));
    e.arguments = lower_alloc(c, e.count, sizeof(*e.arguments));
    e.variables = lower_alloc(c, e.count, sizeof(*e.variables));
    bool good = e.formals && e.arguments && e.variables && lower_build(c, xr_lir_define_function(c->module, e.function)) &&
        lower_build(c, xr_lir_add_block(c->module, e.function, NULL, 0, &block)) &&
        lower_build(c, xr_lir_set_entry(c->module, e.function, block));
    for (uint32_t p = 0; good && p < e.count; ++p) {
        good = lower_build(c, xr_lir_function_parameter(c->module, e.function, p, &e.formals[p]));
        e.arguments[p] = e.formals[p];
    }
    /* An owner that came with the call leaves with the next one. */
    for (uint32_t p = 0; good && p < source->parameter_count; ++p)
        if (lower_formal_adopted(c, index, false, p))
            good = lower_path_value(c, block, (XrLirInstruction){.op=XR_LIR_PARAMETER_ADOPT,
                .type=lower_ref_value_type(&e, e.formals[p]), .operands=&e.formals[p], .operand_count=1}, &e.arguments[p]);
    for (uint32_t p = 0; good && p < source->parameter_count; ++p)
        if (lower_ref_captured(c, index, p)) good = lower_ref_take(&e, block, p);
    good = good && lower_ref_call(&e, block);
    xr_free(e.formals);
    xr_free(e.arguments);
    xr_free(e.variables);
    return good;
}
