/* Lower a verified method family to ordinary typed LIR calls. */
static bool lower_class_dispatch_return(Lower *c, XrLirBlock block, XrLirValue *arguments,
    XrLirType actual, uint32_t target, uint32_t count, XrLirType result, XrLirSource source) {
    XrLirFunction callee = c->functions[target], dispatch = {block.module, block.function};
    XrLirType expected = c->module->functions[callee.id - 1].parameter_types[0];
    XrLirValue receiver = arguments[0], returned = {0};
    if (actual != expected) {
        XrLirInstruction adopt = {.op=XR_LIR_CLASS_ADOPT,.type=expected,.operands=&receiver,
            .operand_count=1,.source=source};
        if (!lower_build(c, xr_lir_emit_value(c->module, block, &adopt, &arguments[0]))) return false;
    }
    XrLirInstruction call = {.op=XR_LIR_CALL,.type=result,.callee=callee,.operands=arguments,
        .operand_count=count + lower_hidden_state(c,target),.source=source};
    bool good = result == XR_LIR_UNIT ? lower_build(c, xr_lir_emit_effect(c->module, block, &call)) :
        lower_build(c, xr_lir_emit_value(c->module, block, &call, &returned));
    /* Dispatch borrows its formals. Only a successfully adopted receiver
     * needs retiring on both outcomes of the selected method. */
    if (good && c->module->functions[callee.id - 1].may_suspend)
        good = lower_synthetic_status_projected(c, dispatch, &block, result, &returned, source,
            arguments, actual != expected);
    if (good && actual != expected) {
        XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&arguments[0],
            .operand_count=1,.source=source};
        good = lower_build(c, xr_lir_emit_effect(c->module, block, &drop));
    }
    arguments[0] = receiver;
    XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operand_count=returned.id ? 1u : 0u,
        .operands=&returned,.source=source};
    return good && lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

typedef struct LowerDispatchOwners {
    const uint32_t *formals;
    XrLirType *types;
    XrLirValue *values;
    uint32_t count;
} LowerDispatchOwners;

/* The helper owns each formal its arms consume, and an owner stays in its
 * block: every block of the test chain receives the owners of the one before
 * it. */
static bool lower_class_dispatch_block(Lower *c, XrLirFunction dispatch, const LowerDispatchOwners *owners,
    const XrXirFunction *signature, XrLirBlock *block) {
    bool good = lower_build(c, xr_lir_add_block(c->module, dispatch, owners->types, owners->count, block));
    for (uint32_t k = 0; good && k < owners->count; ++k) {
        XrLirValue owner = {0};
        XrLirArrayShape shape = {lower_array_element(c, signature->parameters[owners->formals[k]])};
        if (owners->types[k] == XR_LIR_ARRAY)
            good = lower_build(c, xr_lir_block_parameter(c->module, *block, k, &owner)) &&
                lower_build(c, xr_lir_set_array_shape(c->module, owner, &shape));
    }
    return good;
}
static bool lower_class_dispatch_receive(Lower *c, XrLirBlock block, const LowerDispatchOwners *owners,
    XrLirValue *arguments) {
    bool good = true;
    for (uint32_t k = 0; good && k < owners->count; ++k)
        good = lower_build(c, xr_lir_block_parameter(c->module, block, k, &arguments[owners->formals[k]]));
    return good;
}

/* One site has one helper. A body can be lowered twice, for example when it
 * rewrites a parameter, and both copies use the helper of the site. The helper
 * of a function value is the target of a closure that captures the receiver. */
