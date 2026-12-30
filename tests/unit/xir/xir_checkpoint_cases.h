/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_checkpoint_cases.h - Checkpoint suspension through Checked control summaries
 */
typedef enum CheckpointSuspend { NEVER, MAY, UNKNOWN, BY_CALLBACK } CheckpointSuspend;

static void checkpoint_facts(const XrXirArtifact *artifact, bool from_source) {
    static const struct { const char *name; CheckpointSuspend suspend; } cases[] = {
        {"pollTask",MAY}, {"callPollTask",MAY}, {"cleanupPollTask",MAY},
        {"indirectPollTask",MAY}, {"dormantPollTask",NEVER},
        {"pollDir",MAY}, {"pure",NEVER}, {"indirect",MAY}, {"knownPure",NEVER}, {"knownPoll",MAY},
        {"referenceOnly",NEVER}, {"closedPure",NEVER}, {"closedPoll",MAY},
        {"cleanupPure",NEVER}, {"cleanupPoll",MAY},
        {"captured",MAY}, {"duringCleanup",MAY}, {"fallback",NEVER}, {"omitted",MAY},
        {"supplied",NEVER}, {"instantiated",MAY}, {"listed",MAY}, {"readDir",NEVER},
        {"_names",NEVER}, {"__dirOpen",NEVER}, {"__dirNext",NEVER}, {"__dirClose",NEVER}, {"probe",NEVER},
        {"__fileRead",NEVER}, {"__fileOpen",NEVER}, {"__workingDirectory",NEVER},
        /* The signature states the callback, whether the body calls it or not. */
        {"invoke",BY_CALLBACK}, {"ignore",BY_CALLBACK}, {"dormant",MAY},
        /* A mutable binding may hold any function of its type. */
        {"mutablePure",UNKNOWN}, {"mutablePoll",UNKNOWN},
        /* Only the source artifact knows a binding that was assigned again;
         * lowering refuses such a binding. Keep these two last. */
        {"overwritePure",UNKNOWN}, {"overwritePoll",UNKNOWN}
    };
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    XrXirFunctionEffects facts = {0};
    size_t count = sizeof(cases) / sizeof(*cases) - (from_source ? 0u : 2u);
    for (size_t i = 0; i < count; ++i) {
        uint32_t index = root_find(module, cases[i].name);
        CHECK(xr_xir_compile_specialization_control(artifact, index, &facts) == XR_XIR_OK);
        uint32_t origin;
        CHECK(xr_xir_compile_specialization_origin(artifact, index, &origin) == XR_XIR_OK);
        const XrXirEffects *effects = artifact->checked_effects ? artifact->checked_effects :
            module->provenance->source->checked_effects;
        const uint32_t f = artifact->checked_effects ? index : origin;
        const XrXirEffectFacts read = xr_xir_effects_read(effects, f);
        CHECK(read.status == XR_XIR_OK && read.control.suspend == facts.suspend &&
            read.control.suspend_conditional == facts.suspend_conditional);
        if (!strcmp(cases[i].name, "pure")) CHECK(!root_closed(effects->checked_roots, f));
        if (!strcmp(cases[i].name, "mutablePure") || !strcmp(cases[i].name, "mutablePoll"))
            CHECK(root_closed(effects->checked_roots, f) & EFFECT_ROOT_UNRESOLVED);
        /* Listing a directory reports a host refusal as an error. */
        bool refuses = !strcmp(cases[i].name, "readDir") || !strcmp(cases[i].name, "_names");
        XrXirEffect suspend = cases[i].suspend == NEVER ? XR_XIR_EFFECT_NONE :
            cases[i].suspend == MAY ? XR_XIR_EFFECT_MAY : XR_XIR_EFFECT_UNKNOWN;
        bool matches = facts.suspend == suspend &&
            facts.suspend_conditional == (cases[i].suspend == BY_CALLBACK) &&
            (module->functions[index].error_type != XR_XIR_NEVER) == refuses;
        if (!matches)
            fprintf(stderr, "checkpoint mismatch for %s: suspend %u conditional %u error type %u\n", cases[i].name,
                (unsigned)facts.suspend, (unsigned)facts.suspend_conditional, (unsigned)module->functions[index].error_type);
        CHECK(matches);
    }
    facts = (XrXirFunctionEffects){XR_XIR_EFFECT_UNKNOWN, true};
    CHECK(xr_xir_compile_specialization_control(artifact, module->function_count, &facts) == XR_XIR_BAD_VALUE);
    CHECK(xr_xir_compile_specialization_control(artifact, 0, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(facts.suspend_conditional && facts.suspend == XR_XIR_EFFECT_UNKNOWN);
}

/* The instance can reuse a retained template after the caller releases
 * its handle. The row still belongs to the template's original ledger. */
static void checkpoint_retained_control(const XrXirArtifact *closed, uint32_t index) {
    XrXirProvenance evidence = *closed->module.provenance;
    XrXirArtifact source = *evidence.source;
    XrXirArtifact instance = *closed;
    instance.checked_effects = NULL;
    instance.module.provenance = &evidence;
    evidence.source = &source;
    XrXirFunctionEffects control = {0};
    CHECK(xr_xir_compile_specialization_control(&instance, index, &control) == XR_XIR_OK);
    CHECK(control.suspend == XR_XIR_EFFECT_MAY && !control.suspend_conditional);
    ++source.module.function_count;
    CHECK(xr_xir_compile_specialization_control(&instance, index, &control) == XR_XIR_BAD_STRUCTURE);
    CHECK(control.suspend == XR_XIR_EFFECT_MAY && !control.suspend_conditional);
    --source.module.function_count;
    source.evaluation_only = 1;
    CHECK(xr_xir_compile_specialization_control(&instance, index, &control) == XR_XIR_BAD_STAGE);
    CHECK(control.suspend == XR_XIR_EFFECT_MAY && !control.suspend_conditional);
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
    checkpoint_facts(source.checked, true);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    XrXirArtifact *checked = NULL, *closed = NULL;
    CHECK(xr_xir_compile_checked_read(&effect_context, packet.bytes, packet.length, &checked, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    checkpoint_facts(checked, false);
    CHECK(xr_xir_compile_specialize(checked, &closed, NULL, NULL) == XR_XIR_OK);
    uint32_t generic = root_find(xr_xir_compile_artifact_module(checked), "generic");
    xr_xir_compile_artifact_free(checked);
    checkpoint_facts(closed, false);
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    bool found = false;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        uint32_t origin = UINT32_MAX;
        CHECK(xr_xir_compile_specialization_origin(closed, i, &origin) == XR_XIR_OK);
        if (origin != generic) continue;
        XrXirFunctionEffects facts = {0};
        CHECK(xr_xir_compile_specialization_control(closed, i, &facts) == XR_XIR_OK);
        CHECK(facts.suspend == XR_XIR_EFFECT_MAY && !facts.suspend_conditional);
        checkpoint_retained_control(closed, i);
        found = true;
    }
    CHECK(found);
    xr_xir_compile_artifact_free(closed);
    effect_mark_check(before);
}
