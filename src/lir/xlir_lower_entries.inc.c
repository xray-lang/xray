/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_entries.inc.c - Function bodies and executable entry wrappers
 *
 * KEY CONCEPT:
 *   The selected entry determines the calling convention used by its wrapper.
 */
/* A synthesized operation transfers an owned result only on success.
 * A projected storage owner crosses both edges; a failed operation
 * must retire it before propagating the status. */
static bool lower_synthetic_status_projected(Lower *c, XrLirFunction function, XrLirBlock *block,
    XrLirType type, XrLirValue *result, XrLirSource source, XrLirValue *projected, uint32_t projections) {
    if (!c->module->functions[function.id - 1].may_suspend)
        return lower_unsupported(c, "suspension in a synchronous helper");
    XR_CHECK(!projections || projected, "a synthetic call names the owners it projects");
    XrLirBlock normal = {0}, failure = {0};
    XrLirValue status = {0}, delivered = {0}, formal = {0};
    XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS, .type=XR_LIR_U8, .source=source};
    XrLirInstruction branch = {.op=XR_LIR_FAIL_BR, .type=XR_LIR_UNIT, .operands=&status, .operand_count=1,
        .edge_count=2, .source=source};
    XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT, .operands=&delivered,
        .operand_count=1, .source=source};
    /* The branch passes on an owner, and all that its block received. */
    const XrLirValueData *made = type == XR_LIR_UNIT ? NULL :
        &c->module->functions[function.id - 1].values[result->id - 1];
    const XrLirArrayShape shape = {made ? made->array_element : XR_LIR_TYPE_INVALID};
    const bool carried = made && (made->parameter || xr_lir_block_owner_type(c->module, type));
    XrLirType *success = lower_alloc(c, (size_t)projections + 1, sizeof(*success));
    XrLirType *failed = lower_alloc(c, (size_t)projections + 1, sizeof(*failed));
    XrLirValue *arguments = lower_alloc(c, (size_t)projections + 1, sizeof(*arguments));
    bool good = success && failed && arguments;
    if (good) { success[0] = type; failed[0] = XR_LIR_U8; }
    if (good && carried) arguments[0] = *result;
    for (uint32_t p = 0; good && p < projections; ++p) {
        success[carried + p] = failed[1 + p] = c->module->functions[function.id - 1].values[projected[p].id - 1].type;
        arguments[carried + p] = projected[p];
    }
    uint32_t count = carried + projections;
    good = good && lower_build(c, xr_lir_add_block(c->module, function, count ? success : NULL, count, &normal)) &&
        lower_build(c, xr_lir_add_block(c->module, function, failed, 1 + projections, &failure)) &&
        lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &delivered)) &&
        lower_build(c, xr_lir_emit_value(c->module, *block, &read, &status));
    if (good && carried)
        good = lower_build(c, xr_lir_block_parameter(c->module, normal, 0, &formal)) &&
            (!xr_lir_internal_array_type(type) || lower_build(c, xr_lir_set_array_shape(c->module, formal, &shape)));
    for (uint32_t p = projections; good && p-- > 0;) {
        XrLirValue retired = {0};
        XrLirInstruction drop = {.op=lower_drop_operation(failed[1 + p]), .type=XR_LIR_UNIT,
            .operands=&retired, .operand_count=1};
        good = lower_build(c, xr_lir_block_parameter(c->module, normal, carried + p, &projected[p])) &&
            lower_build(c, xr_lir_block_parameter(c->module, failure, 1 + p, &retired)) &&
            lower_build(c, xr_lir_emit_effect(c->module, failure, &drop));
    }
    if (good) {
        branch.edges[0] = (XrLirEdge){normal, count ? arguments : NULL, count};
        branch.edges[1] = (XrLirEdge){failure, projections ? &arguments[carried] : NULL, projections};
        good = lower_build(c, xr_lir_set_terminator(c->module, *block, &branch)) &&
            lower_build(c, xr_lir_set_terminator(c->module, failure, &leave));
    }
    xr_free(arguments);
    xr_free(failed);
    xr_free(success);
    if (!good) return false;
    *block = normal;
    if (carried) *result = formal;
    return true;
}

static bool lower_host_function(Lower *c, uint32_t index) {
    return lower_native_entry(c, index) || lower_unsupported(c, "unregistered host leaf");
}

