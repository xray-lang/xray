/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_task_result.inc.c - Task arguments and results that travel in an Array
 *
 * KEY CONCEPT:
 *   The record of a task has room for one word or one reference per argument,
 *   and for one such result. A value that is neither, such as a struct or an
 *   f64, becomes the only row of an Array. The task then runs a helper: it
 *   takes the arguments out of their Arrays, calls the worker and makes the
 *   Array of the result. Whoever receives the result copies the row out of it.
 *   An Iterator keeps the arguments of its generator in the same way. Its helper
 *   also hands the error of the generator over, in an Array.
 *   Where the function uses what the script gives up, the helper takes a keeper
 *   first and ends it last.
 */

/* Replaces VALUE by an Array whose only row it is. An owned one ends here. */
static bool lower_task_wrap(Lower *c, XrLirBlock block, XrLirType row, XrLirSource source, bool owned,
    XrLirValue *value) {
    const XrLirType type = c->module->functions[block.function - 1].values[value->id - 1].type;
    XrLirValue item = *value;
    XrLirInstruction make = {.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_ARRAY,.operands=&item,.operand_count=1,.source=source};
    if (!lower_build(c, xr_lir_array_operation(c->module, row, XR_LIR_ARRAY_OP_NEW, &make.intrinsic)) ||
        !lower_build(c, xr_lir_emit_value(c->module, block, &make, value))) return false;
    if (!owned || !lower_managed_type(c, type)) return true;
    XrLirInstruction drop = {.op=lower_drop_operation(type),.type=XR_LIR_UNIT,.operands=&item,.operand_count=1,.source=source};
    return lower_build(c, xr_lir_emit_effect(c->module, block, &drop));
}

/* Replaces the Array VALUE by its only row, a value of TYPE. */
static bool lower_task_unwrap(Lower *c, XrLirBlock block, XrLirType type, XrLirSource source, XrLirValue *value) {
    const XrLirType row = c->module->functions[block.function - 1].values[value->id - 1].array_element;
    XrLirValue operands[2] = {*value, {0}};
    XrLirInstruction first = {.op=XR_LIR_CONST,.type=XR_LIR_I64,.source=source};
    XrLirInstruction read = {.op=XR_LIR_CALL_INTRINSIC,.type=type,.operands=operands,.operand_count=2,.source=source};
    XrLirInstruction drop = {.op=XR_LIR_ARRAY_DROP,.type=XR_LIR_UNIT,.operands=operands,.operand_count=1,.source=source};
    return lower_build(c, xr_lir_emit_value(c->module, block, &first, &operands[1])) &&
        lower_build(c, xr_lir_array_operation(c->module, row, XR_LIR_ARRAY_OP_GET, &read.intrinsic)) &&
        lower_build(c, xr_lir_emit_value(c->module, block, &read, value)) &&
        lower_build(c, xr_lir_emit_effect(c->module, block, &drop));
}

/* The helper takes what the worker takes, after a keeper if it has one, except
 * that an argument may arrive in an Array, and its task has the same name. ROW
 * is that of a result that leaves in an Array. OP starts it. */
