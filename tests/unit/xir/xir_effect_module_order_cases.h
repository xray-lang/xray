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
    for (size_t point = 0; point < sites; point = fault_point_next(point, sites)) {
        EffectCheckedRoots *roots = NULL;
        attempts = 0;
        injected = false;
        fail_at = point;
        XrXirStatus status = effect_checked_roots_build(&effect_context, (XirEffectInput){module, NULL, NULL}, NULL, &roots, true, NULL);
        fail_at = SIZE_MAX;
        CHECK(status == XR_XIR_OUT_OF_MEMORY && injected && !roots);
        effect_mark_check(baseline);
    }
}

static XrXirStatus module_suspend_step(void *context, const XirSuspendCauseStep *step) {
    uint32_t *count = context;
    CHECK(step->function == *count && step->terminal == (*count == 3));
    CHECK(step->instruction == (*count == 3 ? 1u : 0u) && step->callee == (*count == 3 ? UINT32_MAX : *count + 1));
    ++*count;
    return XR_XIR_OK;
}

static void module_stage_projection(XrXirEffects *effects) {
    EffectCheckedRoots *roots = effects->checked_roots;
    EffectFinalOutcomes *owner = effects->outcomes_owner;
    EffectCheckFunction *row = &roots->function[4];
    uint32_t saved = row->root;
    row->root = row->result;
    CHECK(effect_checked_project(&effect_context, effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(!effects->outcomes_work.count);
    row->root = saved;
    effects->outcomes_owner = NULL;
    CHECK(effect_checked_project(&effect_context, effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(!effects->outcomes_work.count);
    effects->outcomes_owner = owner;
    size_t before = attempts;
    CHECK(effect_checked_project(&effect_context, effects) == XR_XIR_OK);
    CHECK(effects->outcomes_work.count == effects->count);
    CHECK(effect_checked_root_row(roots, 4) == row);
    row->root = row->result;
    CHECK(!effect_checked_root_row(roots, 4));
    row->root = saved;
    /* A stale vector stride must not select bits from a different node. */
    uint32_t stride = row->stride;
    row->stride++;
    CHECK(!effect_checked_root_row(roots, 4));
    row->stride = stride;
    uint64_t *bits = row->bits;
    row->bits = NULL;
    CHECK(!effect_checked_root_row(roots, 4));
    row->bits = bits;
    CHECK(xr_xir_effects_read(effects, 4).status == XR_XIR_BAD_STRUCTURE);
    if (attempts != before) fprintf(stderr, "module projection allocations: %zu\n", attempts - before);
    CHECK(attempts == before);
}

/* One owner receives the parameters, then the rows, then the summary. No
 * reader sees them before publication, and none of the steps runs twice. */
static void module_projection(const XrXirModule *module, EffectCheckedRoots *roots) {
    EffectFinalOutcomes owner = {0};
    XrXirEffects effects = {.resources=effect_context.resources, .count=module->function_count,
        .outcomes_owner=&owner, .checked_roots=roots};
    CHECK(effect_checked_parameters(&effect_context, (XirEffectInput){module, NULL, NULL}, &effects) == XR_XIR_OK);
    module_stage_projection(&effects);
    EffectCheckFunction *row = &roots->function[4];
    uint32_t saved = row->root;
    effects.outcomes_work.count--;
    CHECK(effect_checked_control_finish(&effect_context, &effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(!effects.outcomes_work.control_summary);
    effects.outcomes_work.count++;
    /* This chain fails after the rows before it were filled. Neither the
     * staged owner nor the ledger may keep the failed block. */
    EffectMark pending = effect_mark();
    uint32_t *reason = &roots->node[roots->function[3].root].suspend_reason[1];
    uint32_t terminal = *reason;
    CHECK(terminal == roots->function[3].root);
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
    XrXirFunctionEffects control = {XR_XIR_EFFECT_UNKNOWN, true};
    /* Neither the constructor nor publication can use rows from a shorter
     * projection. The receiver must still own every allocation on failure. */
    summary->functions--;
    CHECK(xir_effects_declaration_read(&effect_context, &effects, 0, &control, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(control.suspend == XR_XIR_EFFECT_UNKNOWN && control.suspend_conditional);
    CHECK(effect_outcomes_publish(&effect_context, module, &effects) == XR_XIR_BAD_STRUCTURE);
    CHECK(effects.outcomes_owner == &owner && !effects.final_outcomes);
    summary->functions++;
    CHECK(xr_xir_effects_read(&effects, 4).status == XR_XIR_BAD_STRUCTURE);
    XrXirEffectWitness pending_witness = {XR_XIR_EFFECT_CAUSE_CALL, 3, 1, 2};
    CHECK(effect_read_final(&effects, 4, &control, &pending_witness) == XR_XIR_BAD_STRUCTURE);
    CHECK(control.suspend == XR_XIR_EFFECT_UNKNOWN && control.suspend_conditional &&
        pending_witness.cause == XR_XIR_EFFECT_CAUSE_CALL && pending_witness.instruction == 3 &&
        pending_witness.callee == 1 && pending_witness.distance == 2);
    const EffectCheckNode *first = effect_declaration_body(&effect_context, &effects, 4, NULL);
    const EffectCheckNode *second = effect_declaration_body(&effect_context, &effects, 5, NULL);
    CHECK(first && first->task_creation);
    CHECK(second && !second->task_creation);
    CHECK(xir_effects_declaration_read(&effect_context, &effects, 4, NULL, NULL) == XR_XIR_BAD_STRUCTURE);
    uint32_t steps = 0;
    CHECK(xir_effects_suspend_trace(&effects, 0, UINT32_MAX, module_suspend_step, &steps, NULL) == XR_XIR_OK);
    CHECK(steps == 4);
    CHECK(effect_outcomes_publish(&effect_context, module, &effects) == XR_XIR_OK);
    summary->resources = NULL;
    CHECK(xr_xir_effects_read(&effects, 0).status == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_declaration_read(&effect_context, &effects, 4, &control, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(control.suspend == XR_XIR_EFFECT_UNKNOWN && control.suspend_conditional);
    CHECK(xir_effects_suspend_trace(&effects, 0, 0, module_suspend_step, &steps, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(steps == 4);
    summary->resources = effect_context.resources;
    CHECK(effect_declaration_body(&effect_context, &effects, 4, NULL) == first && first->task_creation);
    CHECK(effect_declaration_body(&effect_context, &effects, 5, NULL) == second && !second->task_creation);
    CHECK(xir_effects_declaration_read(&effect_context, &effects, effects.count, &control, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(control.suspend == XR_XIR_EFFECT_UNKNOWN && control.suspend_conditional);
    steps = 0;
    CHECK(xir_effects_suspend_trace(&effects, 0, 0, module_suspend_step, &steps, NULL) == XR_XIR_OK);
    CHECK(steps == 4);
    XrXirEffectFacts caller = xr_xir_effects_read(&effects, 1), quiet = xr_xir_effects_read(&effects, 4);
    CHECK(caller.status == XR_XIR_OK && caller.control.suspend == XR_XIR_EFFECT_MAY && caller.suspend_witness.callee == 2);
    CHECK(quiet.status == XR_XIR_OK && quiet.control.suspend == XR_XIR_EFFECT_NONE);
    CHECK(effect_read_final(&effects, 1, NULL, &pending_witness) == XR_XIR_BAD_STRUCTURE);
    CHECK(pending_witness.cause == XR_XIR_EFFECT_CAUSE_CALL && pending_witness.instruction == 3 &&
        pending_witness.callee == 1 && pending_witness.distance == 2);
    CHECK(effect_read_final(&effects, 1, &control, &pending_witness) == XR_XIR_OK);
    CHECK(control.suspend == caller.control.suspend && control.suspend_conditional == caller.control.suspend_conditional);
    CHECK(pending_witness.cause == caller.suspend_witness.cause &&
        pending_witness.instruction == caller.suspend_witness.instruction &&
        pending_witness.callee == caller.suspend_witness.callee &&
        pending_witness.distance == caller.suspend_witness.distance);
    CHECK(effect_read_final(&effects, 4, &control, NULL) == XR_XIR_OK);
    CHECK(control.suspend == quiet.control.suspend && control.suspend_conditional == quiet.control.suspend_conditional);
    /* Even a node of the same function cannot stand for its root. The last
     * case preserves the index but makes twice the value count wrap at 32 bits. */
    const uint32_t wrong[] = {row->result, row->first, row->contents, row->result_contents,
        roots->function[5].root, UINT32_MAX, saved};
    uint32_t values = row->values;
    for (size_t i = 0; i < sizeof(wrong) / sizeof(*wrong); ++i) {
        row->root = wrong[i];
        if (wrong[i] == saved) row->values = values | (UINT32_C(1) << 31);
        CHECK(xr_xir_effects_read(&effects, 4).status == XR_XIR_BAD_STRUCTURE);
        control = (XrXirFunctionEffects){XR_XIR_EFFECT_UNKNOWN, true};
        XrXirEffectWitness witness = {XR_XIR_EFFECT_CAUSE_CALL, 3, 1, 2};
        CHECK(effect_read_final(&effects, 4, &control, &witness) == XR_XIR_BAD_STRUCTURE);
        CHECK(control.suspend == XR_XIR_EFFECT_UNKNOWN && control.suspend_conditional &&
            witness.cause == XR_XIR_EFFECT_CAUSE_CALL && witness.instruction == 3 &&
            witness.callee == 1 && witness.distance == 2);
        CHECK(xir_effects_declaration_read(&effect_context, &effects, 4, &control, &witness) == XR_XIR_BAD_STRUCTURE);
        CHECK(control.suspend == XR_XIR_EFFECT_UNKNOWN && control.suspend_conditional &&
            witness.cause == XR_XIR_EFFECT_CAUSE_CALL &&
            witness.instruction == 3 && witness.callee == 1 && witness.distance == 2);
        XrXirStatus trace_status = xir_effects_suspend_trace(&effects, 4, UINT32_MAX, module_suspend_step, &steps, NULL);
        CHECK(trace_status == XR_XIR_BAD_STRUCTURE && steps == 4);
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
}

/* All bits are set, including both constants and the padding at the end.
 * Exactly two runs of formal ordinals must survive at every word boundary. */
static void module_suspend_inputs(void) {
    const uint64_t bits[] = {UINT64_MAX, UINT64_MAX, UINT64_MAX};
    for (uint32_t parameters = 0; parameters <= 64; ++parameters) {
        EffectSuspendContract contract = {bits, parameters};
        uint32_t words = (2 + 2 * parameters + 63) / 64;
        CHECK(effect_suspend_words(parameters) == words);
        uint32_t count = 0;
        for (uint32_t w = 0; w < words; ++w) {
            uint64_t terms = effect_suspend_word(contract, w);
            while (terms) {
                EffectSuspendInput input = effect_suspend_take(contract, w, &terms);
                CHECK(input.term == count && input.contents == (count >= parameters));
                CHECK(input.parameter == (input.contents ? count - parameters : count));
                ++count;
            }
        }
        CHECK(count == 2 * parameters);
    }
}

/* A row grows from one word to two between 31 and 32 parameters. One
 * instruction leaves enough values for either apparent signature. */
static void module_equation_stride(void) {
    EffectMark baseline = effect_mark();
    XrXirType parameters[32];
    for (uint32_t p = 0; p < 32; ++p) parameters[p] = XR_XIR_I64;
    XrXirInstruction ret = {.op=XR_XIR_RETURN};
    XrXirTypes types = {0};
    XrXirFunction functions[2];
    for (uint32_t f = 0; f < 2; ++f)
        functions[f] = (XrXirFunction){.parameters=parameters, .parameter_count=31 + f,
            .instructions=&ret, .instruction_count=1, .error_type=XR_XIR_NEVER};
    XrXirModule module = {.functions=functions, .function_count=2, .types=&types};
    EffectCheckBuild build = {.memory=&effect_context, .module=&module};
    CHECK(effect_check_allocate(&build) == XR_XIR_OK);
    EffectCheckedRoots *roots = build.roots;
    EffectMark allocated = effect_mark();
    EffectControlSummary *summary = NULL;
    for (uint32_t f = 0; f < 2; ++f) {
        EffectCheckFunction *row = &roots->function[f];
        CHECK(effect_checked_root_row(roots, f) == row);
        row->parameters = functions[1 - f].parameter_count;
        CHECK(!effect_checked_root_row(roots, f));
        CHECK(effect_checked_control_project(&effect_context, roots, &summary) == XR_XIR_BAD_STRUCTURE);
        CHECK(!summary);
        effect_mark_check(allocated);
        row->parameters = functions[f].parameter_count;
    }
    CHECK(effect_checked_control_project(&effect_context, roots, &summary) == XR_XIR_OK);
    xr_compile_resources_free(summary);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

/* Adding a declaration needs at most one allocation for its rows,
 * regardless of how many words span a parameter list. */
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
            const EffectCheckFunction *row = &roots->function[roots->node[node].function];
            uint32_t words = effect_suspend_words(row->parameters);
            if (node < row->last)
                CHECK(effect_check_suspend_bits(roots, node) + words == effect_check_suspend_bits(roots, node + 1));
            for (uint32_t w = 0; w < words; ++w)
                effect_check_suspend_bits(roots, node)[w] = ((uint64_t)node + 1) * 8 + w;
        }
        for (unsigned reset = 0; reset < 2; ++reset) {
            if (reset) effect_suspend_reset(roots);
            for (uint32_t node = 0; node < roots->nodes; ++node) {
                const EffectCheckFunction *row = &roots->function[roots->node[node].function];
                for (uint32_t w = 0; w < effect_suspend_words(row->parameters); ++w)
                    CHECK(effect_check_suspend_bits(roots, node)[w] == (reset ? 0 : ((uint64_t)node + 1) * 8 + w));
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

/* The provider follows its user in the function table but closes first.
 * Appending an instance of the last module preserves both ranges. */
static void module_contiguous_functions(void) {
    EffectMark baseline = effect_mark();
    uint32_t library = 1;
    XrXirSourceModule modules[] = {
        {.name="entry", .name_length=5, .dependencies=&library, .dependency_count=1, .initializer=0},
        {.name="lib", .name_length=3, .initializer=2}
    };
    XrXirFunctionIdentity owners[] = {{.module=0}, {.module=1}, {.module=1}};
    XrXirDeclarations declarations = {.modules=modules, .module_count=2, .functions=owners};
    XrXirInstruction rows[][2] = {
        {{.op=XR_XIR_CALL, .immediate=1}, {.op=XR_XIR_RETURN}},
        {{.op=XR_XIR_TASK_YIELD}, {.op=XR_XIR_RETURN}},
        {{.op=XR_XIR_RETURN}}
    };
    XrXirFunction functions[3];
    for (uint32_t f = 0; f < 3; ++f)
        functions[f] = (XrXirFunction){.name="f", .name_length=1, .instructions=rows[f],
            .instruction_count=f == 2 ? 1 : 2, .error_type=XR_XIR_NEVER};
    XrXirType type = XR_XIR_I64;
    XrXirGeneric generic[] = {{.arguments=&type, .argument_count=1}, {.parameter_count=1}, {0}};
    XrXirModule module = {.stage=XR_XIR_CHECKED, .functions=functions, .function_count=3,
        .declarations=&declarations, .linkage_kind=XR_XIR_PROGRAM};
    for (uint32_t instance = 0; instance < 2; ++instance) {
        module.generics = instance ? generic : NULL;
        rows[0][0].type_arguments[1] = instance;
        EffectCheckedRoots *roots = NULL;
        attempts = 0;
        CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, &roots, true, NULL) == XR_XIR_OK);
        size_t sites = attempts;
        CHECK(roots->functions == 3 + instance && roots->module_offsets[0] == 0 &&
            roots->module_offsets[1] == 1 && roots->module_offsets[2] == roots->functions);
        module_components_precede(roots, library, 0);
        CHECK(!roots->module_functions);
        EffectCheckBuild close = {.memory=&effect_context, .roots=roots};
        CHECK(effect_check_close(&close) == XR_XIR_OK && !roots->module_functions);
        module_components_precede(roots, library, 0);
        effect_checked_roots_free(roots);
        effect_mark_check(baseline);
        module_order_allocation_failures(&module, sites);
    }
}

static void control_modules_close_in_dependency_order(void) {
    module_contiguous_functions();
    module_equation_storage();
    module_equation_stride();
    module_suspend_inputs();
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
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, &roots, true, NULL) == XR_XIR_OK);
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
    module_projection(&module, roots);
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
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&specialized, NULL, NULL}, NULL, &linked, true, NULL) == XR_XIR_OK);
    const uint32_t ranges[] = {0, 1, 5, 7}, order[] = {0, 2, 3, 4, 6, 1, 5};
    CHECK(linked->functions == 7 && !memcmp(linked->module_offsets, ranges, sizeof(ranges)) &&
        linked->module_functions && !memcmp(linked->module_functions, order, sizeof(order)));
    CHECK(linked->node[linked->function[6].root].component == linked->node[linked->function[3].root].component);
    module_components_precede(linked, leaf, bridge);
    module_components_precede(linked, bridge, 0);
    effect_checked_roots_free(linked);

    /* A dependency can also run in the opposite direction. A module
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

#endif // XIR_EFFECT_MODULE_ORDER_CASES_H
