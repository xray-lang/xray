/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_error_adapters.inc.c - Functions that stand for ones with more errors
 *
 * KEY CONCEPT:
 *   A call through a function value receives the error that the type of the
 *   value names, and nothing at the call knows what the callee throws. Where a
 *   function that throws less, or nothing, becomes such a value, a helper with
 *   the errors of the type calls it and carries its error on as the larger one.
 *   A named function keeps its captures, and the helper takes the same ones. A
 *   function without captures is a named one wherever its value is known. Any
 *   other function value becomes the one capture of the helper.
 *   Checked XIR converts a function value with an operation, except where a call
 *   takes it as an argument. The copy that the call receives stands there for
 *   the conversion.
 */

typedef struct LowerErrorAdapter {
    XrLirType from, to;       /* FROM is absent for a named function. */
    uint32_t callee;
    bool synchronous;         /* No call through the made value waits. */
    bool keeps;               /* The value owns a keeper, which the callee does not take. */
    XrLirFunction function;
} LowerErrorAdapter;

static bool lower_errors_differ(const Lower *c, XrXirType named, XrXirType type) {
    XrXirType error = xr_xir_callable_error(c->source->types, type);
    return lower_empty_error(named) ? !lower_empty_error(error) : named != error;
}
/* The type of the function value that OP makes: that of the argument that it
 * is, or its own. */
static XrXirType lower_made_callable(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    const XrXirType *bounds = c->argument_bounds ? c->argument_bounds[f - c->source->functions] : NULL;
    return bounds && bounds[op - f->instructions] != XR_XIR_UNIT ? bounds[op - f->instructions] : op->type;
}
/* A function that waits when a callback of it does has one entry, which can
 * wait. Where its type says that no callback waits, calls through the value do
 * not expect that, and a helper makes the call for them. */
static bool lower_waits_differ(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op, XrXirType made, uint32_t named) {
    const XrXirTypes *types = c->source->types;
    const XrXirTypeNode *signature = xr_xir_callable_signature(types, made);
    bool callback = false;
    if (!signature || (signature->flags & (XR_XIR_CALLABLE_SUSPENDS | XR_XIR_CALLABLE_C_ABI))) return false;
    for (uint32_t p = 0; p < signature->parameter_count; ++p) {
        const XrXirTypeNode *formal = xr_xir_held_signature(types, signature->parameters[p].type);
        if (!formal || (formal->flags & XR_XIR_CALLABLE_C_ABI)) continue;
        if (!(formal->flags & XR_XIR_CALLABLE_NO_SUSPEND)) return false;
        callback = true;
    }
    if (!callback) return false;
    if (named != UINT32_MAX) return (lower_control(c, named) & LOWER_CONDITIONAL) != 0;
    return xr_xir_callable_callback_open(types, xr_xir_operand_type(f, op->args[0]));
}
/* References lowered entirely as calls have neither an environment nor an
 * entry of their own. */
static bool lower_direct_reference(const Lower *c, uint32_t function, uint32_t instruction) {
    return c->direct_refs && c->direct_refs[function] && c->direct_refs[function][instruction];
}
static bool lower_c_callable(const Lower *, XrLirType);
/* The function that OP names, or UINT32_MAX if it makes another value of one that is not known. */
static uint32_t lower_named_callable(const XrXirFunction *f, const XrXirInstruction *op) {
    return op->op == XR_XIR_FUNCTION_REF ? (uint32_t)op->immediate : xr_xir_plain_function(f, op->args[0]);
}
/* Whether the function NAMED becomes one for C and is an ordinary value too. */
static bool lower_c_entry_apart(const Lower *c, uint32_t named, XrXirType made) {
    const XrLirType shared = named != UINT32_MAX && c->closure_types ? c->closure_types[named] : XR_LIR_TYPE_INVALID;
    return shared && xr_xir_type_is_c_callable(c->source->types, made) && !lower_c_callable(c, shared);
}
/* Whether the function value that OP makes needs another entry than the one of
 * what it names. */
