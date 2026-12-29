/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_effect_component_cases.h - Scratch space and recursive effect components
 */
#ifndef XIR_EFFECT_COMPONENT_CASES_H
#define XIR_EFFECT_COMPONENT_CASES_H

static bool module_search_cancel(const void *opaque) {
    return ++*(unsigned *)opaque == 10;
}

static bool module_cancel_after_provider(const void *opaque) {
    const EffectCheckedRoots *roots = opaque;
    return roots->node[roots->function[roots->functions - 1].root].component != UINT32_MAX;
}

/* The last module is the first one solved. A reverse argument added later
 * can put the whole chain on the live stack at once. */
static void module_search_growth(const XrXirCompileContext *memory, EffectCheckedRoots *roots) {
    uint32_t entry = roots->function[0].root;
    effect_refinement_reset(roots);
    attempts = 0;
    CHECK(module_search_close(memory, roots, NULL) == XR_XIR_OK);
    size_t sites = attempts;
    CHECK(sites > 0);
    for (size_t point = 0; point < sites; ++point) {
        effect_refinement_reset(roots);
        attempts = 0;
        injected = false;
        fail_at = point;
        XrXirStatus status = module_search_close(memory, roots, NULL);
        fail_at = SIZE_MAX;
        CHECK(status == XR_XIR_OUT_OF_MEMORY && injected);
    }
    unsigned polls = 0;
    XrCompileRequestControl control = {0};
    XrCompileRequestOptions options = {module_search_cancel, &polls, XR_COMPILE_DEADLINE_NONE, 0};
    CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    effect_refinement_reset(roots);
    CHECK(module_search_close(memory, roots, &control) == XR_XIR_CANCELLED && polls == 10);
    effect_refinement_reset(roots);
    CHECK(module_search_close(memory, roots, NULL) == XR_XIR_OK);
    for (uint32_t i = 0; i < roots->functions; ++i)
        CHECK(roots->node[roots->function[i].root].component == roots->node[entry].component);
    for (uint32_t n = 0; n < roots->nodes; ++n)
        CHECK(roots->node[n].component != UINT32_MAX && !roots->node[n].queued);
    EffectControlSummary *summary = NULL;
    CHECK(effect_checked_control_project(memory, roots, &summary) == XR_XIR_OK);
    const EffectControlRow *control_rows = effect_control_rows(summary);
    CHECK(control_rows[0].facts.suspend == XR_XIR_EFFECT_MAY && control_rows[0].witness.distance == roots->functions - 1);
    CHECK(control_rows[0].witness.instruction == 0 && control_rows[0].witness.callee == 1);
    xr_compile_resources_free(summary);
}

