/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_storage_workspace_cases.h - Fixed storage-table ownership and rollback
 */
#ifndef XIR_STORAGE_WORKSPACE_CASES_H
#define XIR_STORAGE_WORKSPACE_CASES_H

typedef struct StorageWorkspaceFixture {
    XrXirType parameters[2];
    XrXirBlock blocks[2];
    XrXirInstruction instructions[4];
    XrXirFunction function;
    XrXirModule module;
    EffectCheckedRoots execution;
} StorageWorkspaceFixture;

static void storage_workspace_fixture(StorageWorkspaceFixture *fixture, bool empty) {
    memset(fixture, 0, sizeof(*fixture));
    fixture->parameters[0] = fixture->parameters[1] = XR_XIR_I64;
    fixture->blocks[0] = (XrXirBlock){.count=2};
    fixture->blocks[1] = (XrXirBlock){.first=2,.count=2};
    fixture->instructions[0] = (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7};
    fixture->instructions[1] = (XrXirInstruction){.op=XR_XIR_JUMP,.targets={1}};
    fixture->instructions[2] = (XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=9};
    fixture->instructions[3] = (XrXirInstruction){.op=XR_XIR_RETURN,.args={4}};
    fixture->function = (XrXirFunction){.parameters=empty ? NULL : fixture->parameters,
        .parameter_count=empty ? 0 : 2,.blocks=empty ? NULL : fixture->blocks,
        .block_count=empty ? 0 : 2,.instructions=empty ? NULL : fixture->instructions,
        .instruction_count=empty ? 0 : 4,.result=XR_XIR_I64,.error_type=XR_XIR_NEVER};
    fixture->module = (XrXirModule){.functions=&fixture->function,.function_count=1};
}

static void storage_workspace_constructor(bool empty) {
    StorageWorkspaceFixture fixture;
    storage_workspace_fixture(&fixture, empty);
    EffectMark baseline = effect_mark();
    XirStorageFlow *flow = NULL;
    attempts = 0;
    CHECK(xir_storage_flow_new(&effect_context,&fixture.module,&fixture.execution,NULL,&flow) == XR_XIR_OK);
    size_t sites = attempts;
    CHECK(sites == 4);
    XirStorageFlowView view = {0};
    CHECK(xir_storage_flow_view(flow,&view) == XR_XIR_OK && view.function_count == 1);
    CHECK(view.functions[0].parameter_count == (empty ? 0u : 2u) &&
        view.functions[0].physical_values == (empty ? 0u : 6u));
    if (!empty) {
        memset(fixture.parameters,0xCE,sizeof(fixture.parameters));
        memset(fixture.blocks,0xCE,sizeof(fixture.blocks));
        for (uint32_t i = 0; i < fixture.function.instruction_count; ++i)
            CHECK(xir_storage_flow_observe(flow,0,i,&fixture.instructions[i]) == XR_XIR_OK);
        CHECK(xir_storage_flow_finish_local(flow) == XR_XIR_OK);
    }
    xir_storage_flow_free(flow);
    effect_mark_check(baseline);
    storage_workspace_fixture(&fixture, empty);
    for (size_t site = 0; site < sites; ++site) {
        flow = NULL; attempts = 0; injected = false; fail_at = site;
        CHECK(xir_storage_flow_new(&effect_context,&fixture.module,&fixture.execution,NULL,&flow) ==
            XR_XIR_OUT_OF_MEMORY && injected && !flow);
        fail_at = SIZE_MAX;
        effect_mark_check(baseline);
    }
}

static void storage_workspace_invalid_headers(void) {
    StorageWorkspaceFixture fixture;
    storage_workspace_fixture(&fixture, false);
    EffectMark baseline = effect_mark();
    XrXirFunction valid = fixture.function;
    for (uint32_t variant = 0; variant < 7; ++variant) {
        fixture.function = valid;
        switch (variant) {
        case 0: fixture.function.parameter_count = UINT32_MAX; break;
        case 1: fixture.function.instruction_count = UINT32_MAX; break;
        case 2: fixture.function.block_count = UINT32_MAX; break;
        case 3: fixture.function.parameters = NULL; break;
        case 4: fixture.function.blocks = NULL; break;
        case 5: fixture.function.instruction_count = 1; break;
        default: fixture.blocks[1].first = 5; break;
        }
        XirStorageFlow *flow = NULL;
        /* An impossible block count must fail before attempting the workspace allocation. */
        bool excess_blocks = fixture.function.block_count > fixture.function.instruction_count;
        attempts = 0; injected = false;
        if (excess_blocks) fail_at = 3;
        CHECK(xir_storage_flow_new(&effect_context,&fixture.module,&fixture.execution,NULL,&flow) ==
            XR_XIR_BAD_STRUCTURE && !flow);
        fail_at = SIZE_MAX;
        CHECK(!injected);
        effect_mark_check(baseline);
    }
}

