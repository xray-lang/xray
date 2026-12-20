/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_host_cancel_cases.h - Synchronous cancellation through Checked control summaries
 */
static void host_cancel_facts(const XrXirArtifact *artifact) {
    static const struct { const char *name; bool polls; } cases[] = {
        {"pollTask",true}, {"callPollTask",true}, {"cleanupPollTask",true},
        {"indirectPollTask",true}, {"dormantPollTask",false},
        {"pollHost",true}, {"pure",false}, {"invoke",true}, {"ignore",false},
        {"dormant",false}, {"indirect",true}, {"knownPure",false}, {"knownHost",true},
        {"overwritePure",false}, {"overwriteHost",true}, {"referenceOnly",false},
        {"closedPure",false}, {"closedHost",true}, {"mutablePure",false}, {"mutableHost",true},
        {"cleanupPure",false}, {"cleanupHost",true},
        {"captured",true}, {"duringCleanup",true}, {"fallback",false}, {"omitted",true},
        {"supplied",false}, {"instantiated",true}, {"listed",true}, {"readDir",true},
        {"_names",true}, {"__dirOpen",true}, {"__dirNext",true}, {"__dirClose",true},
        {"__fileRead",false}, {"__fileOpen",false}, {"__getcwd",false}
    };
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    XrXirFunctionEffects facts = {0};
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        uint32_t index = root_find(module, cases[i].name);
        CHECK(xr_xir_compile_specialization_control(artifact, index, &facts) == XR_XIR_OK);
        if (facts.sync_cancel != cases[i].polls)
            fprintf(stderr, "synchronous cancellation mismatch for %s\n", cases[i].name);
        /* Listing a directory reports a host refusal as an error. */
        bool refuses = !strcmp(cases[i].name, "readDir") || !strcmp(cases[i].name, "_names");
        CHECK(facts.sync_cancel == cases[i].polls && facts.suspend == XR_XIR_EFFECT_NONE &&
            !facts.suspend_conditional &&
            facts.throws == (refuses ? XR_XIR_EFFECT_MAY : XR_XIR_EFFECT_NONE));
    }
    facts = (XrXirFunctionEffects){XR_XIR_EFFECT_UNKNOWN, XR_XIR_EFFECT_MAY, true, true};
    CHECK(xr_xir_compile_specialization_control(artifact, module->function_count, &facts) == XR_XIR_BAD_VALUE);
    CHECK(facts.sync_cancel && facts.suspend_conditional && facts.suspend == XR_XIR_EFFECT_UNKNOWN &&
        facts.throws == XR_XIR_EFFECT_MAY);
}

