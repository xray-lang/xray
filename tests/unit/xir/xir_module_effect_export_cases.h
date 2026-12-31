/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_module_effect_export_cases.h - Detached numeric facts and failure ownership
 */
#ifndef XIR_MODULE_EFFECT_EXPORT_CASES_H
#define XIR_MODULE_EFFECT_EXPORT_CASES_H
/* Each detached term is a write and belongs to exactly one span. */
static void module_export_summary_terms(XirModuleEffectExportView view) {
    size_t used = 0;
    for (uint32_t f = 0; f < view.function_count; ++f) {
        const XirModuleEffectFunction *row = &view.functions[f];
        CHECK(row->write.first == (row->write.count ? used : 0));
        CHECK(row->write.count <= view.term_count - used);
        used += row->write.count;
        if (row->result_parameter != UINT32_MAX)
            CHECK(row->result_parameter >= row->capture_count && row->result_parameter < row->parameter_count);
    }
    CHECK(used == view.term_count);
}
static bool module_export_contains(XirModuleEffectExportView view, XirModuleEffectSpan span,
    XirModuleEffectTermKind kind, uint32_t identity) {
    CHECK(span.first <= view.term_count && span.count <= view.term_count - span.first);
    for (size_t n = 0; n < span.count; ++n)
        if (view.terms[span.first + n].kind == kind && view.terms[span.first + n].identity == identity) return true;
    return false;
}
static void compare_interface_effects(const XrXirArtifact *artifact, XirModuleEffectExportView full) {
    EffectMark before = effect_mark();
    module_export_summary_terms(full);
    CHECK(artifact->module.function_count == full.function_count);
    attempts = 0;
    XirInterfaceSuspension preserved = XIR_INTERFACE_BY_CALLBACK;
    XirInterfaceCallback term = XIR_INTERFACE_CALLBACK_SYNC;
    CHECK(xir_effects_interface_callback(NULL, 0, 0, &term) == XR_XIR_BAD_STRUCTURE &&
        term == XIR_INTERFACE_CALLBACK_SYNC);
    CHECK(xir_effects_interface_callback(artifact, 0, 0, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_interface_callback(artifact, full.function_count, 0, &term) == XR_XIR_BAD_VALUE &&
        term == XIR_INTERFACE_CALLBACK_SYNC);
    CHECK(xir_effects_interface_contract(NULL, 0, UINT32_MAX, NULL, &preserved) == XR_XIR_BAD_STRUCTURE &&
        preserved == XIR_INTERFACE_BY_CALLBACK);
    CHECK(xir_effects_interface_contract(artifact, 0, UINT32_MAX, NULL, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_interface_contract(artifact, full.function_count, UINT32_MAX, NULL, &preserved) == XR_XIR_BAD_VALUE &&
        preserved == XIR_INTERFACE_BY_CALLBACK);
    for (uint32_t f = 0; f < full.function_count; ++f) {
        const XirModuleEffectFunction *row = &full.functions[f];
        XrXirEffectFacts facts = xr_xir_effects_read(artifact->checked_effects, f);
        CHECK(facts.status == XR_XIR_OK);
        XirInterfaceSuspension expected = facts.control.suspend_conditional ? XIR_INTERFACE_BY_CALLBACK :
            !facts.control.may_suspend ? XIR_INTERFACE_SYNC : XIR_INTERFACE_MAY_SUSPEND;
        XirInterfaceSuspension initial = expected == XIR_INTERFACE_SYNC ? XIR_INTERFACE_MAY_SUSPEND : XIR_INTERFACE_SYNC;
        XirInterfaceSuspension suspends = initial;
        XrXirStatus status = xir_effects_interface_contract(artifact, f, UINT32_MAX, NULL, &suspends);
        const EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
        uint32_t result = roots->function[f].result;
        if ((roots->module_access && roots->node[result].module_sets[EFFECT_MODULE_ORIGIN] != UINT32_MAX) ||
            row->callback_loans.count)
            CHECK(status == XR_XIR_UNSUPPORTED && suspends == initial);
        else CHECK(status == XR_XIR_OK && suspends == expected);
        const XrXirFunction *body = &artifact->module.functions[f];
        CHECK(xir_effects_interface_callback(artifact, f, body->parameter_count, &term) == XR_XIR_BAD_VALUE &&
            term == XIR_INTERFACE_CALLBACK_SYNC);
        for (uint32_t p = 0; p < body->parameter_count; ++p) {
            XirInterfaceCallback callback = XIR_INTERFACE_CALLBACK_SYNC;
            status = xir_effects_interface_callback(artifact, f, p, &callback);
            if (!xr_xir_callable_wait_open(artifact->module.types, body->parameters[p]) ||
                xr_xir_function_parameter_escaping(body, p))
                CHECK(status == XR_XIR_BAD_TYPE && callback == XIR_INTERFACE_CALLBACK_SYNC);
            else CHECK(status == XR_XIR_OK && callback != XIR_INTERFACE_CALLBACK_SYNC);
        }
    }
    CHECK(!attempts);
    effect_mark_check(before);
}
static void module_export_storage(EffectMark before, XirModuleEffectExportView view) {
    /* A write or origin has a kind and an identity. A loan also names its callback. */
    _Static_assert(sizeof(XirModuleEffectTerm) <= 2 * sizeof(uint32_t), "compact module term");
    _Static_assert(sizeof(XirModuleCallbackLoan) <= 3 * sizeof(uint32_t), "compact callback loan");
    /* The receiving state layout owns slot membership and dependencies. */
    size_t limit = 1u + (view.function_count != 0) + (view.term_count != 0) + (view.callback_loan_count != 0);
    CHECK(effect_mark().blocks <= before.blocks + limit);
}
static void module_export_retirement(void) {
    EffectMark baseline = effect_mark(); XrXirCompileContext context = effect_owner_new(effect_caps());
    ModuleBorrowFixture fixture; module_borrow_fixture(&fixture, false);
    XrXirConstruction *construction = NULL; XrXirArtifact *artifact = NULL;
    CHECK(xir_fixture_module_construction(&context, &fixture.module, &construction) == XR_XIR_OK);
    CHECK(xr_xir_compile_check_v2(&context, &fixture.module, construction, &artifact, NULL) == XR_XIR_OK);
    EffectMark source = effect_mark();
    XirModuleEffectExport *owned = NULL; attempts = 0;
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_OK && owned); size_t sites = attempts;
    XirModuleEffectExportView view;
    CHECK(xir_effects_module_export_view(owned, &view) == XR_XIR_OK && view.module_access_complete && view.slot_count == 2);
    module_export_storage(source, view);
    CHECK(module_export_contains(view, view.functions[0].write, XIR_MODULE_EFFECT_SLOT, 1));
    compare_interface_effects(artifact, view);
    XirModuleEffectExport *preserved = owned;
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_BAD_STRUCTURE && owned == preserved);
    xir_effects_module_export_free(owned); owned = NULL; effect_mark_check(source);
    XirModuleEffectExportView untouched = {.term_count=42};
    CHECK(xir_effects_module_export_view(NULL, &untouched) == XR_XIR_BAD_STRUCTURE && untouched.term_count == 42);
    EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
    XirModuleBorrowConflict conflict = {0};
    const EffectModuleQuery query = {.context=&artifact->context, .roots=roots, .module=&artifact->module, .function=1};
    CHECK(effect_module_conflict_set(&query, roots->function[1].root, EFFECT_MODULE_ACCESS,
        (EffectModuleTarget){EFFECT_MODULE_SLOT,EFFECT_MODULE_ACCESS,1}, &conflict));
    CHECK(conflict.slot == 1 && conflict.access_function == 1);
    uint32_t member = roots->node[roots->function[1].root].module_sets[EFFECT_MODULE_ACCESS];
    CHECK(member < roots->module_members); uint8_t kind = roots->module_member[member].kind;
    roots->module_member[member].kind = UINT8_MAX;
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_BAD_STRUCTURE && !owned);
    roots->module_member[member].kind = kind; effect_mark_check(source);
    uint32_t slot = roots->module_member[member].identity;
    CHECK(kind == EFFECT_MODULE_SLOT && slot == 1);
    roots->module_member[member].identity = artifact->module.declarations->slot_count;
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_BAD_STRUCTURE && !owned);
    roots->module_member[member].identity = slot; effect_mark_check(source);
    uint32_t next = roots->module_member[member].next;
    roots->module_member[member].next = member;
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_BAD_STRUCTURE && !owned);
    roots->module_member[member].next = next; effect_mark_check(source);
    uint32_t result = roots->function[1].result;
    roots->function[1].result = roots->nodes;
    XirInterfaceSuspension preserved_bit = XIR_INTERFACE_BY_CALLBACK;
    CHECK(xir_effects_interface_contract(artifact, 1, UINT32_MAX, NULL, &preserved_bit) == XR_XIR_BAD_STRUCTURE &&
        preserved_bit == XIR_INTERFACE_BY_CALLBACK);
    roots->function[1].result = result;
    CHECK(roots->module_access);
    roots->module_access = false;
    CHECK(xir_effects_interface_contract(artifact, 1, UINT32_MAX, NULL, &preserved_bit) == XR_XIR_UNSUPPORTED &&
        preserved_bit == XIR_INTERFACE_BY_CALLBACK);
    roots->module_access = true;
    effect_mark_check(source);
    for (size_t point = 0; point < sites; point = fault_point_next(point, sites)) {
        attempts = 0; injected = false; fail_at = point;
        CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_OUT_OF_MEMORY && !owned && injected);
        fail_at = SIZE_MAX; effect_mark_check(source);
    }
    CHECK(xir_effects_module_export_copy(NULL, &owned) == XR_XIR_BAD_STRUCTURE && !owned);
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_OK);
    xr_xir_compile_artifact_free(artifact); xr_xir_compile_construction_free(construction);
    memset(&fixture, 0xCE, sizeof(fixture));
    xr_compile_resources_release(context.resources); context = (XrXirCompileContext){0};
    CHECK(xir_effects_module_export_view(owned, &view) == XR_XIR_OK);
    CHECK(module_export_contains(view, view.functions[0].write, XIR_MODULE_EFFECT_SLOT, 1));
    xir_effects_module_export_free(owned); effect_mark_check(baseline);
}
static void module_export_slice_lender(XrXirArtifact *artifact, uint32_t function) {
    EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
    uint32_t result = roots->function[function].result;
    uint32_t *origin = &roots->node[result].module_sets[EFFECT_MODULE_ORIGIN];
    uint32_t link = *origin;
    CHECK(roots->module_access && roots->callback_loans_closed && link < roots->module_members);
    EffectModuleMember *member = &roots->module_member[link];
    CHECK(member->kind == EFFECT_MODULE_PARAMETER && !member->identity && member->next == UINT32_MAX);
    /* A well-bounded but truncated row must not skip the final local origin. */
    XirModuleEffectExport *none = NULL;
    EffectCheckFunction *row = &roots->function[function];
    CHECK(row->values);
    --row->values;
    CHECK(xir_effects_module_export_copy(artifact, &none) == XR_XIR_BAD_STRUCTURE && !none);
    ++row->values;
    uint32_t *owner = &roots->node[row->first + row->values - 1].function;
    CHECK(*owner == function);
    *owner = UINT32_MAX;
    CHECK(xir_effects_module_export_copy(artifact, &none) == XR_XIR_BAD_STRUCTURE && !none);
    *owner = function;
    /* The root records the function's writes. A result node in its place
     * would quietly publish a different contract for the same declaration. */
    uint32_t root = row->root;
    row->root = result;
    CHECK(xir_effects_module_export_copy(artifact, &none) == XR_XIR_BAD_STRUCTURE && !none);
    row->root = root;
    ++row->first;
    CHECK(xir_effects_module_export_copy(artifact, &none) == XR_XIR_BAD_STRUCTURE && !none);
    --row->first;
    member->identity = row->parameters;
    CHECK(xir_effects_module_export_copy(artifact, &none) == XR_XIR_UNSUPPORTED && !none);
    member->identity = 0;
    *origin = roots->module_members;
    CHECK(xir_effects_module_export_copy(artifact, &none) == XR_XIR_BAD_STRUCTURE && !none);
    *origin = link;
    member->next = link;
    CHECK(xir_effects_module_export_copy(artifact, &none) == XR_XIR_BAD_STRUCTURE && !none);
    member->next = UINT32_MAX;
    row->result = row->first;
    CHECK(xir_effects_module_export_copy(artifact, &none) == XR_XIR_BAD_STRUCTURE && !none);
    row->result = result;
    XirInterfaceSuspension value = XIR_INTERFACE_BY_CALLBACK;
    attempts = 0;
    CHECK(xir_effects_interface_contract(artifact, function, 1, NULL, &value) == XR_XIR_UNSUPPORTED &&
        value == XIR_INTERFACE_BY_CALLBACK);
    member->identity = 1;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_UNSUPPORTED &&
        value == XIR_INTERFACE_BY_CALLBACK);
    member->identity = 0;
    member->kind = EFFECT_MODULE_UNKNOWN;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_UNSUPPORTED &&
        value == XIR_INTERFACE_BY_CALLBACK);
    member->kind = EFFECT_MODULE_PARAMETER;
    *origin = UINT32_MAX;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_UNSUPPORTED &&
        value == XIR_INTERFACE_BY_CALLBACK);
    *origin = link;
    roots->function[function].result = roots->function[function].first;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_BAD_STRUCTURE &&
        value == XIR_INTERFACE_BY_CALLBACK);
    roots->function[function].result = result;
    roots->module_access = false;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_UNSUPPORTED &&
        value == XIR_INTERFACE_BY_CALLBACK);
    roots->module_access = true;
    roots->callback_loans_closed = false;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_UNSUPPORTED &&
        value == XIR_INTERFACE_BY_CALLBACK);
    roots->callback_loans_closed = true;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_OK &&
        value == XIR_INTERFACE_SYNC && !attempts);
}
static void module_export_slice_sources(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *artifact = root_source("slice_module_export.xr", XR_XIR_OK);
    XirModuleEffectExport *owned = NULL; XirModuleEffectExportView view;
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_OK);
    CHECK(xir_effects_module_export_view(owned, &view) == XR_XIR_OK && view.module_access_complete && !view.slot_count);
    compare_interface_effects(artifact, view);
    const char *names[] = {"tail","relay","carry"};
    for (size_t n = 0; n < sizeof(names)/sizeof(*names); ++n) {
        uint32_t f = root_find(&artifact->module, names[n]);
        CHECK(f < view.function_count && view.functions[f].result_parameter == 0);
        module_export_slice_lender(artifact, f);
    }
    uint32_t invoke = root_find(&artifact->module, "invoke");
    CHECK(module_export_contains(view, view.functions[invoke].write, XIR_MODULE_EFFECT_CALLBACK, 1) ||
        module_export_contains(view, view.functions[invoke].write, XIR_MODULE_EFFECT_UNKNOWN, 0));
    xr_xir_compile_artifact_free(artifact);
    CHECK(xir_effects_module_export_view(owned, &view) == XR_XIR_OK && view.module_access_complete);
    xir_effects_module_export_free(owned); effect_mark_check(baseline);
    artifact = root_source("root.xr", XR_XIR_OK); owned = NULL;
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_OK);
    CHECK(xir_effects_module_export_view(owned, &view) == XR_XIR_OK);
    uint32_t indirect = root_find(&artifact->module, "indirect");
    CHECK(module_export_contains(view, view.functions[indirect].write, XIR_MODULE_EFFECT_CALLBACK, 0) ||
        module_export_contains(view, view.functions[indirect].write, XIR_MODULE_EFFECT_UNKNOWN, 0));
    xr_xir_compile_artifact_free(artifact); xir_effects_module_export_free(owned); effect_mark_check(baseline);
    /* The complete live-after-callback positive stays in its own fixture;
     * normalizing that indirect loan still needs contextual lifetime facts.
     * This receiver checks the admitted whole-call module WRITE contract. */
    artifact = root_source("slice_callback_after_read.xr", XR_XIR_OK); owned = NULL;
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_OK);
    CHECK(xir_effects_module_export_view(owned, &view) == XR_XIR_OK && view.module_access_complete);
    uint32_t change = root_find(&artifact->module, "change");
    CHECK(view.functions[change].write.count);
    xr_xir_compile_artifact_free(artifact); xir_effects_module_export_free(owned); effect_mark_check(baseline);
    CHECK(!root_source_expect("rejected/slice_callback_alias.xr", XR_XIR_BAD_TYPE,
        "E0382: the Slice of the module variable `values` conflicts with the call of `invoke`, which changes it in `change`"));
    effect_mark_check(baseline);
}
static void module_export_unused_slice(void) {
    EffectMark baseline = effect_mark();
    XrXirTypeNode slice = {.kind=XR_XIR_TYPE_SLICE,.element=XR_XIR_I64}; XrXirTypes types = {.nodes=&slice,.count=1};
    XrXirInstruction initialize = {.op=XR_XIR_RETURN};
    XrXirInstruction body[] = {{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=42},{.op=XR_XIR_RETURN,.args={0}}};
    XrXirBlock blocks[] = {{.count=1},{.count=2}};
    XrXirFunction functions[] = {{.name="init",.name_length=4,.error_type=XR_XIR_NEVER,
        .instructions=&initialize,.instruction_count=1,.blocks=blocks,.block_count=1},
        {.name="main",.name_length=4,.result=XR_XIR_I64,.error_type=XR_XIR_NEVER,
        .instructions=body,.instruction_count=2,.blocks=blocks+1,.block_count=1}};
    XrXirSourceModule source = {.name="unused",.name_length=6}; XrXirFunctionIdentity identities[2] = {{0}};
    XrXirDeclarations declarations = {.modules=&source,.module_count=1,.functions=identities,.entry_function=1};
    XrXirModule module = {.stage=XR_XIR_BUILT,.linkage_kind=XR_XIR_PROGRAM,.types=&types,
        .functions=functions,.function_count=2,.declarations=&declarations};
    XrXirConstruction *construction = NULL; XrXirArtifact *artifact = NULL;
    CHECK(xir_fixture_module_construction(&effect_context, &module, &construction) == XR_XIR_OK);
    CHECK(xr_xir_compile_check_v2(&effect_context, &module, construction, &artifact, NULL) == XR_XIR_OK);
    XirModuleEffectExport *owned = NULL; XirModuleEffectExportView view;
    CHECK(xir_effects_module_export_copy(artifact, &owned) == XR_XIR_OK);
    CHECK(xir_effects_module_export_view(owned, &view) == XR_XIR_OK && view.module_access_complete && !view.term_count);
    xr_xir_compile_artifact_free(artifact); xr_xir_compile_construction_free(construction);
    xir_effects_module_export_free(owned); effect_mark_check(baseline);
}
static void module_export_instance_rows(const XrXirArtifact *closed, uint32_t source_function,
    XirModuleEffectExportView view) {
    module_export_summary_terms(view);
    const XrXirProvenance *provenance=closed->module.provenance;
    CHECK(provenance && provenance->kind==XR_XIR_EVIDENCE_INSTANCE && provenance->count==view.function_count &&
        view.module_access_complete && view.slot_count==1 && view.function_count==closed->module.function_count);
    unsigned families=0, instances=0;
    for (uint32_t f=0;f<view.function_count;++f) {
        const XirModuleEffectFunction *row=&view.functions[f];
        const XrXirFunction *actual=&closed->module.functions[f];
        CHECK(row->parameter_count==actual->parameter_count &&
            row->module==closed->module.declarations->functions[f].module &&
            row->capture_count==closed->module.declarations->functions[f].capture_count);
        if (provenance->origins[f].function!=source_function) continue;
        const XrXirTypeNode *type=xr_xir_type_node(closed->module.types,actual->parameters[0]);
        CHECK(type && type->kind==XR_XIR_TYPE_SLICE && type->element==XR_XIR_I64 && row->parameter_count==2 &&
            row->result_parameter==0 &&
            module_export_contains(view,row->write,XIR_MODULE_EFFECT_SLOT,0));
        /* Distinct marker types instantiate the same source declaration;
         * the loan itself stays within the concrete Slice admission. */
        unsigned family=actual->parameters[1]==XR_XIR_I64 ? 1u : actual->parameters[1]==XR_XIR_U8 ? 2u : 0u;
        CHECK(family && !(families&family)); families|=family; ++instances;
    }
    CHECK(families==3 && instances==2);
}
static void module_export_value_origin_failures(XrXirArtifact *closed) {
    const XrXirProvenance *provenance=closed->module.provenance;
    const XrXirArtifact *source=provenance->source;
    EffectCheckedRoots *roots=source->checked_effects->checked_roots;
    EffectMark baseline=effect_mark();
    for (uint32_t f=0;f<provenance->count;++f) {
        EffectCheckFunction row=roots->function[provenance->origins[f].function];
        for (uint32_t v=0;v<row.values;++v) {
            uint32_t m=roots->node[row.first+v].module_sets[EFFECT_MODULE_ORIGIN];
            if (m==UINT32_MAX) continue;
            CHECK(m<roots->module_members);
            EffectModuleMember *member=&roots->module_member[m], original=*member;
            XirModuleEffectExport *owned=NULL;
            member->function=source->module.function_count;
            CHECK(xir_effects_module_export_copy(closed,&owned)==XR_XIR_BAD_STRUCTURE && !owned);
            *member=original; effect_mark_check(baseline);
            member->next=m;
            CHECK(xir_effects_module_export_copy(closed,&owned)==XR_XIR_BAD_STRUCTURE && !owned);
            *member=original; effect_mark_check(baseline);
            return;
        }
    }
    CHECK(false);
}
static void module_export_allocation_failures(const XrXirArtifact *closed, size_t sites) {
    XirModuleEffectExport *owned=NULL;
    EffectMark baseline=effect_mark(); XrCompileResourceStats memory=effect_stats(&closed->context);
    for (size_t point=0;point<sites;point=fault_point_next(point,sites)) {
        attempts=0; injected=false; fail_at=point;
        XrXirStatus status=xir_effects_module_export_copy(closed,&owned); fail_at=SIZE_MAX;
        if (status!=XR_XIR_OUT_OF_MEMORY || owned || !injected)
            fprintf(stderr,"Instance module export allocation%zu/%zu status%u injected%d\n",point,sites,(unsigned)status,injected);
        CHECK(status==XR_XIR_OUT_OF_MEMORY && !owned && injected);
        effect_mark_check(baseline); CHECK(effect_stats(&closed->context).held_bytes==memory.held_bytes);
    }
    printf("Instance module export: %zu real allocation failures preserve empty output and refund\n",sites);
}
static void module_export_materialization(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *source = root_source("slice_module_materialization.xr", XR_XIR_OK), *closed = NULL;
    CHECK(xr_xir_compile_specialize(source, &closed, NULL, NULL) == XR_XIR_OK && closed);
    xr_xir_compile_artifact_free(source);
    CHECK(closed->module.provenance && closed->module.provenance->source);
    const XrXirArtifact *producer = closed->module.provenance->source;
    CHECK(xr_xir_compile_construction_materialization_count(producer->construction) == 1);
    EffectMark before = effect_mark();
    XirEffectInput input = {&producer->module, producer->construction, NULL};
    attempts = 0;
    CHECK(xir_effects_source_body_match_input(&closed->context, input, producer->checked_effects) == XR_XIR_OK);
    size_t admission = attempts;
    effect_mark_check(before);
    XirModuleEffectExport *owned = NULL;
    XirModuleEffectExportView view;
    attempts = 0;
    CHECK(xir_effects_module_export_copy(closed, &owned) == XR_XIR_OK && owned);
    size_t sites = attempts, detached = effect_mark().blocks - before.blocks;
    CHECK(xir_effects_module_export_view(owned, &view) == XR_XIR_OK && view.module_access_complete);
    uint32_t tail = root_find(&closed->module, "tail");
    CHECK(tail < view.function_count && view.functions[tail].result_parameter == 0);
    module_export_storage(before, view);
    /* Full construction checks may allocate for private literal materializers.
     * Count and copy each need at most one complete admission. */
    printf("Materialized Slice export: %zu allocations, %zu detached, %zu per admission\n", sites, detached, admission);
    CHECK(sites <= detached + 2 * admission);
    xir_effects_module_export_free(owned); owned = NULL;
    effect_mark_check(before);
    module_export_allocation_failures(closed, sites);
    XrXirMaterializationBinding *binding = (XrXirMaterializationBinding *)
        xr_xir_compile_construction_materialization(producer->construction, 0);
    CHECK(binding);
    uint32_t saved = binding->caller;
    binding->caller = producer->module.function_count;
    CHECK(xir_effects_module_export_copy(closed, &owned) == XR_XIR_BAD_STRUCTURE && !owned);
    binding->caller = saved;
    effect_mark_check(before);
    xr_xir_compile_artifact_free(closed);
    effect_mark_check(baseline);
}
static void module_export_instance_failures(XrXirArtifact *closed) {
    module_export_value_origin_failures(closed);
    EffectMark baseline = effect_mark();
    XirModuleEffectExport *owned=NULL; attempts=0;
    CHECK(xir_effects_module_export_copy(closed,&owned)==XR_XIR_OK && owned);
    XirModuleEffectExportView view;
    CHECK(xir_effects_module_export_view(owned, &view) == XR_XIR_OK);
    module_export_storage(baseline, view);
    /* Only the detached rows require storage, even for multiple instances. */
    CHECK(attempts == effect_mark().blocks - baseline.blocks);
    size_t sites=attempts; CHECK(sites); xir_effects_module_export_free(owned); owned=NULL;
    effect_mark_check(baseline);
    module_export_allocation_failures(closed, sites);
    XrXirProvenance *provenance=(XrXirProvenance *)closed->module.provenance;
    XrXirOrigin *origins=(XrXirOrigin *)provenance->origins;
    uint32_t origin=origins[0].function; origins[0].function=UINT32_MAX;
    CHECK(xir_effects_module_export_copy(closed,&owned)==XR_XIR_BAD_STRUCTURE && !owned);
    origins[0].function=origin; effect_mark_check(baseline);
    XrXirSlot *slots=(XrXirSlot *)closed->module.declarations->slots;
    uint32_t module=slots[0].module; slots[0].module=UINT32_MAX;
    CHECK(xir_effects_module_export_copy(closed,&owned)==XR_XIR_BAD_STRUCTURE && !owned);
    slots[0].module=module; effect_mark_check(baseline);
    XrXirArtifact instance = *closed;
    XrXirDeclarations declarations = *closed->module.declarations;
    instance.module.declarations = &declarations;
    CHECK(declarations.slot_count == 1);
    declarations.slot_count = 0;
    CHECK(xir_effects_module_export_copy(&instance, &owned) == XR_XIR_BAD_STRUCTURE && !owned);
    effect_mark_check(baseline);
    declarations.slot_count = 1;
    declarations.slots = NULL;
    CHECK(xir_effects_module_export_copy(&instance, &owned) == XR_XIR_BAD_STRUCTURE && !owned);
    effect_mark_check(baseline);
}
static void module_export_loan_witness(XrXirArtifact *closed, uint32_t invoke, uint32_t relay) {
    CHECK(closed->module.provenance && closed->module.provenance->source);
    const XrXirArtifact *source = closed->module.provenance->source;
    EffectCheckedRoots *roots = source->checked_effects->checked_roots;
    EffectMark before = effect_mark();
    XirModuleEffectExport *owned = NULL;
    for (uint32_t i = 0; i < roots->callback_loans; ++i) {
        EffectCheckCallbackLoan *pair = &roots->callback_loan[i];
        if (pair->relation.loan_kind == XIR_MODULE_EFFECT_UNKNOWN || pair->function != relay) continue;
        CHECK(pair->witness.function == invoke);
        pair->witness.function = source->module.function_count;
        CHECK(xir_effects_module_export_copy(closed, &owned) == XR_XIR_BAD_STRUCTURE && !owned);
        pair->witness.function = invoke;
        effect_mark_check(before);
        return;
    }
    CHECK(false);
}
static void module_export_instances(void) {
    EffectMark baseline=effect_mark();
    XrXirArtifact *source=root_source("slice_module_instances.xr",XR_XIR_OK), *closed=NULL;
    uint32_t identity=root_find(&source->module,"identity");
    CHECK(identity<source->module.function_count && xr_xir_compile_specialize(source,&closed,NULL,NULL)==XR_XIR_OK && closed);
    XirModuleEffectExport *owned=NULL; XirModuleEffectExportView view;
    CHECK(xir_effects_module_export_copy(closed,&owned)==XR_XIR_OK && owned);
    CHECK(xir_effects_module_export_view(owned,&view)==XR_XIR_OK);
    module_export_instance_rows(closed,identity,view); xir_effects_module_export_free(owned); owned=NULL;
    module_export_instance_failures(closed);
    CHECK(xir_effects_module_export_copy(closed,&owned)==XR_XIR_OK && owned);
    CHECK(xir_effects_module_export_view(owned,&view)==XR_XIR_OK);
    xr_xir_compile_artifact_free(source); source=NULL;
    module_export_instance_rows(closed,identity,view);
    xr_xir_compile_artifact_free(closed); closed=NULL;
    CHECK(xir_effects_module_export_view(owned,&view)==XR_XIR_OK && view.module_access_complete && view.slot_count==1);
    bool returned=false;
    for (uint32_t f=0;f<view.function_count;++f)
        returned|=view.functions[f].result_parameter==0;
    CHECK(returned); xir_effects_module_export_free(owned); effect_mark_check(baseline);
}
static void module_export_callback_pair(XirModuleEffectExportView view,uint32_t function,
    uint32_t callback,uint32_t loan) {
    CHECK(view.callback_loans_complete && view.callback_loan_count && view.callback_loans &&
        function<view.function_count);
    XirModuleEffectSpan span=view.functions[function].callback_loans;
    CHECK(span.first<=view.callback_loan_count && span.count<=view.callback_loan_count-span.first);
    bool found=false;
    for (size_t p=0;p<span.count;++p) {
        XirModuleCallbackLoan row=view.callback_loans[span.first+p];
        found|=row.callback_parameter==callback && row.loan_kind==XIR_MODULE_EFFECT_PARAMETER &&
            row.loan_parameter==loan;
    }
    CHECK(found);
}
typedef struct CallbackLoanObserver {
    const XrXirModule *module;
    XrXirEffects *pending;
} CallbackLoanObserver;
static XrXirStatus module_callback_loan_observe(void *user,const XrXirCompileContext *context,
    const XrXirViewLiveEvent *event) {
    CallbackLoanObserver *observer=user;
    return xir_effects_callback_loan_observe(context,observer->module,observer->pending,event);
}
/* The live input and the relay's actual are both entry parameters. Neither
 * needs a module origin, and neither permits a call before closure. */
