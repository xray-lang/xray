/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * register_state_cases.h - Raw capability spill provenance and shape checks
 */
#ifndef REGISTER_STATE_CASES_H
#define REGISTER_STATE_CASES_H

typedef struct RawStateTransport {
    XrtValueImageType types[3];
    XrtValueImage values;
    XrtModuleSpec owner;
    XrtModuleSlotSpec slots[4];
    XrtModuleLayoutSpec layout;
    XrRbcModule module;
    XrRbcFunction function;
    XrRbcRegisterKind kinds[7];
    XrRbcStateAccess accesses[8];
    uint32_t code[28];
} RawStateTransport;

static void test_raw_state_deferred_publication(void) {
    XrtValueImageType type = {.kind=XRT_VALUE_I64, .size=8, .alignment=8};
    XrtValueImage values = {.types=&type, .type_count=1};
    XrtModuleSpec owner = {0};
    XrtModuleSlotSpec slot = {0, 1, XRT_MODULE_SLOT_MUTABLE, 0, 8, 8};
    XrtModuleLayoutSpec layout = {.values=&values, .modules=&owner,
        .module_count=1, .slots=&slot, .slot_count=1, .payload_size=8,
        .payload_alignment=8};
    uint32_t code[7], ids[] = {1, 1, 1, 1, 1, 2, 2};
    XrRbcStateAccess accesses[] = {{0}, {0, 0, 1}};
    XrRbcRegisterKind kinds[] = {XR_RBC_STATE, XR_RBC_BITS, XR_RBC_STATE_REF, XR_RBC_STATE_REF};
    XrRbcFunction function = {.code=code, .code_count=7, .register_count=4,
        .parameter_count=1, .register_kinds=kinds, .register_kind_count=4,
        .state_accesses=accesses, .state_access_count=2, .source_ids=ids, .source_id_count=7};
    XrRbcModule module = {.functions=&function, .function_count=1, .state_spec=&layout};
    immediate(code, 0, XR_RBC_MODULE_BEGIN, 0, 0);
    immediate(code, 1, XR_RBC_STATE_REFERENCE, 2, 0);
    immediate(code, 2, XR_RBC_LOADI, 1, 37);
    immediate(code, 3, XR_RBC_STATE_INITIALIZE, 0, 1);
    immediate(code, 4, XR_RBC_MODULE_READY, 0, 0);
    emit(code, 5, XR_RBC_STATE_READ, 1, 2, XRT_VALUE_I64);
    emit(code, 6, XR_RBC_RET, 1, 0, 0);
    XrtSourceLocation points[] = {{.path="reference.xr", .path_length=12, .line=3, .column=1},
        {.path="actual-access.xr", .path_length=16, .line=37, .column=9}};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(points, 2, &locations) == XRT_LOCATION_OK);
    XrRbcExecution *execution = NULL;
    CHECK(rbc_module_prepare(&module, 0, NULL, 0, locations, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    uint64_t result = 0;
    CHECK(xr_rbc_outcome_bits(outcome, &result) && result == 37);
    xr_rbc_outcome_free(&outcome); xr_rbc_execution_free(&execution);
    for (unsigned write = 0; write < 2; ++write) {
        immediate(code, 0, XR_RBC_STATE_REFERENCE, 2, 0);
        emit(code, 1, write ? XR_RBC_STATE_WRITE : XR_RBC_STATE_READ,
            write ? 2u : 1u, write ? 1u : 2u, XRT_VALUE_I64);
        emit(code, 2, XR_RBC_RET, 1, 0, 0);
        ids[1] = ids[2] = 2;
        function.code_count = function.source_id_count = 3;
        CHECK(rbc_module_prepare(&module, 0, NULL, 0, locations, &execution) == XR_RBC_OK);
        CHECK(ids[1] == 2 && xrt_locations_get(locations, ids[1])->line == 37);
        VM_FATAL(xr_rbc_execution_run(execution), VM_UNINITIALIZED);
        xr_rbc_execution_free(&execution);
    }
    xrt_locations_release(locations);
}

static void raw_state_transport(RawStateTransport *f) {
    memset(f, 0, sizeof(*f));
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_I64,.size=8,.alignment=8},
        {.kind=XRT_VALUE_BOOL,.size=1,.alignment=1},
        {.kind=XRT_VALUE_F64,.size=8,.alignment=8}
    };
    memcpy(f->types,types,sizeof(types));
    f->values=(XrtValueImage){.types=f->types,.type_count=3};
    const XrtModuleSlotSpec slots[] = {
        {0,1,XRT_MODULE_SLOT_MUTABLE,0,8,8},
        {0,2,XRT_MODULE_SLOT_MUTABLE,8,1,1},
        {0,1,0,16,8,8},
        {0,3,XRT_MODULE_SLOT_MUTABLE,24,8,8}
    };
    memcpy(f->slots,slots,sizeof(slots));
    f->layout=(XrtModuleLayoutSpec){.values=&f->values,.modules=&f->owner,
        .module_count=1,.slots=f->slots,.slot_count=4,.payload_size=32,.payload_alignment=8};
    const XrRbcRegisterKind kinds[] = {XR_RBC_BITS, XR_RBC_STATE, XR_RBC_BITS,
        XR_RBC_STATE_REF, XR_RBC_STATE_REF, XR_RBC_BITS, XR_RBC_BITS};
    memcpy(f->kinds, kinds, sizeof(kinds));
    const XrRbcStateAccess accesses[] = {
        {0, 0, 2}, {1, 0, 2}, {2, 0, 2},
        {0, 1, 0}, {1, 1, 0}, {2, 1, 0}, {3, 1, 0}, {3, 0, 6}
    };
    memcpy(f->accesses, accesses, sizeof(accesses));
    f->function = (XrRbcFunction){.code=f->code, .code_count=28, .register_count=7,
        .parameter_count=2, .register_kinds=f->kinds, .register_kind_count=7,
        .state_accesses=f->accesses, .state_access_count=8, .spill_count=1};
    f->module = (XrRbcModule){.functions=&f->function, .function_count=1,
        .state_spec=&f->layout};
    immediate(f->code, 0, XR_RBC_MODULE_BEGIN, 1, 0);
    immediate(f->code, 1, XR_RBC_LOADI, 2, 11);
    immediate(f->code, 2, XR_RBC_STATE_INITIALIZE, 1, 0);
    immediate(f->code, 3, XR_RBC_STATE_REFERENCE, 3, 3);
    immediate(f->code, 4, XR_RBC_LOADI, 2, 1);
    immediate(f->code, 5, XR_RBC_STATE_INITIALIZE, 1, 1);
    immediate(f->code, 6, XR_RBC_STATE_REFERENCE, 3, 4);
    immediate(f->code, 7, XR_RBC_LOADI, 2, 33);
    immediate(f->code, 8, XR_RBC_STATE_INITIALIZE, 1, 2);
    immediate(f->code, 9, XR_RBC_LOADI, 6, 0);
    immediate(f->code, 10, XR_RBC_STATE_INITIALIZE, 1, 7);
    immediate(f->code, 11, XR_RBC_STATE_REFERENCE, 3, 6);
    immediate(f->code, 12, XR_RBC_LOADI, 6, 0);
    immediate(f->code, 13, XR_RBC_MODULE_READY, 1, 0);
    immediate(f->code, 14, XR_RBC_LOADI, 2, 0);
    emit(f->code, 15, XR_RBC_EQ, 0, 2, 0);
    CHECK(xr_rbc_jump(f->code + 16, 16, 21, 28));
    immediate(f->code, 17, XR_RBC_STATE_REFERENCE, 3, 3);
    immediate(f->code, 18, XR_RBC_SPILL, 3, 0);
    immediate(f->code, 19, XR_RBC_STATE_REFERENCE, 3, 4);
    CHECK(xr_rbc_jump(f->code + 20, 20, 25, 28));
    immediate(f->code, 21, XR_RBC_STATE_REFERENCE, 3, 3);
    immediate(f->code, 22, XR_RBC_SPILL, 3, 0);
    immediate(f->code, 23, XR_RBC_STATE_REFERENCE, 3, 4);
    CHECK(xr_rbc_jump(f->code + 24, 24, 25, 28));
    immediate(f->code, 25, XR_RBC_RELOAD, 4, 0);
    emit(f->code, 26, XR_RBC_STATE_READ, 5, 4, XRT_VALUE_I64);
    emit(f->code, 27, XR_RBC_RET, 5, 0, 0);
}

