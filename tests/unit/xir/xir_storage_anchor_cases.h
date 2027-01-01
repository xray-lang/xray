/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Check normal storage versions and growth, independently of wall time. */
typedef struct AnchorCancel {
    size_t polls, stop;
} AnchorCancel;

static bool anchor_cancel(const void *context) {
    AnchorCancel *cancel = (AnchorCancel *)context;
    return ++cancel->polls == cancel->stop;
}

static void storage_anchor_cancellation(const XrXirModule *module, const XirExecutionOwner *execution) {
    EffectMark baseline = effect_mark();
    size_t polls = 0;
    for (size_t stop = 0; stop <= polls; stop = fault_point_next(stop, polls + 1)) {
        AnchorCancel cancel = {0, stop};
        XrCompileRequestOptions options = {.cancel_poll=anchor_cancel, .cancel_context=&cancel};
        XrCompileRequestControl control = {0};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        XirStorageFlow *flow = NULL;
        XrXirStatus status = xir_storage_flow_new(&effect_context, module, execution, &control, &flow);
        for (uint32_t f = 0; status == XR_XIR_OK && f < module->function_count; ++f) {
            const XrXirFunction *body = &module->functions[f];
            for (uint32_t i = 0; status == XR_XIR_OK && i < body->instruction_count; ++i)
                status = xir_storage_flow_observe(flow, f, i, &body->instructions[i]);
        }
        if (status == XR_XIR_OK) status = xir_storage_flow_finish_local(flow);
        CHECK(status == (stop ? XR_XIR_CANCELLED : XR_XIR_OK));
        if (!stop) { polls = cancel.polls; CHECK(polls > 0); }
        xir_storage_flow_free(flow);
        effect_mark_check(baseline);
    }
}

