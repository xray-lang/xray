/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_execution_runs.inc.c - Closures that a call may run inside its callees
 *
 * KEY CONCEPT:
 *   An unknown function may run every function it is given, and as often as it
 *   likes. Following such a function value outwards through the parameters of
 *   the callers ends at the call in the frame that built the closure. That frame
 *   owns what the closure captured, so the effect of the run belongs there.
 */
typedef struct ExecutionRunVisit {
    const XirExecutionOwner *owner;
    XirExecutionVisitor visit;
    void *context;
    XirExecutionSite call;
    ExecutionEntryIndex entries;
} ExecutionRunVisit;

static bool execution_run_callable(const EffectCheckedRoots *roots, XrXirType type) {
    const XrXirTypes *types = xir_execution_types(roots);
    return xr_xir_type_is_callable(types, type) && !xr_xir_type_is_c_callable(types, type);
}

/* Whether a closure captures a variable that holds a function. Only such a
 * variable may hold a parameter that must not escape: any other place that holds
 * functions takes only those that may be stored. */
static bool execution_captures_function_cell(const EffectCheckedRoots *roots) {
    for (uint32_t c = 0; c < roots->calls; ++c) {
        const EffectCheckCall *call = &roots->call[c];
        if (call->protocol != 1)
            continue;
        for (uint32_t p = 0; p < call->count; ++p) {
            const EffectCheckNode *node = &roots->node[roots->argument[call->first + p]];
            if (node->cell && execution_run_callable(roots, node->payload))
                return true;
        }
    }
    return false;
}

static XrXirStatus execution_run_capture(void *context, const XirExecutionSite *capture) {
    ExecutionRunVisit *run = context;
    const EffectCheckedRoots *roots = run->owner;
    if (capture->kind != XIR_EXECUTION_CALL || capture->protocol != 1)
        return XR_XIR_OK;
    if (capture->target >= roots->functions || capture->index >= roots->calls)
        return XR_XIR_BAD_STRUCTURE;
    const EffectCheckFunction *callee = &roots->function[capture->target];
    const EffectCheckCall *binding = &roots->call[capture->index];
    bool holds = false;
    for (uint32_t p = 0; p < binding->count; ++p) {
        const EffectCheckNode *node = &roots->node[roots->argument[binding->first + p]];
        holds |= execution_run_callable(roots, node->cell ? node->payload : node->type);
    }
    if (!holds || binding->count != callee->capture_count)
        return XR_XIR_OK;
    XirExecutionSite site = run->call;
    if (capture->entry_caller != UINT32_MAX) {
        XirStorageFlowView view = {0};
        XrXirStatus status = xir_storage_flow_view(roots->storage, &view);
        if (status != XR_XIR_OK)
            return status;
        if (capture->entry_caller >= view.application_count)
            return XR_XIR_BAD_STRUCTURE;
        XirStorageApplication app = view.applications[capture->entry_caller];
        /* A closure inside another one runs during the same call. */
        site.index = app.site;
        site.parent_kind = app.kind == XIR_EXECUTION_PASSED_RUN ? app.parent_kind : app.kind;
        site.function = app.function;
        site.instruction = app.instruction;
        site.block = app.block;
        site.caller_instance = app.caller_instance;
        site.environment = app.environment;
        site.order = app.order;
        site.port = app.port;
    } else
        site.parent_kind = site.kind;
    site.kind = XIR_EXECUTION_PASSED_RUN;
    site.target = capture->target;
    site.declaration = capture->declaration;
    site.reference = capture->index;
    site.capture_environment = capture->environment;
    site.argument_count = site.capture_count = callee->capture_count;
    site.output_function = site.output_value = UINT32_MAX;
    site.receiver_function = site.receiver_value = UINT32_MAX;
    site.callback_parameter = site.entry_context = site.entry_caller = UINT32_MAX;
    site.native_callable = 0;
    site.remainder = 0;
    site.unresolved = site.invocation_contract = false;
    site.protocol = 2;
    return run->visit(run->context, &site);
}

static XrXirStatus execution_run_value(ExecutionRunVisit *run, uint32_t function, uint32_t value) {
    bool complete = false;
    uint32_t remainder = 0;
    return execution_visit_origins(
        run->owner, function, value, XIR_EXECUTION_CURRENT_ENVIRONMENT, execution_run_capture, run,
        &complete, &remainder,
        (ExecutionOriginRequest) {.kind = EXECUTION_ORIGINS_PASSED_RUN, .entries = &run->entries});
}

static XrXirStatus execution_run_call(void *context, const XirExecutionSite *parent) {
    ExecutionRunVisit *run = context;
    const EffectCheckedRoots *roots = run->owner;
    if (!parent->unresolved && !parent->native_callable)
        return XR_XIR_OK;
    if (parent->unresolved &&
        !(parent->remainder & (XIR_EXECUTION_REMAINDER_PARAMETER | XIR_EXECUTION_REMAINDER_OPAQUE)))
        return XR_XIR_OK;
    run->call = *parent;
    XrXirStatus status = XR_XIR_OK;
    if (parent->kind == XIR_EXECUTION_PENDING &&
        roots->pending[parent->index].kind == EFFECT_CHECK_HIGHER_ORDER) {
        uint32_t receiver = roots->pending[parent->index].receiver;
        uint32_t function = roots->node[receiver].function;
        status = execution_run_value(run, function, receiver - roots->function[function].first);
    }
    for (uint32_t p = 0; p < parent->argument_count && status == XR_XIR_OK; ++p) {
        XirExecutionArgument actual = {0};
        status = xir_execution_argument(run->owner, parent, p, &actual);
        if (status == XR_XIR_UNRESOLVED) {
            status = XR_XIR_OK;
            continue;
        }
        if (status != XR_XIR_OK || actual.cell || !execution_run_callable(roots, actual.type))
            continue;
        status = execution_run_value(
            run, actual.function == parent->function ? parent->caller_instance : actual.function,
            actual.value);
    }
    return status;
}

XR_FUNC XrXirStatus xir_execution_visit_passed_runs(const XirExecutionOwner *owner,
                                                    XirExecutionVisitor visit, void *context) {
    if (!owner || !visit)
        return XR_XIR_BAD_STRUCTURE;
    if (!owner->storage || !execution_captures_function_cell(owner))
        return XR_XIR_OK;
    ExecutionRunVisit run = {
        .owner = owner, .visit = visit, .context = context, .entries = {.passed_runs = true}};
    XrXirStatus status = xir_execution_visit_calls(owner, execution_run_call, &run);
    xr_compile_resources_free(run.entries.incoming);
    xr_compile_resources_free(run.entries.next_application);
    return status;
}