static void module_search_workspace(void) {
    enum { COUNT = 80, CAP = 2 * 1024 * 1024, ROOM = 2048 };
    EffectMark baseline = effect_mark();
    XrXirCompileContext finite = effect_owner_new((XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE, CAP, true});
    uint64_t held = effect_stats(&finite).held_bytes;
    XrXirSourceModule modules[COUNT] = {0};
    XrXirFunctionIdentity owners[COUNT] = {0};
    XrXirFunction functions[COUNT] = {0};
    XrXirInstruction rows[COUNT][3] = {0};
    uint32_t dependency[COUNT];
    char names[COUNT][8];
    for (uint32_t f = 0; f < COUNT; ++f) {
        int length = snprintf(names[f], sizeof(names[f]), "m%u", f);
        CHECK(length > 0 && (size_t)length < sizeof(names[f]));
        bool imported = f + 1 < COUNT;
        dependency[f] = f + 1;
        modules[f] = (XrXirSourceModule){.name=names[f], .name_length=(uint32_t)length, .initializer=f,
            .dependencies=imported ? &dependency[f] : NULL, .dependency_count=imported};
        owners[f].module = f;
        rows[f][0] = imported ? (XrXirInstruction){.op=XR_XIR_CALL, .immediate=f + 1} :
            (XrXirInstruction){.op=XR_XIR_TASK_YIELD};
        rows[f][1] = f ? (XrXirInstruction){.op=XR_XIR_RETURN} : rows[f][0];
        rows[f][2].op = XR_XIR_RETURN;
        functions[f] = (XrXirFunction){.name="f", .name_length=1, .instructions=rows[f],
            .instruction_count=f ? 2 : 3, .error_type=XR_XIR_NEVER};
    }
    XrXirDeclarations declarations = {.modules=modules, .module_count=COUNT, .functions=owners};
    XrXirModule module = {.stage=XR_XIR_CHECKED, .functions=functions, .function_count=COUNT,
        .declarations=&declarations, .linkage_kind=XR_XIR_PROGRAM};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&finite, (XirEffectInput){&module, NULL, NULL},
        NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    uint32_t entry = roots->function[0].root, source = roots->function[1].root;
    CHECK(roots->node[entry].calls != UINT32_MAX && roots->call[roots->node[entry].calls].next != UINT32_MAX);
    uint32_t edges = module_dependency_count(roots, source, entry);
    --roots->function[COUNT - 1].last;
    XrXirStatus orphan = module_search_close(&finite, roots, NULL);
    ++roots->function[COUNT - 1].last;
    effect_refinement_reset(roots);
    uint64_t current = effect_stats(&finite).held_bytes;
    CHECK(current + ROOM < CAP);
    void *held_pad = NULL;
    CHECK(xr_compile_resources_alloc(finite.resources, (size_t)(CAP - current - ROOM), &held_pad) == XR_COMPILE_RESOURCE_OK);
    XrCompileRequestControl control = {0};
    XrCompileRequestOptions options = {module_cancel_after_provider, roots, XR_COMPILE_DEADLINE_NONE, 0};
    CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    CHECK(module_search_close(&finite, roots, &control) == XR_XIR_CANCELLED);
    CHECK(roots->node[entry].component == UINT32_MAX);
    effect_refinement_reset(roots);
    /* Each module needs only its already closed provider. The chain must
     * propagate the full cause without allocating a search stack. */
    attempts = 0;
    XrXirStatus narrow = module_search_close(&finite, roots, NULL);
    if (attempts) fprintf(stderr, "ordered chain of %u modules: %zu scratch allocations\n", COUNT, attempts);
    CHECK(!attempts);
    CHECK(effect_checked_suspend_mask(roots, entry) == 2 && roots->node[entry].suspend_distance[1] == COUNT - 1);
    for (uint32_t f = 1; f < COUNT; ++f)
        CHECK(roots->node[roots->function[f].root].component < roots->node[roots->function[f - 1].root].component);
    if (orphan != XR_XIR_BAD_STRUCTURE || edges != 1 || narrow != XR_XIR_OK)
        fprintf(stderr, "module search: missing tail=%u, repeated edges=%u, narrow close=%u\n",
            (unsigned)orphan, edges, (unsigned)narrow);
    CHECK(orphan == XR_XIR_BAD_STRUCTURE && edges == 1 && narrow == XR_XIR_OK);
    EffectCheckBuild build = {.memory=&finite, .roots=roots};
    CHECK(effect_check_dependency(&build, entry, roots->function[COUNT - 1].root));
    effect_refinement_reset(roots);
    CHECK(module_search_close(&finite, roots, NULL) == XR_XIR_MEMORY_LIMIT);
    xr_compile_resources_free(held_pad);
    module_search_growth(&finite, roots);
    effect_checked_roots_free(roots);
    effect_owner_free(&finite, held);
    effect_mark_check(baseline);
}

/* A pending sibling can outlive its search frame. Compare the component
 * partition with mutual reachability, including edges to closed siblings. */
static void module_search_siblings(void) {
    enum { COUNT = 12 };
    const uint32_t arcs[][2] = {{0,1}, {0,2}, {0,3}, {0,4}, {0,5}, {0,6}, {0,7},
        {1,2}, {2,1}, {1,8}, {3,9}, {9,10}, {10,9}, {4,0}, {5,0}, {6,7}, {7,0}, {8,8}, {11,0}};
    EffectMark baseline = effect_mark();
    XrXirInstruction ret = {.op=XR_XIR_RETURN};
    XrXirFunction functions[COUNT] = {0};
    uint32_t reach[COUNT];
    for (uint32_t f = 0; f < COUNT; ++f) {
        functions[f] = (XrXirFunction){.name="f", .name_length=1, .instructions=&ret, .instruction_count=1,
            .error_type=XR_XIR_NEVER};
        reach[f] = 1u << f;
    }
    XrXirModule module = {.stage=XR_XIR_CHECKED, .functions=functions, .function_count=COUNT};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL},
        NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    EffectCheckBuild build = {.memory=&effect_context, .roots=roots};
    for (size_t i = 0; i < sizeof(arcs) / sizeof(*arcs); ++i) {
        uint32_t user = arcs[i][0], source = arcs[i][1];
        reach[user] |= 1u << source;
        CHECK(effect_check_dependency(&build, roots->function[source].root, roots->function[user].root));
    }
    for (uint32_t via = 0; via < COUNT; ++via)
        for (uint32_t f = 0; f < COUNT; ++f)
            if (reach[f] & (1u << via)) reach[f] |= reach[via];
    CHECK(module_search_close(&effect_context, roots, NULL) == XR_XIR_OK);
    for (uint32_t i = 0; i < COUNT; ++i) {
        uint32_t user = roots->node[roots->function[i].root].component;
        CHECK(user != UINT32_MAX);
        for (uint32_t j = 0; j < COUNT; ++j) {
            uint32_t source = roots->node[roots->function[j].root].component;
            if (reach[i] & (1u << j)) CHECK((reach[j] & (1u << i)) ? user == source : source < user);
            else CHECK(user != source);
        }
    }
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}
#endif // XIR_EFFECT_COMPONENT_CASES_H
