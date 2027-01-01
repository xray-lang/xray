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
#include "xir/xxir_internal.h"
#include "xir_effect_fixture.h"
/* The fields that FUNCTION lends while it runs a callback. */
static uint32_t interface_path_count(const EffectCheckedRoots *roots, uint32_t function) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < roots->callback_paths; ++i) count += roots->callback_path[i].function == function;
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
        XirEffectRead facts = xir_fixture_effect_read(&artifact->context, artifact->checked_effects, f);
        CHECK(facts.status == XR_XIR_OK);
        XirInterfaceSuspension expected = facts.control.suspend_conditional ? XIR_INTERFACE_BY_CALLBACK :
            !facts.control.may_suspend ? XIR_INTERFACE_SYNC : XIR_INTERFACE_MAY_SUSPEND;
        XirInterfaceSuspension initial = expected == XIR_INTERFACE_SYNC ? XIR_INTERFACE_MAY_SUSPEND : XIR_INTERFACE_SYNC;
        XirInterfaceSuspension suspends = initial;
        XrXirStatus status = xir_effects_interface_contract(artifact, f, UINT32_MAX, NULL, &suspends);
        const EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
        uint32_t result = roots->function[f].result;
        if ((roots->module_access && roots->node[result].module_sets[EFFECT_MODULE_ORIGIN] != UINT32_MAX) ||
            interface_path_count(roots, f))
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
    CHECK(xir_check(&context, &fixture.module, construction, &artifact, NULL, NULL) == XR_XIR_OK);
    interface_effects(artifact);
    EffectCheckedRoots *roots = artifact->checked_effects->checked_roots;
    XirModuleBorrowConflict conflict = {0};
    EffectModuleQuery query = {.context=&artifact->context, .roots=roots, .module=&artifact->module, .function=1};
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
    CHECK(roots->module_access && link < roots->module_members);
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
/* Asks for the paths of FUNCTION. Each refused allocation leaves nothing behind. */
static void interface_paths(const XrXirArtifact *source, uint32_t function, uint32_t count) {
    EffectMark before = effect_mark();
    XirInterfacePaths paths = {0};
    XirInterfaceSuspension value = XIR_INTERFACE_MAY_SUSPEND;
    CHECK(xir_effects_interface_contract(source, function, UINT32_MAX, NULL, &value) == XR_XIR_UNSUPPORTED &&
        value == XIR_INTERFACE_MAY_SUSPEND);
    for (size_t site = 0;; ++site) {
        attempts = 0; injected = false; fail_at = site;
        XrXirStatus status = xir_effects_interface_contract(source, function, UINT32_MAX, &paths, &value);
        fail_at = SIZE_MAX;
        if (status == XR_XIR_OK) {
            CHECK(!injected && attempts == site && site > 0);
            break;
        }
        CHECK(injected && status == XR_XIR_OUT_OF_MEMORY && value == XIR_INTERFACE_MAY_SUSPEND);
        CHECK(!paths.items && !paths.count);
        effect_mark_check(before);
    }
    CHECK(paths.items && paths.count == count);
    for (uint32_t i = 0; i < count; ++i) CHECK(paths.items[i].function == function);
    CHECK(xir_effects_interface_contract(source, function, UINT32_MAX, &paths, &value) == XR_XIR_BAD_STRUCTURE);
    xr_compile_resources_free(paths.items);
    effect_mark_check(before);
}
static bool callback_path_found(const EffectCheckedRoots *roots, uint32_t function, uint32_t parameter, uint32_t ordinal) {
    uint32_t found = 0;
    for (uint32_t i = 0; i < roots->callback_paths; ++i) {
        const XirCallbackPath *path = &roots->callback_path[i];
        found += path->function == function && path->parameter == parameter &&
            (path->field & ((1u << XIR_CLASS_FIELD_BITS) - 1u)) == ordinal;
    }
    return found == 1;
}
/* A function that lends a field says so once for each callback and field, and so
 * does everyone who passes a callback of its own on. */
static void callback_paths(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *source = root_source("callback_paths.xr", XR_XIR_OK);
    const XrXirModule *module = &source->module;
    EffectCheckedRoots *roots = source->checked_effects->checked_roots;
    const uint32_t each = root_find(module, "each"), both = root_find(module, "both"), relay = root_find(module, "relay");
    CHECK(callback_path_found(roots, each, 1, 0) && callback_path_found(roots, both, 1, 0) &&
        callback_path_found(roots, both, 2, 1) && callback_path_found(roots, relay, 0, 0));
    CHECK(roots->callback_paths == 4 && !interface_path_count(roots, root_find(module, "plain")));
    interface_paths(source, each, 1);
    interface_paths(source, both, 2);
    interface_paths(source, relay, 1);
    /* The definition alone is enough to find the paths of the callers again. */
    const XirEffectInput input = {.module = module, .construction = source->construction};
    uint32_t lenders = 0;
    for (uint32_t i = 0; i < roots->callback_paths; ++i)
        if (roots->callback_path[i].function == each || (roots->callback_path[i].function == both && roots->callback_path[i].parameter == 2))
            roots->callback_path[lenders++] = roots->callback_path[i];
    CHECK(lenders == 2);
    roots->callback_paths = lenders;
    CHECK(xir_effects_callback_paths_verify_input(&source->context, input, source->checked_effects, NULL) == XR_XIR_OK);
    EffectMark before = effect_mark(); /* What a type reaches is known now and stays. */
    size_t sites = 0;
    for (size_t point = SIZE_MAX;; point = point == SIZE_MAX ? 0 : fault_point_next(point, sites)) {
        roots->callback_paths = lenders;
        attempts = 0; injected = false; fail_at = point;
        XrXirStatus status = xir_effects_callback_paths_verify_input(&source->context, input, source->checked_effects, NULL);
        fail_at = SIZE_MAX;
        if (point == SIZE_MAX) {
            CHECK(status == XR_XIR_OK && roots->callback_paths == 4);
            sites = attempts;
            CHECK(sites);
        } else CHECK(status == XR_XIR_OUT_OF_MEMORY && injected);
        effect_mark_check(before);
        if (point != SIZE_MAX && point + 1 == sites) break;
    }
    roots->callback_paths = lenders;
    CHECK(xir_effects_callback_paths_verify_input(&source->context, input, source->checked_effects, NULL) == XR_XIR_OK);
    CHECK(callback_path_found(roots, relay, 0, 0) && callback_path_found(roots, both, 1, 0));
    /* An instance keeps to what its template was checked for. */
    XrXirArtifact *closed = NULL;
    CHECK(xr_xir_compile_specialize(source, &closed, NULL, NULL) == XR_XIR_OK && closed);
    CHECK(closed->module.provenance && closed->module.provenance->kind == XR_XIR_EVIDENCE_INSTANCE);
    XirInterfaceSuspension unchanged = XIR_INTERFACE_BY_CALLBACK;
    CHECK(xir_effects_interface_contract(closed, 0, UINT32_MAX, NULL, &unchanged) != XR_XIR_OK &&
        unchanged == XIR_INTERFACE_BY_CALLBACK);
    xr_xir_compile_artifact_free(source); xr_xir_compile_artifact_free(closed);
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
    callback_paths(); interface_default_callbacks();
}
#endif // XIR_INTERFACE_EFFECT_CASES_H
