/* Lower a verified method family to ordinary typed LIR calls. */
typedef struct LowerDispatchArm {
    XrLirValue *arguments;
    /* What the helper owns while the callee borrows it. */
    XrLirValue *owners;
    uint32_t owner_count;
    XrLirType receiver, result, error; /* of the helper */
    XrLirArrayShape array_result;
    XrLirType row; /* Of the Array that carries the result out of a task. */
    XrLirType yielded; /* Of the Array in which a generator hands its error over. */
    uint32_t parameters;
    XrLirSource source;
} LowerDispatchArm;

static bool lower_class_dispatch_error(Lower *, const LowerDispatchArm *, XrLirBlock, XrLirType);
static bool lower_task_wrap(Lower *, XrLirBlock, XrLirType row, XrLirSource, bool owned, XrLirValue *);
static bool lower_generator_fail(Lower *, XrLirBlock, XrLirType row, XrLirSource, XrLirValue error);
static bool lower_dispatch_indirect(const XrLirInstruction *call) {
    return !call->callee.id;
}

static bool lower_dispatch_retire(Lower *c, XrLirBlock block, const LowerDispatchArm *arm) {
    for (uint32_t p = arm->owner_count; p-- > 0;) {
        const XrLirType type = c->module->functions[block.function - 1].values[arm->owners[p].id - 1].type;
        XrLirInstruction drop = {.op=lower_drop_operation(type),.type=XR_LIR_UNIT,.operands=&arm->owners[p],
            .operand_count=1,.source=arm->source};
        if (!lower_build(c, xr_lir_emit_effect(c->module, block, &drop))) return false;
    }
    return true;
}
/* The owners of the helper enter BLOCK after its first FIRST parameters. */
static bool lower_dispatch_receive(Lower *c, XrLirBlock block, const LowerDispatchArm *arm, uint32_t first) {
    for (uint32_t p = 0; p < arm->owner_count; ++p)
        if (!lower_build(c, xr_lir_block_parameter(c->module, block, first + p, &arm->owners[p]))) return false;
    return true;
}

/* Each outcome of an arm that can throw enters a block of its own, which
 * receives its value and the owners of the helper. The arm goes on where it
 * returned. */
static bool lower_class_dispatch_invoke(Lower *c, const LowerDispatchArm *arm, XrLirBlock *block,
    XrLirInstruction *call, XrLirType thrown, XrLirValue *returned) {
    XrLirFunction dispatch = {block->module, block->function};
    const uint32_t produced = arm->result != XR_LIR_UNIT, owners = arm->owner_count;
    /* The value of an outcome stands in front of the types of the owners. */
    XrLirType *types = lower_alloc(c, (size_t)owners + 1, sizeof(*types));
    XrLirValue *passed = lower_alloc(c, owners, sizeof(*passed));
    bool good = types && (passed || !owners);
    for (uint32_t p = 0; good && p < owners; ++p) {
        passed[p] = arm->owners[p];
        types[1 + p] = c->module->functions[dispatch.id - 1].values[passed[p].id - 1].type;
    }
    XrLirBlock normal = {0}, failed = {0};
    call->op = lower_dispatch_indirect(call) ? XR_LIR_INVOKE_INDIRECT : XR_LIR_INVOKE;
    call->edge_count = 2;
    if (good) types[0] = arm->result;
    good = good && lower_build(c, xr_lir_add_block(c->module, dispatch, produced + owners ? types + !produced : NULL,
        produced + owners, &normal));
    if (good) types[0] = thrown;
    good = good && lower_build(c, xr_lir_add_block(c->module, dispatch, types, 1 + owners, &failed));
    if (good) {
        call->edges[0] = (XrLirEdge){normal, passed, owners};
        call->edges[1] = (XrLirEdge){failed, passed, owners};
        good = (!produced || lower_build(c, xr_lir_block_parameter(c->module, normal, 0, returned))) &&
            (arm->result != XR_LIR_ARRAY ||
                lower_build(c, xr_lir_set_array_shape(c->module, *returned, &arm->array_result))) &&
            lower_build(c, xr_lir_set_terminator(c->module, *block, call)) &&
            lower_class_dispatch_error(c, arm, failed, thrown) && lower_dispatch_receive(c, normal, arm, produced);
    }
    xr_free(passed);
    xr_free(types);
    *block = normal;
    return good;
}