static void test_raw_state_spill_transport(void) {
    RawStateTransport f;
    raw_state_transport(&f);
    for (uint64_t choice = 0; choice < 2; ++choice) {
        uint64_t result = 0;
        CHECK(execute(&f.module, 0, &choice, 1, &result) == XR_RBC_OK && result == 11);
    }
    uint64_t choice = 0;
    uint32_t saved = f.code[22];
    immediate(f.code, 22, XR_RBC_LOADI, 2, 0);
    reject_prepare(&f.module, 0, &choice, 1);
    /* A fresh producer restores the guarantee after the missing spill. */
    immediate(f.code, 25, XR_RBC_STATE_REFERENCE, 4, 3);
    uint64_t result = 0;
    CHECK(execute(&f.module, 0, &choice, 1, &result) == XR_RBC_OK && result == 11);
    f.code[22] = saved;
    immediate(f.code, 25, XR_RBC_RELOAD, 4, 0);
    immediate(f.code, 21, XR_RBC_STATE_REFERENCE, 3, 4);
    reject_prepare(&f.module, 0, &choice, 1);
    immediate(f.code, 21, XR_RBC_STATE_REFERENCE, 3, 3);
    emit(f.code, 26, XR_RBC_STATE_READ, 5, 4, XRT_VALUE_BOOL);
    reject_prepare(&f.module, 0, &choice, 1);
    emit(f.code, 26, XR_RBC_STATE_READ, 5, 4, XRT_VALUE_I64);
    immediate(f.code, 25, XR_RBC_LOADI, 4, 1);
    reject_prepare(&f.module, 0, &choice, 1);
    immediate(f.code, 25, XR_RBC_RELOAD, 4, 0);
    f.kinds[4] = XR_RBC_CALL_WINDOW;
    reject_prepare(&f.module, 0, &choice, 1);
    f.kinds[4] = XR_RBC_STATE_REF;
    f.function.reference_spill_count = 1;
    reject_prepare(&f.module, 0, &choice, 1);
}

