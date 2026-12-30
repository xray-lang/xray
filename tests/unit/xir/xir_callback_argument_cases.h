/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_callback_argument_cases.h - Function values as arguments
 */
#ifndef XIR_CALLBACK_ARGUMENT_CASES_H
#define XIR_CALLBACK_ARGUMENT_CASES_H
#include "base/xsha256.h"
#include "xir/xxir_internal.h"
#include "xir_construction_fixture.h"
/* The returned signature promises a synchronous call that uses no variables
 * of the caller. Checking those promises is independent of lowering a live
 * Slice across an indirect call. */
static void indirect_returned_nosuspend(void) {
    static const char text[] =
        "class Box { data:Array<i64> = [1] }\n"
        "fn make(x:i64) -> nosuspend sendable fn() -> i64 {\n"
        "    return fn() -> i64 {\n"
        "        return x\n"
        "    }\n"
        "}\n"
        "fn probe() {\n"
        "    const box = Box()\n"
        "    const run = make(7)\n"
        "    const view:Slice<i64> = box.data[:]\n"
        "    print(run())\n"
        "    print(view[0])\n"
        "}\n"
        "probe()\n";
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(effect_context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, "returned-nosuspend", NULL};
    XrXirSourceRequest request = {session, NULL, &authority, &effect_context, NULL, NULL,
        XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    XrXirSourceText input = {NULL, text, sizeof(text) - 1};
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check_text(&request, &input, &result, &diagnostic, NULL);
    if (status != XR_XIR_OK)
        fprintf(stderr, "returned callable %d:%d %s\n", diagnostic.line, diagnostic.column, diagnostic.message);
    CHECK(status == XR_XIR_OK && result.checked);
    CHECK(xr_xir_compile_artifact_verify(result.checked, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    xr_compile_session_free(session);
}

/* A default returning a callable keeps the parameter's exact type. The
 * conversion carries suspension and value flow on one edge. */
static void indirect_default_conversion(void) {
    static const char text[] =
        "enum Fault { Bad }\n"
        "fn answer()->i64 { return 42 }\n"
        "fn apply(f:fn() throws(Fault)->i64=answer) throws(Fault)->i64 { return f() }\n"
        "fn call()->i64 { try { return apply() } catch(e) { return 17 } }\n"
        "print(call())\n";
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(effect_context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, "weaken-default", NULL};
    XrXirSourceRequest request = {session, NULL, &authority, &effect_context, NULL, NULL,
        XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    XrXirSourceText input = {NULL, text, sizeof(text) - 1};
    XrXirSourceResult result = {0};
    CHECK(xr_xir_compile_source_check_text(&request, &input, &result, NULL, NULL) == XR_XIR_OK);
    xr_compile_session_free(session);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(result.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    XrXirArtifact *checked = NULL;
    CHECK(xr_xir_compile_checked_read(&effect_context, packet.bytes, packet.length, &checked, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    const EffectCheckedRoots *roots = checked->checked_effects->checked_roots;
    unsigned conversions = 0;
    for (uint32_t f = 0; f < checked->module.function_count; ++f) {
        const EffectCheckFunction *row = &roots->function[f];
        if (!row->default_callback) continue;
        const XrXirFunction *body = &checked->module.functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op != XR_XIR_FUNCTION_WEAKEN) continue;
            uint32_t edge = roots->node[row->first + row->parameters + i].aliases;
            CHECK(edge < roots->aliases);
            const EffectCheckAlias *flow = &roots->alias[edge];
            CHECK(flow->source == row->first + op->args[0] && flow->suspension);
            CHECK(flow->next == UINT32_MAX);
            ++conversions;
        }
    }
    CHECK(conversions == 1);
    xr_xir_compile_artifact_free(checked);
}

/* Rebuild from both physical forms, independently of the solver that
 * admitted the source. An opaque arm still contributes its upper bound. */
static void indirect_default_joins(const XrXirArtifact *artifact) {
    XrXirEffects *effects = NULL;
    EffectMark before = effect_mark();
    attempts = 0;
    CHECK(xr_xir_compile_effects_analyze(artifact, &effects) == XR_XIR_OK && effects);
    size_t sites = attempts;
    const char *names[] = {"call", "mixed", "generic", "opaque"};
    for (uint32_t i = 0; i < 4; ++i) {
        uint32_t f = root_find(&artifact->module, names[i]);
        XrXirEffectFacts read = xr_xir_effects_read(effects, f);
        CHECK(read.status == XR_XIR_OK);
        if (i < 2) CHECK(read.control.suspend == XR_XIR_EFFECT_NONE);
        if (i == 3) CHECK(read.control.suspend == XR_XIR_EFFECT_UNKNOWN);
    }
    xr_xir_compile_effects_free(effects);
    effect_mark_check(before);
    for (size_t site = 0; site < sites; ++site) {
        effects = NULL;
        attempts = 0;
        injected = false;
        fail_at = site;
        XrXirStatus status = xr_xir_compile_effects_analyze(artifact, &effects);
        fail_at = SIZE_MAX;
        if (status != XR_XIR_OUT_OF_MEMORY || !injected || effects)
            fprintf(stderr, "callback site %zu/%zu status %u injected %d\n", site, sites, (unsigned)status, injected);
        CHECK(status == XR_XIR_OUT_OF_MEMORY && injected && !effects);
        effect_mark_check(before);
    }
    printf("Fresh default callback joins: %zu allocation failures PASS\n", sites);
}

static void indirect_default_roundtrip(void) {
    XrXirArtifact *source = root_source("default_callback_joins.xr", XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(source);
    XrXirArtifact *decoded = NULL, *instance = NULL;
    CHECK(xr_xir_compile_checked_read(&effect_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    indirect_default_joins(decoded);
    CHECK(xr_xir_compile_specialize(decoded, &instance, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);
    indirect_default_joins(instance);
    xr_xir_compile_artifact_free(instance);
}

static void callback_argument_cases(void) {
    EffectMark baseline=effect_mark();
    indirect_returned_nosuspend();
    indirect_default_conversion();
    indirect_default_roundtrip();
    XrXirArtifact *rejected=root_source("reject_kept_callback_generic.xr",XR_XIR_BAD_TYPE);CHECK(!rejected);
    rejected=root_source("reject_kept_callback_rest.xr",XR_XIR_BAD_TYPE);CHECK(!rejected);
    effect_mark_check(baseline);
    puts("Function values as arguments PASS");
}
#endif
