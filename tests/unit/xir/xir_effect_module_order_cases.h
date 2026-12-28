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

static void control_modules_close_in_dependency_order(void) {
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
    EffectControlSummary *summary = NULL;
    CHECK(effect_checked_control_project(&effect_context, roots, &summary) == XR_XIR_OK);
    CHECK(summary->facts[0].suspend == XR_XIR_EFFECT_MAY && summary->causes[0].distance == 3);
    CHECK(summary->causes[0].callee == 1 && summary->causes[1].callee == 2 && summary->causes[2].callee == 3);
    xir_effect_control_free(summary);
    module_components_precede(roots, leaf, bridge);
    module_components_precede(roots, bridge, 0);
    module_order_allocation_failures(&module, sites);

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
#endif // XIR_EFFECT_MODULE_ORDER_CASES_H
