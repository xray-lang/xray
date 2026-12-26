/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_callback_entry_cases.h - Opaque callback guards and numeric ownership
 */
/* An unknown caller passes the declared parameter of the second closure. The
 * third one captures a Cell that holds a function of its own. */
typedef enum CallbackEntryCase { CALLBACK_ENTRY_PLAIN, CALLBACK_ENTRY_PARAMETER, CALLBACK_ENTRY_CALLABLE_CELL } CallbackEntryCase;
typedef struct CallbackEntryOracle { const XirExecutionOwner *owner; uint32_t count; } CallbackEntryOracle;

static XrXirStatus callback_entry_oracle(void *context, const XirExecutionSite *site) {
    CallbackEntryOracle *oracle = context;
    CHECK(site->kind == XIR_EXECUTION_CALLBACK_ENTRY && site->parent_kind == XIR_EXECUTION_PENDING);
    CHECK(site->function == 1 && site->instruction == 4 && !site->callback_parameter);
    CHECK(!site->unresolved && site->declaration == 2 && site->argument_count == 1 && site->capture_count == 1);
    /* A Cell that holds a function leaves nothing unknown either: the same call
     * has a passed run of the closure, and callback_run_application checks that
     * it names what the Cell holds during and after the call. */
    CHECK(!site->remainder);
    XirExecutionArgument actual = {0};
    CHECK(xir_execution_argument(oracle->owner, site, 0, &actual) == XR_XIR_OK);
    CHECK(actual.function == 1 && actual.value == 2 && actual.cell);
    actual.value = 91;
    CHECK(xir_execution_argument(oracle->owner, site, 1, &actual) == XR_XIR_BAD_STRUCTURE && actual.value == 91);
    ++oracle->count;
    return XR_XIR_OK;
}

static uint32_t callback_entry_application(const XirStorageFlowView *view, uint32_t instruction) {
    uint32_t found = UINT32_MAX;
    for (uint32_t a = 0; a < view->application_count; ++a) {
        XirStorageApplication app = view->applications[a];
        if (app.kind != XIR_EXECUTION_CALLBACK_ENTRY) continue;
        CHECK(found == UINT32_MAX && app.function == 1 && app.declaration == 2);
        CHECK(app.instruction == instruction && app.parent_kind == XIR_EXECUTION_PENDING && !app.callback_parameter);
        CHECK(app.outcome == XIR_EXECUTION_NORMAL && app.reference != UINT32_MAX);
        bool identity = false;
        for (uint32_t b = 0; b < app.count; ++b) {
            XirStorageBinding binding = view->bindings[app.first + b];
            if (binding.formal_value) continue;
            CHECK(binding.formal_function == 2 && binding.actual_function == 1);
            CHECK(binding.actual_value == instruction - 2 && binding.actual_environment == XIR_EXECUTION_CURRENT_ENVIRONMENT);
            identity = true;
        }
        CHECK(identity);
        for (uint32_t e = 0; e < view->crossflow_count; ++e) CHECK(view->crossflows[e].application != a);
        found = a;
    }
    CHECK(found != UINT32_MAX);
    return found;
}

/* A closure that captured a function's place may leave another one there while
 * the call runs. What it leaves reaches the place through its own application. */
static void callback_run_application(const XirStorageFlowView *view, CallbackEntryCase kind, uint32_t instruction) {
    uint32_t found = 0, left = 0;
    for (uint32_t a = 0; a < view->application_count; ++a) {
        XirStorageApplication app = view->applications[a];
        if (app.kind != XIR_EXECUTION_PASSED_RUN) continue;
        ++found;
        CHECK(app.function == 1 && app.declaration == 2 && app.instruction == instruction);
        CHECK(app.parent_kind == XIR_EXECUTION_PENDING && app.outcome == XIR_EXECUTION_NORMAL);
        bool identity = false;
        for (uint32_t b = 0; b < app.count; ++b) {
            XirStorageBinding binding = view->bindings[app.first + b];
            CHECK(binding.formal_function == 2 && binding.actual_function == 1);
            identity |= !binding.formal_value && binding.actual_value == instruction - 2;
        }
        CHECK(identity && app.count > 1);
        for (uint32_t e = 0; e < view->crossflow_count; ++e) {
            XirStorageCrossFlow edge = view->crossflows[e];
            if (edge.application != a) continue;
            CHECK(edge.source_function == 2 && edge.target_function == 1);
            ++left;
        }
    }
    CHECK(found == (kind == CALLBACK_ENTRY_CALLABLE_CELL ? 1u : 0u) && !left == !found);
}