static bool lower_library_callable(Lower *c, XrLirFunction function) {
    XrLirBlock block = {0};
    XrLirValue arguments[3] = {{0}}, result = {0};
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, block)))
        return false;
    for (uint32_t p = 0; p < 3; ++p)
        if (!lower_build(c, xr_lir_function_parameter(c->module, function, p, &arguments[p])))
            return false;
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_F64, .callee=c->library_call,
        .operands=arguments, .operand_count=3, .source=lower_source(c)};
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
    return lower_build(c, xr_lir_emit_value(c->module, block, &call, &result)) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_constructor_fields_supported(Lower *c, uint32_t index) {
    const XrXirDeclarations *declarations = c->source->declarations;
    if (!declarations || !declarations->functions) return true;
    const XrXirFunctionIdentity *identity = &declarations->functions[index];
    if (identity->method_kind != XR_XIR_CONSTRUCTOR_FIELDS) return true;
    const XrXirTypes *types = c->source->types;
    const XrXirNominalTable *nominals = types ? types->nominals : NULL;
    XrXirType result = c->source->functions[index].result;
    // Checked constructor stages return Unit when the class has no fields.
    if (result == XR_XIR_UNIT) return true;
    const XrXirTypeNode *tuple = xr_xir_type_node(types, result);
    if (!nominals || !identity->nominal_owner || identity->nominal_owner > nominals->count ||
        !tuple || tuple->kind != XR_XIR_TYPE_TUPLE || (tuple->parameter_count && !tuple->parameters)) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked class constructor field signature");
        return false;
    }
    const uint32_t owner = identity->nominal_owner - 1;
    const XrXirNominalIdentity *projected = nominals->identities ? &nominals->identities[owner] : NULL;
    const XrXirNominalDeclaration *declared = nominals->declarations ? &nominals->declarations[owner] : NULL;
    if (projected ? projected->field_count != tuple->parameter_count || (tuple->parameter_count && !projected->fields) :
        !declared || declared->field_count != tuple->parameter_count || (tuple->parameter_count && !declared->fields)) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked class constructor field owner");
        return false;
    }
    return true;
}

static bool lower_parallel_body(Lower *c, XrLirFunction function, XrLirOp operation) {
    XrLirValue arguments[7], result;
    const XrLirType type = c->module->functions[function.id - 1].result;
    const uint32_t count = c->module->functions[function.id - 1].parameter_count;
    XR_CHECK(count <= sizeof(arguments) / sizeof(arguments[0]), "the library declares the primitives of a batch");
    XrLirBlock block;
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, block))) return false;
    for (uint32_t p = 0; p < count; ++p)
        if (!lower_build(c, xr_lir_function_parameter(c->module, function, p, &arguments[p]))) return false;
    const XrLirInstruction batch = {.op=operation, .type=type,
        .operands=arguments, .operand_count=count, .source=lower_source(c)};
    const bool value = type != XR_LIR_UNIT;
    const XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT,
        .operands=value ? &result : NULL, .operand_count=value ? 1u : 0u};
    return lower_build(c, value ? xr_lir_emit_value(c->module, block, &batch, &result) :
            xr_lir_emit_effect(c->module, block, &batch)) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_function_body(Lower *c, uint32_t index, bool consuming) {
    c->function = index;
    c->block = 0;
    c->instruction = UINT32_MAX;
    if (!lower_constructor_fields_supported(c, index)) return false;
    if (c->library_call.id && index == c->library.function)
        return lower_library_callable(c, c->functions[index]);
    if (lower_package_c_i64(c, index)) return true;
    const XrLirOp primitive = lower_parallel_primitive(c, index);
    if (primitive != XR_LIR_OP_INVALID) return lower_parallel_body(c, c->functions[index], primitive);
    if (!c->source->functions[index].block_count) return lower_host_function(c, index);
    LowerFunction f = {.owner = c, .source = &c->source->functions[index],
        .function = consuming ? c->consuming[index] : c->bodies[index].id ? c->bodies[index] : c->functions[index],
        .consuming = consuming};
    if (lower_automatic_test_deadline(c, index))
        c->module->functions[f.function.id - 1].test_deadline_guarded = true;
    bool good = lower_sole_users(&f) && lower_build(c, xr_lir_define_function(c->module, f.function)) && lower_order(&f) &&
                lower_cell_inventory(&f) && lower_string_updates(&f) &&
                lower_liveness(&f) && lower_blocks(&f);
    for (uint32_t p = 0; p < f.source->parameter_count && good; ++p)
        good = lower_build(c, xr_lir_function_parameter(c->module, f.function, p, &f.values[p]));
    if (lower_hidden_state(c, index) && good)
        good = lower_build(c, xr_lir_function_parameter(c->module, f.function,
            f.source->parameter_count, &f.state));
    if (good) good = lower_adopt_formals(&f) && lower_early_storage(&f);
    for (uint32_t n = 0; n < f.ordered && good; ++n) {
        uint32_t b = f.order[n];
        XrLirBlock entry = f.blocks[b];
        if (!entry.id) {
            f.reachable[b] = 0;
            continue;
        }
        good = lower_body(&f, b) && lower_unwind_follow(&f, b);
        if (f.exits) f.exits[b] = f.blocks[b];
        f.blocks[b] = entry;
    }
    if (good) good = lower_view_cleanups_finish(&f);
    for (uint32_t b = 0; b < f.source->block_count && good; ++b) {
        if (!f.reachable[b]) continue;
        f.active_entry = f.blocks[b];
        if (f.exits && f.exits[b].id) f.blocks[b] = f.exits[b];
        good = lower_terminator(&f, b);
        f.blocks[b] = f.active_entry;
    }
    /* Both write in front of a landing. The loans end before what they read. */
    if (good && lower_can_cancel(&f)) good = lower_cell_landings(&f) && lower_view_failure_cleanups(&f);
    lower_function_free(&f);
    return good;
}
#include "xlir_lower_ref_entries.inc.c"

