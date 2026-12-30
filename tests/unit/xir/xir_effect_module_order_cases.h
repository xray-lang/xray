/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_effect_module_order_cases.h - Dependency order and recursive effects
 */
#ifndef XIR_EFFECT_MODULE_ORDER_CASES_H
#define XIR_EFFECT_MODULE_ORDER_CASES_H

/* Component numbers are assigned at closure. Every equation, including
 * unused results and private helpers, belongs to the module that closes it. */
static void module_components_precede(const EffectCheckedRoots *roots, uint32_t provider, uint32_t user) {
    uint32_t last = 0, first = UINT32_MAX;
    bool found = false;
    for (uint32_t n = 0; n < roots->nodes; ++n) {
        uint32_t owner = roots->function[roots->node[n].function].module;
        uint32_t component = roots->node[n].component;
        CHECK(component != UINT32_MAX);
        if (owner == provider) {
            found = true;
            if (last < component) last = component;
        }
        if (owner == user && first > component) first = component;
    }
    CHECK(found && first != UINT32_MAX && last < first);
}

static void module_order_allocation_failures(const XrXirModule *module, size_t sites) {
    EffectMark baseline = effect_mark();
    CHECK(sites > 0);
    for (size_t point = 0; point < sites; ++point) {
        EffectCheckedRoots *roots = NULL;
        attempts = 0;
        injected = false;
        fail_at = point;
        XrXirStatus status = effect_checked_roots_build(&effect_context, (XirEffectInput){module, NULL, NULL},
            NULL, NULL, &roots, true, NULL);
        fail_at = SIZE_MAX;
        CHECK(status == XR_XIR_OUT_OF_MEMORY && injected && !roots);
        effect_mark_check(baseline);
    }
}

/* An invalid caller must report a context failure only after its target
 * passes. Neither failure may expose permissions from the target. */
static void module_reference_failure(const XrXirEffects *effects, uint32_t count, int64_t target,
    uint32_t expected) {
    XirEffectReference read = xir_effects_construction_reference(&effect_context, effects, count,
        0, UINT32_MAX, target);
    if (read.target != expected)
        fprintf(stderr, "immediate=%lld functions=%u owner=%u read.target=%u expected=%u\n",
            (long long)target, count, effects->count, read.target, expected);
    CHECK(read.status == XR_XIR_BAD_STRUCTURE && read.target == expected && !read.mask);
}

static XrXirStatus module_suspend_step(void *context, const XirSuspendCauseStep *step) {
    uint32_t *count = context;
    CHECK(step->function == *count && step->terminal == (*count == 3));
    CHECK(step->instruction == (*count == 3 ? 1u : 0u) && step->callee == (*count == 3 ? UINT32_MAX : *count + 1));
    ++*count;
    return XR_XIR_OK;
}

/* Isolate the admission decision from target discovery. The caller already
 * resolved a worker site, and its closed mask may contain several causes. */