static void module_callback_entry_pairs(const XrXirArtifact *source, XrXirEffects *pending) {
    const XrXirModule *module = &source->module;
    uint32_t invoke = root_find(module, "invoke"), relay = root_find(module, "relay");
    EffectCheckedRoots *roots = pending->checked_roots;
    CHECK(!roots->module_members && roots->callback_loans == 1);
    const EffectCheckCallbackLoan direct = roots->callback_loan[0];
    CHECK(direct.function == invoke && direct.relation.callback_parameter == 1 &&
        direct.relation.loan_kind == XIR_MODULE_EFFECT_PARAMETER && direct.relation.loan_parameter == 0);
    CHECK(xir_effects_callback_loan_observed(&source->context, module, pending) == XR_XIR_OK);
    EffectCheckBuild build = {.memory=&source->context, .module=module, .roots=roots};
    CHECK(effect_callback_loans_evaluate(&build, roots->function[relay].root));
    CHECK(build.status == XR_XIR_OK && !roots->module_members && roots->callback_loans == 2);
    const EffectCheckCallbackLoan forwarded = roots->callback_loan[1];
    CHECK(forwarded.function == relay && forwarded.relation.callback_parameter == 0 &&
        forwarded.relation.loan_kind == XIR_MODULE_EFFECT_PARAMETER && forwarded.relation.loan_parameter == 1);
    CHECK(forwarded.witness.function == invoke && forwarded.witness.instruction == direct.witness.instruction);
    bool granted = true;
    CHECK(xir_effects_callback_loan_contract(&source->context, module, pending, relay, 0,
        XIR_MODULE_EFFECT_PARAMETER, 1, &granted) == XR_XIR_OK && !granted);
}
/* The immutable admitted body supplies real liveness events. A separate pending
 * ROOT owner receives those same events, so every replay reaches the new hash
 * and seed storage without faulting a parser or fabricating a live-bit set. */