static void test_raw_state_spill_shapes(void) {
    RawStateTransport f;
    raw_state_transport(&f);
    uint64_t choice = 0, result = 0;
    immediate(f.code, 17, XR_RBC_STATE_REFERENCE, 3, 5);
    immediate(f.code, 21, XR_RBC_STATE_REFERENCE, 3, 5);
    CHECK(execute(&f.module, 0, &choice, 1, &result) == XR_RBC_OK && result == 33);
    emit(f.code, 26, XR_RBC_STATE_WRITE, 4, 2, XRT_VALUE_I64);
    reject_prepare(&f.module, 0, &choice, 1);
    emit(f.code, 26, XR_RBC_STATE_READ, 5, 4, XRT_VALUE_I64);
    immediate(f.code, 21, XR_RBC_STATE_REFERENCE, 3, 3);
    reject_prepare(&f.module, 0, &choice, 1);
    immediate(f.code, 17, XR_RBC_STATE_REFERENCE, 3, 6);
    immediate(f.code, 21, XR_RBC_STATE_REFERENCE, 3, 6);
    reject_prepare(&f.module, 0, &choice, 1);
}

/* Only a slot that the layout releases can be given up, by the initializer
 * that has the State, and a keeper holds such slots alone. */
static void test_raw_state_release(void) {
    RawStateTransport f;
    raw_state_transport(&f);
    uint64_t choice = 0, result = 0;
    XrtModuleKeeperSpec keeper = {0, 1};
    uint32_t kept = 3;
    immediate(f.code, 14, XR_RBC_STATE_RELEASE, 1, 3);
    reject_prepare(&f.module, 0, &choice, 1);
    f.slots[3].flags |= XRT_MODULE_SLOT_RELEASED;
    f.layout.keepers = &keeper; f.layout.keeper_count = 1;
    f.layout.kept_slots = &kept; f.layout.kept_slot_count = 1;
    immediate(f.code, 12, XR_RBC_LOADI, 2, 0);
    CHECK(execute(&f.module, 0, &choice, 1, &result) == XR_RBC_OK && result == 11);
    immediate(f.code, 14, XR_RBC_STATE_RELEASE, 1, 9);
    reject_prepare(&f.module, 0, &choice, 1);
    immediate(f.code, 14, XR_RBC_STATE_RELEASE, 2, 3);
    reject_prepare(&f.module, 0, &choice, 1);
    immediate(f.code, 14, XR_RBC_STATE_RELEASE, 1, 3);
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        kept = scenario == 0 ? 2 : scenario == 1 ? 9 : 3;
        keeper = (XrtModuleKeeperSpec){scenario == 2, scenario == 3 ? 2 : 1};
        reject_prepare(&f.module, 0, &choice, 1);
    }
}

/* Only a slot that the layout releases can give its value away, also by the
 * initializer that has the State. */