static bool lower_class_dispatch(LowerFunction *f, LowerClassCall *method,
    const XrXirInstruction *op, XrLirFunction *selected, uint32_t *hidden) {
    Lower *c = f->owner;
    uint32_t explicit_count = lower_class_arguments(c, op);
    const XrLirFunctionData *base = &c->module->functions[selected->id - 1];
    const XrXirFunction *signature = &c->source->functions[method->callee - 1];
    XrLirType receiver = lower_type(c, xr_xir_operand_type(f->source, method->receiver));
    if (!method->override_count && receiver == base->parameter_types[0]) return true;
    for (uint32_t i = 0; i < method->override_count; ++i)
        *hidden |= lower_hidden_state(c, method->overrides[i]);
    if (method->dispatch) {
        *selected = (XrLirFunction){c->module, method->dispatch};
        return true;
    }
    /* The helper hands every arm the same owners. */
    bool uniform = true;
    for (uint32_t i = 0; i < method->override_count; ++i)
        uniform &= !signature->consume_parameter_count ||
            c->adopting[method->overrides[i]] == c->adopting[method->callee - 1];
    if (!uniform || explicit_count >= UINT32_MAX - *hidden)
        return lower_unsupported(c, "class dispatch parameter count or ownership");
    uint32_t parameters = explicit_count + 1, count = parameters + *hidden;
    XrLirType *types = lower_alloc(c, count, sizeof(*types));
    XrLirValue *arguments = lower_alloc(c, count, sizeof(*arguments));
    uint32_t *formals = NULL;
    LowerDispatchOwners owners = {0};
    bool good = types && arguments && lower_consumed_formals(c, method->callee - 1, false, &owners.count, &formals);
    if (good) {
        owners.formals = formals;
        owners.types = lower_alloc(c, owners.count, sizeof(*owners.types));
        owners.values = lower_alloc(c, owners.count, sizeof(*owners.values));
        good = !owners.count || (owners.types && owners.values);
    }
    XrLirType result = base->result;
    XrLirArrayShape array_result = {base->array_result};
    XrLirSource source = lower_source(c);
    XrLirBlock next = {0};
    if (good) {
        memcpy(types, base->parameter_types, parameters * sizeof(*types));
        types[0] = receiver;
        if (*hidden) types[parameters] = XR_LIR_STATE;
        char name[64];
        int length = snprintf(name, sizeof(name), "class_dispatch_%u_%u", c->function, c->instruction);
        XrLirFunctionSpec spec = {.name=name,.name_length=(size_t)length,.parameters=types,
            .parameter_count=count,.result=result,.kind=XR_LIR_FUNCTION_DEFINITION,.may_suspend=base->may_suspend,
            .suspend_conditional=base->suspend_conditional,
            .consumed_parameters=formals,.consumed_parameter_count=owners.count,
            .callable_parameters=base->callable_parameters,
            .callable_parameter_count=base->callable_parameter_count};
        for (uint32_t i = 0; i < method->override_count; ++i)
            lower_merge_control(c, method->overrides[i], &spec);
        *selected = (XrLirFunction){0};
        good = lower_build(c, xr_lir_declare_function(c->module, &spec, selected)) &&
            (result != XR_LIR_ARRAY || lower_build(c, xr_lir_set_array_result(c->module, *selected, &array_result))) &&
            lower_build(c, xr_lir_define_function(c->module, *selected)) &&
            lower_build(c, xr_lir_add_block(c->module, *selected, NULL, 0, &next)) &&
            lower_build(c, xr_lir_set_entry(c->module, *selected, next));
    }
    for (uint32_t p = 0; good && p < count; ++p) {
        good = lower_build(c, xr_lir_function_parameter(c->module, *selected, p, &arguments[p]));
        if (good && types[p] == XR_LIR_ARRAY) {
            XrLirArrayShape shape = {lower_array_element(c, signature->parameters[p])};
            good = lower_build(c, xr_lir_set_array_shape(c->module, arguments[p], &shape));
        }
    }
    for (uint32_t k = 0; good && k < owners.count; ++k) {
        uint32_t p = formals[k];
        owners.types[k] = types[p];
        XrLirValue formal = arguments[p];
        XrLirInstruction adopt = {.op=XR_LIR_PARAMETER_ADOPT,.type=types[p],.operands=&formal,
            .operand_count=1,.source=source};
        good = lower_build(c, xr_lir_emit_value(c->module, next, &adopt, &arguments[p]));
    }
    for (uint32_t i = 0; good && i < method->override_count; ++i) {
        uint32_t target = method->overrides[i];
        XrLirType target_type = lower_type(c, c->source->functions[target].parameters[0]);
        XrLirBlock current = next, matched = {0};
        next = (XrLirBlock){0};
        XrLirValue condition = {0};
        XrLirInstruction test = {.op=XR_LIR_CLASS_IS,.type=XR_LIR_I1,.bits=target_type,
            .operands=arguments,.operand_count=1,.source=source};
        for (uint32_t k = 0; k < owners.count; ++k) owners.values[k] = arguments[formals[k]];
        good = lower_class_dispatch_block(c, *selected, &owners, signature, &matched) &&
            lower_class_dispatch_block(c, *selected, &owners, signature, &next) &&
            lower_build(c, xr_lir_emit_value(c->module, current, &test, &condition));
        XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&condition,
            .operand_count=1,.edge_count=2,.edges={{matched,owners.values,owners.count},
                {next,owners.values,owners.count}},.source=source};
        good = good && lower_build(c, xr_lir_set_terminator(c->module, current, &branch)) &&
            lower_class_dispatch_receive(c, matched, &owners, arguments) &&
            lower_class_dispatch_return(c, matched, arguments, receiver, target, parameters, result, source) &&
            lower_class_dispatch_receive(c, next, &owners, arguments);
    }
    if (good)
        good = lower_class_dispatch_return(c, next, arguments, receiver, method->callee - 1, parameters, result, source);
    if (good && op->op == XR_XIR_CLASS_METHOD_REF)
        good = lower_build(c, xr_lir_set_closure_target(c->module, *selected, (XrLirClosureTarget){
            .callable=lower_type(c, op->type), .capture_count=1, .state_capture=*hidden != 0}));
    xr_free(owners.values);
    xr_free(owners.types);
    xr_free(formals);
    xr_free(arguments);
    xr_free(types);
    if (good) method->dispatch = selected->id;
    return good;
}