static void module_callback_producer_failures(const XrXirArtifact *source) {
    EffectMark baseline=effect_mark();
    XrCompileResourceStats memory=effect_stats(&source->context);
    XirEffectInput input={.module=&source->module,.construction=source->construction};
    size_t sites=0;
    for (size_t point=SIZE_MAX;;point=point==SIZE_MAX?0:fault_point_next(point,sites)) {
        XrXirEffects *pending=NULL;
        CHECK(xir_effects_prepare_verified_input(&source->context,input,NULL,&pending,NULL)==XR_XIR_OK && pending);
        CHECK(!pending->checked_roots->callback_loans && !pending->checked_roots->callback_loans_closed);
        CallbackLoanObserver observer={&source->module,pending};
        XirViewLiveRequest request={.visitor=module_callback_loan_observe,.user=&observer};
        attempts=0;injected=false;fail_at=point;
        XrXirStatus status=xir_compile_view_liveness_loans_verified(&source->context,
            &source->module,source->checked_effects,&request);
        fail_at=SIZE_MAX;
        if (point==SIZE_MAX) {
            CHECK(status==XR_XIR_OK && pending->checked_roots->callback_loans &&
                pending->checked_roots->callback_loan_capacity && pending->checked_roots->callback_loan_index_capacity);
            sites=attempts;CHECK(sites);
            module_callback_entry_pairs(source,pending);
        } else {
            if(status!=XR_XIR_OUT_OF_MEMORY || !injected)
                fprintf(stderr,"callback loan producer allocation%zu/%zu status%u injected%d\n",
                    point,sites,(unsigned)status,injected);
            CHECK(status==XR_XIR_OUT_OF_MEMORY && injected);
        }
        CHECK(!pending->checked_roots->callback_loans_closed);
        xr_xir_compile_effects_free(pending);effect_mark_check(baseline);
        CHECK(effect_stats(&source->context).held_bytes==memory.held_bytes);
        if(point!=SIZE_MAX && point+1==sites)break;
    }
    printf("callback loan producer: %zu real allocation failures refund unpublished relations\n",sites);
    /* Close the same real seeds through the production ROOT equations. This
     * separately covers scheduling and derived/forwarded pairs, rather than
     * claiming that the liveness observation sweep ran the closure stage. */
    for(size_t point=SIZE_MAX;;point=point==SIZE_MAX?0:fault_point_next(point,sites)) {
        XrXirEffects *pending=NULL;
        CHECK(xir_effects_prepare_verified_input(&source->context,input,NULL,&pending,NULL)==XR_XIR_OK && pending);
        CallbackLoanObserver observer={&source->module,pending};
        XirViewLiveRequest request={.visitor=module_callback_loan_observe,.user=&observer};
        CHECK(xir_compile_view_liveness_loans_verified(&source->context,&source->module,
            source->checked_effects,&request)==XR_XIR_OK);
        CHECK(xir_effects_callback_loan_observed(&source->context,&source->module,pending)==XR_XIR_OK);
        EffectCheckBuild build={.memory=&source->context,.module=&source->module,.roots=pending->checked_roots};
        attempts=0;injected=false;fail_at=point;XrXirStatus status=effect_check_close(&build);fail_at=SIZE_MAX;
        if(point==SIZE_MAX) {
            CHECK(status==XR_XIR_OK && pending->checked_roots->callback_loans_scheduled);
            size_t completed=0;
            for(uint32_t p=0;p<pending->checked_roots->callback_loans;++p)
                completed += pending->checked_roots->callback_loan[p].relation.loan_kind != XIR_MODULE_EFFECT_UNKNOWN;
            CHECK(completed>=2);sites=attempts;CHECK(sites);
        } else {
            if(status!=XR_XIR_OUT_OF_MEMORY || !injected)
                fprintf(stderr,"callback loan closure allocation%zu/%zu status%u injected%d\n",
                    point,sites,(unsigned)status,injected);
            CHECK(status==XR_XIR_OUT_OF_MEMORY && injected);
        }
        CHECK(!pending->checked_roots->callback_loans_closed);
        xr_xir_compile_effects_free(pending);effect_mark_check(baseline);
        CHECK(effect_stats(&source->context).held_bytes==memory.held_bytes);
        if(point!=SIZE_MAX && point+1==sites)break;
    }
    printf("callback loan closure: %zu real allocation failures refund unpublished derived pairs\n",sites);
}
/* The access checker uses point queries, the export walks the per-function
 * lists. Both must describe exactly the same closed pairs, including relays. */