static XrXirStatus callback_entry_owner_case(CallbackEntryCase kind) {
    XrXirType callable = XR_XIR_CONSTRUCTED_TYPE_BASE, executor = callable + 1, cell = callable + 2;
    XrXirCallableParameter callback = {.type = callable};
    XrXirCallableParameter argument = {.type = XR_XIR_I64};
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_UNIT, .element = XR_XIR_NEVER,
            .parameters = &argument, .parameter_count = 1, .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED},
        {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_UNIT, .element = XR_XIR_NEVER,
            .parameters = &callback, .parameter_count = 1, .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED},
        {.kind = XR_XIR_TYPE_CELL, .element = XR_XIR_I64}
    };
    XrXirTypes types = {.nodes = nodes, .count = 3};
    bool parameter = kind == CALLBACK_ENTRY_PARAMETER, contents = kind == CALLBACK_ENTRY_CALLABLE_CELL;
    if (!parameter) { nodes[0].parameters = NULL; nodes[0].parameter_count = 0; }
    if (contents) nodes[2].element = callable;
    XrXirInstruction done = {.op = XR_XIR_RETURN};
    XrXirInstruction caller[] = {
        {.op = XR_XIR_CONST_INT, .type = XR_XIR_I64},
        {.op = XR_XIR_LOCAL_NEW, .type = nodes[2].element, .args = {1}},
        {.op = XR_XIR_PLACE_BORROW, .type = cell, .args = {2}},
        {.op = XR_XIR_FUNCTION_REF, .type = callable, .immediate = 2, .args = {0, 1}},
        {.op = XR_XIR_CALL_INDIRECT, .immediate = 0, .args = {1, 1}},
        {.op = XR_XIR_RETURN}
    };
    if (contents) caller[0] = (XrXirInstruction){.op = XR_XIR_FUNCTION_REF, .type = callable, .immediate = 0};
    XrXirInstruction entry[] = {{.op = XR_XIR_CONST_INT, .type = XR_XIR_I64}, {.op = XR_XIR_RETURN}};
    uint32_t operands[] = {3, 4};
    XrXirType captured_parameters[] = {cell, XR_XIR_I64};
    XrXirBlock blocks[] = {{.count = 1}, {.count = 6}, {.count = 1}, {.count = 2}};
    XrXirFunction functions[] = {
        {.instructions = &done, .instruction_count = 1, .blocks = blocks, .block_count = 1, .error_type = XR_XIR_NEVER},
        {.parameters = &executor, .parameter_count = 1, .instructions = caller, .instruction_count = 6,
            .blocks = blocks + 1, .block_count = 1, .operands = operands, .operand_count = 2, .error_type = XR_XIR_NEVER},
        {.parameters = captured_parameters, .parameter_count = 2, .instructions = &done, .instruction_count = 1,
            .blocks = blocks + 2, .block_count = 1, .error_type = XR_XIR_NEVER},
        {.result = XR_XIR_I64, .instructions = entry, .instruction_count = 2,
            .blocks = blocks + 3, .block_count = 1, .error_type = XR_XIR_NEVER}
    };
    if (!parameter) functions[2].parameter_count = 1;
    XrXirFunctionIdentity identities[] = {{0}, {0}, {.capture_owner = 2, .capture_count = 1}, {0}};
    XrXirSourceModule source = {.initializer = 0};
    XrXirDeclarations declarations = {.modules = &source, .module_count = 1, .functions = identities, .entry_function = 3};
    XrXirModule module = {.stage = XR_XIR_CHECKED, .types = &types, .functions = functions,
        .function_count = 4, .declarations = &declarations};
    EffectCheckedRoots *roots = NULL;
    XrXirStatus status = effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, false, NULL);
    CallbackEntryOracle oracle = {.owner = roots};
    if (status == XR_XIR_OK) status = xir_execution_visit_callback_entries(roots, callback_entry_oracle, &oracle);
    if (status == XR_XIR_OK) CHECK(oracle.count == 1);
    XirStorageFlowView view = {0};
    if (status == XR_XIR_OK) status = xir_storage_flow_seal(roots->storage, &view);
    uint32_t application = status == XR_XIR_OK ? callback_entry_application(&view, 4) : UINT32_MAX;
    if (status == XR_XIR_OK) callback_run_application(&view, kind, 4);
    uint32_t values[] = {0, 2, 3, 4, 5, 6, 7}, instructions[] = {1, 2, 3, 4, 5, 6};
    XirStorageRelocation relocation = {1, 8, 7, values, instructions};
    if (status == XR_XIR_OK) {
        const XirStorageApplication *previous = view.applications;
        status = xir_storage_flow_relocate(roots->storage, &relocation, 1, NULL);
        CHECK(xir_storage_flow_view(roots->storage, &view) == XR_XIR_OK);
        if (status != XR_XIR_OK) CHECK(view.applications == previous && view.applications[application].instruction == 4);
        else {
            CHECK(callback_entry_application(&view, 5) == application);
            callback_run_application(&view, kind, 5);
        }
    }
    effect_checked_roots_free(roots);
    if (status != XR_XIR_OK && fail_at == SIZE_MAX)
        fprintf(stderr, "callback entry owner status %u\n", status);
    return status;
}

