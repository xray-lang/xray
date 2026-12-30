/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_source_formula.c - Source ownership of closed callback terms
 */
#include <stdio.h>
#include <stdlib.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../xir_source_compile_owner.h"
#include "xir/xxir_source.c"

static XrCompileResourceStats formula_stats(const XrXirCompileContext *context) {
    XrCompileResourceStats stats = {0};
    CHECK(xr_compile_resources_stats(context->resources, &stats) == XR_COMPILE_RESOURCE_OK);
    return stats;
}

static bool formula_exact(const XrXirCompileContext *context, XrXirRootFormula formula) {
    if (!formula.term_count) return !formula.terms;
    size_t bytes = formula.term_count * sizeof(*formula.terms);
    return xr_compile_resources_extent(context->resources, formula.terms, bytes) == XR_COMPILE_RESOURCE_OK &&
        xr_compile_resources_extent(context->resources, formula.terms, bytes + 1) == XR_COMPILE_RESOURCE_BAD_ARGUMENT;
}

/* No callback or binding occupies storage proportional to the instruction bank. */
static uint64_t formula_empty(const XrXirCompileContext *context, uint32_t instructions) {
    static const XrXirInstruction ops[512] = {0};
    XrXirFunction function = {.instructions=ops, .instruction_count=instructions};
    SourceFunction body = {0};
    SourceContext ctx = {.compile=*context, .function_count=1, .functions=&function, .bodies=&body};
    XrCompileResourceStats before = formula_stats(context);
    CHECK(source_effect_prepare(&ctx));
    CHECK(formula_exact(context, ctx.effect_evidence->contracts[0].formula));
    uint64_t bytes = formula_stats(context).held_bytes - before.held_bytes;
    source_comptime_context_free(&ctx, NULL);
    CHECK(formula_stats(context).held_bytes == before.held_bytes);
    fprintf(stderr,"empty instructions=%u held=%llu\n", instructions, (unsigned long long)bytes);
    return bytes;
}

/* One inserted BORROW_END advances the call and leaves the formal alone. */
static bool formula_relocate(const XrXirCompileContext *context) {
    XrXirInstruction ops[4] = {{.op=XR_XIR_BORROW_END}, {.op=XR_XIR_CALL_INDIRECT}};
    XrXirFunction function = {.parameter_count=1, .instruction_count=4};
    SourceContext ctx = {.compile=*context, .function_count=1, .functions=&function};
    uint32_t values[] = {0,2,3,4};
    XirViewNormalizedFunction map = {.instructions=ops, .values=values, .old_instructions=3};
    XirViewNormalization view = {.bodies=&function, .functions=&map};
    const XrXirRootTerm terms[] = {{XR_XIR_ROOT_TERM_PARAMETER,0}, {XR_XIR_ROOT_TERM_CONTEXT_CALL,0}};
    XrXirFunctionEffectContract contract = {0};
    SourceFunction body = {0};
    XrCompileResourceStats before = formula_stats(context);
    CHECK(source_view_effect_contract(&ctx, 0, &view, &body, &contract));
    uint64_t empty = formula_stats(context).held_bytes - before.held_bytes;
    contract.formula = (XrXirRootFormula){0,2,terms};
    CHECK(source_view_effect_contract(&ctx, 0, &view, &body, &contract));
    CHECK(contract.formula.terms != terms && !terms[1].index);
    CHECK(!contract.formula.terms[0].index && contract.formula.terms[1].index == 1);
    bool exact = formula_exact(context, contract.formula);
    source_comptime_context_free(&ctx, NULL);
    CHECK(formula_stats(context).held_bytes == before.held_bytes);
    fprintf(stderr,"relocation empty=%llu exact=%u\n", (unsigned long long)empty, (unsigned)exact);
    return !empty && exact;
}

static bool formula_cancel(const void *armed) { return *(const bool *)armed; }

/* Failure must preserve the previous owned copy. Changing just the constant
 * mask reuses it. Returning to the empty formula releases every term. */
static void formula_replace(const XrXirCompileContext *context, XrXirStatus expected) {
    XrXirFunction function = {.parameter_count=2};
    XrXirRootTerm terms[] = {{XR_XIR_ROOT_TERM_PARAMETER,0},{XR_XIR_ROOT_TERM_PARAMETER,1}};
    XrXirRootFormula stored = {0}, derived = {0,1,terms};
    bool armed = false, changed = false;
    XrCompileRequestOptions options = {.cancel_poll=formula_cancel, .cancel_context=&armed};
    XrCompileRequestControl control = {0};
    CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    SourceContext ctx = {.compile=*context, .request=&control};
    XrCompileResourceStats before = formula_stats(context);
    CHECK(source_effect_formula_sync(&ctx, &function, &stored, &derived, &changed) && changed);
    const XrXirRootTerm *saved = stored.terms;
    size_t attempts = source_fixture_compile_attempts;
    derived.constant_mask = XR_XIR_CALLABLE_ROOT_REQUIRED;
    changed = false;
    CHECK(source_effect_formula_sync(&ctx, &function, &stored, &derived, &changed) && changed);
    CHECK(stored.terms == saved && stored.constant_mask == derived.constant_mask && source_fixture_compile_attempts == attempts);
    XrCompileResourceStats single = formula_stats(context);
    derived.term_count = 2;
    changed = false;
    armed = expected == XR_XIR_CANCELLED;
    if (expected == XR_XIR_OUT_OF_MEMORY) source_fixture_compile_fail_at = attempts;
    CHECK(source_effect_formula_sync(&ctx, &function, &stored, &derived, &changed) == (expected == XR_XIR_OK));
    CHECK(ctx.diagnostic.status == expected && source_fixture_compile_injected == (expected == XR_XIR_OUT_OF_MEMORY));
    source_fixture_compile_fail_at = SIZE_MAX;
    source_fixture_compile_injected = false;
    if (expected == XR_XIR_OK) {
        CHECK(changed && stored.term_count == 2 && formula_exact(context, stored) && stored.terms[1].index == 1);
        CHECK(formula_stats(context).held_bytes == single.held_bytes + sizeof(*terms));
        derived = (XrXirRootFormula){0};
        changed = false;
        CHECK(source_effect_formula_sync(&ctx, &function, &stored, &derived, &changed) && changed);
        CHECK(!stored.terms && !stored.term_count && !stored.constant_mask && !ctx.memory);
    } else {
        CHECK(!changed && stored.terms == saved && stored.term_count == 1 && !saved->index);
        CHECK(formula_stats(context).held_bytes == single.held_bytes);
    }
    source_comptime_context_free(&ctx, NULL);
    CHECK(formula_stats(context).held_bytes == before.held_bytes);
}