static void module_callback_loan_queries(const XrXirArtifact *source, XirModuleEffectExportView view) {
    const XrXirEffects *effects = source->checked_effects;
    const EffectCheckedRoots *roots = effects->checked_roots;
    EffectMark before = effect_mark();
    CHECK(roots->callback_loans && roots->callback_loan_index_capacity);
    CHECK(view.function_count == source->module.function_count);
    for (uint32_t f = 0; f < view.function_count; ++f) {
        XirModuleEffectSpan span = view.functions[f].callback_loans;
        uint32_t n = view.functions[f].parameter_count;
        for (uint32_t cb = 0; cb < n; ++cb) {
            for (uint32_t loan = 0; loan < n; ++loan) {
                bool expected = false, paired = false;
                for (size_t i = 0; i < span.count; ++i) {
                    XirModuleCallbackLoan row = view.callback_loans[span.first+i];
                    expected |= row.callback_parameter == cb && row.loan_kind == XIR_MODULE_EFFECT_PARAMETER &&
                        row.loan_parameter == loan;
                }
                CHECK(xir_effects_callback_loan_contract(&source->context, &source->module, effects, f, cb,
                    XIR_MODULE_EFFECT_PARAMETER, loan, &paired) == XR_XIR_OK && paired == expected);
                CHECK(xir_effects_callback_loan_contract(&source->context, &source->module, effects, f, cb,
                    XIR_MODULE_EFFECT_CAPTURE, loan, &paired) == XR_XIR_OK && !paired);
            }
        }
    }
    /* A damaged bucket must never grant access. Restore the entry and query
     * the same contract again without rebuilding the owner. */
    uint32_t checked = 0;
    for (uint32_t i = 0; i < roots->callback_loan_index_capacity; ++i) {
        uint32_t link = roots->callback_loan_index[i];
        if (!link) continue;
        CHECK(link <= roots->callback_loans);
        EffectCheckCallbackLoan pair = roots->callback_loan[link-1];
        if (pair.relation.loan_kind == XIR_MODULE_EFFECT_UNKNOWN) continue;
        XirModuleCallbackLoan r = pair.relation;
        bool paired = true;
        roots->callback_loan_index[i] = roots->callback_loans + 1;
        CHECK(xir_effects_callback_loan_contract(&source->context, &source->module, effects, pair.function,
            r.callback_parameter, r.loan_kind, r.loan_parameter, &paired) == XR_XIR_BAD_STRUCTURE && !paired);
        roots->callback_loan_index[i] = link;
        CHECK(xir_effects_callback_loan_contract(&source->context, &source->module, effects, pair.function,
            r.callback_parameter, r.loan_kind, r.loan_parameter, &paired) == XR_XIR_OK && paired);
        ++checked;
    }
    CHECK(checked == view.callback_loan_count && checked >= 2);
    effect_mark_check(before);
}
static void module_interface_callback_loans(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *source = root_source("slice_callback_sync.xr", XR_XIR_OK);
    uint32_t f = root_find(&source->module, "inspect");
    EffectCheckedRoots *roots = source->checked_effects->checked_roots;
    CHECK(roots->callback_loans_closed && roots->function[f].callback_loans);
    EffectMark before = effect_mark();
    XirInterfaceLoans loans = {0};
    XirInterfaceSuspension value = XIR_INTERFACE_MAY_SUSPEND;
    CHECK(xir_effects_interface_contract(source, f, UINT32_MAX, NULL, &value) == XR_XIR_UNSUPPORTED);
    roots->callback_loans_closed = false;
    CHECK(xir_effects_interface_contract(source, f, UINT32_MAX, &loans, &value) == XR_XIR_UNSUPPORTED);
    roots->callback_loans_closed = true;
    CHECK(!loans.items && !loans.count && value == XIR_INTERFACE_MAY_SUSPEND);
    for (size_t site = 0;; ++site) {
        attempts = 0; injected = false; fail_at = site;
        XrXirStatus status = xir_effects_interface_contract(source, f, UINT32_MAX, &loans, &value);
        fail_at = SIZE_MAX;
        if (status == XR_XIR_OK) {
            CHECK(!injected && attempts == site && site > 0);
            break;
        }
        CHECK(injected && status == XR_XIR_OUT_OF_MEMORY && value == XIR_INTERFACE_MAY_SUSPEND);
        CHECK(!loans.items && !loans.count);
        effect_mark_check(before);
    }
    CHECK(value == XIR_INTERFACE_BY_CALLBACK && loans.items && loans.count == 2);
    CHECK(xir_effects_interface_contract(source, f, UINT32_MAX, &loans, &value) == XR_XIR_BAD_STRUCTURE);
    xr_xir_compile_artifact_free(source);
    unsigned seen = 0;
    for (uint32_t i = 0; i < loans.count; ++i) {
        XirModuleCallbackLoan term = loans.items[i];
        CHECK(term.callback_parameter == 1 && term.loan_kind == XIR_MODULE_EFFECT_PARAMETER);
        CHECK(term.loan_parameter == 0 || term.loan_parameter == 2);
        seen |= 1u << term.loan_parameter;
    }
    CHECK(seen == 5);
    xr_compile_resources_free(loans.items);
    effect_mark_check(baseline);
}