static void storage_origin_prior(const EffectCheckOrigins *origins, EffectMark retained) {
    effect_mark_check(retained);
    CHECK(origins->nodes == 6 && origins->count == 3 && origins->offsets[1] == 3);
    CHECK(origins->heads[0] == UINT32_MAX && origins->heads[1] == UINT32_MAX && origins->heads[2] == 1);
    CHECK(origins->heads[3] == 2 && origins->heads[4] == UINT32_MAX && origins->heads[5] == UINT32_MAX);
    CHECK(origins->edges[1].value == 1 && origins->edges[1].next == 0);
    CHECK(origins->edges[0].value == 0 && origins->edges[0].next == UINT32_MAX);
    CHECK(origins->edges[2].function == 1 && origins->edges[2].value == 1);
}

static void storage_origin_rebuild(void) {
    EffectMark baseline = effect_mark();
    EffectCheckFunction functions[2] = {0};
    EffectCheckedRoots roots = {.resources=effect_context.resources,.templates=2,.functions=2,.function=functions};
    EffectCheckOrigins *origins = &roots.storage_origins;
    XirStorageFlowFunction rows[2] = {0};
    XirStorageFlowView view = {.functions=rows,.function_count=2};
    for (unsigned pass = 0; pass < 2; ++pass) {
        CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_OK);
        CHECK(!origins->nodes && !origins->count && !origins->heads && !origins->edges);
    }
    rows[0].physical_values = rows[1].physical_values = functions[0].values = functions[1].values = 2;
    rows[0].value_count = rows[1].value_count = 3;
    for (unsigned pass = 0; pass < 2; ++pass) {
        CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_OK);
        CHECK(origins->nodes == 6 && !origins->count && !origins->edges);
        for (unsigned i = 0; i < 6; ++i) CHECK(origins->heads[i] == UINT32_MAX);
    }
    XrXirValueFlow edges[] = {{0,2},{1,2},{1,0}};
    rows[0].flows = edges; rows[0].flow_count = 2;
    rows[1].flows = edges+2; rows[1].flow_count = 1;
    CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_OK);
    EffectMark retained = effect_mark();
    storage_origin_prior(origins,retained);
    CHECK(execution_origins_receive(NULL,&roots,&view) == XR_XIR_BAD_STRUCTURE);
    XrXirCompileContext foreign = effect_owner_new(effect_caps());
    uint64_t held = effect_stats(&foreign).held_bytes;
    CHECK(execution_origins_receive(&foreign,&roots,&view) == XR_XIR_BAD_STRUCTURE);
    effect_owner_free(&foreign,held);
    EffectCheckOrigins saved = *origins;
    origins->heads = NULL;
    CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_BAD_STRUCTURE);
    *origins = saved; origins->edges = NULL;
    CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_BAD_STRUCTURE);
    *origins = saved;
    storage_origin_prior(origins,retained);
    /* Keep both input addresses and totals, but move the function boundary
     * and replace the edges. A late failure cannot expose the new prefix. */
    rows[0].value_count = 2; rows[1].value_count = 4;
    edges[0].target = 1; edges[1].target = 0; edges[2].target = 3;
    XirStorageUnknown unknown = {.function=2,.application=UINT32_MAX,.bank=XIR_STORAGE_FOOTPRINT};
    for (unsigned variant = 0; variant < 5; ++variant) {
        rows[1].physical_values = variant == 0 ? 1 : 2;
        rows[1].flows = variant == 1 ? NULL : edges+2;
        edges[2].source = variant == 2 ? 4 : 1;
        edges[2].target = variant == 3 ? 4 : 3;
        view.unknowns = &unknown; view.unknown_count = variant == 4;
        CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_BAD_STRUCTURE);
        storage_origin_prior(origins,retained);
    }
    /* A footprint unknown adds no local edge, but needs separate validation
     * and therefore a private destination up to the last failure point. */
    unknown.function = 1;
    for (size_t site = 0; site < 3; ++site) {
        view.unknown_count = site != 0;
        attempts = 0; fail_at = site; injected = false;
        CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_OUT_OF_MEMORY && injected);
        fail_at = SIZE_MAX;
        storage_origin_prior(origins,retained);
    }
    view.unknown_count = 0; attempts = 0;
    CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_OK && attempts == 1);
    CHECK(origins->offsets[1] == 2 && origins->heads[0] == 1 && origins->heads[1] == 0 && origins->heads[5] == 2);
    CHECK(origins->edges[1].next == UINT32_MAX && origins->heads[2] == UINT32_MAX && origins->heads[3] == UINT32_MAX);
    edges[0].source = 1; edges[0].target = 0; edges[1].source = 0; attempts = 0;
    CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_OK && attempts == 1);
    CHECK(origins->heads[1] == UINT32_MAX && origins->edges[1].next == 0 && origins->edges[0].value == 1);
    view.unknown_count = 1; attempts = 0;
    CHECK(execution_origins_receive(&effect_context,&roots,&view) == XR_XIR_OK && attempts == 3);
    execution_origins_clear(origins);
    effect_mark_check(baseline);
    puts("local origins: empty rows, replacement, failed refresh and nonlocal fallback PASS");
}

static void storage_workspace_ownership(void) {
    storage_origin_rebuild();
    storage_workspace_constructor(true);
    storage_workspace_constructor(false);
    storage_workspace_invalid_headers();
    puts("storage workspace: zero tables, retired inputs, four-site rollback and invalid geometry PASS");
}

#endif // XIR_STORAGE_WORKSPACE_CASES_H
