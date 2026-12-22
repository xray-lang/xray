/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_checkpoint_cases.h - Checkpoint suspension through Checked control summaries
 */
static void checkpoint_facts(const XrXirArtifact *artifact) {
    static const struct { const char *name; bool polls; } cases[] = {
        {"pollTask",true}, {"callPollTask",true}, {"cleanupPollTask",true},
        {"indirectPollTask",true}, {"dormantPollTask",false},
        {"pollDir",true}, {"pure",false}, {"invoke",true}, {"ignore",false},
        {"dormant",false}, {"indirect",true}, {"knownPure",false}, {"knownPoll",true},
        {"overwritePure",false}, {"overwritePoll",true}, {"referenceOnly",false},
        {"closedPure",false}, {"closedPoll",true}, {"mutablePure",false}, {"mutablePoll",true},
        {"cleanupPure",false}, {"cleanupPoll",true},
        {"captured",true}, {"duringCleanup",true}, {"fallback",false}, {"omitted",true},
        {"supplied",false}, {"instantiated",true}, {"listed",true}, {"readDir",true},
        {"_names",true}, {"__dirOpen",false}, {"__dirNext",false}, {"__dirClose",false}, {"probe",false},
        {"__fileRead",false}, {"__fileOpen",false}, {"__getcwd",false}
    };
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    XrXirFunctionEffects facts = {0};
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        uint32_t index = root_find(module, cases[i].name);
        CHECK(xr_xir_compile_specialization_control(artifact, index, &facts) == XR_XIR_OK);
        /* Listing a directory reports a host refusal as an error. */
        bool refuses = !strcmp(cases[i].name, "readDir") || !strcmp(cases[i].name, "_names");
        bool matches = facts.suspend == (cases[i].polls ? XR_XIR_EFFECT_MAY : XR_XIR_EFFECT_NONE) &&
            facts.throws == (refuses ? XR_XIR_EFFECT_MAY : XR_XIR_EFFECT_NONE);
        if (!matches)
            fprintf(stderr, "checkpoint mismatch for %s: suspend %u throws %u\n", cases[i].name,
                (unsigned)facts.suspend, (unsigned)facts.throws);
        CHECK(matches && !facts.suspend_conditional);
    }
    facts = (XrXirFunctionEffects){XR_XIR_EFFECT_UNKNOWN, XR_XIR_EFFECT_MAY, true};
    CHECK(xr_xir_compile_specialization_control(artifact, module->function_count, &facts) == XR_XIR_BAD_VALUE);
    CHECK(facts.suspend_conditional && facts.suspend == XR_XIR_EFFECT_UNKNOWN &&
        facts.throws == XR_XIR_EFFECT_MAY);
}

static void checkpoint_cases(void) {
    EffectMark before = effect_mark();
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(effect_context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, XR_ROOT_EFFECT_FIXTURES};
    XrXirSourceRequest request = {session, XR_ROOT_EFFECT_FIXTURES "/checkpoint.xr", &authority,
        &effect_context, XR_ROOT_EFFECT_STDLIB, NULL, XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    XrXirSourceResult source = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check(&request, &source, &diagnostic, NULL);
    if (status != XR_XIR_OK) fprintf(stderr, "checkpoint source %u: %s\n", (unsigned)status, diagnostic.message);
    CHECK(status == XR_XIR_OK);
    xr_compile_session_free(session);
    checkpoint_facts(source.checked);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    XrXirArtifact *checked = NULL, *closed = NULL;
    CHECK(xr_xir_compile_checked_read(&effect_context, packet.bytes, packet.length, &checked, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    checkpoint_facts(checked);
    CHECK(xr_xir_compile_specialize(checked, &closed, NULL, NULL) == XR_XIR_OK);
    uint32_t generic = root_find(xr_xir_compile_artifact_module(checked), "generic");
    xr_xir_compile_artifact_free(checked);
    checkpoint_facts(closed);
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    bool found = false;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        uint32_t origin = UINT32_MAX;
        CHECK(xr_xir_compile_specialization_origin(closed, i, &origin) == XR_XIR_OK);
        if (origin != generic) continue;
        XrXirFunctionEffects facts = {0};
        CHECK(xr_xir_compile_specialization_control(closed, i, &facts) == XR_XIR_OK);
        CHECK(facts.suspend == XR_XIR_EFFECT_MAY && !facts.suspend_conditional);
        found = true;
    }
    CHECK(found);
    xr_xir_compile_artifact_free(closed);
    effect_mark_check(before);
}