static void module_export_callback_loans(void) {
    EffectMark baseline=effect_mark();
    XrXirArtifact *source=root_source("slice_callback_loans.xr",XR_XIR_OK),*closed=NULL;
    uint32_t invoke=root_find(&source->module,"invoke"),relay=root_find(&source->module,"relay");
    XirModuleEffectExport *owned=NULL;XirModuleEffectExportView view;
    CHECK(xir_effects_module_export_copy(source,&owned)==XR_XIR_OK && owned);
    CHECK(xir_effects_module_export_view(owned,&view)==XR_XIR_OK);
    compare_interface_effects(source, view);
    module_export_callback_pair(view,invoke,1,0);module_export_callback_pair(view,relay,0,1);
    module_callback_loan_queries(source, view);
    XirInterfaceSuspension follows = XIR_INTERFACE_SYNC;
    XirInterfaceLoans lent = {0};
    CHECK(xir_effects_interface_contract(source, invoke, UINT32_MAX, &lent, &follows) == XR_XIR_OK);
    CHECK(follows == XIR_INTERFACE_BY_CALLBACK && lent.count == 1 && lent.items[0].callback_parameter == 1 &&
        lent.items[0].loan_kind == XIR_MODULE_EFFECT_PARAMETER && lent.items[0].loan_parameter == 0);
    xr_compile_resources_free(lent.items);
    xir_effects_module_export_free(owned);owned=NULL;
    module_callback_producer_failures(source);
    CHECK(xr_xir_compile_specialize(source,&closed,NULL,NULL)==XR_XIR_OK && closed);
    module_export_loan_witness(closed, invoke, relay);
    module_export_instance_failures(closed);
    CHECK(xir_effects_module_export_copy(closed,&owned)==XR_XIR_OK && owned);
    CHECK(xir_effects_module_export_view(owned,&view)==XR_XIR_OK);
    CHECK(closed->module.provenance && closed->module.provenance->kind==XR_XIR_EVIDENCE_INSTANCE);
    module_export_summary_terms(view);
    XirInterfaceSuspension unchanged = XIR_INTERFACE_BY_CALLBACK;
    CHECK(xir_effects_interface_contract(closed, 0, UINT32_MAX, NULL, &unchanged) != XR_XIR_OK &&
        unchanged == XIR_INTERFACE_BY_CALLBACK);
    unsigned families=0,instances=0;
    for(uint32_t f=0;f<closed->module.function_count;++f) {
        if(closed->module.provenance->origins[f].function!=relay)continue;
        const XrXirFunction *actual=closed->module.functions+f;
        CHECK(actual->parameter_count==3);
        unsigned family=actual->parameters[2]==XR_XIR_I64?1u:actual->parameters[2]==XR_XIR_U8?2u:0u;
        CHECK(family && !(families&family));families|=family;++instances;
        module_export_callback_pair(view,f,0,1);
    }
    CHECK(families==3 && instances==2);
    size_t count=view.callback_loan_count;
    XirModuleCallbackLoan first;memcpy(&first,view.callback_loans,sizeof(first));
    xr_xir_compile_artifact_free(source);xr_xir_compile_artifact_free(closed);
    CHECK(xir_effects_module_export_view(owned,&view)==XR_XIR_OK && view.callback_loans_complete &&
        view.callback_loan_count==count && !memcmp(&first,view.callback_loans,sizeof(first)));
    xir_effects_module_export_free(owned);effect_mark_check(baseline);
}
static void module_export_dependencies(void) {
    EffectMark baseline=effect_mark();
    XrXirArtifact *source=root_source("callable_compose_weaken.xr",XR_XIR_OK), *closed=NULL;
    CHECK(xr_xir_compile_specialize(source,&closed,NULL,NULL)==XR_XIR_OK && closed);
    XrXirArtifact instance=*closed;
    XrXirDeclarations declarations=*instance.module.declarations;
    CHECK(declarations.module_count==2);
    XrXirSourceModule modules[]={declarations.modules[0],declarations.modules[1]};
    declarations.modules=modules;
    instance.module.declarations=&declarations;
    uint32_t owner=modules[0].dependency_count ? 0 : 1;
    CHECK(modules[owner].dependency_count==1 && modules[owner].dependencies[0]!=owner);
    XirModuleEffectExport *owned=NULL;
    EffectMark before=effect_mark();
    const uint32_t *targets=modules[owner].dependencies;
    modules[owner].dependencies=&owner;
    CHECK(xir_effects_module_export_copy(&instance,&owned)==XR_XIR_BAD_STRUCTURE && !owned);
    effect_mark_check(before);
    modules[owner].dependencies=NULL;
    CHECK(xir_effects_module_export_copy(&instance,&owned)==XR_XIR_BAD_STRUCTURE && !owned);
    effect_mark_check(before);
    modules[owner].dependencies=targets;
    modules[owner].dependency_count=0;
    CHECK(xir_effects_module_export_copy(&instance,&owned)==XR_XIR_BAD_STRUCTURE && !owned);
    effect_mark_check(before);
    modules[owner].dependency_count=1;
    CHECK(xir_effects_module_export_copy(&instance,&owned)==XR_XIR_OK && owned);
    XirModuleEffectExportView view;
    CHECK(xir_effects_module_export_view(owned,&view)==XR_XIR_OK);
    module_export_storage(before, view);
    xir_effects_module_export_free(owned); effect_mark_check(before);
    xr_xir_compile_artifact_free(closed); xr_xir_compile_artifact_free(source);
    effect_mark_check(baseline);
}
static void module_interface_default_callbacks(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *source = root_source("default_callback_joins.xr", XR_XIR_OK);
    const XrXirModule *module = &source->module;
    const char *names[] = {"apply", "hidden"};
    bool value = true;
    CHECK(xir_effects_interface_default_callback(NULL, 0, &value) == XR_XIR_BAD_STRUCTURE && value);
    CHECK(xir_effects_interface_default_callback(source, 0, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_interface_default_callback(source, module->function_count, &value) == XR_XIR_BAD_VALUE && value);
    for (unsigned i = 0; i < 2; ++i) {
        const XrXirDefaultBinding *binding = NULL;
        uint32_t f = root_find(module, names[i]);
        CHECK(xr_xir_compile_default_lookup(&source->context, module, f, 0, &binding) == XR_XIR_OK && binding);
        uint32_t helper = binding->function;
        EffectCheckedRoots *roots = source->checked_effects->checked_roots;
        EffectCheckFunction *row = &roots->function[helper];
        EffectCheckNode *result = &roots->node[row->result];
        CHECK(row->default_callback && result->function == helper);
        attempts = 0;
        value = !i;
        row->default_callback = false;
        CHECK(xir_effects_interface_default_callback(source, helper, &value) == XR_XIR_BAD_STRUCTURE && value == !i);
        row->default_callback = true;
        CHECK(row->values);
        --row->values;
        CHECK(xir_effects_interface_default_callback(source, helper, &value) == XR_XIR_BAD_STRUCTURE && value == !i);
        ++row->values;
        result->function = f;
        CHECK(xir_effects_interface_default_callback(source, helper, &value) == XR_XIR_BAD_STRUCTURE && value == !i);
        result->function = helper;
        XrXirType type = result->type;
        result->type = XR_XIR_UNIT;
        CHECK(xir_effects_interface_default_callback(source, helper, &value) == XR_XIR_BAD_STRUCTURE && value == !i);
        result->type = type;
        uint64_t *bits = effect_check_suspend_bits(roots, row->result);
        *bits |= UINT64_C(4); /* A zero-argument helper cannot depend on a formal. */
        CHECK(xir_effects_interface_default_callback(source, helper, &value) == XR_XIR_BAD_STRUCTURE && value == !i);
        *bits &= ~UINT64_C(4);
        XirInterfaceSuspension evaluation = XIR_INTERFACE_BY_CALLBACK;
        CHECK(xir_effects_interface_contract(source, helper, UINT32_MAX, NULL, &evaluation) == XR_XIR_OK);
        CHECK(evaluation == XIR_INTERFACE_SYNC);
        CHECK(xir_effects_interface_default_callback(source, helper, &value) == XR_XIR_OK && value == (i != 0));
        CHECK(!attempts);
    }
    xr_xir_compile_artifact_free(source);
    effect_mark_check(baseline);
}

static void module_effect_export_cases(void) {
    module_export_retirement(); module_export_slice_sources(); module_export_unused_slice(); module_export_instances();
    module_interface_callback_loans(); module_export_callback_loans(); module_export_dependencies();
    module_export_materialization(); module_interface_default_callbacks();
}
#endif