/* Borrow immutable functions only for the duration of this independent Source
 * receiving operation. The completed equations retain their own term arrays. */
static void formula_receive(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirEffects *effects, XrXirStatus expected) {
    XrCompileResourceStats before = formula_stats(context);
    bool armed = false;
    XrCompileRequestOptions options = {.cancel_poll=formula_cancel, .cancel_context=&armed};
    XrCompileRequestControl control = {0};
    CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
    SourceContext ctx = {.compile=*context, .request=&control, .types=*module->types,
        .function_count=module->function_count};
    ctx.functions = source_view_copy(&ctx, module->functions, ctx.function_count, sizeof(*ctx.functions));
    ctx.bodies = source_alloc(&ctx, ctx.function_count, sizeof(*ctx.bodies));
    CHECK(ctx.functions && ctx.bodies && source_effect_prepare(&ctx));
    bool changed = false;
    armed = expected == XR_XIR_CANCELLED;
    if (expected == XR_XIR_OUT_OF_MEMORY) source_fixture_compile_fail_at = source_fixture_compile_attempts;
    CHECK(source_effect_sync(&ctx, effects, &changed) == (expected == XR_XIR_OK));
    CHECK(ctx.diagnostic.status == expected);
    CHECK(source_fixture_compile_injected == (expected == XR_XIR_OUT_OF_MEMORY));
    source_fixture_compile_fail_at = SIZE_MAX;
    source_fixture_compile_injected = false;
    uint32_t count = 0;
    for (uint32_t f = 0; f < ctx.function_count; ++f) {
        const XrXirRootFormula formula = ctx.effect_evidence->contracts[f].formula;
        CHECK(formula_exact(context, formula));
        if (!formula.term_count) continue;
        CHECK(formula.terms != xir_effects_contract(effects, f)->formula.terms);
        CHECK(formula.term_count == 1 && formula.terms[0].kind == XR_XIR_ROOT_TERM_PARAMETER &&
            formula.terms[0].index == 0);
        ++count;
    }
    if (expected == XR_XIR_OK) {
        CHECK(changed && count == 1);
        size_t attempts = source_fixture_compile_attempts;
        for (unsigned i = 0; i < 8; ++i) {
            changed = false;
            CHECK(source_effect_sync(&ctx, effects, &changed) && !changed);
            CHECK(source_fixture_compile_attempts == attempts);
        }
    } else CHECK(count == 0);
    source_comptime_context_free(&ctx, NULL);
    CHECK(formula_stats(context).held_bytes == before.held_bytes);
}

int main(void) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY,0,true};
    const XrXirCompileContext *context = source_fixture_source_owner(limits);
    uint64_t small = formula_empty(context, 1);
    uint64_t large = formula_empty(context, 512);
    bool relocated = formula_relocate(context);
    CHECK(small == large && relocated);
    formula_replace(context, XR_XIR_OUT_OF_MEMORY);
    formula_replace(context, XR_XIR_CANCELLED);
    formula_replace(context, XR_XIR_OK);
    const char text[] = "fn apply(f:fn()->i64)->i64{return f()}\nfn one()->i64{return 1}\nprint(apply(one))\n";
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(context->resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY,"formula",NULL};
    XrXirSourceRequest request = {session,NULL,&authority,context,NULL,NULL,XR_XIR_PROGRAM,NULL,XR_XIR_HOST_TARGET};
    XrXirSourceText input = {NULL,text,sizeof(text)-1};
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(xr_xir_compile_source_check_text(&request, &input, &result, &diagnostic, NULL) == XR_XIR_OK);
    xr_compile_session_free(session);
    XrXirEffects *effects = NULL;
    CHECK(xr_xir_compile_effects_analyze(result.checked, &effects) == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(result.checked);
    formula_receive(context, module, effects, XR_XIR_OUT_OF_MEMORY);
    formula_receive(context, module, effects, XR_XIR_CANCELLED);
    formula_receive(context, module, effects, XR_XIR_OK);
    xr_xir_compile_effects_free(effects);
    CHECK(xr_xir_compile_artifact_verify(result.checked, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    source_fixture_source_owners_free();
    return 0;
}