static uint32_t storage_anchor_work(uint32_t pairs, const char *pair, bool writes) {
    EffectMark baseline = effect_mark();
    static const char prefix[] =
        "fn leaf()->i64{return 1}\n"
        "fn affine(x:i64)->i64{return (x+1)*3-2}\n"
        "fn floating(x:f64)->f64{return (x+1.0)*3.0-2.0}\n"
        "fn widen(x:i32)->i64{return x as i64}\n"
        "fn truncate(x:f64)->i64{return x as i64}\n"
        "struct Box{value:i64 init(v:i64){this.value=v}}\n"
        "var state:i64=0\n"
        "fn mutate(x:i64)->i64{state+=1;return (x+1)*3-2}\n"
        "fn convertAndWrite(x:i32)->i64{state+=1;return x as i64}\n"
        "fn writer()->i64{state=42;return 1}\n"
        "fn reader()->i64{return state}\n"
        "fn nested()->i64{const action=writer;return action()}\n"
        "fn through(v:ref i64)->i64{v=22;return 1}\n"
        "fn relay(v:ref i64)->i64{return through(ref v)}\n"
        "var sum:i64=0\n"
        "{var kept:i64=1\nkept+=1\nsum+=kept}\n";
    size_t pair_size = strlen(pair);
    static const char tail[] =
        "sum+=writer()\nsum+=reader()\nsum+=nested()\nsum+=through(ref state)\nsum+=relay(ref state)\n"
        "sum+=mutate(2)\nsum+=convertAndWrite(2)\nsum+=leaf()\nif (state>0) {sum+=leaf()}\nprint(sum)\nprint(state)\n";
    char source[8192];
    CHECK(sizeof(prefix) + pairs * pair_size + sizeof(tail) <= sizeof(source));
    memcpy(source, prefix, sizeof(prefix) - 1);
    size_t used = sizeof(prefix) - 1;
    for (uint32_t i = 0; i < pairs; ++i) {
        memcpy(source + used, pair, pair_size);
        used += pair_size;
    }
    memcpy(source + used, tail, sizeof(tail));
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(effect_context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, XR_ROOT_EFFECT_FIXTURES};
    XrXirSourceRequest request = {session, XR_ROOT_EFFECT_FIXTURES "/call_anchor.xr", &authority, &effect_context,
        NULL, NULL, XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    XrXirSourceText text = {"call_anchor.xr", source, used + sizeof(tail) - 1};
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    CHECK(xr_xir_compile_source_check_text(&request, &text, &result, &diagnostic, NULL) == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(result.checked);
    XirEffectInput input = {module, result.checked->construction, NULL};
    XrXirEffects *prepared = NULL;
    CHECK(xir_effects_prepare_verified_input(&effect_context, input, NULL, &prepared, NULL) == XR_XIR_OK);
    if (pairs == 64) storage_anchor_cancellation(module, prepared->checked_roots);
    XirStorageFlow *storage = prepared->checked_roots->storage;
    const XrXirDeclarations *d = module->declarations;
    uint32_t owner = d->modules[d->root_module].initializer;
    const XrXirFunction *body = &module->functions[owner];
    uint32_t calls = 0, handle = UINT32_MAX, kept = UINT32_MAX, last = UINT32_MAX;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        if (op->op == XR_XIR_SLOT_PLACE && handle == UINT32_MAX) handle = body->parameter_count + i;
        if (op->op == XR_XIR_LOCAL_NEW && kept == UINT32_MAX) kept = body->parameter_count + i;
        if (op->op != XR_XIR_CALL) continue;
        CHECK(handle != UINT32_MAX && i + 1 < body->instruction_count);
        uint32_t before, after;
        CHECK(xir_storage_flow_contents_at(storage, owner, i, handle, XIR_STORAGE_BEFORE, &before) == XR_XIR_OK);
        CHECK(xir_storage_flow_contents_at(storage, owner, i + 1, handle, XIR_STORAGE_BEFORE, &after) == XR_XIR_OK);
        /* A module write or read, an indirect call, a Cell write, a forwarded
         * ref and scalar operations with hidden writes all remain barriers. */
        uint32_t last_barrier = 2 * pairs + 6;
        CHECK((before == after) == ((!writes && calls < 2 * pairs) || calls > last_barrier));
        if (calls == last_barrier + 1) CHECK(before == last);
        if (calls == last_barrier + 2) CHECK(before != last); /* next block */
        last = after;
        if (!calls) {
            CHECK(kept != UINT32_MAX);
            XirStorageObservation old = {owner, i, XIR_STORAGE_BEFORE,
                {owner, kept, XIR_EXECUTION_CURRENT_ENVIRONMENT}, XIR_STORAGE_HISTORICAL};
            uint32_t old_before, old_after, exposed_before, exposed_after;
            CHECK(xir_storage_flow_reference(storage, &old, &old_before, &exposed_before) == XR_XIR_OK);
            ++old.instruction;
            CHECK(xir_storage_flow_reference(storage, &old, &old_after, &exposed_after) == XR_XIR_OK);
            CHECK(old_before != old_after && exposed_before != exposed_after);
        }
        ++calls;
    }
    CHECK(calls == 2 * pairs + 9);
    XirStorageFlowView view = {0};
    CHECK(xir_storage_flow_seal(storage, &view) == XR_XIR_OK);
    uint32_t outcomes[3] = {0};
    for (uint32_t i = 0; i < view.application_count; ++i) {
        XirStorageApplication app = view.applications[i];
        if (app.function == owner && app.kind == XIR_EXECUTION_CALL && !app.context_only) {
            CHECK((unsigned)app.outcome < 3);
            ++outcomes[app.outcome];
        }
    }
    CHECK(outcomes[0] == calls && outcomes[1] == calls && outcomes[2] == calls);
    XirStorageFlowFunction row = view.functions[owner];
    uint32_t work = row.value_count - row.physical_values + row.flow_count + row.exposure_flow_count;
    xr_xir_compile_effects_free(prepared);
    xr_xir_compile_source_result_free(&result);
    xr_compile_session_free(session);
    effect_mark_check(baseline);
    return work;
}

static void storage_anchor_cases(void) {
    static const struct { const char *name, *pair; bool writes; } cases[] = {
        {"constructor", "sum+=leaf()\nsum+=Box(1).value\n", false},
        {"arithmetic", "sum+=affine(2)\nsum+=(floating(2.0) as i64)\n", false},
        {"conversion", "sum+=widen(2)\nsum+=truncate(2.0)\n", false},
        {"module writes", "sum+=convertAndWrite(2)\nsum+=mutate(2)\n", true},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint32_t small = storage_anchor_work(16, cases[i].pair, cases[i].writes);
        uint32_t large = storage_anchor_work(64, cases[i].pair, cases[i].writes);
        CHECK(small && large > small && large <= 4 * small);
        printf("storage anchors (%s): 16/64 pairs, %u/%u auxiliary values and edges PASS\n",
            cases[i].name, small, large);
    }
}