static bool lower_adapts_callable(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op == XR_XIR_FUNCTION_REF) {
        if (lower_direct_reference(c, (uint32_t)(f - c->source->functions), (uint32_t)(op - f->instructions))) return false;
    } else if ((op->op != XR_XIR_FUNCTION_WEAKEN && op->op != XR_XIR_COPY) ||
        !xr_xir_callable_signature(c->source->types, op->type)) return false;
    const XrXirType made = lower_made_callable(c, f, op);
    const uint32_t named = lower_named_callable(f, op);
    return lower_errors_differ(c, named != UINT32_MAX ? c->source->functions[named].error_type :
        xr_xir_callable_error(c->source->types, xr_xir_operand_type(f, op->args[0])), made) ||
        lower_waits_differ(c, f, op, made, named) || lower_c_entry_apart(c, named, made);
}

/* The types of the parameters that receive the operands of a call. */
static XrXirType lower_argument_formal(const Lower *c, const XrXirFunction *f, const XrXirInstruction *call, uint32_t a) {
    if (call->op == XR_XIR_CALL_INDIRECT || call->op == XR_XIR_INVOKE_INDIRECT) {
        const XrXirTypeNode *signature = xr_xir_callable_signature(c->source->types,
            xr_xir_operand_type(f, (uint32_t)call->immediate));
        return signature && a < signature->parameter_count ? signature->parameters[a].type : XR_XIR_UNIT;
    }
    const uint32_t group = xr_xir_op_is_scoped_spawn(call->op);
    if ((call->op != XR_XIR_CALL && call->op != XR_XIR_INVOKE && call->op != XR_XIR_GENERATOR_NEW &&
            !xr_xir_op_is_spawn(call->op)) || a < group) return XR_XIR_UNIT;
    const XrXirFunction *callee = &c->source->functions[call->immediate];
    return a - group < callee->parameter_count ? callee->parameters[a - group] : XR_XIR_UNIT;
}

/* Inspect each caller once for direct entries and for callback arguments
 * that need a wider error type. Sites can name an already admitted worker
 * or a declaration with no executable body, so this does not mark reachability. */
static bool lower_call_arguments(Lower *c, const XrXirFunction *f, uint8_t *direct) {
    for (uint32_t i = 0; i < f->instruction_count; ++i) {
        const XrXirInstruction *call = &f->instructions[i];
        if (lower_direct_call(c, c->function, i)) direct[call->immediate] = 1;
        if (!xr_xir_op_uses_operand_table(call->op) || call->op == XR_XIR_PHI) continue;
        for (uint32_t a = 0; a < call->args[1]; ++a) {
            const uint32_t value = f->operands[call->args[0] + a];
            const XrXirType actual = xr_xir_operand_type(f, value), formal = lower_argument_formal(c, f, call, a);
            if (!xr_xir_callable_signature(c->source->types, actual) || !xr_xir_callable_signature(c->source->types, formal) ||
                (!lower_errors_differ(c, xr_xir_callable_error(c->source->types, actual), formal) &&
                    (!xr_xir_callable_callback_open(c->source->types, actual) ||
                        xr_xir_callable_callback_open(c->source->types, formal)))) continue;
            const XrXirInstruction *made = lower_place_definition(f, value);
            const bool makes = made && (made->op == XR_XIR_COPY || made->op == XR_XIR_FUNCTION_REF ||
                made->op == XR_XIR_FUNCTION_WEAKEN);
            c->instruction = i;
            if (!c->argument_bounds)
                c->argument_bounds = lower_alloc(c, c->source->function_count, sizeof(*c->argument_bounds));
            if (c->argument_bounds && !c->argument_bounds[c->function])
                c->argument_bounds[c->function] = lower_alloc(c, f->instruction_count, sizeof(**c->argument_bounds));
            if (!c->argument_bounds || !c->argument_bounds[c->function]) return false;
            XrXirType *bound = makes ? &c->argument_bounds[c->function][made - f->instructions] : NULL;
            if (!bound || (*bound != XR_XIR_UNIT && *bound != formal))
                return lower_unsupported(c, "function reference signature conversion");
            *bound = formal;
        }
    }
    return true;
}

typedef struct LowerBoxedParameter {
    XrLirType type;
    bool consumed; /* By the callee. */
} LowerBoxedParameter;

/* The parameters of an adapter are its captures, those of its signature and,
 * for a named function that needs it, the module state. One that KEEPS starts
 * with a keeper, which its call leaves out. */
