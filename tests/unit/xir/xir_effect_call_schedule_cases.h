/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_effect_call_schedule_cases.h - Call dependencies, substitution and retry
 */
#ifndef XIR_EFFECT_CALL_SCHEDULE_CASES_H
#define XIR_EFFECT_CALL_SCHEDULE_CASES_H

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
    /* A foreign local is in range but its suspension terms refer to a
     * different signature. Only the caller's own arguments can be applied. */
    roots->argument[0] = roots->function[1].first;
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

#endif // XIR_EFFECT_CALL_SCHEDULE_CASES_H