static void callback_entry_owner_cases(void) {
    EffectMark baseline = effect_mark();
    for (CallbackEntryCase kind = CALLBACK_ENTRY_PLAIN; kind <= CALLBACK_ENTRY_CALLABLE_CELL; ++kind) {
        attempts = 0;
        CHECK(callback_entry_owner_case(kind) == XR_XIR_OK);
        size_t sites = attempts;
        effect_mark_check(baseline);
        for (size_t site = 0; site < sites; ++site) {
            attempts = 0; injected = false; fail_at = site;
            CHECK(callback_entry_owner_case(kind) == XR_XIR_OUT_OF_MEMORY && injected);
            fail_at = SIZE_MAX;
            effect_mark_check(baseline);
        }
        printf("callback entries: case %u, guards, relocation and %zu allocation failures PASS\n", (unsigned)kind, sites);
    }
}

/* What the captured Cell holds. A passed run names the functions of a Cell that
 * holds one. Nothing says what a run finds in a Cell that holds a Task. */
typedef enum CallbackReceiverPayload { CALLBACK_RECEIVER_SCALAR, CALLBACK_RECEIVER_CALLABLE, CALLBACK_RECEIVER_TASK } CallbackReceiverPayload;
typedef struct CallbackReceiverOracle { uint32_t count; bool opaque; } CallbackReceiverOracle;

static XrXirStatus callback_receiver_run(void *context, const XirExecutionSite *site) {
    uint32_t *count = context;
    CHECK(site->kind == XIR_EXECUTION_PASSED_RUN && site->parent_kind == XIR_EXECUTION_CALL);
    CHECK(site->function == 0 && site->instruction == 4 && site->declaration == 1 && site->capture_count == 1);
    CHECK(!site->unresolved && !site->remainder);
    ++*count;
    return XR_XIR_OK;
}

static XrXirStatus callback_receiver_oracle(void *context, const XirExecutionSite *site) {
    CallbackReceiverOracle *oracle = context;
    CHECK(site->kind == XIR_EXECUTION_CALLBACK_ENTRY && site->parent_kind == XIR_EXECUTION_CALL);
    CHECK(site->function == 0 && site->instruction == 4 && site->declaration == 1);
    CHECK(site->callback_parameter == UINT32_MAX && site->entry_context != UINT32_MAX);
    CHECK(!site->unresolved && site->remainder == (oracle->opaque ? XIR_EXECUTION_REMAINDER_OPAQUE : 0u));
    ++oracle->count;
    return XR_XIR_OK;
}

static uint32_t callback_receiver_application(const XirStorageFlowView *view, uint32_t instruction) {
    uint32_t found = UINT32_MAX;
    for (uint32_t a = 0; a < view->application_count; ++a) {
        XirStorageApplication app = view->applications[a];
        if (app.kind != XIR_EXECUTION_CALLBACK_ENTRY) continue;
        CHECK(found == UINT32_MAX && app.function == 0 && app.instruction == instruction && app.declaration == 1);
        CHECK(app.callback_parameter == UINT32_MAX && app.entry_context < view->application_count);
        XirStorageApplication parent = view->applications[app.entry_context];
        CHECK(parent.kind == XIR_EXECUTION_CALL && parent.function == 0 && parent.declaration == 2 &&
            parent.instruction == instruction && parent.outcome == XIR_EXECUTION_NORMAL);
        for (uint32_t e = 0; e < view->crossflow_count; ++e) CHECK(view->crossflows[e].application != a);
        found = a;
    }
    CHECK(found != UINT32_MAX);
    return found;
}

typedef struct CallbackGrowOracle { EffectCheckedRoots *roots; uint32_t pending, count; } CallbackGrowOracle;

