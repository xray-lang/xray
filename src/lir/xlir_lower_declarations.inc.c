/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_declarations.inc.c - LIR function declarations and entry conventions
 *
 * KEY CONCEPT:
 *   Each entry describes which formal owners the function adopts.
 */
/* The consuming twin shares the signature and differs only in its consumed
 * formals and its name. A body behind an entry has the variables that closures
 * share where the entry has references. */
static bool lower_declare_function(Lower *c, uint32_t index, LowerForm form, XrLirFunction *output) {
    const bool twin = form == LOWER_CONSUMING;
    c->function = index;
    c->instruction = UINT32_MAX;
    const bool worker = (c->function_flags[index] & LOWER_TASK_WORKER) != 0;
    const uint8_t control = lower_control(c, index);
    const bool has_control = (control & LOWER_HAS_CONTROL) != 0;
    if (worker && !has_control) return lower_unsupported(c, "unresolved go worker suspension effect");
    const XrXirFunction *f = &c->source->functions[index];
    const XrXirFunctionIdentity *identity = &c->source->declarations->functions[index];
    XrLirType result = lower_generator_body(c, index) ? XR_LIR_UNIT : lower_type(c, f->result);
    XrLirArrayShape result_shape = {lower_array_element(c, f->result)};
    size_t name_length = f->name_length;
    if (name_length > SIZE_MAX - 32) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "function name size overflow");
        return false;
    }
    char *name = lower_alloc(c, (size_t) f->name_length + 32, 1);
    uint32_t hidden = lower_hidden_state(c, index);
    if (hidden > UINT32_MAX - f->parameter_count) {
        xr_free(name);
        return lower_unsupported(c, "module parameter count");
    }
    uint32_t count = f->parameter_count + hidden;
    XrLirType *parameters = lower_alloc(c, count, sizeof(*parameters));
    if (!name || (count && !parameters)) {
        xr_free(name);
        xr_free(parameters);
        return false;
    }
    int prefix = snprintf(name, 32, "f%u_", index);
    if (prefix < 0 || prefix >= 32) {
        lower_error(c, XR_LIR_OUTPUT_ERROR, "cannot format LIR function identity");
        xr_free(name);
        xr_free(parameters);
        return false;
    }
    memcpy(name + prefix, f->name, f->name_length);
    size_t full_length = (size_t)prefix + f->name_length;
    static const char *const suffixes[] = {"", "$consume", "$body"};
    const size_t suffix_length = strlen(suffixes[form]);
    memcpy(name + full_length, suffixes[form], suffix_length);
    full_length += suffix_length;
    uint32_t contract_count = 0;
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        parameters[p] = lower_type(c, f->parameters[p]);
        const bool shared = p < identity->capture_count || (form == LOWER_BODY && lower_ref_captured(c, index, p));
        if (shared && lower_owned_cell(c, index, p))
            parameters[p] = lower_owned_cell_type(c, f->parameters[p]);
        if (parameters[p] == XR_LIR_I64_CELL && !shared) {
            if (c->closure_types && c->closure_types[index] && (p || count != 1 || identity->capture_count)) {
                xr_free(name);
                xr_free(parameters);
                return lower_unsupported(c, "function reference with a scalar ref parameter");
            }
            parameters[p] = XR_LIR_I64_REF;
        }
        if (parameters[p] == XR_LIR_ARRAY_CELL) {
            XrLirType element = lower_array_element(c, xr_xir_cell_element(c->source->types, f->parameters[p]));
            if (!xr_lir_internal_array_carrier(c->module, XR_LIR_ARRAY_REF, element)) {
                xr_free(name);
                xr_free(parameters);
                return lower_unsupported(c, "ref Array parameter for this element type");
            }
            parameters[p] = XR_LIR_ARRAY_REF;
        }
        if (parameters[p] == XR_LIR_MAP_STRING_I64_CELL) parameters[p] = XR_LIR_MAP_STRING_I64_REF;
        if (parameters[p] == XR_LIR_STRING_CELL) { parameters[p] = XR_LIR_STRING_REF; c->string_appends = true; }
        XrLirCallableType callable;
        contract_count += parameters[p] >= XR_LIR_TYPE_COUNT &&
            xr_lir_callable_type_view(c->module, parameters[p], &callable) == XR_LIR_OK;
    }
    if (hidden) parameters[f->parameter_count] = XR_LIR_STATE;
    XrLirFunctionCallableParameter *contracts = lower_alloc(c, contract_count, sizeof(*contracts));
    if (contract_count && !contracts) { xr_free(name); xr_free(parameters); return false; }
    uint32_t contract = 0;
    for (uint32_t p = 0; contract_count && p < f->parameter_count; ++p) {
        XrLirCallableType callable;
        if (parameters[p] < XR_LIR_TYPE_COUNT ||
            xr_lir_callable_type_view(c->module, parameters[p], &callable) != XR_LIR_OK) continue;
        /* A captured value has no contract of its own: its environment decides. */
        contracts[contract++] = (XrLirFunctionCallableParameter){.parameter=p,
            .contract={.type=parameters[p], .mode=XR_PARAM_READ,
                .escaping=p < identity->capture_count ? !lower_closure_fact(c, index, p, LOWER_VALUE_BOUNDED) :
                    xr_xir_function_parameter_escaping(f, p)}};
    }
    XrLirFunctionSpec spec = {.name = name,
                              .name_length = full_length,
                              .parameters = parameters,
                              .parameter_count = count,
                              .result = result,
                              .generator = lower_generator_body(c, index) ? lower_type(c, f->result) : XR_LIR_TYPE_INVALID,
                              .main_only = (identity->promises & XR_XIR_FUNCTION_MAIN) != 0,
                              .callable_parameters=contracts,
                              .callable_parameter_count=contract_count,
                              .may_suspend = (control & LOWER_MAY_SUSPEND) != 0,
                              .suspend_conditional = (control & LOWER_CONDITIONAL) != 0,
                              .task_name_offset = worker ? (uint32_t)prefix : 0,
                              .task_name_length = worker ? f->name_length : 0};
    if (lower_function_error(c,index)) {
        spec.error = lower_function_error_type(c, index);
        if (spec.task_name_length && !xr_lir_fieldless_error(c->module, spec.error, NULL)) {
            XrLirLiteral metadata = {0};
            if (!lower_build(c, xr_lir_error_literal(c->module, spec.error, &metadata))) return false;
            spec.task_error_literal = metadata.id;
        }
        if (c->initializer_owner[index]!=UINT32_MAX) spec.initializer_module=c->initializer_owner[index]+1;
    }
    if (lower_core_assertion(c, index)) {
        spec.kind = XR_LIR_FUNCTION_EXTERNAL;
        spec.extern_kind = XR_LIR_EXTERN_ASSERT_CONDITION;
    }
    uint32_t *adopted = NULL;
    bool good = lower_consumed_formals(c, index, twin, &spec.consumed_parameter_count, &adopted);
    spec.consumed_parameters = adopted;
    if (good) good = lower_build(c, xr_lir_declare_function(c->module, &spec, output));
    xr_free(adopted);
    if (good && spec.result == XR_LIR_ARRAY)
        good = lower_build(c, xr_lir_set_array_result(c->module, *output, &result_shape));
    for (uint32_t p = 0; p < f->parameter_count && good; ++p) {
        XrXirType type = f->parameters[p];
        if (lower_boxed_formal(c, f, p) || (form == LOWER_BODY && lower_boxed(c, f, p))) continue;
        if (xr_xir_type_is_cell(c->source->types, type)) type = xr_xir_cell_element(c->source->types, type);
        if (lower_array_element(c, type)) {
            XrLirValue value = {0};
            XrLirArrayShape shape = {lower_array_element(c, type)};
            good = lower_build(c, xr_lir_function_parameter(c->module, *output, p, &value)) &&
                lower_build(c, xr_lir_set_array_shape(c->module, value, &shape));
        }
    }
    if (good && form == LOWER_ENTRY && c->closure_types && c->closure_types[index]) {
        XrLirClosureTarget closure = {.callable=c->closure_types[index],
            .capture_count=lower_capture_prefix(c, index), .state_capture=hidden != 0};
        XrLirCallableType signature;
        if (xr_lir_callable_type_view(c->module, closure.callable, &signature) == XR_LIR_OK)
            for (uint32_t p = 0; p < signature.parameter_count && good; ++p)
                if (signature.parameters[p].mode == XR_PARAM_MOVE &&
                    !lower_formal_adopted(c, index, false, closure.capture_count + p))
                    good = lower_unsupported(c, "function value that owns an argument across a wait");
        if (good && f->parameter_count && xr_lir_class_ref_payload(c->module, parameters[f->parameter_count - 1])) {
            if (!has_control) good = lower_unsupported(c, "unresolved class ref callback suspension effect");
            else closure.scoped_class_ref = spec.may_suspend;
        }
        if (good) good = lower_build(c, xr_lir_set_closure_target(c->module, *output, closure));
    }
    xr_free(name);
    xr_free(parameters);
    xr_free(contracts);
    return good;
}
static bool lower_declare(Lower *c, uint32_t index) {
    if (lower_package_c_i64(c, index)) {
        const XrXirFunction *function = &c->source->functions[index];
        const uint32_t promises = c->source->declarations->functions[index].promises;
        const XrLirType parameter = XR_LIR_I64;
        const XrLirFunctionSpec spec = {.name = function->name, .name_length = function->name_length,
            .parameters = &parameter, .parameter_count = 1, .result = XR_LIR_I64,
            .kind = XR_LIR_FUNCTION_EXTERNAL, .extern_kind = XR_LIR_EXTERN_PACKAGE_C_I64,
            .main_only = (promises & XR_XIR_FUNCTION_MAIN) != 0,
            .package_pinned = (promises & XR_XIR_FUNCTION_PINNED) != 0,
            .package_blocks = (promises & XR_XIR_FUNCTION_PACKAGE_C_BLOCKS) != 0};
        return lower_build(c, xr_lir_declare_function(c->module, &spec, &c->functions[index]));
    }
    const XrNativeEntry *native = lower_native_entry(c, index);
    if (native) {
        const XrXirFunction *function = &c->source->functions[index];
        XrLirType parameters[XR_NATIVE_ENTRY_PARAMETERS];
        for (uint32_t p = 0; p < native->parameter_count; ++p) parameters[p] = lower_type(c, function->parameters[p]);
        const XrLirFunctionSpec spec = {.name = native->symbol, .name_length = strlen(native->symbol),
            .parameters = native->parameter_count ? parameters : NULL, .parameter_count = native->parameter_count,
            .result = lower_type(c, function->result), .kind = XR_LIR_FUNCTION_EXTERNAL,
            .extern_kind = XR_LIR_EXTERN_NATIVE,
            .native_entry = c->source->declarations->functions[index].native_callable};
        return lower_build(c, xr_lir_declare_function(c->module, &spec, &c->functions[index]));
    }
    return lower_declare_function(c, index, LOWER_ENTRY, &c->functions[index]) &&
        (!lower_captures_refs(c, index) || lower_declare_function(c, index, LOWER_BODY, &c->bodies[index]));
}
