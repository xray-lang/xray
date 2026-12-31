/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_interface_effect_cases.h - What a declaration promises about waits, lenders and callbacks
 */
#ifndef XIR_INTERFACE_EFFECT_CASES_H
#define XIR_INTERFACE_EFFECT_CASES_H
/* Every obligation of FUNCTION that names a lender. */
static uint32_t interface_loan_count(const EffectCheckedRoots *roots, uint32_t function) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < roots->callback_loans; ++i)
        count += roots->callback_loan[i].function == function &&
            roots->callback_loan[i].relation.loan_kind != XIR_MODULE_EFFECT_UNKNOWN;
    return count;
}
static void interface_effects(const XrXirArtifact *artifact) {
    EffectMark before = effect_mark();
    const uint32_t functions = artifact->module.function_count;
    attempts = 0;
    XirInterfaceSuspension preserved = XIR_INTERFACE_BY_CALLBACK;
    XirInterfaceCallback term = XIR_INTERFACE_CALLBACK_SYNC;
    CHECK(xir_effects_interface_callback(NULL, 0, 0, &term) == XR_XIR_BAD_STRUCTURE &&
        term == XIR_INTERFACE_CALLBACK_SYNC);
    CHECK(xir_effects_interface_callback(artifact, 0, 0, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_interface_callback(artifact, functions, 0, &term) == XR_XIR_BAD_VALUE &&
        term == XIR_INTERFACE_CALLBACK_SYNC);
    CHECK(xir_effects_interface_contract(NULL, 0, UINT32_MAX, NULL, &preserved) == XR_XIR_BAD_STRUCTURE &&
        preserved == XIR_INTERFACE_BY_CALLBACK);
    CHECK(xir_effects_interface_contract(artifact, 0, UINT32_MAX, NULL, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_effects_interface_contract(artifact, functions, UINT32_MAX, NULL, &preserved) == XR_XIR_BAD_VALUE &&
        preserved == XIR_INTERFACE_BY_CALLBACK);
    for (uint32_t f = 0; f < functions; ++f) {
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
            interface_loan_count(roots, f))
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
static void interface_damaged_rows(void) {
    EffectMark baseline = effect_mark(); XrXirCompileContext context = effect_owner_new(effect_caps());
    ModuleBorrowFixture fixture; module_borrow_fixture(&fixture, false);
    XrXirConstruction *construction = NULL; XrXirArtifact *artifact = NULL;
    CHECK(xir_fixture_module_construction(&context, &fixture.module, &construction) == XR_XIR_OK);
    CHECK(xr_xir_compile_check_v2(&context, &fixture.module, construction, &artifact, NULL) == XR_XIR_OK);
    interface_effects(artifact);
    EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
    XirModuleBorrowConflict conflict = {0};
    const EffectModuleQuery query = {.context=&artifact->context, .roots=roots, .module=&artifact->module, .function=1};
    CHECK(effect_module_conflict_set(&query, roots->function[1].root, EFFECT_MODULE_ACCESS,
        (EffectModuleTarget){EFFECT_MODULE_SLOT,EFFECT_MODULE_ACCESS,1}, &conflict));
    CHECK(conflict.slot == 1 && conflict.access_function == 1);
    uint32_t result = roots->function[1].result;
    roots->function[1].result = roots->nodes;
    XirInterfaceSuspension preserved = XIR_INTERFACE_BY_CALLBACK;
    CHECK(xir_effects_interface_contract(artifact, 1, UINT32_MAX, NULL, &preserved) == XR_XIR_BAD_STRUCTURE &&
        preserved == XIR_INTERFACE_BY_CALLBACK);
    roots->function[1].result = result;
    CHECK(roots->module_access);
    roots->module_access = false;
    CHECK(xir_effects_interface_contract(artifact, 1, UINT32_MAX, NULL, &preserved) == XR_XIR_UNSUPPORTED &&
        preserved == XIR_INTERFACE_BY_CALLBACK);
    roots->module_access = true;
    xr_xir_compile_artifact_free(artifact); xr_xir_compile_construction_free(construction);
    xr_compile_resources_release(context.resources); effect_mark_check(baseline);
}
static void interface_slice_lender(XrXirArtifact *artifact, uint32_t function) {
    EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
    uint32_t result = roots->function[function].result;
    uint32_t *origin = &roots->node[result].module_sets[EFFECT_MODULE_ORIGIN];
    uint32_t link = *origin;
    CHECK(roots->module_access && roots->callback_loans_closed && link < roots->module_members);
    EffectModuleMember *member = &roots->module_member[link];
    CHECK(member->kind == EFFECT_MODULE_PARAMETER && !member->identity && member->next == UINT32_MAX);
    XirInterfaceSuspension value = XIR_INTERFACE_BY_CALLBACK;
    attempts = 0;
    member->identity = roots->function[function].parameters;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_UNSUPPORTED &&
        value == XIR_INTERFACE_BY_CALLBACK);
    member->identity = 0;
    *origin = roots->module_members;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_BAD_STRUCTURE &&
        value == XIR_INTERFACE_BY_CALLBACK);
    *origin = link;
    member->next = link;
    CHECK(xir_effects_interface_contract(artifact, function, 0, NULL, &value) == XR_XIR_BAD_STRUCTURE &&
        value == XIR_INTERFACE_BY_CALLBACK);
    member->next = UINT32_MAX;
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
static void interface_slice_sources(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *artifact = root_source("slice_returned_views.xr", XR_XIR_OK);
    interface_effects(artifact);
    const char *names[] = {"tail","relay","carry"};
    for (size_t n = 0; n < sizeof(names)/sizeof(*names); ++n)
        interface_slice_lender(artifact, root_find(&artifact->module, names[n]));
    xr_xir_compile_artifact_free(artifact); effect_mark_check(baseline);
    CHECK(!root_source_expect("rejected/slice_callback_alias.xr", XR_XIR_BAD_TYPE,
        "E0382: the Slice of the module variable `values` conflicts with the call of `invoke`, which changes it in `change`"));
    effect_mark_check(baseline);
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
/* The access checker asks for one pair at a time through an index. Its
 * answers must be exactly the recorded pairs, including relays. */
static void callback_loan_queries(const XrXirArtifact *source) {
    const XrXirEffects *effects = source->checked_effects;
    const EffectCheckedRoots *roots = effects->checked_roots;
    EffectMark before = effect_mark();
    CHECK(roots->callback_loans && roots->callback_loan_index_capacity);
    for (uint32_t f = 0; f < source->module.function_count; ++f) {
        uint32_t n = source->module.functions[f].parameter_count;
        for (uint32_t cb = 0; cb < n; ++cb) {
            for (uint32_t loan = 0; loan < n; ++loan) {
                bool expected = false, paired = false;
                for (uint32_t i = 0; i < roots->callback_loans; ++i) {
                    const EffectCheckCallbackLoan *pair = &roots->callback_loan[i];
                    expected |= pair->function == f && pair->relation.callback_parameter == cb &&
                        pair->relation.loan_kind == XIR_MODULE_EFFECT_PARAMETER && pair->relation.loan_parameter == loan;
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
    CHECK(checked >= 2);
    effect_mark_check(before);
}
static void interface_callback_loans(void) {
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

static void callback_loan_pairs(void) {
    EffectMark baseline=effect_mark();
    XrXirArtifact *source=root_source("slice_callback_loans.xr",XR_XIR_OK);
    interface_effects(source);
    callback_loan_queries(source);
    const struct { const char *name; uint32_t callback, loan; } pairs[] = {{"invoke",1,0},{"relay",0,1}};
    for (unsigned i = 0; i < 2; ++i) {
        XirInterfaceSuspension follows = XIR_INTERFACE_SYNC;
        XirInterfaceLoans lent = {0};
        CHECK(xir_effects_interface_contract(source, root_find(&source->module, pairs[i].name), UINT32_MAX,
            &lent, &follows) == XR_XIR_OK);
        CHECK(follows == XIR_INTERFACE_BY_CALLBACK && lent.count == 1 &&
            lent.items[0].callback_parameter == pairs[i].callback &&
            lent.items[0].loan_kind == XIR_MODULE_EFFECT_PARAMETER && lent.items[0].loan_parameter == pairs[i].loan);
        xr_compile_resources_free(lent.items);
    }
    module_callback_producer_failures(source);
    XrXirArtifact *closed = NULL;
    CHECK(xr_xir_compile_specialize(source,&closed,NULL,NULL)==XR_XIR_OK && closed);
    CHECK(closed->module.provenance && closed->module.provenance->kind==XR_XIR_EVIDENCE_INSTANCE);
    XirInterfaceSuspension unchanged = XIR_INTERFACE_BY_CALLBACK;
    CHECK(xir_effects_interface_contract(closed, 0, UINT32_MAX, NULL, &unchanged) != XR_XIR_OK &&
        unchanged == XIR_INTERFACE_BY_CALLBACK);
    xr_xir_compile_artifact_free(source);xr_xir_compile_artifact_free(closed);
    effect_mark_check(baseline);
}
static void interface_default_callbacks(void) {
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

static void interface_effect_cases(void) {
    interface_damaged_rows(); interface_slice_sources();
    interface_callback_loans(); callback_loan_pairs(); interface_default_callbacks();
}
#endif // XIR_INTERFACE_EFFECT_CASES_H