static XrXirStatus callback_grow_application_bank(void *context, const XirExecutionSite *site) {
    CallbackGrowOracle *oracle = context;
    CHECK(site->kind == XIR_EXECUTION_CALL && site->protocol == 1);
    ++oracle->count;
    XirStorageFlowView before = {0}, after = {0};
    XrXirStatus status = xir_storage_flow_view(oracle->roots->storage, &before);
    oracle->roots->pending_count = oracle->pending;
    bool changed = false;
    if (status == XR_XIR_OK) status = xir_storage_flow_link(oracle->roots->storage, oracle->roots, &changed);
    if (status == XR_XIR_OK) status = xir_storage_flow_view(oracle->roots->storage, &after);
    if (status == XR_XIR_OK) CHECK(changed && after.application_count == before.application_count + oracle->pending &&
        before.applications != after.applications);
    return status;
}

static XrXirStatus callback_origin_rebind(EffectCheckedRoots *roots) {
    uint32_t pending = roots->pending_count;
    roots->pending_count = 0;
    bool changed = false;
    XrXirStatus status = xir_storage_flow_link(roots->storage, roots, &changed);
    XirStorageFlowView view = {0};
    if (status == XR_XIR_OK) status = xir_storage_flow_view(roots->storage, &view);
    uint32_t application = UINT32_MAX;
    for (uint32_t a = 0; status == XR_XIR_OK && a < view.application_count; ++a)
        if (view.applications[a].function == 0 && view.applications[a].declaration == 2 &&
            view.applications[a].outcome == XIR_EXECUTION_NORMAL) application = a;
    if (status == XR_XIR_OK) CHECK(application != UINT32_MAX);
    /* A grounded numeric cycle retains an application edge on the constructor
     * value while its target visitor extends the application bank. */
    XirStorageCrossFlow edge = {2, 0, 0, 3, application, XIR_STORAGE_CONTENTS, false};
    view.crossflows = &edge; view.crossflow_count = 1;
    if (status == XR_XIR_OK) status = execution_origins_receive(&effect_context, roots, &view);
    CallbackGrowOracle oracle = {roots, pending, 0};
    bool complete = false;
    if (status == XR_XIR_OK) status = xir_execution_visit_value_captures(roots, 0, 3,
        callback_grow_application_bank, &oracle, &complete);
    if (status == XR_XIR_OK) CHECK(complete && oracle.count == 1);
    roots->pending_count = pending;
    return status;
}