typedef struct LowerAdapterShape {
    XrLirType *types, *elements; /* Of an Array parameter, its element. */
    /* What the callee takes in place of an Array that brings it into a task as
     * its only row, or no type. */
    const LowerBoxedParameter *boxed;
    XrLirType row, yielded; /* Of the Array that carries the result out of a task, or an error out of a generator. */
    uint32_t *consumed;
    XrLirFunctionCallableParameter *contracts;
    uint32_t count, captures, consumed_count, contract_count;
    bool keeps;
} LowerAdapterShape;

static bool lower_adapter_shape(Lower *c, uint32_t captures, uint32_t hidden, const XrLirCallableType *signature,
    LowerAdapterShape *shape) {
    if (signature->parameter_count > UINT32_MAX - 1 - captures) return lower_unsupported(c, "function parameter count");
    shape->captures = captures;
    shape->count = captures + signature->parameter_count + hidden;
    shape->types = lower_alloc(c, shape->count, sizeof(*shape->types));
    shape->elements = lower_alloc(c, shape->count, sizeof(*shape->elements));
    shape->consumed = lower_alloc(c, shape->count, sizeof(*shape->consumed));
    shape->contracts = lower_alloc(c, shape->count, sizeof(*shape->contracts));
    if (shape->count && (!shape->types || !shape->elements || !shape->consumed || !shape->contracts)) return false;
    for (uint32_t p = 0; p < signature->parameter_count; ++p) {
        const XrLirCallableParameter *formal = &signature->parameters[p];
        shape->types[captures + p] = formal->type;
        shape->elements[captures + p] = formal->array_element;
        if (formal->mode == XR_PARAM_MOVE) shape->consumed[shape->consumed_count++] = captures + p;
        if (xr_lir_held_callable(c->module, formal->type))
            shape->contracts[shape->contract_count++] = (XrLirFunctionCallableParameter){captures + p, *formal};
    }
    if (hidden) shape->types[shape->count - 1] = XR_LIR_STATE;
    return true;
}

static bool lower_task_unwrap(Lower *, XrLirBlock, XrLirType, XrLirSource, XrLirValue *);
/* The body hands its parameters to CALL and leaves with the outcome. */
static bool lower_adapter_body(Lower *c, const LowerAdapterShape *shape, const XrLirFunctionSpec *spec,
    XrLirInstruction *call, XrLirType thrown, XrLirType array_result, XrLirFunction function) {
    XrLirBlock block = {0};
    XrLirValue *arguments = lower_alloc(c, shape->count, sizeof(*arguments));
    const bool owns = shape->boxed || shape->keeps;
    XrLirValue *owners = owns ? lower_alloc(c, shape->count, sizeof(*owners)) : NULL;
    uint32_t owned = 0;
    bool good = (arguments || !shape->count) && (owners || !shape->count || !owns) && lower_build(c, xr_lir_define_function(c->module, function)) &&
        lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) &&
        lower_build(c, xr_lir_set_entry(c->module, function, block));
    for (uint32_t p = 0; good && p < shape->count; ++p) {
        XrLirArrayShape element = {shape->elements[p]};
        good = lower_build(c, xr_lir_function_parameter(c->module, function, p, &arguments[p])) &&
            (!element.element || lower_build(c, xr_lir_set_array_shape(c->module, arguments[p], &element)));
    }
    for (uint32_t k = 0; good && k < shape->consumed_count; ++k) {
        XrLirValue formal = arguments[shape->consumed[k]];
        XrLirInstruction adopt = {.op=XR_LIR_PARAMETER_ADOPT,.type=shape->types[shape->consumed[k]],.operands=&formal,
            .operand_count=1,.source=call->source};
        good = lower_build(c, xr_lir_emit_value(c->module, block, &adopt, &arguments[shape->consumed[k]]));
        if (shape->keeps && !shape->consumed[k]) owners[owned++] = arguments[0];
    }
    for (uint32_t p = 0; good && shape->boxed && p < shape->count; ++p) {
        const LowerBoxedParameter *boxed = &shape->boxed[p];
        if (!boxed->type) continue;
        good = lower_task_unwrap(c, block, boxed->type, call->source, &arguments[p]);
        if (!boxed->consumed && lower_managed_type(c, boxed->type)) owners[owned++] = arguments[p];
    }
    XrLirValue *passed = lower_values_after(arguments, shape->keeps);
    call->operands = passed;
    call->operand_count = shape->count - shape->keeps;
    const LowerDispatchArm arm = {.arguments=passed,.owners=owners,.owner_count=owned,.result=call->type,.error=spec->error,
        .array_result={array_result},.row=shape->row,.yielded=shape->yielded,.parameters=call->operand_count,.source=call->source};
    good = good && lower_class_dispatch_leave(c, block, &arm, call, thrown, spec->may_suspend);
    xr_free(owners);
    xr_free(arguments);
    return good;
}