static bool lower_function(Lower *c, uint32_t index) {
    return lower_function_body(c, index, false) && (!c->bodies[index].id || lower_ref_entry(c, index)) &&
        (!c->consumed || !c->consumed[index] || lower_function_body(c, index, true));
}

static bool lower_uncaught_invoke(Lower *c,XrLirFunction wrapper,XrLirBlock *block,
    XrLirInstruction call,XrLirType error) {
    XrLirBlock success={0},failure={0};
    XrLirValue received={0};
    XrLirInstruction uncaught={.op=XR_LIR_UNCAUGHT_ERROR,.type=XR_LIR_UNIT,
        .operands=&received,.operand_count=1};
    if (!lower_build(c,xr_lir_add_block(c->module,wrapper,NULL,0,&success)) ||
        !lower_build(c,xr_lir_add_block(c->module,wrapper,&error,1,&failure)) ||
        !lower_build(c,xr_lir_block_parameter(c->module,failure,0,&received)) ||
        !lower_error_report(c,error,&uncaught.bits)) return false;
    call.op=XR_LIR_INVOKE;
    call.edges[0].target=success;
    call.edges[1].target=failure;
    call.edge_count=2;
    if (!lower_build(c,xr_lir_set_terminator(c->module,*block,&call)) ||
        !lower_build(c,xr_lir_set_terminator(c->module,failure,&uncaught))) return false;
    *block=success;
    return true;
}

/* Test sessions execute unit actions. Preserve the uncaught typed result at
 * the action boundary while leaving the file initializer owned by the session. */
static bool lower_test_action(Lower *c, uint32_t selected, XrLirFunction *output) {
    if (!lower_function_error(c, selected)) {
        *output = c->functions[selected];
        return true;
    }
    char name[48];
    int length = snprintf(name, sizeof(name), "$test_error_%u", selected);
    XR_DCHECK(length > 0 && (size_t)length < sizeof(name), "test action name fits");
    XrLirType capability = XR_LIR_STATE;
    bool stateful = lower_hidden_state(c, selected);
    XrLirFunctionSpec spec = {.name = name, .name_length = (size_t)length,
        .parameters = stateful ? &capability : NULL, .parameter_count = stateful,
        .result = XR_LIR_UNIT, .main_only = (c->source->declarations->functions[selected].promises & XR_XIR_FUNCTION_MAIN) != 0};
    lower_merge_control(c, selected, &spec);
    XrLirFunction wrapper = {0};
    XrLirBlock block = {0};
    XrLirValue state = {0};
    if (!lower_build(c, xr_lir_declare_function(c->module, &spec, &wrapper)) ||
        !lower_build(c, xr_lir_define_function(c->module, wrapper)) ||
        !lower_build(c, xr_lir_add_block(c->module, wrapper, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, wrapper, block)) ||
        (stateful && !lower_build(c, xr_lir_function_parameter(c->module, wrapper, 0, &state))))
        return false;
    c->module->functions[wrapper.id - 1].test_error_boundary = true;
    XrLirInstruction call = {.type = XR_LIR_UNIT, .callee = c->functions[selected],
        .operands = stateful ? &state : NULL, .operand_count = stateful};
    XrLirInstruction ret = {.op = XR_LIR_RET, .type = XR_LIR_UNIT};
    XrLirType error = lower_function_error_type(c, selected);
    if (!lower_uncaught_invoke(c, wrapper, &block, call, error) ||
        !lower_build(c, xr_lir_set_terminator(c->module, block, &ret)))
        return false;
    *output = wrapper;
    return true;
}