static bool lower_class_dispatch_error(Lower *c, const LowerDispatchArm *arm, XrLirBlock block, XrLirType thrown) {
    XrLirFunction dispatch = {block.module, block.function};
    XrLirValue error = {0};
    XrLirInstruction leave = {.op=XR_LIR_RETURN_ERROR,.type=XR_LIR_UNIT,.operands=&error,
        .operand_count=1,.source=arm->source};
    if (!lower_build(c, xr_lir_block_parameter(c->module, block, 0, &error)) ||
        !lower_dispatch_receive(c, block, arm, 1)) return false;
    /* A cancelled arm enters here as well, without an error. */
    if (c->module->functions[dispatch.id - 1].may_suspend &&
        !lower_synthetic_status_projected(c, dispatch, &block, thrown, &error, arm->source, arm->owners,
            arm->owner_count)) return false;
    if (arm->yielded)
        return lower_dispatch_retire(c, block, arm) && lower_generator_fail(c, block, arm->yielded, arm->source, error);
    return lower_dispatch_retire(c, block, arm) && lower_error_carried(c, block, arm->error, true, &error) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &leave));
}

/* Makes the call of an arm, whose callee throws THROWN if it throws at all,
 * and leaves the helper with its outcome. */
static bool lower_class_dispatch_leave(Lower *c, XrLirBlock block, const LowerDispatchArm *arm,
    XrLirInstruction *call, XrLirType thrown, bool suspends) {
    XrLirFunction dispatch = {block.module, block.function};
    XrLirValue returned = {0};
    bool good = thrown ? lower_class_dispatch_invoke(c, arm, &block, call, thrown, &returned) :
        arm->result == XR_LIR_UNIT ? lower_build(c, xr_lir_emit_effect(c->module, block, call)) :
        lower_build(c, xr_lir_emit_value(c->module, block, call, &returned));
    /* The helper retires its owners on every outcome of the callee. */
    if (good && !thrown && suspends)
        good = lower_synthetic_status_projected(c, dispatch, &block, arm->result, &returned, arm->source,
            arm->owners, arm->owner_count);
    good = good && lower_dispatch_retire(c, block, arm);
    if (good && arm->row) good = lower_task_wrap(c, block, arm->row, arm->source, true, &returned);
    XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operand_count=returned.id ? 1u : 0u,
        .operands=&returned,.source=arm->source};
    return good && lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_class_dispatch_return(Lower *c, XrLirBlock block, const LowerDispatchArm *arm, uint32_t target) {
    XrLirFunction callee = c->functions[target];
    const XrLirFunctionData *method = &c->module->functions[callee.id - 1];
    XrLirType expected = method->parameter_types[0], thrown = method->error;
    bool suspends = method->may_suspend;
    LowerDispatchArm own = *arm;
    XrLirValue receiver = arm->arguments[0];
    /* The helper borrows its formals and owns only a receiver that it adopted. */
    if (arm->receiver != expected) {
        XrLirInstruction adopt = {.op=XR_LIR_CLASS_ADOPT,.type=expected,.operands=&receiver,
            .operand_count=1,.source=arm->source};
        if (!lower_build(c, xr_lir_emit_value(c->module, block, &adopt, &arm->arguments[0]))) return false;
        own.owners = arm->arguments;
        own.owner_count = 1;
    }
    XrLirInstruction call = {.op=XR_LIR_CALL,.type=arm->result,.callee=callee,.operands=arm->arguments,
        .operand_count=arm->parameters + lower_hidden_state(c,target),.source=arm->source};
    bool good = lower_class_dispatch_leave(c, block, &own, &call, thrown, suspends);
    arm->arguments[0] = receiver;
    return good;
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
            lower_adopts(c, method->overrides[i]) == lower_adopts(c, method->callee - 1);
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
    XrLirType result = base->result, error = base->error;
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
            .parameter_count=count,.result=result,.result_lender=base->result_lender,.error=error,.kind=XR_LIR_FUNCTION_DEFINITION,.may_suspend=base->may_suspend,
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
    LowerDispatchArm arm = {.arguments=arguments,.receiver=receiver,.result=result,.error=error,
        .array_result=array_result,.parameters=parameters,.source=source};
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
            lower_class_dispatch_return(c, matched, &arm, target) &&
            lower_class_dispatch_receive(c, next, &owners, arguments);
    }
    if (good)
        good = lower_class_dispatch_return(c, next, &arm, method->callee - 1);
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
    return target < c->source->function_count && lower_active(c, target) &&
        c->source->functions[target].parameter_count == parameters &&
        lower_class_dispatch_fits(c,c->functions[target],parameters,lower_hidden_state(c,target));
}

/* Slice binding demand already needs the full receiving directory while
 * lowering bodies. Materialize ordinary dispatch helpers before publishing
 * it, using the same checked call sites and trailing State capability. */
static bool lower_prepare_class_dispatch(Lower *c) {
    for (uint32_t n = 0; n < c->source->function_count; ++n) {
        LowerClassCall *calls = c->class_calls[n].calls;
        if (!lower_active(c, n) || !calls) continue;
        const XrXirFunction *body = &c->source->functions[n];
        LowerFunction caller = {.owner=c,.source=body};
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            LowerClassCall *method = &calls[i];
            if (!method->callee) continue;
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