/* CALLEE is a named function, or the adapter takes a value of the type FROM. */
static bool lower_adapter_define(Lower *c, const LowerErrorAdapter *wanted, XrLirFunction *output) {
    const uint32_t callee = wanted->callee;
    const XrLirType from = wanted->from, to = wanted->to;
    XrLirCallableType signature = {0}, source = {0};
    const bool named = !from;
    if (!lower_build(c, xr_lir_callable_type_view(c->module, to, &signature)) ||
        (!named && !lower_build(c, xr_lir_callable_type_view(c->module, from, &source)))) return false;
    LowerAdapterShape shape = {.keeps=wanted->keeps};
    const uint32_t hidden = named ? lower_hidden_state(c, callee) : 0, first = wanted->keeps;
    const uint32_t captures = named ? first + lower_capture_prefix(c, callee) : 1;
    bool good = lower_adapter_shape(c, captures, hidden, &signature, &shape);
    char name[64];
    int length = snprintf(name, sizeof(name), "error_adapter_%u_%u", c->function, c->instruction);
    XrLirFunctionSpec spec = {.name=name,.name_length=(size_t)length,.parameter_count=shape.count,
        .result=signature.result,.error=signature.error_type,.kind=XR_LIR_FUNCTION_DEFINITION,
        .result_lender=signature.result_lender ? captures + signature.result_lender : 0};
    XrLirInstruction call = {.op=named ? XR_LIR_CALL : XR_LIR_CALL_INDIRECT,.type=signature.result,.source=lower_source(c)};
    XrLirType thrown = source.error_type;
    const XrLirFunctionData *target = named ? &c->module->functions[c->functions[callee].id - 1] : NULL;
    if (good && named) {
        call.callee = c->functions[callee];
        thrown = target->error;
        if (!wanted->synchronous) lower_merge_control(c, callee, &spec);
        good = target->parameter_count + first == shape.count && target->consumed_parameter_count == shape.consumed_count;
        for (uint32_t k = 0; good && k < shape.consumed_count; ++k)
            good = target->consumed_parameters[k] + first == shape.consumed[k];
        if (!good) lower_unsupported(c, "function value that owns an argument across a wait");
        if (good && first) shape.types[0] = XR_LIR_KEEPER;
        for (uint32_t p = first; good && p < captures; ++p) {
            shape.types[p] = target->parameter_types[p - first];
            shape.elements[p] = target->values[p - first].array_element;
        }
    } else if (good) {
        shape.types[0] = from;
        spec.may_suspend = !wanted->synchronous;
    }
    /* The environment lends the callee what it captures, so a function there
     * may leave the call only where the callee's own environment allows it. */
    uint32_t contracts = 0, known = 0;
    XrLirFunctionCallableParameter *rows = good ? lower_alloc(c, shape.count, sizeof(*rows)) : NULL;
    good = good && (rows || !shape.count);
    for (uint32_t p = 0; good && p < captures; ++p) {
        if (!xr_lir_held_callable(c->module, shape.types[p])) continue;
        while (target && known < target->callable_parameter_count && target->callable_parameters[known].parameter + first < p) ++known;
        rows[contracts++] = (XrLirFunctionCallableParameter){.parameter=p,
            .contract={.type=shape.types[p],.mode=XR_PARAM_READ,.escaping=target && known < target->callable_parameter_count &&
                target->callable_parameters[known].parameter + first == p && target->callable_parameters[known].contract.escaping}};
    }
    if (good && shape.contract_count)
        memcpy(rows + contracts, shape.contracts, shape.contract_count * sizeof(*rows));
    spec.parameters = shape.types;
    spec.consumed_parameters = shape.consumed_count ? shape.consumed : NULL;
    spec.consumed_parameter_count = shape.consumed_count;
    spec.callable_parameter_count = contracts + shape.contract_count;
    spec.callable_parameters = spec.callable_parameter_count ? rows : NULL;
    XrLirArrayShape array_result = {signature.result_element};
    good = good && lower_build(c, xr_lir_declare_function(c->module, &spec, output)) &&
        (!array_result.element || lower_build(c, xr_lir_set_array_result(c->module, *output, &array_result))) &&
        lower_adapter_body(c, &shape, &spec, &call, thrown, array_result.element, *output) &&
        lower_build(c, xr_lir_set_closure_target(c->module, *output, (XrLirClosureTarget){
            .callable=to,.capture_count=captures,.state_capture=hidden != 0}));
    xr_free(rows);
    xr_free(shape.contracts);
    xr_free(shape.consumed);
    xr_free(shape.elements);
    xr_free(shape.types);
    return good;
}