static bool lower_wrapper(Lower *c, uint32_t entry, XrLirFunction *output) {
    const XrXirDeclarations *d = c->source->declarations;
    XrLirType capability = XR_LIR_STATE;
    bool stateful = c->state_layout.slot_count != 0;
    XrLirFunctionSpec spec = {.name = "main", .name_length = 4,
        .parameters = stateful ? &capability : NULL, .parameter_count = stateful ? 1u : 0u,
        .result = entry == UINT32_MAX ? XR_LIR_UNIT : lower_type(c, c->source->functions[entry].result),
        .main_only = entry != UINT32_MAX && (d->functions[entry].promises & XR_XIR_FUNCTION_MAIN) != 0};
    if (entry != UINT32_MAX) lower_merge_control(c, entry, &spec);
    for (uint32_t i = 0; i < c->initialization_count; ++i)
        lower_merge_control(c, d->modules[c->module_order[i]].initializer, &spec);
    XrLirFunction wrapper = {0};
    XrLirBlock block = {0};
    XrLirValue result = {0}, state = {0};
    if (!lower_build(c, xr_lir_declare_function(c->module, &spec, &wrapper)) ||
        (stateful && !lower_build(c, xr_lir_set_state_entry(c->module, wrapper))) ||
        !lower_build(c, xr_lir_define_function(c->module, wrapper)) ||
        ((c->initializer_errors || (entry != UINT32_MAX && lower_function_error(c,entry))) &&
            !lower_build(c,xr_lir_set_startup_entry(c->module,wrapper,d->module_count))) ||
        !lower_build(c, xr_lir_add_block(c->module, wrapper, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, wrapper, block)) ||
        (stateful && !lower_build(c, xr_lir_function_parameter(c->module, wrapper, 0, &state))))
        return false;
    uint32_t call_count = c->initialization_count + (entry != UINT32_MAX);
    for (uint32_t i = 0; i < call_count; ++i) {
        bool initializer = i < c->initialization_count;
        uint32_t module = initializer ? c->module_order[i] : d->root_module;
        uint32_t selected = initializer ? d->modules[module].initializer : entry;
        if (c->source->functions[selected].parameter_count)
            return lower_unsupported(c, "module execution root parameters");
        XrLirInstruction boundary = {.op = XR_LIR_MODULE_BEGIN, .type = XR_LIR_UNIT,
            .operands = &state, .operand_count = 1, .bits = module};
        if (stateful && initializer &&
            !lower_build(c, xr_lir_emit_effect(c->module, block, &boundary))) return false;
        XrLirInstruction call = {.op = XR_LIR_CALL,
            .type = lower_type(c, c->source->functions[selected].result),
            .callee = c->functions[selected], .operands = &state,
            .operand_count = lower_hidden_state(c, selected)};
        if (lower_function_error(c,selected)) {
            if (!lower_uncaught_invoke(c,wrapper,&block,call,lower_function_error_type(c, selected))) return false;
        } else if (!lower_build(c, call.type == XR_LIR_UNIT
            ? xr_lir_emit_effect(c->module, block, &call)
            : xr_lir_emit_value(c->module, block, &call, &result))) return false;
        boundary.op = XR_LIR_MODULE_READY;
        if (stateful && initializer &&
            !lower_build(c, xr_lir_emit_effect(c->module, block, &boundary))) return false;
    }
    XrLirInstruction ret = {.op = XR_LIR_RET, .type = XR_LIR_UNIT,
        .operands = spec.result == XR_LIR_UNIT ? NULL : &result,
        .operand_count = spec.result == XR_LIR_UNIT ? 0u : 1u};
    if (!lower_build(c, xr_lir_set_terminator(c->module, block, &ret))) return false;
    *output = wrapper;
    return true;
}