static void test_raw_state_give(void) {
    RawStateTransport f;
    raw_state_transport(&f);
    uint64_t choice = 0, result = 0;
    immediate(f.code, 14, XR_RBC_STATE_GIVE, 1, 3);
    reject_prepare(&f.module, 0, &choice, 1);
    f.slots[3].flags |= XRT_MODULE_SLOT_RELEASED;
    immediate(f.code, 12, XR_RBC_LOADI, 2, 0);
    CHECK(execute(&f.module, 0, &choice, 1, &result) == XR_RBC_OK && result == 11);
    immediate(f.code, 14, XR_RBC_STATE_GIVE, 1, 9);
    reject_prepare(&f.module, 0, &choice, 1);
    immediate(f.code, 14, XR_RBC_STATE_GIVE, 2, 3);
    reject_prepare(&f.module, 0, &choice, 1);
}

static void test_raw_state_bool_bits(void) {
    RawStateTransport f;
    raw_state_transport(&f);
    const int32_t inputs[] = {0, 1, 2, 256, 257, -1};
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        immediate(f.code, 4, XR_RBC_LOADI, 2, inputs[i]);
        uint64_t choice = 0, result = 0;
        XrRbcStatus status = execute(&f.module, 0, &choice, 1, &result);
        CHECK(status == (inputs[i] <= 1 && inputs[i] >= 0 ? XR_RBC_OK : XR_RBC_INVALID));
    }
}

static void test_raw_state_fused_read_entries(void) {
    RawStateTransport f;
    raw_state_transport(&f);
    f.function.code_count = 25;
    immediate(f.code, 14, XR_RBC_STATE_REFERENCE, 4, 3);
    immediate(f.code, 15, XR_RBC_EQI, 0, 0);
    CHECK(xr_rbc_jump(f.code + 16, 16, 20, 25));
    immediate(f.code, 17, XR_RBC_LOADI, 5, 33);
    emit(f.code, 18, XR_RBC_STATE_WRITE, 4, 5, XRT_VALUE_I64);
    immediate(f.code, 19, XR_RBC_STATE_REFERENCE, 4, 3);
    emit(f.code, 20, XR_RBC_STATE_READ, 5, 4, XRT_VALUE_I64);
    emit(f.code, 21, XR_RBC_STATE_READ, 2, 4, XRT_VALUE_I64);
    CHECK(xr_rbc_encode(f.code + 22, (XrRbcOperands){XR_RBC_MULI, 5, 5, 0, 100}));
    emit(f.code, 23, XR_RBC_ADD, 5, 5, 2);
    emit(f.code, 24, XR_RBC_RET, 5, 0, 0);
    /* One path enters READ directly with the original contents. The other
     * writes first and must keep the fused producer's Ref for the next READ. */
    for (uint64_t choice = 0; choice < 2; ++choice) {
        uint64_t result = 0;
        CHECK(execute(&f.module, 0, &choice, 1, &result) == XR_RBC_OK);
        CHECK(result == (choice ? 3333u : 1111u));
    }
    uint64_t choice = 0;
    f.function.code_count = 20;
    reject_prepare(&f.module, 0, &choice, 1);
    f.function.code_count = 21;
    reject_prepare(&f.module, 0, &choice, 1);
}

