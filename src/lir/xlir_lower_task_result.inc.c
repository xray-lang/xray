/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_task_result.inc.c - Task results that travel in an Array
 *
 * KEY CONCEPT:
 *   The record of a task has room for one word or one reference. A result that
 *   is neither, such as a struct or an f64, becomes the only row of an Array.
 *   The task then runs a helper that calls the worker and makes the Array, and
 *   whoever receives the result copies the row out of it.
 */

/* Replaces VALUE by an Array whose only row it is. */
static bool lower_task_wrap(Lower *c, XrLirBlock block, XrLirType row, XrLirSource source, XrLirValue *value) {
    const XrLirType type = c->module->functions[block.function - 1].values[value->id - 1].type;
    XrLirValue item = *value;
    XrLirInstruction make = {.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_ARRAY,.operands=&item,.operand_count=1,.source=source};
    if (!lower_build(c, xr_lir_array_operation(c->module, row, XR_LIR_ARRAY_OP_NEW, &make.intrinsic)) ||
        !lower_build(c, xr_lir_emit_value(c->module, block, &make, value))) return false;
    if (!lower_managed_type(c, type)) return true;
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

/* The helper takes what the worker takes, and its task has the same name. */
static bool lower_task_worker_define(Lower *c, uint32_t worker, XrLirType row, XrLirFunction *output) {
    static const char suffix[] = "$task";
    const XrLirFunction callee = c->functions[worker];
    const XrLirFunctionData target = c->module->functions[callee.id - 1];
    if (target.name_length > SIZE_MAX - sizeof(suffix))
        return lower_error(c, XR_LIR_OUT_OF_MEMORY, "task function name size overflow"), false;
    char *name = lower_alloc(c, target.name_length + sizeof(suffix), 1);
    XrLirType *elements = lower_alloc(c, target.parameter_count, sizeof(*elements));
    bool good = name && (elements || !target.parameter_count);
    for (uint32_t p = 0; good && p < target.parameter_count; ++p)
        elements[p] = target.values[target.parameters[p] - 1].array_element;
    if (good) {
        memcpy(name, target.name, target.name_length);
        memcpy(name + target.name_length, suffix, sizeof(suffix));
    }
    const LowerAdapterShape shape = {.types=target.parameter_types,.elements=elements,.consumed=target.consumed_parameters,
        .contracts=target.callable_parameters,.count=target.parameter_count,.consumed_count=target.consumed_parameter_count,
        .contract_count=target.callable_parameter_count,.row=row};
    const XrLirFunctionSpec spec = {.name=name,.name_length=target.name_length + sizeof(suffix) - 1,
        .parameters=shape.types,.parameter_count=shape.count,.result=XR_LIR_ARRAY,.kind=XR_LIR_FUNCTION_DEFINITION,
        .callable_parameters=shape.contracts,.callable_parameter_count=shape.contract_count,
        .consumed_parameters=shape.consumed,.consumed_parameter_count=shape.consumed_count,.error=target.error,
        .task_name_offset=target.task_name_offset,.task_name_length=target.task_name_length,
        .task_error_literal=target.task_error_literal,.may_suspend=target.may_suspend,
        .suspend_conditional=target.suspend_conditional,.task_parameter_errors=target.task_parameter_errors};
    const XrLirArrayShape result = {row};
    XrLirInstruction call = {.op=XR_LIR_CALL,.type=target.result,.callee=callee,.source=lower_source(c)};
    good = good && lower_build(c, xr_lir_declare_function(c->module, &spec, output)) &&
        lower_build(c, xr_lir_set_array_result(c->module, *output, &result)) &&
        lower_adapter_body(c, &shape, &spec, &call, target.error, XR_LIR_TYPE_INVALID, *output);
    xr_free(elements);
    xr_free(name);
    return good;
}

/* The bodies that start such tasks name the helpers. */
static bool lower_task_workers(Lower *c) {
    for (uint32_t n = 0; n < c->source->function_count; ++n) {
        const XrXirFunction *body = &c->source->functions[n];
        for (uint32_t i = 0; c->active[n] && i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (!xr_xir_op_is_spawn(op->op) || !lower_task_wraps(c, op->type)) continue;
            c->function = n;
            c->instruction = i;
            if (!c->task_workers) c->task_workers = lower_alloc(c, c->source->function_count, sizeof(*c->task_workers));
            if (!c->task_workers) return false;
            XrLirFunction *made = &c->task_workers[op->immediate];
            if (!made->id && !lower_task_worker_define(c, (uint32_t)op->immediate, lower_value_element(c, op->type), made))
                return false;
        }
    }
    return true;
}