static bool lower_task_worker_define(Lower *c, const XrXirInstruction *op, XrLirType row, XrLirFunction *output) {
    const uint32_t worker = (uint32_t)op->immediate;
    const XrXirFunction *body = &c->source->functions[worker];
    const XrLirFunction callee = c->functions[worker];
    const XrLirFunctionData target = c->module->functions[callee.id - 1];
    const uint32_t first = lower_keeps(c, op);
    const char *suffix = first ? "$keep" : target.generator ? "$start" : "$task";
    const size_t suffix_length = strlen(suffix);
    if (target.name_length > SIZE_MAX - suffix_length - 1)
        return lower_error(c, XR_LIR_OUT_OF_MEMORY, "task function name size overflow"), false;
    const uint32_t count = target.parameter_count + first;
    char *name = lower_alloc(c, target.name_length + suffix_length + 1, 1);
    XrLirType *types = lower_alloc(c, count, sizeof(*types)), *elements = lower_alloc(c, count, sizeof(*elements));
    LowerBoxedParameter *boxed = lower_alloc(c, count, sizeof(*boxed));
    uint32_t *consumed = lower_alloc(c, count, sizeof(*consumed)), consumed_count = 0, contracts = 0;
    XrLirFunctionCallableParameter *rows = lower_alloc(c, target.callable_parameter_count, sizeof(*rows));
    bool good = name && (!count || (types && elements && boxed && consumed)) && (!target.callable_parameter_count || rows);
    if (good && first) {
        types[0] = XR_LIR_KEEPER;
        consumed[consumed_count++] = 0;
    }
    for (uint32_t p = 0; good && p < target.parameter_count; ++p) {
        const uint32_t at = first + p;
        bool adopts = false;
        for (uint32_t k = 0; k < target.consumed_parameter_count; ++k) adopts |= target.consumed_parameters[k] == p;
        types[at] = target.parameter_types[p];
        elements[at] = target.values[target.parameters[p] - 1].array_element;
        if (p < body->parameter_count && lower_argument_boxes(c, op, p)) {
            boxed[at] = (LowerBoxedParameter){.type=types[at],.consumed=adopts};
            types[at] = XR_LIR_ARRAY;
            elements[at] = lower_array_row(c, body->parameters[p]);
        }
        if (adopts || boxed[at].type) consumed[consumed_count++] = at;
    }
    for (uint32_t k = 0; good && k < target.callable_parameter_count; ++k) {
        XrLirFunctionCallableParameter contract = target.callable_parameters[k];
        contract.parameter += first;
        if (!boxed[contract.parameter].type) rows[contracts++] = contract;
    }
    if (good) {
        memcpy(name, target.name, target.name_length);
        memcpy(name + target.name_length, suffix, suffix_length + 1);
    }
    const LowerAdapterShape shape = {.types=types,.elements=elements,.boxed=boxed,.consumed=consumed,
        .contracts=rows,.count=count,.consumed_count=consumed_count,.contract_count=contracts,.row=row,.keeps=first != 0,
        .yielded=target.generator ? xr_lir_iterator_error(c->module, target.generator) : XR_LIR_TYPE_INVALID};
    const XrLirArrayShape result = {row ? row : target.array_result};
    const XrLirFunctionSpec spec = {.name=name,.name_length=target.name_length + suffix_length,
        .parameters=types,.parameter_count=count,.result=row ? XR_LIR_ARRAY : target.result,
        .result_lender=row || !target.result_lender ? 0 : first + target.result_lender,
        .kind=XR_LIR_FUNCTION_DEFINITION,
        .callable_parameters=contracts ? rows : NULL,.callable_parameter_count=contracts,.generator=target.generator,
        .consumed_parameters=consumed_count ? consumed : NULL,.consumed_parameter_count=consumed_count,
        .error=target.generator ? XR_LIR_TYPE_INVALID : target.error,.task_name_offset=target.task_name_offset,.task_name_length=target.task_name_length,
        .task_error_literal=target.task_error_literal,.may_suspend=target.may_suspend,
        .suspend_conditional=target.suspend_conditional};
    XrLirInstruction call = {.op=XR_LIR_CALL,.type=target.result,.callee=callee,.source=lower_source(c)};
    good = good && lower_build(c, xr_lir_declare_function(c->module, &spec, output)) &&
        (!result.element || lower_build(c, xr_lir_set_array_result(c->module, *output, &result))) &&
        lower_adapter_body(c, &shape, &spec, &call, target.error, target.array_result, *output);
    xr_free(rows);
    xr_free(consumed);
    xr_free(boxed);
    xr_free(elements);
    xr_free(types);
    xr_free(name);
    return good;
}

/* Whether the task or the Iterator that OP makes runs a helper for its body. */
static bool lower_task_adapts(const Lower *c, const XrXirInstruction *op) {
    if (!xr_xir_op_is_spawn(op->op) && op->op != XR_XIR_GENERATOR_NEW) return false;
    if (lower_keeps(c, op)) return true;
    const XrXirFunction *worker = &c->source->functions[op->immediate];
    for (uint32_t p = 0; p < worker->parameter_count; ++p)
        if (lower_argument_boxes(c, op, p)) return true;
    return op->op == XR_XIR_GENERATOR_NEW ? lower_function_error(c, (uint32_t)op->immediate) : lower_task_wraps(c, op->type);
}

/* The helper that stands for the function that OP starts. */
static XrLirFunction *lower_task_worker(const Lower *c, const XrXirInstruction *op) {
    return &c->task_workers[(size_t)op->immediate * 2 + lower_keeps(c, op)];
}
/* The bodies that make them name the helpers. */
static bool lower_task_workers(Lower *c) {
    for (uint32_t n = 0; n < c->source->function_count; ++n) {
        const XrXirFunction *body = &c->source->functions[n];
        for (uint32_t i = 0; lower_active(c, n) && i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (!lower_task_adapts(c, op)) continue;
            c->function = n;
            c->instruction = i;
            if (!c->task_workers)
                c->task_workers = lower_alloc(c, (size_t)c->source->function_count * 2, sizeof(*c->task_workers));
            if (!c->task_workers) return false;
            XrLirFunction *made = lower_task_worker(c, op);
            const bool wraps = xr_xir_op_is_spawn(op->op) && lower_task_wraps(c, op->type);
            if (!made->id && !lower_task_worker_define(c, op, wraps ?
                    xr_lir_task_array_element(c->module, lower_type(c, op->type)) : XR_LIR_TYPE_INVALID, made))
                return false;
        }
    }
    return true;
}