/* lower_class_target_fits checked the source signature of every arm. Require
 * the corresponding physical declaration before copying its parameters. */
static bool lower_class_dispatch_fits(Lower *c, XrLirFunction handle, uint32_t parameters, uint32_t hidden) {
    if (handle.module != c->module || !handle.id || handle.id > c->module->function_count) return false;
    const XrLirFunctionData *arm = &c->module->functions[handle.id - 1];
    return hidden <= UINT32_MAX - parameters && arm->parameter_count == parameters + hidden &&
        arm->parameter_types && (!hidden || arm->parameter_types[parameters] == XR_LIR_STATE);
}

static bool lower_class_dispatch_arm_fits(Lower *c, uint32_t target, uint32_t parameters) {
    return target < c->source->function_count && c->active[target] &&
        c->source->functions[target].parameter_count == parameters &&
        lower_class_dispatch_fits(c,c->functions[target],parameters,lower_hidden_state(c,target));
}

/* Slice binding demand already needs the full receiving directory while
 * lowering bodies. Materialize ordinary dispatch helpers before publishing
 * it, using the same checked call sites and trailing State capability. */
static bool lower_prepare_class_dispatch(Lower *c) {
    for (uint32_t n = 0; n < c->source->function_count; ++n) {
        LowerClassCall *calls = c->class_calls[n].calls;
        if (!c->active[n] || !calls) continue;
        const XrXirFunction *body = &c->source->functions[n];
        LowerFunction caller = {.owner=c,.source=body};
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            LowerClassCall *method = &calls[i];
            if (!method->callee || body->instructions[i].op == XR_XIR_INVOKE_INDIRECT) continue;
            c->function = n; c->instruction = i;
            uint32_t explicit_count = lower_class_arguments(c, &body->instructions[i]);
            if (explicit_count == UINT32_MAX || method->override_count == UINT32_MAX ||
                (method->override_count && !method->overrides) ||
                !lower_class_dispatch_arm_fits(c,method->callee - 1,explicit_count + 1))
                return lower_unsupported(c, "class dispatch target differs from its declaration");
            for (uint32_t a = 0; a < method->override_count; ++a)
                if (!lower_class_dispatch_arm_fits(c,method->overrides[a],explicit_count + 1))
                    return lower_unsupported(c, "class dispatch override differs from its declaration");
            XrLirFunction selected = c->functions[method->callee - 1];
            uint32_t hidden = lower_hidden_state(c, method->callee - 1);
            uint32_t previous = c->module->function_count;
            if (!lower_class_dispatch(&caller, method, &body->instructions[i], &selected, &hidden)) return false;
            if (selected.id == c->functions[method->callee - 1].id) continue;
            if (selected.id <= previous || !lower_class_dispatch_fits(c,selected,explicit_count + 1,hidden))
                return lower_unsupported(c, "class dispatch helper has no receiving function");
        }
    }
    return true;
}