static void test_raw_fixed_state_frontier(void) {
    XrtValueImageType types[2] = {{.kind=XRT_VALUE_U8,.size=1,.alignment=1},
        {.kind=XRT_VALUE_FIXED_INT,.count=17,.size=17,.alignment=1,.element=1}};
    XrtValueImage values = {.types=types,.type_count=2};
    XrtModuleSpec owner = {0};
    XrtModuleSlotSpec slot = {.type=2,.size=17, .alignment=1};
    XrtModuleLayoutSpec spec = {.values=&values, .modules=&owner,
        .module_count=1, .slots=&slot, .slot_count=1, .payload_size=17,
        .payload_alignment=1};
    uint32_t code[4];
    immediate(code, 0, XR_RBC_LOADI, 1, 0);
    emit(code, 1, XR_RBC_RET, 1, 0, 0);
    XrRbcRegisterKind kinds[] = {XR_RBC_STATE, XR_RBC_BITS, XR_RBC_STATE_REF};
    XrRbcFunction function = {.code=code, .code_count=2, .register_count=2,
        .parameter_count=1, .register_kinds=kinds, .register_kind_count=2};
    XrRbcModule module = {.functions=&function, .function_count=1, .state_spec=&spec};
    uint64_t result = 91;
    CHECK(execute(&module, 0, NULL, 0, &result) == XR_RBC_OK && !result);
    XrRbcStateAccess reference = {0};
    function.state_accesses = &reference;
    function.state_access_count = 1;
    function.register_count = function.register_kind_count = 3;
    function.code_count = 4;
    immediate(code, 0, XR_RBC_MODULE_BEGIN, 0, 0);
    immediate(code, 1, XR_RBC_STATE_REFERENCE, 2, 0);
    emit(code, 2, XR_RBC_STATE_READ, 1, 2, XRT_VALUE_FIXED_INT);
    emit(code, 3, XR_RBC_RET, 1, 0, 0);
    reject_prepare(&module, 0, NULL, 0);

    /* A fixed State initializer must match lane identity, not just extent. */
    types[0] = (XrtValueImageType){.kind=XRT_VALUE_I64,.size=8,.alignment=8};
    types[1] = (XrtValueImageType){.kind=XRT_VALUE_FIXED_INT,.count=1,.size=8,.alignment=8,.element=1};
    spec.payload_size = slot.size = 8;
    spec.payload_alignment = slot.alignment = 8;
    XrPodType fixed = rbc_fixed_type(1, XR_POD_I64);
    module.aggregate_types = &fixed;
    module.aggregate_type_count = 1;
    XrRbcAggregateValue home = {0};
    XrRbcArrayLocation operands[] = {{1, false}, {0, false}};
    XrRbcAggregateAccess accesses[] = {
        {.operation=XR_RBC_AGGREGATE_NEW,.count=1},
        {.operation=XR_RBC_AGGREGATE_STATE_INITIALIZE,.first=1,.count=1}};
    uint32_t init[5];
    immediate(init, 0, XR_RBC_MODULE_BEGIN, 0, 0);
    immediate(init, 1, XR_RBC_LOADI, 1, -1);
    immediate(init, 2, XR_RBC_AGGREGATE_ACCESS, 0, 0);
    immediate(init, 3, XR_RBC_AGGREGATE_ACCESS, 0, 1);
    emit(init, 4, XR_RBC_RET, 1, 0, 0);
    function = (XrRbcFunction){.code=init,.code_count=5,.register_count=2,
        .parameter_count=1,.register_kinds=kinds,.register_kind_count=2,
        .aggregate_values=&home,.aggregate_value_count=1,.aggregate_size=8,
        .aggregate_accesses=accesses,.aggregate_access_count=2,
        .aggregate_operands=operands,.aggregate_operand_count=2};
    CHECK(execute(&module, 0, NULL, 0, &result) == XR_RBC_OK && result == UINT64_MAX);
    types[0].kind = XRT_VALUE_U64;
    reject_prepare(&module, 0, NULL, 0);
    fixed = rbc_fixed_type(1, XR_POD_U64);
    CHECK(execute(&module, 0, NULL, 0, &result) == XR_RBC_OK && result == UINT64_MAX);
    types[0].kind = XRT_VALUE_I64;
    reject_prepare(&module, 0, NULL, 0);
}

static void test_raw_callable_state_requires_typed_transport(void) {
    size_t owned=16;
    XrtValueImageType types[] = {{.kind=XRT_VALUE_I64,.size=8,.alignment=8},
        {.kind=XRT_VALUE_FUNCTION,.size=24,.alignment=8,.owned_count=1,.result=1}};
    XrtValueImage values={.types=types,.type_count=2,.owned_offsets=&owned,.owned_count=1};
    XrtModuleSpec owner={0};
    XrtModuleSlotSpec slot={.type=2,.size=24,.alignment=8};
    XrtModuleLayoutSpec spec={.values=&values,.modules=&owner,.module_count=1,
        .slots=&slot,.slot_count=1,.payload_size=24,.payload_alignment=8};
    for(unsigned mutable=0;mutable<2;++mutable) {
        slot.flags=mutable ? XRT_MODULE_SLOT_MUTABLE : 0;
        uint32_t code[4];
        XrRbcRegisterKind kinds[]={XR_RBC_STATE,XR_RBC_BITS,XR_RBC_STATE_REF};
        XrRbcStateAccess access={0,0,1};
        XrRbcFunction function={.code=code,.code_count=4,.register_count=3,.parameter_count=1,
            .register_kinds=kinds,.register_kind_count=3,.state_accesses=&access,.state_access_count=1};
        XrRbcModule module={.functions=&function,.function_count=1,.state_spec=&spec};
        immediate(code,0,XR_RBC_MODULE_BEGIN,0,0);immediate(code,1,XR_RBC_LOADI,1,1);
        immediate(code,2,XR_RBC_STATE_INITIALIZE,0,0);
        emit(code,3,XR_RBC_RET0,0,0,0);
        reject_prepare(&module,0,NULL,0);
    }
}

#endif // REGISTER_STATE_CASES_H