static void module_worker_admission(XrXirEffects *effects) {
    EffectCheckedRoots *roots = effects->checked_roots;
    const EffectCheckFunction *row = &roots->function[4];
    EffectCheckNode *site = &roots->node[row->first + row->parameters];
    XrXirDiagnosticReason reason = XR_XIR_DIAGNOSTIC_THREAD_SUSPEND;
    CHECK(!site->spawn);
    CHECK(xir_effects_spawn_verify(&effect_context, effects, 4, 0, false, &reason) == XR_XIR_BAD_STRUCTURE);
    uint8_t saved = site->closed;
    site->spawn = true;
    CHECK(xir_effects_spawn_verify(&effect_context, effects, 4, 0, false, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_spawn_verify(&effect_context, effects, 4, UINT32_MAX, false, &reason) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_spawn_verify(NULL, effects, 4, 0, true, &reason) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_generator_verify(&effect_context, effects, effects->count, &reason) == XR_XIR_BAD_STRUCTURE);
    CHECK(reason == XR_XIR_DIAGNOSTIC_THREAD_SUSPEND);
    const XrXirDiagnosticReason expected[] = {
        XR_XIR_DIAGNOSTIC_NONE, XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED,
        XR_XIR_DIAGNOSTIC_GO_ROOT_UNRESOLVED, XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED,
        XR_XIR_DIAGNOSTIC_GO_PINNED_REQUIRED, XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED,
        XR_XIR_DIAGNOSTIC_GO_ROOT_UNRESOLVED, XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED,
    };
    for (uint8_t mask = 0; mask <= EFFECT_ROOT_MASK; ++mask) {
        site->closed = mask;
        for (unsigned pinned = 0; pinned < 2; ++pinned) {
            XrXirDiagnosticReason want = pinned && mask == EFFECT_ROOT_PINNED ? XR_XIR_DIAGNOSTIC_NONE : expected[mask];
            CHECK(xir_effects_spawn_verify(&effect_context, effects, 4, 0, pinned != 0, &reason) ==
                (want == XR_XIR_DIAGNOSTIC_NONE ? XR_XIR_OK : XR_XIR_BAD_TYPE));
            CHECK(reason == want && site->closed == mask);
        }
    }
    site->closed = saved;
    site->spawn = false;
    for (uint32_t f = 4; f <= 5; ++f) {
        CHECK(xir_effects_generator_verify(&effect_context, effects, f, &reason) == XR_XIR_BAD_TYPE);
        CHECK(reason == XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED);
    }
}

/* The module initializers already need root authority. Missing proof on one
 * and a pinned operation on another must survive alongside it. */
static void module_root_projection(const XrXirModule *module, EffectCheckedRoots *roots) {
    effect_check_seed(roots, roots->function[4].root, EFFECT_ROOT_UNRESOLVED,
        (XrXirRootEffectWitness){XR_XIR_ROOT_CAUSE_INDIRECT, 0, UINT32_MAX, UINT32_MAX, 0});
    effect_check_seed(roots, roots->function[5].root, EFFECT_ROOT_PINNED,
        (XrXirRootEffectWitness){XR_XIR_ROOT_CAUSE_NATIVE, 0, UINT32_MAX, UINT32_MAX, 0});
    EffectCheckBuild build = {.memory=&effect_context, .roots=roots};
    CHECK(effect_check_close(&build) == XR_XIR_OK);
    EffectFinalOutcomes owner = {0};
    XrXirEffects effects = {.resources=effect_context.resources, .count=module->function_count,
        .outcomes_owner=&owner, .checked_roots=roots};
    CHECK(effect_checked_parameters(&effect_context, (XirEffectInput){module, NULL, NULL}, &effects) == XR_XIR_OK);
    XrXirRootEffects facts = {0};
    module_reference_failure(&effects, effects.count, 4, UINT32_MAX);
    EffectCheckFunction *row = &roots->function[4];
    uint32_t saved = row->root;
    row->root = row->result;
    CHECK(effect_checked_project(&effect_context, &effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(!effects.outcomes_work.count);
    row->root = saved;
    module_reference_failure(&effects, effects.count, 4, UINT32_MAX);
    size_t before = attempts;
    CHECK(effect_checked_project(&effect_context, &effects) == XR_XIR_OK);
    size_t allocations = attempts - before;
    CHECK(effect_checked_function_root(roots, 4, &facts) == XR_XIR_OK);
    CHECK(facts.requires_root && facts.unresolved && !facts.requires_pinned);
    module_reference_failure(&effects, effects.count, 4, 4);
    effects.outcomes_owner = NULL;
    module_reference_failure(&effects, effects.count, 4, UINT32_MAX);
    effects.outcomes_owner = &owner;
    module_reference_failure(&effects, effects.count, -1, UINT32_MAX);
    module_reference_failure(&effects, effects.count, effects.count, UINT32_MAX);
    module_reference_failure(&effects, effects.count, (INT64_C(1) << 32) + 4, UINT32_MAX);
    module_reference_failure(&effects, effects.count, 4 - (INT64_C(1) << 32), UINT32_MAX);
    module_reference_failure(&effects, effects.count - 1, 4, UINT32_MAX);
    row->root = row->result;
    module_reference_failure(&effects, effects.count, 4, UINT32_MAX);
    CHECK(effect_checked_function_root(roots, 4, &facts) == XR_XIR_BAD_STRUCTURE);
    CHECK(facts.requires_root && facts.unresolved && !facts.requires_pinned);
    row->root = saved;
    /* A stale vector stride must not select bits from a different node. */
    uint32_t words = row->words;
    row->words++;
    CHECK(!effect_checked_root_row(roots, 4));
    row->words = words;
    uint64_t *bits = row->bits;
    row->bits = NULL;
    CHECK(!effect_checked_root_row(roots, 4));
    row->bits = bits;
    uint32_t capacity = roots->root_witness_capacity;
    roots->root_witness_capacity = roots->nodes - 1;
    CHECK(!effect_checked_root_row(roots, 4));
    roots->root_witness_capacity = capacity;
    CHECK(xr_xir_effects_read(&effects, 4).status == XR_XIR_BAD_STRUCTURE);
    CHECK(attempts == before + allocations);
    effects.outcomes_work.count--;
    module_reference_failure(&effects, effects.count, 4, UINT32_MAX);
    CHECK(effect_checked_control_finish(&effect_context, &effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(!effects.outcomes_work.control_summary);
    effects.outcomes_work.count++;
    /* The last permission chain fails after all suspension rows were filled.
     * Neither the staged owner nor the ledger may keep the failed block. */
    EffectMark pending = effect_mark();
    uint32_t *reason = &roots->node[roots->function[5].root].reason[XR_XIR_ROOT_CHAIN_PINNED];
    uint32_t terminal = *reason;
    *reason = UINT32_MAX;
    CHECK(effect_checked_control_finish(&effect_context, &effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(!effects.outcomes_work.control_summary);
    effect_mark_check(pending);
    *reason = terminal;
    size_t before_finish = attempts;
    CHECK(effect_checked_control_finish(&effect_context, &effects) == XR_XIR_OK);
    CHECK(attempts == before_finish + 1);
    EffectControlSummary *summary = effects.outcomes_work.control_summary;
    CHECK(effect_checked_project(&effect_context, &effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(effect_checked_control_finish(&effect_context, &effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(effects.outcomes_work.control_summary == summary && effects.outcomes_work.count == effects.count);
    XrXirEffect task = XR_XIR_EFFECT_UNKNOWN;
    /* Neither the constructor nor publication can use rows from a shorter
     * projection. The receiver must still own every allocation on failure. */
    summary->functions--;
    CHECK(xir_effects_declaration_read(&effect_context, &effects, 0, &task).status == XR_XIR_BAD_STRUCTURE);
    CHECK(task == XR_XIR_EFFECT_UNKNOWN);
    CHECK(effect_outcomes_publish(&effect_context, module, &effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(effects.outcomes_owner == &owner && !effects.final_outcomes);
    summary->functions++;
    CHECK(xr_xir_effects_read(&effects, 4).status == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_declaration_read(&effect_context, &effects, 4, &task).status == XR_XIR_OK);
    CHECK(task == XR_XIR_EFFECT_MAY);
    XrXirEffectFacts declaration = xir_effects_declaration_read(&effect_context, &effects, 5, &task);
    CHECK(declaration.status == XR_XIR_OK && declaration.root.requires_root &&
        !declaration.root.unresolved && declaration.root.requires_pinned && task == XR_XIR_EFFECT_NONE);
    uint32_t steps = 0;
    CHECK(xir_effects_suspend_trace(&effects, 0, UINT32_MAX, module_suspend_step, &steps, NULL) == XR_XIR_OK);
    CHECK(steps == 4);
    CHECK(effect_outcomes_publish(&effect_context, module, &effects) == XR_XIR_OK);
    module_worker_admission(&effects);
    summary->resources = NULL;
    CHECK(xr_xir_effects_read(&effects, 0).status == XR_XIR_BAD_STRUCTURE);
    task = XR_XIR_EFFECT_UNKNOWN;
    CHECK(xir_effects_declaration_read(&effect_context, &effects, 4, &task).status == XR_XIR_BAD_STRUCTURE);
    CHECK(task == XR_XIR_EFFECT_UNKNOWN);
    CHECK(xir_effects_suspend_trace(&effects, 0, 0, module_suspend_step, &steps, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(steps == 4);
    summary->resources = effect_context.resources;
    CHECK(xir_effects_declaration_read(&effect_context, &effects, 4, &task).status == XR_XIR_OK);
    CHECK(task == XR_XIR_EFFECT_MAY);
    CHECK(xir_effects_declaration_read(&effect_context, &effects, 5, &task).status == XR_XIR_OK);
    CHECK(task == XR_XIR_EFFECT_NONE);
    CHECK(xir_effects_declaration_read(&effect_context, &effects, effects.count, &task).status == XR_XIR_BAD_STRUCTURE);
    CHECK(task == XR_XIR_EFFECT_NONE);
    steps = 0;
    CHECK(xir_effects_suspend_trace(&effects, 0, 0, module_suspend_step, &steps, NULL) == XR_XIR_OK);
    CHECK(steps == 4);
    module_reference_failure(&effects, effects.count, 5, UINT32_MAX);
    XrXirEffectFacts missing = xr_xir_effects_read(&effects, 4), pinned = xr_xir_effects_read(&effects, 5);
    CHECK(missing.status == XR_XIR_OK && missing.root.requires_root && missing.root.unresolved &&
        !missing.root.requires_pinned && missing.root_witness.cause == XR_XIR_ROOT_CAUSE_INITIALIZER &&
        missing.unresolved_witness.cause == XR_XIR_ROOT_CAUSE_INDIRECT && !missing.pinned_witness.cause);
    CHECK(pinned.status == XR_XIR_OK && pinned.root.requires_root && !pinned.root.unresolved &&
        pinned.root.requires_pinned && pinned.root_witness.cause == XR_XIR_ROOT_CAUSE_INITIALIZER &&
        !pinned.unresolved_witness.cause && pinned.pinned_witness.cause == XR_XIR_ROOT_CAUSE_NATIVE);
    /* Even a node of the same function cannot stand for its root. The last
     * case preserves the index but makes twice the value count wrap at 32 bits. */
    const uint32_t wrong[] = {row->result, row->first, row->contents, row->result_contents,
        roots->function[5].root, UINT32_MAX, saved};
    uint32_t values = row->values;
    for (size_t i = 0; i < sizeof(wrong) / sizeof(*wrong); ++i) {
        row->root = wrong[i];
        if (wrong[i] == saved) row->values = values | (UINT32_C(1) << 31);
        CHECK(xr_xir_effects_read(&effects, 4).status == XR_XIR_BAD_STRUCTURE);
        CHECK(xir_effects_declaration_read(&effect_context, &effects, 4, &task).status == XR_XIR_BAD_STRUCTURE);
        CHECK(task == XR_XIR_EFFECT_NONE);
        XrXirStatus trace_status = xir_effects_suspend_trace(&effects, 4, UINT32_MAX, module_suspend_step, &steps, NULL);
        CHECK(trace_status == XR_XIR_BAD_STRUCTURE && steps == 4);
        XrXirRootCauseTrace *trace = NULL;
        CHECK(xr_xir_compile_root_cause_trace_copy(&effect_context, &effects, 4, &trace) == XR_XIR_BAD_STRUCTURE);
        CHECK(!trace);
    }
    row->values = values;
    row->root = saved;
    CHECK(attempts == before_finish + 1);
    /* A bad row late in projection must release the partially filled block. */
    EffectMark projection = effect_mark();
    EffectControlSummary *rejected = NULL;
    row->root = row->result;
    CHECK(effect_checked_control_project(&effect_context, roots, &rejected) == XR_XIR_BAD_STRUCTURE);
    CHECK(!rejected);
    row->root = saved;
    effect_mark_check(projection);
    effect_outcomes_clear(&owner, effects.count);
    /* No formula terms here. Refinement must not build a second table of
     * causes for a result that can still change. */
    if (allocations) fprintf(stderr, "module root projection allocations: %zu\n", allocations);
    CHECK(!allocations);
}

/* Both receivers name the same physical target. Only the second invocation
 * retains its precise effects. The first has the weakened callable bound. */
static void module_selected_call_cause(void) {
    EffectMark baseline = effect_mark();
    XrXirType fn = XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode node = {.kind=XR_XIR_TYPE_CALLABLE, .result=XR_XIR_UNIT,
        .element=XR_XIR_NEVER, .flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types = {.nodes=&node, .count=1};
    XrXirInstruction leaf[] = {{.op=XR_XIR_RETURN}};
    XrXirInstruction body[] = {{.op=XR_XIR_FUNCTION_REF, .type=fn},
        {.op=XR_XIR_FUNCTION_WEAKEN, .type=fn, .args={0}},
        {.op=XR_XIR_CALL_INDIRECT, .immediate=1}, {.op=XR_XIR_CALL_INDIRECT, .immediate=0},
        {.op=XR_XIR_RETURN}};
    XrXirInstruction entry[] = {{.op=XR_XIR_CALL, .immediate=1}, {.op=XR_XIR_RETURN}};
    XrXirFunction functions[] = {
        {.error_type=XR_XIR_NEVER, .instructions=leaf, .instruction_count=1},
        {.error_type=XR_XIR_NEVER, .instructions=body, .instruction_count=5},
        {.error_type=XR_XIR_NEVER, .instructions=entry, .instruction_count=2}};
    XrXirFunctionIdentity identities[] = {{.promises=XR_XIR_FUNCTION_PACKAGE_C_PINNED}, {0}, {0}};
    XrXirDeclarations declarations = {.module_count=1, .functions=identities};
    XrXirModule module = {.stage=XR_XIR_BUILT, .types=&types, .functions=functions,
        .function_count=3, .declarations=&declarations};
    XirEffectInput input = {&module, NULL, NULL};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, input, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    EffectFinalOutcomes owner = {0};
    XrXirEffects effects = {.resources=effect_context.resources, .count=module.function_count,
        .outcomes_owner=&owner, .checked_roots=roots};
    CHECK(effect_checked_parameters(&effect_context, input, &effects) == XR_XIR_OK);
    CHECK(effect_checked_project(&effect_context, &effects) == XR_XIR_OK);
    CHECK(effect_checked_control_finish(&effect_context, &effects) == XR_XIR_OK);
    CHECK(effect_outcomes_publish(&effect_context, &module, &effects) == XR_XIR_OK);
    XrXirEffectFacts caller = xr_xir_effects_read(&effects, 1);
    CHECK(caller.status == XR_XIR_OK && caller.root.unresolved && caller.root.requires_pinned &&
        !caller.root.requires_root && !caller.root_witness.cause);
    CHECK(caller.unresolved_witness.cause == XR_XIR_ROOT_CAUSE_INDIRECT && caller.unresolved_witness.instruction == 1);
    CHECK(caller.pinned_witness.cause == XR_XIR_ROOT_CAUSE_CALL && caller.pinned_witness.callee == 0 &&
        caller.pinned_witness.instruction == 3 && caller.pinned_witness.distance == 1);
    XrXirEffectFacts outer = xr_xir_effects_read(&effects, 2);
    CHECK(outer.status == XR_XIR_OK && outer.pinned_witness.distance == 2 && outer.unresolved_witness.distance == 1);
    XrXirRootCauseTrace *trace = NULL;
    CHECK(xr_xir_compile_root_cause_trace_copy(&effect_context, &effects, 2, &trace) == XR_XIR_OK);
    effect_outcomes_clear(&owner, effects.count);
    effect_checked_roots_free(roots);
    uint32_t count = 0;
    const XrXirRootCauseStep *steps = xr_xir_root_cause_trace_steps(trace, XR_XIR_ROOT_CHAIN_PINNED, &count);
    CHECK(steps && count == 3 && steps[0].distance == 2 && steps[0].callee == 1);
    CHECK(steps[1].function == 1 && steps[1].instruction == 3 && steps[1].callee == 0 && steps[1].distance == 1);
    CHECK(steps[2].function == 0 && steps[2].cause == XR_XIR_ROOT_CAUSE_NATIVE && !steps[2].distance);
    xr_xir_compile_root_cause_trace_free(trace);
    effect_mark_check(baseline);
}

/* The same choice for a symbolic input. A trace must take the argument
 * from the application which actually substituted the formal requirement. */
static void module_selected_parameter_cause(void) {
    EffectMark baseline = effect_mark();
    XrXirType fn = XR_XIR_CONSTRUCTED_TYPE_BASE, higher = fn + 1;
    XrXirCallableParameter callback = {.type=fn};
    XrXirTypeNode nodes[] = {
        {.kind=XR_XIR_TYPE_CALLABLE, .result=XR_XIR_UNIT, .element=XR_XIR_NEVER,
            .flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED},
        {.kind=XR_XIR_TYPE_CALLABLE, .result=XR_XIR_UNIT, .element=XR_XIR_NEVER,
            .flags=XR_XIR_CALLABLE_ROOT_NONE, .parameters=&callback, .parameter_count=1}};
    XrXirTypes types = {.nodes=nodes, .count=2};
    XrXirInstruction apply[] = {{.op=XR_XIR_CALL_INDIRECT}, {.op=XR_XIR_RETURN}};
    XrXirInstruction body[] = {{.op=XR_XIR_FUNCTION_REF, .type=higher},
        {.op=XR_XIR_FUNCTION_WEAKEN, .type=higher, .args={1}},
        {.op=XR_XIR_CALL_INDIRECT, .immediate=2, .args={0,1}},
        {.op=XR_XIR_CALL_INDIRECT, .immediate=1, .args={0,1}}, {.op=XR_XIR_RETURN}};
    uint32_t operands[] = {0};
    XrXirFunction functions[] = {
        {.parameters=&fn, .parameter_count=1, .error_type=XR_XIR_NEVER, .instructions=apply, .instruction_count=2},
        {.parameters=&fn, .parameter_count=1, .error_type=XR_XIR_NEVER, .instructions=body, .instruction_count=5,
            .operands=operands, .operand_count=1}};
    XrXirModule module = {.stage=XR_XIR_BUILT, .types=&types, .functions=functions, .function_count=2};
    XrXirEffectParameter parameter = {.kind=XR_XIR_EFFECT_PARAMETER_VARIABLE};
    XrXirFunctionEffectContract contracts[] = {
        {.parameters=&parameter, .parameter_count=1}, {.parameters=&parameter, .parameter_count=1}};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL},
        contracts, NULL, &roots, true, NULL) == XR_XIR_OK);
    uint32_t caller = roots->function[1].root, next = UINT32_MAX;
    CHECK(effect_check_bits(roots, caller)[0] == (UINT64_C(1) << EFFECT_ROOT_FACTS));
    EffectCheckTraceWalk walk = {.roots=roots, .visited=xr_calloc(roots->nodes, sizeof(uint8_t))};
    XrXirRootEffectWitness cause = {0};
    CHECK(walk.visited && effect_checked_trace_next(&walk, caller, XR_XIR_ROOT_CHAIN_UNRESOLVED,
        &next, &cause) == XR_XIR_OK);
    CHECK(next == roots->function[1].first && cause.cause == XR_XIR_ROOT_CAUSE_PARAMETER &&
        cause.callee == 0 && cause.instruction == 3 && cause.slot == 0);
    xr_free(walk.visited);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

static XrXirStatus module_local_seed(XrXirOp op, int64_t slot, XrXirRootEffectCause expected) {
    XrXirCallableParameter pair[] = {{.type=XR_XIR_I64}, {.type=XR_XIR_STRING}};
    XrXirTypeNode types[] = {
        {.kind=XR_XIR_TYPE_TUPLE, .parameters=pair, .parameter_count=2},
        {.kind=XR_XIR_TYPE_CALLABLE, .element=XR_XIR_NEVER, .flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED}
    };
    XrXirTypes pool = {.nodes=types, .count=2};
    /* The last physical record lies beyond the declared slots. */
    XrXirSlot slots[] = {{0,XR_XIR_I64,1}, {0,XR_XIR_CONSTRUCTED_TYPE_BASE,0},
        {0,XR_XIR_CONSTRUCTED_TYPE_BASE+1,0}, {0,XR_XIR_I64,1}};
    XrXirDeclarations declarations = {.slots=slots, .slot_count=3};
    XrXirInstruction instruction = {.op=op, .immediate=slot};
    XrXirFunction function = {.instructions=&instruction, .instruction_count=1};
    XrXirModule module = {.types=&pool, .functions=&function, .function_count=1, .declarations=&declarations};
    uint64_t bits[2] = {0};
    EffectCheckNode node = {.reason={UINT32_MAX, UINT32_MAX, UINT32_MAX}};
    EffectCheckFunction row = {.bits=bits, .words=1};
    EffectRootWitnesses causes = {0};
    EffectCheckedRoots roots = {.node=&node, .nodes=1, .function=&row, .functions=1, .root_witnesses=&causes};
    EffectCheckBuild build = {.memory=&effect_context, .module=&module, .roots=&roots,
        .scratch={.resources=effect_context.resources}};
    XrXirStatus status = effect_check_local(&build, 0, 0, &instruction);
    xir_read_scratch_free(&build.scratch);
    if (status != XR_XIR_OK) expected = XR_XIR_ROOT_CAUSE_NONE;
    CHECK(bits[0] == (expected ? EFFECT_ROOT_REQUIRED : 0u) && node.root_seed == bits[0]);
    CHECK(causes[0].cause == expected && !causes[1].cause && !causes[2].cause);
    if (expected) CHECK(!causes[0].instruction && causes[0].slot ==
        (op == XR_XIR_SLOT_PLACE ? (uint32_t)slot : UINT32_MAX));
    return status;
}

/* Adding a declaration needs at most one allocation for its two equation
 * families, regardless of how many words span a parameter list. */
static void module_equation_storage(void) {
    EffectMark baseline = effect_mark();
    XrXirType parameters[64];
    for (uint32_t i = 0; i < 64; ++i) parameters[i] = XR_XIR_I64;
    XrXirTypes types = {0};
    XrXirFunction functions[9] = {0};
    for (uint32_t f = 0; f < 9; ++f) functions[f] = (XrXirFunction){
        .parameters=parameters, .parameter_count=f % 2 ? 64u : 1u, .error_type=XR_XIR_NEVER};
    size_t first = 0;
    for (uint32_t count = 1; count <= 9; count += 8) {
        XrXirModule module = {.functions=functions, .function_count=count, .types=&types};
        EffectCheckBuild build = {.memory=&effect_context, .module=&module};
        attempts = 0;
        CHECK(effect_check_allocate(&build) == XR_XIR_OK);
        size_t sites = attempts;
        EffectCheckedRoots *roots = build.roots;
        for (uint32_t node = 0; node < roots->nodes; ++node) {
            uint32_t words = roots->function[roots->node[node].function].words;
            for (uint32_t w = 0; w < words; ++w) {
                uint64_t pattern = ((uint64_t)node + 1) * 8 + w;
                effect_check_bits(roots, node)[w] = pattern;
                effect_check_suspend_bits(roots, node)[w] = ~pattern;
            }
        }
        for (uint32_t node = 0; node < roots->nodes; ++node) {
            uint32_t words = roots->function[roots->node[node].function].words;
            for (uint32_t w = 0; w < words; ++w) {
                uint64_t pattern = ((uint64_t)node + 1) * 8 + w;
                CHECK(effect_check_bits(roots, node)[w] == pattern);
                CHECK(effect_check_suspend_bits(roots, node)[w] == ~pattern);
            }
        }
        effect_checked_roots_free(roots);
        effect_mark_check(baseline);
        if (count == 1) first = sites;
        else {
            printf("equation storage: %zu allocations for 8 more functions\n", sites - first);
            CHECK(sites <= first + 8);
        }
    }
}

static void module_local_authority(void) {
    EffectMark mark = effect_mark();
    const XrXirOp pending[] = {XR_XIR_CALL_INDIRECT, XR_XIR_INVOKE_INDIRECT,
        XR_XIR_CALL_REQUIREMENT, XR_XIR_INVOKE_REQUIREMENT};
    for (size_t i = 0; i < sizeof(pending) / sizeof(*pending); ++i)
        CHECK(module_local_seed(pending[i], 0, XR_XIR_ROOT_CAUSE_NONE) == XR_XIR_OK);
    const XrXirOp starts[] = {XR_XIR_GO_MAIN, XR_XIR_SCOPED_GO_MAIN, XR_XIR_GO_MAIN_BACKGROUND};
    for (size_t i = 0; i < sizeof(starts) / sizeof(*starts); ++i)
        CHECK(module_local_seed(starts[i], 0, XR_XIR_ROOT_CAUSE_MAIN_SPAWN) == XR_XIR_OK);
    CHECK(module_local_seed(XR_XIR_INVALID, 0, XR_XIR_ROOT_CAUSE_NONE) == XR_XIR_BAD_STRUCTURE);
    CHECK(module_local_seed(XR_XIR_OP_COUNT, 0, XR_XIR_ROOT_CAUSE_NONE) == XR_XIR_BAD_STRUCTURE);
    CHECK(module_local_seed(XR_XIR_PLACE_INIT, 0, XR_XIR_ROOT_CAUSE_INITIALIZER) == XR_XIR_OK);
    CHECK(module_local_seed(XR_XIR_SLOT_PLACE, 0, XR_XIR_ROOT_CAUSE_MUTABLE_SLOT) == XR_XIR_OK);
    CHECK(module_local_seed(XR_XIR_SLOT_PLACE, 2, XR_XIR_ROOT_CAUSE_NON_SENDABLE_CONST) == XR_XIR_OK);
    attempts = 0;
    CHECK(module_local_seed(XR_XIR_SLOT_PLACE, 1, XR_XIR_ROOT_CAUSE_NONE) == XR_XIR_OK);
    size_t sites = attempts;
    CHECK(sites > 0);
    for (size_t i = 0; i < sites; ++i) {
        fail_at = i; attempts = 0; injected = false;
        CHECK(module_local_seed(XR_XIR_SLOT_PLACE, 1, XR_XIR_ROOT_CAUSE_NONE) == XR_XIR_OUT_OF_MEMORY);
        CHECK(injected);
        fail_at = SIZE_MAX;
        effect_mark_check(mark);
    }
    CHECK(module_local_seed(XR_XIR_SLOT_PLACE, 3, XR_XIR_ROOT_CAUSE_NONE) == XR_XIR_BAD_STRUCTURE);
    CHECK(module_local_seed(XR_XIR_SLOT_PLACE, -1, XR_XIR_ROOT_CAUSE_NONE) == XR_XIR_BAD_STRUCTURE);
    effect_mark_check(mark);
    printf("local root authority: deferred calls, slot bounds and %zu scratch failures PASS\n", sites);
}

static void control_modules_close_in_dependency_order(void) {
    module_local_authority();
    module_equation_storage();
    EffectMark baseline = effect_mark();
    uint32_t bridge = 2, leaf = 1;
    XrXirSourceModule modules[] = {
        {.name="entry", .name_length=5, .dependencies=&bridge, .dependency_count=1, .initializer=0},
        {.name="leaf", .name_length=4, .initializer=4},
        {.name="bridge", .name_length=6, .dependencies=&leaf, .dependency_count=1, .initializer=5},
    };
    XrXirFunctionIdentity owners[] = {
        {.module=0}, {.module=2}, {.module=1}, {.module=1}, {.module=1}, {.module=2},
    };
    XrXirDeclarations declarations = {.modules=modules, .module_count=3, .functions=owners};
    XrXirInstruction rows[6][3] = {
        {{.op=XR_XIR_CALL, .immediate=1}, {.op=XR_XIR_RETURN}},
        {{.op=XR_XIR_CALL, .immediate=2}, {.op=XR_XIR_RETURN}},
        {{.op=XR_XIR_CALL, .immediate=3}, {.op=XR_XIR_RETURN}},
        {{.op=XR_XIR_CALL, .immediate=2}, {.op=XR_XIR_TASK_YIELD}, {.op=XR_XIR_RETURN}},
        {{.op=XR_XIR_RETURN}}, {{.op=XR_XIR_RETURN}},
    };
    XrXirFunction functions[6] = {0};
    const uint32_t lengths[] = {2, 2, 2, 3, 1, 1};
    for (uint32_t f = 0; f < 6; ++f)
        functions[f] = (XrXirFunction){.name="f", .name_length=1, .instructions=rows[f],
            .instruction_count=lengths[f], .error_type=XR_XIR_NEVER};
    XrXirModule module = {.stage=XR_XIR_CHECKED, .functions=functions, .function_count=6,
        .declarations=&declarations, .linkage_kind=XR_XIR_PROGRAM};
    EffectCheckedRoots *roots = NULL;
    attempts = 0;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL},
        NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    size_t sites = attempts;
    uint32_t entry = roots->function[0].root, first = roots->function[2].root, second = roots->function[3].root;
    CHECK(roots->node[first].component == roots->node[second].component);
    roots->node[roots->function[4].root].task_creation = true;
    EffectControlSummary *summary = NULL;
    size_t before_projection = attempts;
    CHECK(effect_checked_control_project(&effect_context, roots, &summary) == XR_XIR_OK);
    size_t projection_sites = attempts - before_projection;
    const EffectControlRow *control_rows = effect_control_rows(summary);
    CHECK(control_rows[0].facts.suspend == XR_XIR_EFFECT_MAY && control_rows[0].witness.distance == 3);
    CHECK(control_rows[0].witness.callee == 1 && control_rows[1].witness.callee == 2 && control_rows[2].witness.callee == 3);
    xr_compile_resources_free(summary);
    module_root_projection(&module, roots);
    /* A single allocation owns the header and every fact/cause pair. */
    CHECK(projection_sites == 1);
    module_components_precede(roots, leaf, bridge);
    module_components_precede(roots, bridge, 0);
    module_order_allocation_failures(&module, sites);

    /* Both callers select the same specialization in the middle module.
     * Its extra function moves the bridge range without reordering it. */
    XrXirType argument = XR_XIR_I64;
    XrXirGeneric generic[6] = {
        [1] = {.arguments=&argument, .argument_count=1}, [2] = {.parameter_count=1},
        [3] = {.arguments=&argument, .argument_count=1}
    };
    XrXirModule specialized = module;
    specialized.generics = generic;
    rows[1][0] = (XrXirInstruction){.op=XR_XIR_CALL, .immediate=2, .type_arguments={0, 1}};
    rows[3][0] = rows[1][0];
    EffectCheckedRoots *linked = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&specialized, NULL, NULL},
        NULL, NULL, &linked, true, NULL) == XR_XIR_OK);
    const uint32_t ranges[] = {0, 1, 5, 7}, order[] = {0, 2, 3, 4, 6, 1, 5};
    CHECK(linked->functions == 7 && !memcmp(linked->module_offsets, ranges, sizeof(ranges)) &&
        linked->module_functions && !memcmp(linked->module_functions, order, sizeof(order)));
    CHECK(linked->node[linked->function[6].root].component == linked->node[linked->function[3].root].component);
    module_components_precede(linked, leaf, bridge);
    module_components_precede(linked, bridge, 0);
    effect_checked_roots_free(linked);

    /* Refinement can add a dependency in the opposite direction. A module
     * boundary must never split an actual cycle or require the producer. */
    memset(modules, 0xCE, sizeof(modules));
    memset(functions, 0xCE, sizeof(functions));
    EffectCheckBuild build = {.memory=&effect_context, .roots=roots};
    CHECK(effect_check_dependency(&build, entry, first));
    effect_suspend_reset(roots);
    CHECK(effect_check_close(&build) == XR_XIR_OK);
    CHECK(roots->node[entry].component == roots->node[first].component);
    CHECK(roots->node[entry].component == roots->node[roots->function[1].root].component);
    CHECK(roots->node[entry].component != roots->node[roots->function[4].root].component);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

static uint32_t module_dependency_count(const EffectCheckedRoots *roots, uint32_t source, uint32_t target) {
    uint32_t count = 0;
    for (uint32_t e = roots->node[target].dependencies; e != UINT32_MAX; e = roots->dependency[e].next_target)
        if (roots->dependency[e].source == source) ++count;
    return count;
}

static XrXirStatus module_search_close(const XrXirCompileContext *memory, EffectCheckedRoots *roots,
    XrCompileRequestControl *control) {
    EffectCheckBuild build = {.memory=memory, .roots=roots, .control=control};
    uint64_t held = effect_stats(memory).held_bytes;
    XrXirStatus status = effect_check_close(&build);
    CHECK(held == effect_stats(memory).held_bytes);
    return status;
}

static bool module_cancel_on_call(const void *opaque) {
    const EffectCheckedRoots *roots = opaque;
    return module_dependency_count(roots, roots->function[1].root, roots->function[0].root) != 0;
}

/* Cancel after one complete output and part of a second one. Retrying
 * must reuse both dependencies and reach the final provider. */
static void module_resume_call_sites(XrXirModule module) {
    enum { SITES = 160 };
    XrXirInstruction entry[SITES] = {0};
    for (unsigned i = 0; i < SITES - 2; ++i)
        entry[i] = (XrXirInstruction){.op=XR_XIR_CALL, .immediate=1};
    entry[1] = (XrXirInstruction){.op=XR_XIR_FUNCTION_REF, .type=XR_XIR_CONSTRUCTED_TYPE_BASE, .immediate=1};
    entry[SITES - 2] = (XrXirInstruction){.op=XR_XIR_CALL, .immediate=2};
    entry[SITES - 1].op = XR_XIR_RETURN;
    XrXirFunction functions[] = {module.functions[0], module.functions[1], module.functions[2]};
    functions[0].instructions = entry;
    functions[0].instruction_count = SITES;
    XrXirBlock blocks[3] = {0};
    for (unsigned f = 0; f < 3; ++f) {
        blocks[f].count = functions[f].instruction_count;
        functions[f].blocks = &blocks[f];
        functions[f].block_count = 1;
    }
    module.functions = functions;
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL},
        NULL, NULL, &roots, false, NULL) == XR_XIR_OK);
    uint32_t caller = roots->function[0].root, value = roots->function[0].first + 1;
    uint32_t provider = roots->function[1].root, other = roots->function[2].root;
    XrCompileRequestControl control = {0};
    XrCompileRequestOptions options = {module_cancel_on_call, roots, XR_COMPILE_DEADLINE_NONE, 0};
    CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    EffectCheckBuild build = {.memory=&effect_context, .roots=roots, .control=&control};
    CHECK(effect_check_close(&build) == XR_XIR_CANCELLED);
    CHECK(module_dependency_count(roots, provider, value) == 1);
    CHECK(module_dependency_count(roots, provider, caller) == 1);
    CHECK(module_dependency_count(roots, other, caller) == 0);
    build = (EffectCheckBuild){.memory=&effect_context, .roots=roots};
    CHECK(effect_check_close(&build) == XR_XIR_OK);
    CHECK(module_dependency_count(roots, provider, value) == 1);
    CHECK(module_dependency_count(roots, provider, caller) == 1);
    CHECK(module_dependency_count(roots, other, caller) == 1);
    effect_checked_roots_free(roots);
}

/* Taking a function value creates a second consumer of the same summary.
 * A call to another function also separates the two uses in the entry row. */
static void module_interleaved_call_sites(void) {
    EffectMark baseline = effect_mark();
    uint32_t dependency = 1;
    XrXirSourceModule modules[] = {
        {.name="entry", .name_length=5, .dependencies=&dependency, .dependency_count=1, .initializer=0},
        {.name="leaf", .name_length=4, .initializer=2},
    };
    XrXirFunctionIdentity owners[] = {{.module=0}, {.module=1}, {.module=1}};
    XrXirDeclarations declarations = {.modules=modules, .module_count=2, .functions=owners};
    XrXirTypeNode callable = {.kind=XR_XIR_TYPE_CALLABLE, .result=XR_XIR_UNIT, .element=XR_XIR_NEVER,
        .flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types = {.nodes=&callable, .count=1};
    XrXirInstruction entry[] = {
        {.op=XR_XIR_CALL, .immediate=1},
        {.op=XR_XIR_FUNCTION_REF, .type=XR_XIR_CONSTRUCTED_TYPE_BASE, .immediate=1},
        {.op=XR_XIR_CALL, .immediate=2},
        {.op=XR_XIR_CALL, .immediate=1},
        {.op=XR_XIR_RETURN},
    };
    XrXirInstruction leaf[] = {{.op=XR_XIR_TASK_YIELD}, {.op=XR_XIR_RETURN}};
    XrXirFunction functions[] = {
        {.name="f", .name_length=1, .instructions=entry, .instruction_count=5, .error_type=XR_XIR_NEVER},
        {.name="g", .name_length=1, .instructions=leaf, .instruction_count=2, .error_type=XR_XIR_NEVER},
        {.name="h", .name_length=1, .instructions=&leaf[1], .instruction_count=1, .error_type=XR_XIR_NEVER},
    };
    XrXirModule module = {.stage=XR_XIR_CHECKED, .functions=functions, .function_count=3, .types=&types,
        .declarations=&declarations, .linkage_kind=XR_XIR_PROGRAM};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL},
        NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    uint32_t caller = roots->function[0].root, value = roots->function[0].first + 1;
    uint32_t provider = roots->function[1].root, other = roots->function[2].root;
    uint32_t site = roots->node[value].calls;
    CHECK(site < roots->calls && roots->call[site].instruction == 1 && roots->call[site].target == provider);
    uint32_t positions[] = {0, 2, 3};
    site = roots->node[caller].calls;
    for (size_t i = 0; i < sizeof(positions) / sizeof(*positions); ++i) {
        CHECK(site < roots->calls && roots->call[site].instruction == positions[i]);
        CHECK(roots->call[site].target == (i == 1 ? other : provider));
        site = roots->call[site].next;
    }
    CHECK(site == UINT32_MAX);
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (pass) {
            effect_refinement_reset(roots);
            CHECK(module_search_close(&effect_context, roots, NULL) == XR_XIR_OK);
        }
        CHECK(module_dependency_count(roots, provider, value) == 1);
        CHECK(module_dependency_count(roots, other, caller) == 1);
        CHECK(module_dependency_count(roots, provider, caller) == 1);
        EffectControlSummary *summary = NULL;
        CHECK(effect_checked_control_project(&effect_context, roots, &summary) == XR_XIR_OK);
        const EffectControlRow *control_rows = effect_control_rows(summary);
        CHECK(control_rows[0].facts.suspend == XR_XIR_EFFECT_MAY && control_rows[0].witness.instruction == 0);
        CHECK(control_rows[0].witness.distance == 1 && control_rows[0].witness.callee == 1);
        xr_compile_resources_free(summary);
    }
    effect_checked_roots_free(roots);
    module_resume_call_sites(module);
    effect_mark_check(baseline);
}

/* Each call of apply runs and returns its argument. The three results
 * need their own dependencies, while the calls share one execution root. */
static void module_argument_call_sites(void) {
    EffectMark baseline = effect_mark();
    uint32_t imported = 1;
    XrXirSourceModule modules[] = {
        {.name="entry", .name_length=5, .dependencies=&imported, .dependency_count=1, .initializer=0},
        {.name="library", .name_length=7, .initializer=4},
    };
    XrXirFunctionIdentity owners[] = {{.module=0}, {.module=1}, {.module=0}, {.module=0}, {.module=1}};
    XrXirDeclarations declarations = {.modules=modules, .module_count=2, .functions=owners};
    XrXirTypeNode callable = {.kind=XR_XIR_TYPE_CALLABLE, .result=XR_XIR_UNIT, .element=XR_XIR_NEVER,
        .flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types = {.nodes=&callable, .count=1};
    XrXirType type = XR_XIR_CONSTRUCTED_TYPE_BASE;
    uint32_t args[] = {0, 1};
    XrXirInstruction entry[] = {
        {.op=XR_XIR_FUNCTION_REF, .type=type, .immediate=2},
        {.op=XR_XIR_FUNCTION_REF, .type=type, .immediate=3},
        {.op=XR_XIR_CALL, .type=type, .immediate=1, .args={0,1}},
        {.op=XR_XIR_CALL, .type=type, .immediate=1, .args={1,1}},
        {.op=XR_XIR_CALL, .type=type, .immediate=1, .args={0,1}},
        {.op=XR_XIR_RETURN},
    };
    XrXirInstruction apply[] = {{.op=XR_XIR_CALL_INDIRECT, .immediate=0}, {.op=XR_XIR_RETURN, .args={0}}};
    XrXirInstruction wait[] = {{.op=XR_XIR_TASK_YIELD}, {.op=XR_XIR_RETURN}};
    XrXirFunction functions[] = {
        {.instructions=entry, .instruction_count=6, .operands=args, .operand_count=2, .error_type=XR_XIR_NEVER},
        {.instructions=apply, .instruction_count=2, .parameters=&type, .parameter_count=1, .result=type,
            .error_type=XR_XIR_NEVER},
        {.instructions=wait+1, .instruction_count=1, .error_type=XR_XIR_NEVER},
        {.instructions=wait, .instruction_count=2, .error_type=XR_XIR_NEVER},
        {.instructions=wait+1, .instruction_count=1, .error_type=XR_XIR_NEVER},
    };
    XrXirModule module = {.stage=XR_XIR_CHECKED, .functions=functions, .function_count=5, .types=&types,
        .declarations=&declarations, .linkage_kind=XR_XIR_PROGRAM};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL},
        NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    const EffectCheckFunction caller = roots->function[0], provider = roots->function[1];
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (pass) {
            effect_refinement_reset(roots);
            CHECK(module_search_close(&effect_context, roots, NULL) == XR_XIR_OK);
        }
        module_components_precede(roots, 1, 0);
        uint32_t site = roots->node[caller.root].calls;
        for (uint32_t i = 2; i <= 4; ++i) {
            uint32_t actual = caller.first + (i == 3), result = caller.first + i;
            CHECK(site < roots->calls && roots->call[site].instruction == i &&
                roots->call[site].target == provider.root && roots->argument[roots->call[site].first] == actual);
            CHECK(module_dependency_count(roots, provider.result, result) == 1);
            CHECK(module_dependency_count(roots, actual, result) == 1);
            CHECK(module_dependency_count(roots, effect_check_actual_contents(roots, actual), result) == 1);
            site = roots->call[site].next;
        }
        CHECK(site == UINT32_MAX && module_dependency_count(roots, provider.root, caller.root) == 1);
        EffectControlSummary *summary = NULL;
        CHECK(effect_checked_control_project(&effect_context, roots, &summary) == XR_XIR_OK);
        const EffectControlRow *control_rows = effect_control_rows(summary);
        CHECK(control_rows[0].facts.suspend == XR_XIR_EFFECT_MAY && control_rows[0].witness.instruction == 3 &&
            control_rows[0].witness.distance == 2);
        xr_compile_resources_free(summary);
        for (uint32_t i = 0; i < 2; ++i) {
            uint32_t values = module_dependency_count(roots, caller.first + i, caller.root);
            uint32_t contents = module_dependency_count(roots, caller.contents + i, caller.root);
            if (values != 1 || contents != 1)
                fprintf(stderr, "argument %u has %u value and %u contents edges to the caller\n", i, values, contents);
            CHECK(values == 1 && contents == 1);
        }
    }
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

static bool module_cancel_on_argument(const void *opaque) {
    const EffectCheckedRoots *roots = opaque;
    return module_dependency_count(roots, roots->function[0].first, roots->function[0].root) != 0;
}

/* Stop within a single call, then fail the next allocation. Neither
 * attempt finishes the output, and retry must reuse its partial edges. */
static void module_resume_arguments(void) {
    enum { COUNT = 160 };
    EffectMark baseline = effect_mark();
    XrXirType types[COUNT];
    uint32_t args[COUNT];
    XrXirInstruction entry[COUNT + 2] = {0}, ret = {.op=XR_XIR_RETURN};
    for (uint32_t i = 0; i < COUNT; ++i) {
        types[i] = XR_XIR_I64;
        args[i] = i;
        entry[i] = (XrXirInstruction){.op=XR_XIR_CONST_INT, .type=XR_XIR_I64, .immediate=i};
    }
    entry[COUNT] = (XrXirInstruction){.op=XR_XIR_CALL, .immediate=1, .args={0,COUNT}};
    entry[COUNT + 1] = ret;
    XrXirBlock blocks[] = {{.count=COUNT + 2}, {.count=1}};
    XrXirFunction functions[] = {
        {.instructions=entry, .instruction_count=COUNT + 2, .blocks=blocks, .block_count=1,
            .operands=args, .operand_count=COUNT, .error_type=XR_XIR_NEVER},
        {.instructions=&ret, .instruction_count=1, .blocks=blocks+1, .block_count=1,
            .parameters=types, .parameter_count=COUNT, .error_type=XR_XIR_NEVER},
    };
    XrXirModule module = {.stage=XR_XIR_CHECKED, .functions=functions, .function_count=2};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL},
        NULL, NULL, &roots, false, NULL) == XR_XIR_OK);
    EffectCheckFunction caller = roots->function[0];
    /* Only linked physical values have contents. Reject a broken range,
     * callback or actual without advancing the completed-output cursor. */
    CHECK(roots->calls == 1 && roots->arguments == COUNT);
    EffectCheckBuild build = {.memory=&effect_context, .roots=roots};
    EffectCheckCall *call = &roots->call[0];
    call->first = roots->arguments;
    CHECK(effect_check_schedule_calls(&build, caller.root) == XR_XIR_BAD_STRUCTURE);
    call->first = 0;
    call->protected_callback = roots->functions + 1;
    CHECK(effect_check_schedule_calls(&build, caller.root) == XR_XIR_BAD_STRUCTURE);
    call->protected_callback = 0;
    roots->argument[0] = caller.root;
    CHECK(effect_check_schedule_calls(&build, caller.root) == XR_XIR_BAD_STRUCTURE);
    roots->argument[0] = caller.first;
    CHECK(!roots->scheduled_outputs && !roots->scheduled_calls);
    XrCompileRequestControl control = {0};
    XrCompileRequestOptions options = {module_cancel_on_argument, roots, XR_COMPILE_DEADLINE_NONE, 0};
    CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    build.control = &control;
    CHECK(effect_check_close(&build) == XR_XIR_CANCELLED && !roots->scheduled_calls);
    CHECK(module_dependency_count(roots, caller.first, caller.root) == 1);
    CHECK(module_dependency_count(roots, caller.first + COUNT - 1, caller.root) == 0);
    attempts = fail_at = 0;
    injected = false;
    build = (EffectCheckBuild){.memory=&effect_context, .roots=roots};
    XrXirStatus status = effect_check_close(&build);
    fail_at = SIZE_MAX;
    CHECK(status == XR_XIR_OUT_OF_MEMORY && injected && !roots->scheduled_calls);
    build = (EffectCheckBuild){.memory=&effect_context, .roots=roots};
    CHECK(effect_check_close(&build) == XR_XIR_OK && roots->scheduled_calls == 1);
    CHECK(module_dependency_count(roots, roots->function[1].root, caller.root) == 1);
    for (uint32_t i = 0; i < COUNT; ++i) {
        CHECK(module_dependency_count(roots, caller.first + i, caller.root) == 1);
        CHECK(module_dependency_count(roots, caller.contents + i, caller.root) == 1);
    }
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

#endif // XIR_EFFECT_MODULE_ORDER_CASES_H