static void host_cancel_native_cases(void) {
    static const uint32_t polls[] = {
        XR_NATIVE_CALLABLE_OS_SYSTEM_USERNAME, XR_NATIVE_CALLABLE_OS_SYSTEM_HOMEDIR,
        XR_NATIVE_CALLABLE_OS_SETENV, XR_NATIVE_CALLABLE_OS_UNSETENV, XR_NATIVE_CALLABLE_OS_ENVIRON_BLOCK,
        XR_NATIVE_CALLABLE_OS_FREE_MEMORY, XR_NATIVE_CALLABLE_OS_PPID, XR_NATIVE_CALLABLE_OS_LOADAVG,
        XR_NATIVE_CALLABLE_OS_KILL, XR_NATIVE_CALLABLE_NET_LISTEN_FD, XR_NATIVE_CALLABLE_IO_CHDIR,
        XR_NATIVE_CALLABLE_IO_CHMOD, XR_NATIVE_CALLABLE_IO_MKDIR, XR_NATIVE_CALLABLE_IO_RMDIR,
        XR_NATIVE_CALLABLE_IO_UTIME_NOW, XR_NATIVE_CALLABLE_IO_RENAME, XR_NATIVE_CALLABLE_IO_REMOVE,
        XR_NATIVE_CALLABLE_IO_SYMLINK, XR_NATIVE_CALLABLE_IO_READLINK, XR_NATIVE_CALLABLE_IO_REALPATH,
        XR_NATIVE_CALLABLE_IO_STAT, XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR, XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE,
        XR_NATIVE_CALLABLE_OS_EXEC_SHELL_SPAWN, XR_NATIVE_CALLABLE_SYS_PROCESS_SPAWN,
        XR_NATIVE_CALLABLE_SYS_PROCESS_TRY_WAIT, XR_NATIVE_CALLABLE_SYS_PROCESS_KILL,
        XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN, XR_NATIVE_CALLABLE_SYS_PIPE_OPEN,
        XR_NATIVE_CALLABLE_SYS_PIPE_READ, XR_NATIVE_CALLABLE_SYS_PIPE_WRITE
    };
    static const uint32_t unpolled[] = {
        XR_NATIVE_CALLABLE_OS_GETENV, XR_NATIVE_CALLABLE_OS_GETPID, XR_NATIVE_CALLABLE_OS_TOTAL_MEMORY,
        XR_NATIVE_CALLABLE_OS_UPTIME, XR_NATIVE_CALLABLE_OS_UID, XR_NATIVE_CALLABLE_OS_GID,
        XR_NATIVE_CALLABLE_OS_HOSTNAME, XR_NATIVE_CALLABLE_SYS_PIPE_CLOSE,
        XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE, XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE_WRITE,
        XR_NATIVE_CALLABLE_IO_FILE_WRITE, XR_NATIVE_CALLABLE_IO_FILE_CLOSE,
        XR_NATIVE_CALLABLE_SYS_ON_SIGNAL, XR_NATIVE_CALLABLE_SYS_ONCE_ACQUIRE, XR_NATIVE_CALLABLE_NET_ACCEPT
    };
    for (size_t i = 0; i < sizeof(polls) / sizeof(*polls); ++i) CHECK(xr_native_host_may_cancel(polls[i]));
    for (size_t i = 0; i < sizeof(unpolled) / sizeof(*unpolled); ++i) CHECK(!xr_native_host_may_cancel(unpolled[i]));
}

static void host_cancel_cases(void) {
    host_cancel_native_cases();
    EffectMark before = effect_mark();
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(effect_context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, XR_ROOT_EFFECT_FIXTURES};
    XrXirSourceRequest request = {session, XR_ROOT_EFFECT_FIXTURES "/host_cancel.xr", &authority,
        &effect_context, XR_ROOT_EFFECT_STDLIB, NULL, XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    XrXirSourceResult source = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check(&request, &source, &diagnostic, NULL);
    if (status != XR_XIR_OK) fprintf(stderr, "host control %u: %s\n", (unsigned)status, diagnostic.message);
    CHECK(status == XR_XIR_OK);
    xr_compile_session_free(session);
    host_cancel_facts(source.checked);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    XrXirArtifact *checked = NULL, *closed = NULL;
    CHECK(xr_xir_compile_checked_read(&effect_context, packet.bytes, packet.length, &checked, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    host_cancel_facts(checked);
    CHECK(xr_xir_compile_specialize(checked, &closed, NULL, NULL) == XR_XIR_OK);
    uint32_t generic = root_find(xr_xir_compile_artifact_module(checked), "generic");
    xr_xir_compile_artifact_free(checked);
    host_cancel_facts(closed);
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    bool found = false;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        uint32_t origin = UINT32_MAX;
        CHECK(xr_xir_compile_specialization_origin(closed, i, &origin) == XR_XIR_OK);
        if (origin != generic) continue;
        XrXirFunctionEffects facts = {0};
        CHECK(xr_xir_compile_specialization_control(closed, i, &facts) == XR_XIR_OK);
        CHECK(facts.sync_cancel && facts.suspend == XR_XIR_EFFECT_NONE && !facts.suspend_conditional);
        found = true;
    }
    CHECK(found);
    xr_xir_compile_artifact_free(closed);
    effect_mark_check(before);
}