/* Whether no call through the function value that OP makes waits. */
static bool lower_made_synchronous(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    const XrXirType made = lower_made_callable(c, f, op);
    const XrXirTypeNode *signature = xr_xir_callable_signature(c->source->types, made);
    return (signature->flags & XR_XIR_CALLABLE_NO_SUSPEND) || lower_waits_differ(c, f, op, made, lower_named_callable(f, op));
}

/* The adapter for the function value that OP makes, one for each pair of what
 * it names and the type that it gets. */
static bool lower_error_adapter(Lower *c, const XrXirFunction *f, const XrXirInstruction *op, XrLirFunction *output) {
    const uint32_t named = lower_named_callable(f, op);
    const LowerErrorAdapter wanted = {
        .from=named != UINT32_MAX ? XR_LIR_TYPE_INVALID : lower_type(c, xr_xir_operand_type(f, op->args[0])),
        .to=lower_type(c, lower_made_callable(c, f, op)),.callee=named != UINT32_MAX ? named : 0,
        .synchronous=lower_made_synchronous(c, f, op),
        .keeps=lower_reference_keeps(c, (uint32_t)(f - c->source->functions), (uint32_t)(op - f->instructions))};
    for (uint32_t n = 0; n < c->error_adapter_count; ++n) {
        const LowerErrorAdapter *made = &c->error_adapters[n];
        if (made->from != wanted.from || made->to != wanted.to || made->callee != wanted.callee ||
            made->synchronous != wanted.synchronous || made->keeps != wanted.keeps) continue;
        *output = made->function;
        return true;
    }
    if (c->error_adapter_count == c->error_adapter_capacity) {
        uint32_t capacity = c->error_adapter_capacity ? c->error_adapter_capacity * 2 : 8;
        LowerErrorAdapter *grown = capacity > c->error_adapter_capacity ? lower_alloc(c, capacity, sizeof(*grown)) : NULL;
        if (!grown) return lower_error(c, XR_LIR_OUT_OF_MEMORY, "function value adapter allocation failed"), false;
        if (c->error_adapter_count)
            memcpy(grown, c->error_adapters, c->error_adapter_count * sizeof(*grown));
        xr_free(c->error_adapters);
        c->error_adapters = grown;
        c->error_adapter_capacity = capacity;
    }
    LowerErrorAdapter *made = &c->error_adapters[c->error_adapter_count];
    *made = wanted;
    if (!lower_adapter_define(c, &wanted, &made->function)) return false;
    ++c->error_adapter_count;
    *output = made->function;
    return true;
}

/* The bodies name the adapters, and facts about views need every function. */
static bool lower_error_adapters(Lower *c) {
    bool good = true;
    for (uint32_t n = 0; good && n < c->source->function_count; ++n) {
        const XrXirFunction *body = &c->source->functions[n];
        uint8_t *uses = NULL;
        for (uint32_t b = 0; good && lower_active(c, n) && b < body->block_count; ++b) {
            const XrXirBlock *block = &body->blocks[b];
            for (uint32_t i = block->first; good && i < block->first + block->count; ++i) {
                XrLirFunction made;
                bool omitted = false;
                if (!lower_adapts_callable(c, body, &body->instructions[i]) && !lower_reference_keeps(c, n, i)) continue;
                c->function = n;
                c->instruction = i;
                good = lower_reference_omitted(c, body, block, i, &uses, &omitted) &&
                    (omitted || lower_error_adapter(c, body, &body->instructions[i], &made));
            }
        }
        xr_free(uses);
    }
    return good;
}