static XrXirStatus callback_receiver_owner_case(CallbackReceiverPayload payload, bool grow) {
    XrXirType callable = XR_XIR_CONSTRUCTED_TYPE_BASE, cell = callable + 1;
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_UNIT, .element = XR_XIR_NEVER,
            .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED},
        {.kind = XR_XIR_TYPE_CELL, .element = XR_XIR_I64},
        {.kind = XR_XIR_TYPE_TASK, .element = XR_XIR_I64}
    };
    XrXirTypes types = {.nodes = nodes, .count = 3};
    if (payload == CALLBACK_RECEIVER_CALLABLE) nodes[1].element = callable;
    if (payload == CALLBACK_RECEIVER_TASK) nodes[1].element = callable + 2;
    XrXirInstruction done = {.op = XR_XIR_RETURN};
    XrXirInstruction caller[] = {
        {.op = XR_XIR_CONST_INT, .type = XR_XIR_I64},
        {.op = XR_XIR_LOCAL_NEW, .type = nodes[1].element, .args = {0}},
        {.op = XR_XIR_PLACE_BORROW, .type = cell, .args = {1}},
        {.op = XR_XIR_FUNCTION_REF, .type = callable, .immediate = 1, .args = {0, 1}},
        {.op = XR_XIR_CALL, .immediate = 2, .args = {1, 1}},
        {.op = XR_XIR_CONST_INT, .type = XR_XIR_I64},
        {.op = XR_XIR_RETURN, .args = {5}}
    };
    XrXirInstruction invoke[] = {{.op = XR_XIR_CALL_INDIRECT}, {.op = XR_XIR_RETURN}};
    XrXirInstruction repeated[30] = {{0}};
    for (uint32_t i = 0; i < 29; ++i) repeated[i].op = XR_XIR_CALL_INDIRECT;
    repeated[29].op = XR_XIR_RETURN;
    if (payload == CALLBACK_RECEIVER_CALLABLE)
        caller[0] = (XrXirInstruction){.op = XR_XIR_FUNCTION_REF, .type = callable, .immediate = 4};
    if (payload == CALLBACK_RECEIVER_TASK) caller[0].type = nodes[1].element;
    uint32_t operands[] = {2, 3};
    XrXirBlock blocks[] = {{.count = 7}, {.count = 1}, {.count = 2}, {.count = 1}, {.count = 1}};
    XrXirFunction functions[] = {
        {.result = XR_XIR_I64, .instructions = caller, .instruction_count = 7, .blocks = blocks,
            .block_count = 1, .operands = operands, .operand_count = 2, .error_type = XR_XIR_NEVER},
        {.parameters = &cell, .parameter_count = 1, .instructions = &done, .instruction_count = 1,
            .blocks = blocks + 1, .block_count = 1, .error_type = XR_XIR_NEVER},
        {.parameters = &callable, .parameter_count = 1, .instructions = invoke, .instruction_count = 2,
            .blocks = blocks + 2, .block_count = 1, .error_type = XR_XIR_NEVER},
        {.instructions = &done, .instruction_count = 1, .blocks = blocks + 3, .block_count = 1, .error_type = XR_XIR_NEVER},
        {.instructions = &done, .instruction_count = 1, .blocks = blocks + 4, .block_count = 1, .error_type = XR_XIR_NEVER}
    };
    XrXirFunctionIdentity identities[] = {{0}, {.capture_owner = 1, .capture_count = 1}, {0}, {0}, {0}};
    if (grow) {
        functions[2].instructions = repeated; functions[2].instruction_count = 30; blocks[2].count = 30;
    }
    XrXirSourceModule source = {.initializer = 3};
    XrXirDeclarations declarations = {.modules = &source, .module_count = 1, .functions = identities, .entry_function = 0};
    XrXirModule module = {.stage = XR_XIR_CHECKED, .types = &types, .functions = functions,
        .function_count = 5, .declarations = &declarations};
    EffectCheckedRoots *roots = NULL;
    XrXirStatus status = grow ? effect_checked_roots_collect(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) :
        effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, false, NULL);
    if (grow) {
        if (status == XR_XIR_OK) status = callback_origin_rebind(roots);
        effect_checked_roots_free(roots);
        return status;
    }
    CallbackReceiverOracle oracle = {.opaque = payload == CALLBACK_RECEIVER_TASK};
    if (status == XR_XIR_OK) status = xir_execution_visit_callback_entries(roots, callback_receiver_oracle, &oracle);
    if (status == XR_XIR_OK) CHECK(oracle.count == 1);
    uint32_t runs = 0;
    if (status == XR_XIR_OK) status = xir_execution_visit_passed_runs(roots, callback_receiver_run, &runs);
    if (status == XR_XIR_OK) CHECK(runs == (payload == CALLBACK_RECEIVER_CALLABLE ? 1u : 0u));
    XirStorageFlowView view = {0};
    if (status == XR_XIR_OK) status = xir_storage_flow_seal(roots->storage, &view);
    uint32_t application = status == XR_XIR_OK ? callback_receiver_application(&view, 4) : UINT32_MAX;
    uint32_t values[] = {1, 2, 3, 4, 5, 6, 7}, instructions[] = {1, 2, 3, 4, 5, 6, 7};
    XirStorageRelocation relocation = {0, 8, 8, values, instructions};
    if (status == XR_XIR_OK) {
        const XirStorageApplication *previous = view.applications;
        status = xir_storage_flow_relocate(roots->storage, &relocation, 1, NULL);
        CHECK(xir_storage_flow_view(roots->storage, &view) == XR_XIR_OK);
        if (status != XR_XIR_OK) CHECK(view.applications == previous && view.applications[application].instruction == 4);
        else CHECK(callback_receiver_application(&view, 5) == application);
    }
    effect_checked_roots_free(roots);
    return status;
}

static void callback_receiver_owner_cases(void) {
    EffectMark baseline = effect_mark();
    for (CallbackReceiverPayload payload = CALLBACK_RECEIVER_SCALAR; payload <= CALLBACK_RECEIVER_TASK; ++payload) {
        attempts = 0;
        CHECK(callback_receiver_owner_case(payload, false) == XR_XIR_OK);
        size_t sites = attempts;
        effect_mark_check(baseline);
        for (size_t site = 0; site < sites; ++site) {
            attempts = 0; injected = false; fail_at = site;
            CHECK(callback_receiver_owner_case(payload, false) == XR_XIR_OUT_OF_MEMORY && injected);
            fail_at = SIZE_MAX;
            effect_mark_check(baseline);
        }
        printf("callback receivers: payload %u, application substitution, relocation and %zu allocation failures PASS\n", (unsigned)payload, sites);
    }
    CHECK(callback_receiver_owner_case(CALLBACK_RECEIVER_SCALAR, true) == XR_XIR_OK);
    effect_mark_check(baseline);
    printf("callback origins: application bank growth within a grounded origin cursor PASS\n");
}
