/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_c_faults.c - Unpublished failures and the real C output ICE boundary
 */
#include "lir/xlir_builder.h"
#include "lir/xlir_c.h"
#include "lir/xlir_map.h"
#include "lir/xi_cgen_verify_output.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#include "os/os_time.h"
#include "../unit/xir/xir_sdk_resource_test.h"
static bool clock_override, clock_at_publication;
static uint64_t clock_now, publication_clock;
static uint64_t request_clock(void) {
    return clock_override ? clock_now : xr_time_monotonic_ns();
}
#define xr_time_monotonic_ns request_clock
#include "base/xcompile_request.c"
#undef xr_time_monotonic_ns
static bool fail_workspace, fail_text, fail_divisors, corrupt_text, injected;
static unsigned divisor_attempt, failed_divisor_attempt;
static bool *cancel_at_publication;
static XrCompileResourceStatus workspace_allocate(XrCompileResources *r, size_t n, void **out) {
    if (fail_workspace && !injected) {
        injected = true;
        return XR_COMPILE_RESOURCE_OUT_OF_MEMORY;
    }
    return xr_compile_resources_alloc(r, n, out);
}
static XrCompileResourceStatus facts_allocate(XrCompileResources *r, size_t n, size_t size, void **out) {
    /* The closure seen set is first; the new per-function facts are next. */
    if (fail_divisors && size == 1 && n == 4 &&
        ++divisor_attempt == failed_divisor_attempt) {
        injected = true;
        return XR_COMPILE_RESOURCE_OUT_OF_MEMORY;
    }
    return xr_compile_resources_calloc(r, n, size, out);
}
static XrCompileResourceStatus text_resize(XrCompileResources *r, void **out, size_t n) {
    if (fail_text && !injected) {
        injected = true;
        return XR_COMPILE_RESOURCE_OUT_OF_MEMORY;
    }
    return xr_compile_resources_resize(r, out, n);
}
static XiCgenVerifyStatus publication_verify(XrCompileResources *r, const char *text, size_t length,
                                              const char *name) {
    if (clock_at_publication)
        clock_now = publication_clock;
    if (cancel_at_publication)
        *cancel_at_publication = true;
    if (corrupt_text) {
        static const char invalid[] = "int xray_lir_entry(void) {\n    return v9;\n}\n";
        return xr_compile_cgen_verify_output_or_ice(r, invalid, sizeof(invalid) - 1, name);
    }
    return xr_compile_cgen_verify_output_or_ice(r, text, length, name);
}
static size_t callable_checks;
static bool counted_accepts(const XrLirModule *m, XrLirType expected, XrLirType actual) {
    ++callable_checks;
    return xr_lir_callable_accepts(m, expected, actual);
}
#define xr_lir_callable_accepts counted_accepts
#define xr_compile_resources_calloc facts_allocate
#define xr_compile_resources_alloc workspace_allocate
#define xr_compile_resources_resize text_resize
#define xr_compile_cgen_verify_output_or_ice publication_verify
#include "lir/xlir_c.c"
#undef xr_lir_callable_accepts
#undef xr_compile_resources_calloc
#undef xr_compile_resources_alloc
#undef xr_compile_resources_resize
#undef xr_compile_cgen_verify_output_or_ice
#define OK(c) CHECK((c) == XR_LIR_OK)

static bool cancel_now(const void *context) { return *(const bool *) context; }

static void refusal(XrLirCRequest *request, XrLirCStatus expected) {
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic;
    uint64_t held = sdk_stats(request->resources).held_bytes;
    XrLirCStatus actual = xr_lir_emit_c(request, &output, &diagnostic);
    if (actual != expected)
        fprintf(stderr,"C refusal expected=%u actual=%u: %s\n",(unsigned)expected,(unsigned)actual,diagnostic.message);
    CHECK(actual == expected);
    CHECK(!output.bytes && !output.length && !output.entry_result);
    if (diagnostic.status != expected || sdk_stats(request->resources).held_bytes != held)
        fprintf(stderr, "C refusal expected=%u actual=%u held=%llu prior=%llu allocation=%zu: %s\n",
            (unsigned)expected, (unsigned)diagnostic.status, (unsigned long long)sdk_stats(request->resources).held_bytes,
            (unsigned long long)held, runtime_attempts, diagnostic.message);
    CHECK(diagnostic.status == expected && sdk_stats(request->resources).held_bytes == held);
}
static void control_boundaries(XrLirCRequest *request) {
    bool cancelled = true;
    XrCompileRequestOptions options = {cancel_now, &cancelled, XR_COMPILE_DEADLINE_NONE, 0};
    {
        XrCompileRequestControl control = {0};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        request->control = &control;
        refusal(request, XR_LIR_C_CANCELLED);
        CHECK(control.status == XR_COMPILE_RESOURCE_CANCELLED);
        request->control = NULL;
    }
    {
        XrCompileRequestControl control = {0};
        cancelled = false; cancel_at_publication = &cancelled;
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        request->control = &control;
        refusal(request, XR_LIR_C_CANCELLED);
        CHECK(cancelled && control.status == XR_COMPILE_RESOURCE_CANCELLED);
        cancel_at_publication = NULL; request->control = NULL;
    }
    options = (XrCompileRequestOptions){NULL, NULL, XR_COMPILE_DEADLINE_AFTER, 0};
    {
        XrCompileRequestControl control = {0};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        request->control = &control;
        size_t attempts = runtime_attempts;
        refusal(request, XR_LIR_C_DEADLINE);
        CHECK(runtime_attempts == attempts && control.status == XR_COMPILE_RESOURCE_DEADLINE);
        request->control = NULL;
    }
    clock_override = true;
    options.timeout_ns = 5;
    {
        XrCompileRequestControl control = {0};
        clock_now = 1000;
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        CHECK(control.deadline_ns == 1005);
        request->control = &control;
        clock_at_publication = true; publication_clock = control.deadline_ns;
        refusal(request, XR_LIR_C_DEADLINE);
        CHECK(control.deadline_ns == 1005 && control.status == XR_COMPILE_RESOURCE_DEADLINE);
        clock_at_publication = false; request->control = NULL;
    }
    {
        XrCompileRequestControl control = {0};
        clock_now = 0;
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_CLOCK_FAILURE);
        CHECK(!control.initialized && !control.has_deadline && !control.deadline_ns);
        clock_now = 1000;
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        request->control = &control;
        clock_at_publication = true; publication_clock = 0;
        refusal(request, XR_LIR_C_CLOCK_FAILURE);
        CHECK(control.status == XR_COMPILE_RESOURCE_CLOCK_FAILURE);
        clock_at_publication = false; request->control = NULL;
    }
    {
        XrCompileRequestControl control = {0};
        clock_now = UINT64_MAX - 2;
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OVERFLOW);
        CHECK(!control.initialized && !control.deadline_ns);
    }
    clock_override = false;
    void *overflow = NULL;
    LirC c = {.request = request};
    CHECK(!c_resource(&c, xr_compile_resources_calloc(request->resources, SIZE_MAX, 2, &overflow)));
    CHECK(c.status == XR_LIR_C_OVERFLOW && !overflow);
    puts("real request cancellation, final publication deadline/clock failure, absolute deadline and overflow PASS");
}
static XrLirCOutput memory_boundaries(XrLirCRequest *request) {
    XrLirCOutput output = {0};
    XrCompileResources *original = request->resources;
    uint64_t baseline = sdk_stats(original).held_bytes;
    runtime_attempts = 0;
    CHECK(xr_lir_emit_c(request, &output, NULL) == XR_LIR_C_OK);
    size_t sites = runtime_attempts;
    XrCompileResourceStats measured = sdk_stats(original);
    CHECK(sites && measured.peak_bytes > baseline);
    xr_lir_c_output_free(&output);
    CHECK(sdk_stats(original).held_bytes == baseline);
    for (size_t i = 0; i < sites; ++i) {
        runtime_attempts = 0; runtime_fail_at = i;
        refusal(request, XR_LIR_C_OUT_OF_MEMORY);
        CHECK(runtime_attempts > i);
        runtime_fail_at = SIZE_MAX;
    }
    CHECK(measured.peak_bytes > 0 && measured.peak_bytes < UINT64_MAX);
    for (int adjustment = -1; adjustment <= 1; ++adjustment) {
        uint64_t limit = measured.peak_bytes;
        if (adjustment < 0) --limit;
        if (adjustment > 0) ++limit;
        XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_FINITE, limit, true};
        XrCompileResources *finite = sdk_ledger(&limits);
        request->resources = finite;
        if (adjustment < 0) refusal(request, XR_LIR_C_MEMORY_LIMIT);
        else {
            CHECK(xr_lir_emit_c(request, &output, NULL) == XR_LIR_C_OK);
            xr_lir_c_output_free(&output);
        }
        xr_compile_resources_release(finite);
    }
    request->resources = original;
    bool *context = xr_malloc(sizeof(*context)); CHECK(context); *context = false;
    XrCompileRequestControl *control = xr_calloc(1, sizeof(*control)); CHECK(control);
    XrCompileRequestOptions options = {cancel_now, context, XR_COMPILE_DEADLINE_NONE, 0};
    CHECK(xr_compile_request_control_init(&options, control) == XR_COMPILE_RESOURCE_OK);
    request->control = control;
    CHECK(xr_lir_emit_c(request, &output, NULL) == XR_LIR_C_OK);
    memset(control, 0xa5, sizeof(*control)); memset(context, 0xa5, sizeof(*context));
    xr_free(control); xr_free(context); request->control = NULL;
    printf("actual C controlled allocator OOM sites=%zu; held peak=%llu minus1/exact/plus1 PASS\n",
        sites, (unsigned long long)measured.peak_bytes);
    return output;
}
#include "lir_record_fixture.h"
static void record_memory_boundaries(void) {
    XrLirFunction root = {0};
    XrLirModule *module = record_fixture(&root);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrCompileResources *resources = sdk_ledger(&limits);
    XrLirCRequest request = {module, root, resources, "record-publication-fault", NULL};
    uint64_t held = sdk_stats(resources).held_bytes;
    XrLirCOutput output = memory_boundaries(&request);
    xr_lir_module_destroy(module);
    CHECK(!strstr(output.bytes, "xrt_boxed_new") && !strstr(output.bytes, "xrt_boxed_field"));
    xr_lir_c_output_free(&output);
    CHECK(sdk_stats(resources).held_bytes == held);
    xr_compile_resources_release(resources);
}
/* A named invoke has a destination for either a returned owner or an
 * erased error. Exercise the admission decision before roles are closed. */
static void declared_payload_step(void) {
    XrLirBlockData block = {.instruction_count=1};
    XrLirFunctionData functions[] = {
        {.result=XR_LIR_UNIT, .may_suspend=true},
        {.result=XR_LIR_STRING, .error=XR_LIR_ERASED_ERROR, .may_error=true, .may_suspend=true,
            .blocks=&block, .block_count=1},
        {.result=XR_LIR_UNIT}};
    XrLirModule module = {.functions=functions, .function_count=3};
    XrLirCRequest request = {.module=&module, .entry={&module, 3}};
    uint32_t roles[3] = {0};
    LirC c = {.request=&request, .function={&module, 1}, .seen=roles, .direct_step_calls=true};
    XrLirInstructionView invoke = {.op=XR_LIR_INVOKE, .callee=2};
    XrLirFunctionData *target = &functions[1];
    c_admit_step_successor(&c, &invoke, target);
    CHECK(c.direct_step_calls && c.step_successor);
    roles[1] = LIR_C_TASK_BODY | LIR_C_CALLED_BY_NAME;
    CHECK(c_step_invoke_callee(&c, 2) && c_direct_payload_error_step(&c, 2));
    roles[1] |= LIR_C_TASK_WORKER;
    CHECK(c_step_invoke_callee(&c, 2) && c_direct_payload_error_step(&c, 2));
    /* A cycle of upper bounds cannot establish a physical wait. */
    roles[1] = LIR_C_SCANNED;
    c.step_successor = false;
    c_admit_step_successor(&c, &invoke, target);
    CHECK(!c.step_successor);
    roles[1] = 0;
    functions[0].initializer_module = 1;
    c_admit_step_successor(&c, &invoke, target);
    CHECK(!c.direct_step_calls && !c.step_successor);
    functions[0].initializer_module = 0;
    c.direct_step_calls = true;
    target->suspend_conditional = true;
    c_admit_step_successor(&c, &invoke, target);
    CHECK(!c.direct_step_calls && !c.step_successor);
    target->suspend_conditional = false;
    target->closure.callable = XR_LIR_TYPE_COUNT;
    c.direct_step_calls = true;
    c_admit_step_successor(&c, &invoke, target);
    CHECK(!c.direct_step_calls && !c.step_successor);
    target->closure.callable = 0;
    uint32_t result = 1;
    XrLirInstructionData tail[] = {
        {.view={.op=XR_LIR_CALL, .result=1}},
        {.view={.op=XR_LIR_RET, .operands=&result, .operand_count=1}}};
    block.instructions = tail;
    block.instruction_count = 2;
    c.direct_step_calls = true;
    c_admit_step_successor(&c, &invoke, target);
    CHECK(!c.direct_step_calls && !c.step_successor);
    target->block_count = 0;
    c.direct_step_calls = true;
    c_admit_step_successor(&c, &invoke, target);
    CHECK(!c.direct_step_calls && !c.step_successor);
}

/* A known wait in the producer proves nothing about its creator. */
static void generator_creation_boundary(void) {
    XrLirFunctionData functions[] = {
        {.result=XR_LIR_TYPE_COUNT},
        {.result=XR_LIR_UNIT, .generator=XR_LIR_TYPE_COUNT, .may_suspend=true}};
    XrLirModule module = {.functions=functions, .function_count=2};
    XrLirCRequest request = {.module=&module, .entry={&module, 1}};
    uint32_t roles[] = {0, LIR_C_SCANNED | LIR_C_TASK_BODY};
    LirC c = {.request=&request, .function=request.entry, .seen=roles, .direct_step_calls=true};
    XrLirInstructionView create = {.op=XR_LIR_GENERATOR_NEW, .type=XR_LIR_TYPE_COUNT, .callee=2};
    c_admit_call_role(&c, &create);
    CHECK(c.direct_step_calls && !c.step_successor);
    CHECK(!(roles[0] & LIR_C_TASK_BODY) && (roles[1] & LIR_C_TASK_BODY));
    CHECK(!(roles[0] & LIR_C_CHECK_STEP_USES));
}

/* A worker owns its wait. A reference only promises the target's declared
 * bound, even when a previous use of the same target started a worker. */
static void task_use_boundary(void) {
    XrLirFunctionData functions[] = {{.result=XR_LIR_UNIT}, {.result=XR_LIR_UNIT}};
    XrLirModule module = {.functions=functions, .function_count=2};
    XrLirCRequest request = {.module=&module, .entry={&module, 1}};
    const XrLirOp ops[] = {XR_LIR_GO, XR_LIR_SCOPED_GO, XR_LIR_FUNCTION_REF, XR_LIR_INVOKE};
    for (uint32_t waits = 0; waits < 2; ++waits) {
        functions[1].may_suspend = waits != 0;
        uint32_t roles[2] = {0};
        LirC c = {.request=&request, .function=request.entry, .seen=roles};
        for (uint32_t i = 0; i < sizeof(ops) / sizeof(*ops); ++i) {
            bool starts = ops[i] == XR_LIR_GO || ops[i] == XR_LIR_SCOPED_GO;
            XrLirInstructionView use = {.op=ops[i], .callee=2,
                .bits=starts && waits ? XR_LIR_GO_MAY_SUSPEND : 0};
            c_admit_call_role(&c, &use);
            CHECK((!!(roles[0] & LIR_C_CHECK_STEP_USES)) == (waits && !starts));
            CHECK(roles[1] & LIR_C_LANDING_REQUIRED);
            roles[0] = 0;
        }
    }
}

/* The invoke precedes its target in admission order. The target becomes
 * a step only after visiting the call of a third function. */
static void late_invoke_boundary(void) {
    XrLirInstructionData invoke = {.view={.op=XR_LIR_INVOKE, .callee=2, .type=XR_LIR_UNIT}};
    XrLirInstructionData call = {.view={.op=XR_LIR_CALL, .callee=3, .type=XR_LIR_UNIT}};
    XrLirBlockData blocks[] = {{.instructions=&invoke, .instruction_count=1},
        {.instructions=&call, .instruction_count=1}};
    XrLirFunctionData functions[] = {
        {.result=XR_LIR_UNIT, .may_suspend=true, .blocks=blocks, .block_count=1},
        {.result=XR_LIR_UNIT, .may_suspend=true, .may_error=true, .blocks=blocks+1, .block_count=1},
        {.result=XR_LIR_UNIT, .may_suspend=true}};
    XrLirModule module = {.functions=functions, .function_count=3};
    XrLirCRequest request = {.module=&module, .entry={&module, 1}};
    uint32_t closure[] = {1, 2, 3};
    for (uint32_t valid = 0; valid < 2; ++valid) {
        functions[1].error = valid ? XR_LIR_ERASED_ERROR : XR_LIR_I64_CELL;
        uint32_t roles[] = {0, LIR_C_CALLED_BY_NAME, LIR_C_TASK_BODY | LIR_C_CALLED_BY_NAME};
        XrLirCDiagnostic diagnostic = {0};
        LirC c = {.request=&request, .diagnostic=&diagnostic, .function=request.entry, .seen=roles,
            .closure=closure, .closure_count=3, .tasks=true};
        c_admit_call_role(&c, &invoke.view);
        CHECK(roles[0] & LIR_C_CHECK_STEP_USES);
        c.function.id = 2;
        c_admit_call_role(&c, &call.view);
        c_task_calls(&c);
        CHECK(roles[1] & LIR_C_TASK_BODY);
        if (valid) {
            CHECK(c.status == XR_LIR_C_OK && c.direct_step_results);
            CHECK(!(roles[0] & LIR_C_CHECK_STEP_USES));
        } else {
            CHECK(c.status == XR_LIR_C_UNSUPPORTED && diagnostic.function == 1 &&
                diagnostic.block == 1 && diagnostic.instruction == 1);
        }
    }
}

/* A worker or producer can also be called by name or through a closure.
 * Only the latter uses can require another round of entry selection. */
static void called_wait_boundary(void) {
    XrLirCRequest request = {0};
    uint32_t closure[] = {1, 2, 3};
    uint32_t roles[] = {LIR_C_TASK_BODY | LIR_C_STEP_WORKER | LIR_C_NONROOT_USE | LIR_C_LANDING_REQUIRED,
        LIR_C_TASK_BODY | LIR_C_CALLED_BY_NAME | LIR_C_CALLED_FROM_ROOT,
        LIR_C_CALLED_BY_NAME | LIR_C_NONROOT_USE};
    LirC c = {.request=&request, .closure=closure, .closure_count=3, .seen=roles};
    CHECK(!c_has_called_wait(&c));
    roles[0] |= LIR_C_CALLED_BY_NAME;
    CHECK(c_has_called_wait(&c));
    roles[0] &= ~LIR_C_CALLED_BY_NAME;
    roles[1] |= LIR_C_LANDING_REQUIRED;
    CHECK(c_has_called_wait(&c));
    roles[1] &= ~LIR_C_LANDING_REQUIRED;
    roles[2] |= LIR_C_TASK_BODY;
    CHECK(c_has_called_wait(&c));
    roles[2] &= ~LIR_C_TASK_BODY;
    uint8_t used[] = {1, 0, 0};
    c.callable_used = used;
    CHECK(c_has_called_wait(&c));
}

/* A waiting sendable target can also supply an ordinary callback. The
 * first receiving type in module order selects the C union member. */
static size_t callable_step_checks(uint32_t unrelated, uint32_t references, bool strong_first) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType forms[2], unused;
    for (uint32_t i = 0; i < unrelated; ++i)
        OK(xr_lir_fixed_array_type(m, XR_LIR_I64, i + 1, &unused));
    for (uint32_t i = 0; i < 2; ++i) {
        uint32_t index = strong_first ? 1 - i : i;
        OK(xr_lir_callable_type(m, &(XrLirCallableType){.result=XR_LIR_UNIT,
            .flags=index ? XR_LIR_CALLABLE_SENDABLE : 0}, &forms[index]));
    }
    XrLirFunction target, root;
    XrLirBlock body, entry;
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="wait", .name_length=4,
        .result=XR_LIR_UNIT, .may_suspend=true}, &target));
    OK(xr_lir_set_closure_target(m, target, (XrLirClosureTarget){.callable=forms[1]}));
    OK(xr_lir_define_function(m, target));
    OK(xr_lir_add_block(m, target, NULL, 0, &body));
    OK(xr_lir_set_entry(m, target, body));
    OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
    const XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
    OK(xr_lir_set_terminator(m, body, &ret));
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="root", .name_length=4, .result=XR_LIR_UNIT}, &root));
    OK(xr_lir_define_function(m, root));
    OK(xr_lir_add_block(m, root, NULL, 0, &entry));
    OK(xr_lir_set_entry(m, root, entry));
    for (uint32_t i = 0; i < references; ++i) {
        XrLirValue value;
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_FUNCTION_REF,
            .type=forms[i % 2], .callee=target}, &value));
    }
    OK(xr_lir_set_terminator(m, entry, &ret));
    OK(xr_lir_module_finish(m, NULL));
    XrCompileResources *resources = sdk_ledger(&sdk_unlimited);
    uint64_t held = sdk_stats(resources).held_bytes;
    XrLirCRequest request = {m, root, resources, "step-forms.xr", NULL};
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic = {0};
    callable_checks = 0;
    CHECK(xr_lir_emit_c(&request, &output, &diagnostic) == XR_LIR_C_OK);
    char member[64];
    snprintf(member, sizeof(member), "{.k%u=xrl_step_thunk_%u}", forms[strong_first], target.id);
    CHECK(strstr(output.bytes, member));
    xr_lir_c_output_free(&output);
    CHECK(sdk_stats(resources).held_bytes == held);
    xr_compile_resources_release(resources);
    xr_lir_module_destroy(m);
    return callable_checks;
}
static void callable_step_boundaries(void) {
    size_t one = callable_step_checks(0, 1, true);
    size_t types = callable_step_checks(64, 1, true);
    size_t repeated = callable_step_checks(64, 32, false);
    printf("Callable checks with one reference, unrelated types, repeated references: %zu %zu %zu\n", one, types, repeated);
    CHECK(one == types && types == repeated);
}

/* The index must select exactly the same directed conversions as the
 * verifier, including sparse families and unrelated physical signatures. */
static void callable_step_receivers(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    const uint32_t flags[] = {XR_LIR_CALLABLE_SENDABLE, 0, XR_LIR_CALLABLE_C_ABI};
    enum { PLAIN = sizeof(flags) / sizeof(*flags), SHAPES = PLAIN + 7 };
    XrLirCRequest request = {.module=m};
    LirC c = {.request=&request};
    XrLirType types[SHAPES];
    XrLirCallableType signature = {.result=XR_LIR_I64};
    for (uint32_t n = 0; n < SHAPES; ++n) {
        XrLirCallableParameter parameter = {.type=XR_LIR_STRING};
        signature.flags = n < PLAIN ? flags[n] : 0;
        if (n >= PLAIN) {
            signature.parameters = &parameter;
            signature.parameter_count = 1;
            if (n == PLAIN + 1) parameter.mode = XR_PARAM_MOVE;
            if (n == PLAIN + 2 || n == PLAIN + 3) {
                parameter.type = types[0];
                parameter.escaping = n == PLAIN + 3;
            }
            if (n == PLAIN + 4 || n == PLAIN + 5) {
                parameter.type = XR_LIR_ARRAY;
                parameter.array_element = n == PLAIN + 4 ? XR_LIR_I64 : XR_LIR_U8;
            }
            if (n == PLAIN + 6) {
                signature.throws = true;
                signature.error_type = XR_LIR_ERASED_ERROR;
            }
        }
        OK(xr_lir_callable_type(m, &signature, &types[n]));
        CHECK(m->type_count == n + 1);
        for (uint32_t a = 0; a <= n; ++a) {
            XrLirCallableForms forms = c_step_receivers(&c, types[a]);
            uint32_t accepted = 0;
            for (uint32_t e = 0; e <= n; ++e) {
                bool found = false;
                for (uint32_t i = 0; i < forms.count; ++i) found |= types[e] == forms.types[i];
                CHECK(found == xr_lir_callable_accepts(m, types[e], types[a]));
                accepted += found;
            }
            CHECK(accepted == forms.count);
        }
        CHECK(m->type_count == n + 1);
    }
    xr_lir_module_destroy(m);
}

/* Forming a reference does not suspend the caller. Its target still has
 * to carry the captured values across a wait, even without an invocation. */
static void synchronous_capture_boundary(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType callable = 0, capture = XR_LIR_I64_CELL;
    OK(xr_lir_callable_type(m, &(XrLirCallableType){.result=XR_LIR_UNIT}, &callable));
    XrLirFunction target = {0}, root = {0};
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="wait", .name_length=4,
        .parameters=&capture, .parameter_count=1, .result=XR_LIR_UNIT, .may_suspend=true}, &target));
    OK(xr_lir_set_closure_target(m, target, (XrLirClosureTarget){.callable=callable, .capture_count=1}));
    OK(xr_lir_define_function(m, target));
    XrLirBlock body = {0}, entry = {0};
    OK(xr_lir_add_block(m, target, NULL, 0, &body));
    OK(xr_lir_set_entry(m, target, body));
    OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
    const XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
    OK(xr_lir_set_terminator(m, body, &ret));
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="root", .name_length=4, .result=XR_LIR_UNIT}, &root));
    OK(xr_lir_define_function(m, root));
    OK(xr_lir_add_block(m, root, NULL, 0, &entry));
    OK(xr_lir_set_entry(m, root, entry));
    XrLirValue value = {0}, cell = {0}, reference = {0};
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CONST, .type=XR_LIR_I64}, &value));
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CELL_NEW, .type=capture,
        .operands=&value, .operand_count=1}, &cell));
    static const char path[] = "callback.xr";
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_FUNCTION_REF, .type=callable,
        .callee=target, .operands=&cell, .operand_count=1, .source={path, sizeof(path)-1, 8, 6, 8, 9}}, &reference));
    OK(xr_lir_set_terminator(m, entry, &ret));
    OK(xr_lir_module_finish(m, NULL));
    XrCompileResources *resources = sdk_ledger(&sdk_unlimited);
    uint64_t held = sdk_stats(resources).held_bytes;
    XrLirCRequest request = {m, root, resources, path, NULL};
    XrLirCOutput output = {0};
    XrLirCDiagnostic d = {0};
    XrLirCStatus status = xr_lir_emit_c(&request, &output, &d);
    CHECK(status == XR_LIR_C_UNSUPPORTED && d.status == status &&
        !strcmp(d.message, "suspending callable cannot keep this capture or parameter"));
    CHECK(!output.bytes && !output.length && !output.entry_result && sdk_stats(resources).held_bytes == held);
    CHECK(d.source.path && d.source.path_length == sizeof(path)-1 && !memcmp(d.source.path, path, sizeof(path)-1) &&
        d.source.line == 8 && d.source.column == 6 && d.source.end_line == 8 && d.source.end_column == 9);
    CHECK(d.function == root.id && d.block == 1 && d.instruction == 3);
    xr_compile_resources_release(resources);
    xr_lir_module_destroy(m);
}
static void literal_memory_boundaries(void) {
    XrLirModule *module = NULL;
    CHECK(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    const unsigned char bytes[] = {'A', 0, 0xc3, 0xa9};
    XrLirLiteral literal = {0};
    CHECK(xr_lir_add_literal(module, bytes, sizeof(bytes), &literal) == XR_LIR_OK);
    XrLirFunction entry = {0};
    XrLirFunctionSpec spec = {.name = "literal", .name_length = 7, .result = XR_LIR_I64};
    CHECK(xr_lir_declare_function(module, &spec, &entry) == XR_LIR_OK);
    CHECK(xr_lir_define_function(module, entry) == XR_LIR_OK);
    XrLirBlock block = {0};
    CHECK(xr_lir_add_block(module, entry, NULL, 0, &block) == XR_LIR_OK);
    CHECK(xr_lir_set_entry(module, entry, block) == XR_LIR_OK);
    XrLirValue text = {0}, answer = {0};
    XrLirInstruction op = {.op = XR_LIR_STRING_LITERAL, .type = XR_LIR_STRING, .bits = literal.id};
    CHECK(xr_lir_emit_value(module, block, &op, &text) == XR_LIR_OK);
    op = (XrLirInstruction){.op = XR_LIR_PRINT, .type = XR_LIR_UNIT, .operands = &text, .operand_count = 1};
    CHECK(xr_lir_emit_effect(module, block, &op) == XR_LIR_OK);
    op = (XrLirInstruction){.op = XR_LIR_STRING_DROP, .type = XR_LIR_UNIT, .operands = &text, .operand_count = 1};
    CHECK(xr_lir_emit_effect(module, block, &op) == XR_LIR_OK);
    op = (XrLirInstruction){.op = XR_LIR_CONST, .type = XR_LIR_I64, .bits = 42};
    CHECK(xr_lir_emit_value(module, block, &op, &answer) == XR_LIR_OK);
    op = (XrLirInstruction){.op = XR_LIR_RET, .type = XR_LIR_UNIT,
        .operands = &answer, .operand_count = 1};
    CHECK(xr_lir_set_terminator(module, block, &op) == XR_LIR_OK);
    CHECK(xr_lir_module_finish(module, NULL) == XR_LIR_OK);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrCompileResources *resources = sdk_ledger(&limits);
    XrLirCRequest request = {module, entry, resources, "literal-publication-fault", NULL};
    control_boundaries(&request);
    XrLirCOutput output = memory_boundaries(&request);
    xr_lir_module_destroy(module);
    xr_compile_resources_release(resources);
    memset(&request, 0xa5, sizeof(request));
    CHECK(strstr(output.bytes, "0x41,0x00,0xc3,0xa9,0") &&
          strstr(output.bytes, "xrt_print_line(") && output.entry_result == XR_LIR_I64);
    xr_lir_c_output_free(&output);
    CHECK(!runtime_live && !runtime_bytes);
    puts("literal used-set OOM/held/control and retired-producer output ownership PASS");
}
static void fixed_memory_boundaries(void) {
    XrLirModule *module = NULL;
    CHECK(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    XrLirType fixed = 0;
    CHECK(xr_lir_fixed_array_type(module, XR_LIR_U8, 17, &fixed) == XR_LIR_OK);
    XrLirFunction entry = {0};
    XrLirFunctionSpec spec = {.name = "fixed", .name_length = 5, .result = fixed};
    CHECK(xr_lir_declare_function(module, &spec, &entry) == XR_LIR_OK);
    CHECK(xr_lir_define_function(module, entry) == XR_LIR_OK);
    XrLirBlock block = {0};
    CHECK(xr_lir_add_block(module, entry, NULL, 0, &block) == XR_LIR_OK);
    CHECK(xr_lir_set_entry(module, entry, block) == XR_LIR_OK);
    XrLirValue values[17] = {{0}}, aggregate = {0};
    for (uint32_t n = 0; n < 17; ++n) {
        XrLirInstruction byte = {.op = XR_LIR_CONST, .type = XR_LIR_U8, .bits = n};
        CHECK(xr_lir_emit_value(module, block, &byte, &values[n]) == XR_LIR_OK);
    }
    XrLirInstruction instruction = {.op = XR_LIR_FIXED_ARRAY_NEW, .type = fixed,
        .operands = values, .operand_count = 17};
    CHECK(xr_lir_emit_value(module, block, &instruction, &aggregate) == XR_LIR_OK);
    instruction = (XrLirInstruction){.op = XR_LIR_RET, .type = XR_LIR_UNIT,
        .operands = &aggregate, .operand_count = 1};
    CHECK(xr_lir_set_terminator(module, block, &instruction) == XR_LIR_OK);
    CHECK(xr_lir_module_finish(module, NULL) == XR_LIR_OK);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrCompileResources *resources = sdk_ledger(&limits);
    XrLirCRequest request = {module, entry, resources, "fixed-publication-fault", NULL};
    control_boundaries(&request);
    XrLirCOutput output = memory_boundaries(&request);
    xr_lir_module_destroy(module);
    xr_compile_resources_release(resources);
    memset(&request, 0xa5, sizeof(request));
    CHECK(output.entry_shape.kind == XR_LIR_TYPE_FIXED_ARRAY && output.entry_shape.element == XR_LIR_U8 &&
        output.entry_shape.count == 17 && output.entry_layout.size == 17 &&
        output.entry_layout.alignment == 1 && output.entry_layout.scalar_count == 17 &&
        !output.entry_layout.managed && strstr(output.bytes, "uint8_t bytes[17]"));
    xr_lir_c_output_free(&output);
    CHECK(!output.entry_shape.count && !output.entry_layout.size && !runtime_live && !runtime_bytes);
    puts("fixed type workspace FI and retired-producer result shape PASS");
}

static void managed_string_boundaries(const char *path) {
    XrLirModule *module = NULL;
    CHECK(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    XrLirLiteral literal = {0};
    const unsigned char bytes[] = {'A', 0, 0xc3, 0xa9};
    CHECK(xr_lir_add_literal(module, bytes, sizeof(bytes), &literal) == XR_LIR_OK);
    XrLirFunction entry = {0}; XrLirBlock block = {0};
    XrLirFunctionSpec spec = {.name="owned", .name_length=5, .result=XR_LIR_STRING};
    CHECK(xr_lir_declare_function(module, &spec, &entry) == XR_LIR_OK);
    CHECK(xr_lir_define_function(module, entry) == XR_LIR_OK);
    CHECK(xr_lir_add_block(module, entry, NULL, 0, &block) == XR_LIR_OK);
    CHECK(xr_lir_set_entry(module, entry, block) == XR_LIR_OK);
    XrLirValue input = {0}, copy = {0}, joined = {0};
    XrLirInstruction op = {.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING, .bits=literal.id};
    CHECK(xr_lir_emit_value(module, block, &op, &input) == XR_LIR_OK);
    op = (XrLirInstruction){.op=XR_LIR_STRING_RETAIN, .type=XR_LIR_STRING, .operands=&input, .operand_count=1};
    CHECK(xr_lir_emit_value(module, block, &op, &copy) == XR_LIR_OK);
    XrLirValue inputs[] = {input, copy};
    op = (XrLirInstruction){.op=XR_LIR_STRING_CONCAT, .type=XR_LIR_STRING, .operands=inputs, .operand_count=2};
    CHECK(xr_lir_emit_value(module, block, &op, &joined) == XR_LIR_OK);
    for (unsigned i = 0; i < 2; ++i) {
        op = (XrLirInstruction){.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT, .operands=&inputs[i], .operand_count=1};
        CHECK(xr_lir_emit_effect(module, block, &op) == XR_LIR_OK);
    }
    op = (XrLirInstruction){.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&joined, .operand_count=1};
    CHECK(xr_lir_set_terminator(module, block, &op) == XR_LIR_OK);
    CHECK(xr_lir_module_finish(module, NULL) == XR_LIR_OK);
    XrCompileResources *resources = sdk_ledger(&sdk_unlimited);
    XrLirCRequest request = {module, entry, resources, "managed-string-publication", NULL};
    control_boundaries(&request);
    XrLirCOutput output = memory_boundaries(&request);
    CHECK(strstr(output.bytes, "xrt_native_literal_keep(") && strstr(output.bytes, "xrt_managed_home_store(") &&
        strstr(output.bytes, "xrt_native_string_concat_create(") && !strstr(output.bytes, "xrt_string_retain("));
    xr_lir_module_destroy(module); xr_compile_resources_release(resources);
    memset(&request, 0xa5, sizeof(request));
    FILE *file = fopen(path, "wb");
    CHECK(file && fwrite(output.bytes, 1, output.length, file) == output.length && fclose(file) == 0);
    xr_lir_c_output_free(&output);
    CHECK(!runtime_live && !runtime_bytes);
    puts("managed String receiving metadata, actual allocation faults and producer retirement PASS");
}
typedef struct EdgeControl {
    unsigned polls, trigger, mode;
} EdgeControl;
static bool edge_interrupt(const void *context) {
    EdgeControl *control = (EdgeControl *)context;
    if (++control->polls != control->trigger) return false;
    if (control->mode) clock_now = control->mode == 1 ? 1005 : 0;
    return !control->mode;
}
static void edge_control_boundaries(void) {
    XrCompileResources *resources = sdk_ledger(&sdk_unlimited);
    XrLirHomeEvent events[6] = {{0}};
    for (size_t i = 0; i < 6; ++i) events[i].kind = XR_LIR_OWNERSHIP_SELECTED_EDGE_TRANSFER;
    XrLirValueHomes homes = {.events=events, .event_count=6};
    const XrLirCStatus failures[] = {XR_LIR_C_CANCELLED, XR_LIR_C_DEADLINE, XR_LIR_C_CLOCK_FAILURE};
    for (unsigned mode = 0; mode < 3; ++mode) for (unsigned statistic = 2; statistic <= 3; ++statistic) {
        EdgeControl interrupted = {.trigger=statistic + (mode == 0), .mode=mode};
        clock_override = true; clock_now = 1000;
        XrCompileRequestOptions options = {edge_interrupt, &interrupted,
            mode ? XR_COMPILE_DEADLINE_AFTER : XR_COMPILE_DEADLINE_NONE, mode ? 5 : 0};
        XrCompileRequestControl control = {0};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        XrLirCRequest request = {.resources=resources, .translation_unit="edge-control", .control=&control};
        LirC c = {.request=&request}; LirCEdgeEvents index = {0};
        size_t attempts = runtime_attempts; uint64_t held = sdk_stats(resources).held_bytes;
        c_edge_events_prepare(&c, &homes, &index);
        CHECK(c.status == failures[mode] && !index.index && !index.capacity);
        CHECK(runtime_attempts == attempts && sdk_stats(resources).held_bytes == held);
        clock_override = false;
    }
    xr_compile_resources_release(resources); CHECK(!runtime_live && !runtime_bytes);
    puts("edge statistics mid-loop cancellation, deadline and clock failure allocate nothing and refund exactly PASS");
}
#include "lir_c_managed_state_fixture.h"
static void managed_state_boundaries(const char *path) {
    XrLirFunction root = {0}; XrLirModule *module = managed_state_fixture(&root);
    XrCompileResources *resources = sdk_ledger(&sdk_unlimited);
    XrLirCRequest request = {module, root, resources, "managed-State-publication", NULL};
    control_boundaries(&request);
    XrLirCOutput output = memory_boundaries(&request);
    CHECK(strstr(output.bytes, "XrtValueImage xrl_value_image") && strstr(output.bytes, "XrtModuleLayoutSpec xrl_state_spec") &&
        strstr(output.bytes, "source_access_") && !strstr(output.bytes, "XrtModuleTypeSpec"));
    xr_lir_module_destroy(module); xr_compile_resources_release(resources);
    memset(&request, 0xa5, sizeof(request));
    FILE *file = fopen(path, "wb");
    CHECK(file && fwrite(output.bytes, 1, output.length, file) == output.length && fclose(file) == 0);
    xr_lir_c_output_free(&output);
    CHECK(!runtime_live && !runtime_bytes);
    puts("State images, mixed String/reference cache edges, allocator faults and producer retirement PASS");
}
static void cell_memory_boundaries(void) {
    XrLirModule *module = NULL; CHECK(xr_lir_module_create(NULL,&module) == XR_LIR_OK);
    XrLirType cell = 0; CHECK(xr_lir_cell_type(module,(XrLirCellType){XR_LIR_I64,0},&cell) == XR_LIR_OK);
    XrLirFunction entry = {0}; XrLirBlock block = {0};
    CHECK(xr_lir_declare_function(module,&(XrLirFunctionSpec){.name="cell",.name_length=4,.result=XR_LIR_I64},&entry) == XR_LIR_OK);
    CHECK(xr_lir_define_function(module,entry) == XR_LIR_OK);
    CHECK(xr_lir_add_block(module,entry,NULL,0,&block) == XR_LIR_OK);
    CHECK(xr_lir_set_entry(module,entry,block) == XR_LIR_OK);
    XrLirValue seed = {0}, identity = {0}, copied = {0}, result = {0};
    CHECK(xr_lir_emit_value(module,block,&(XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64,.bits=42},&seed) == XR_LIR_OK);
    CHECK(xr_lir_emit_value(module,block,&(XrLirInstruction){.op=XR_LIR_CELL_NEW,.type=cell,.operands=&seed,.operand_count=1},&identity) == XR_LIR_OK);
    CHECK(xr_lir_emit_value(module,block,&(XrLirInstruction){.op=XR_LIR_VALUE_RETAIN,.type=cell,.operands=&identity,.operand_count=1},&copied) == XR_LIR_OK);
    CHECK(xr_lir_emit_value(module,block,&(XrLirInstruction){.op=XR_LIR_CELL_READ,.type=XR_LIR_I64,.operands=&copied,.operand_count=1},&result) == XR_LIR_OK);
    CHECK(xr_lir_emit_effect(module,block,&(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&copied,.operand_count=1}) == XR_LIR_OK);
    CHECK(xr_lir_emit_effect(module,block,&(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&identity,.operand_count=1}) == XR_LIR_OK);
    CHECK(xr_lir_set_terminator(module,block,&(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=&result,.operand_count=1}) == XR_LIR_OK);
    CHECK(xr_lir_module_finish(module,NULL) == XR_LIR_OK);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrCompileResources *resources = sdk_ledger(&limits);
    XrLirCRequest request = {module,entry,resources,"cell-publication-fault",NULL};
    control_boundaries(&request); XrLirCOutput output = memory_boundaries(&request);
    xr_lir_module_destroy(module); xr_compile_resources_release(resources);
    CHECK(strstr(output.bytes,"xrt_native_cell_create") && strstr(output.bytes,"xrt_native_cell_i64_read") &&
        strstr(output.bytes,"xrt_inline_value_replace") && output.entry_result == XR_LIR_I64);
    xr_lir_c_output_free(&output); CHECK(!runtime_live && !runtime_bytes);
}
static void map_literal_memory_boundaries(void) {
    XrLirModule *module = NULL; CHECK(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    char path[] = "map-fault.xr";
    XrLirMapLiteral literal = {.path=path, .path_length=(uint32_t)sizeof(path) - 1};
    uint32_t ordinal = 0; CHECK(xr_lir_map_literal_add(module, &literal, &ordinal) == XR_LIR_OK);
    path[0] = 'z';
    XrLirFunction entry = {0}; XrLirBlock block = {0};
    CHECK(xr_lir_declare_function(module, &(XrLirFunctionSpec){.name="map", .name_length=3,
        .result=XR_LIR_I64}, &entry) == XR_LIR_OK);
    CHECK(xr_lir_define_function(module, entry) == XR_LIR_OK);
    CHECK(xr_lir_add_block(module, entry, NULL, 0, &block) == XR_LIR_OK);
    CHECK(xr_lir_set_entry(module, entry, block) == XR_LIR_OK);
    XrLirValue map = {0}, answer = {0};
    CHECK(xr_lir_emit_value(module, block, &(XrLirInstruction){.op=XR_LIR_MAP_LITERAL_NEW,
        .type=XR_LIR_MAP_STRING_I64, .bits=ordinal}, &map) == XR_LIR_OK);
    CHECK(xr_lir_emit_effect(module, block, &(XrLirInstruction){.op=XR_LIR_MAP_DROP,
        .type=XR_LIR_UNIT, .operands=&map, .operand_count=1}) == XR_LIR_OK);
    CHECK(xr_lir_emit_value(module, block, &(XrLirInstruction){.op=XR_LIR_CONST,
        .type=XR_LIR_I64, .bits=42}, &answer) == XR_LIR_OK);
    CHECK(xr_lir_set_terminator(module, block, &(XrLirInstruction){.op=XR_LIR_RET,
        .type=XR_LIR_UNIT, .operands=&answer, .operand_count=1}) == XR_LIR_OK);
    CHECK(xr_lir_module_finish(module, NULL) == XR_LIR_OK);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrCompileResources *resources = sdk_ledger(&limits);
    XrLirCRequest request = {module, entry, resources, "map-literal-publication-fault", NULL};
    control_boundaries(&request); XrLirCOutput output = memory_boundaries(&request);
    xr_lir_module_destroy(module); xr_compile_resources_release(resources);
    CHECK(strstr(output.bytes, "xrt_native_map_literal_create") && strstr(output.bytes, "map-fault.xr") &&
        !strstr(output.bytes, "zap-fault.xr") && output.entry_result == XR_LIR_I64);
    xr_lir_c_output_free(&output); CHECK(!runtime_live && !runtime_bytes);
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--edge-control")) {
        edge_control_boundaries(); return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--managed-state")) {
        managed_state_boundaries(argv[2]); return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--managed-string")) {
        edge_control_boundaries();
        managed_string_boundaries(argv[2]); return 0;
    }
    if (argc == 1) edge_control_boundaries();
    if (argc == 1) record_memory_boundaries();
    if (argc == 1) synchronous_capture_boundary();
    if (argc == 1) callable_step_boundaries();
    if (argc == 1) callable_step_receivers();
    if (argc == 1) declared_payload_step();
    if (argc == 1) generator_creation_boundary();
    if (argc == 1) task_use_boundary();
    if (argc == 1) late_invoke_boundary();
    if (argc == 1) called_wait_boundary();
    (void)sdk_fixture_malloc; (void)sdk_fixture_free;
    CHECK(argc == 1 || (argc == 2 && !strcmp(argv[1], "--ice")));
    XrLirModule *module = NULL;
    XrLirFunction entry;
    XrLirBlock block;
    XrLirValue value;
    XrLirFunctionSpec function = {.name = "root", .name_length = 4, .result = XR_LIR_I64};
    CHECK(xr_lir_module_create(NULL, &module) == XR_LIR_OK);
    CHECK(xr_lir_declare_function(module, &function, &entry) == XR_LIR_OK);
    CHECK(xr_lir_define_function(module, entry) == XR_LIR_OK);
    CHECK(xr_lir_add_block(module, entry, NULL, 0, &block) == XR_LIR_OK);
    CHECK(xr_lir_set_entry(module, entry, block) == XR_LIR_OK);
    XrLirInstruction constant = {.op = XR_LIR_CONST, .type = XR_LIR_I64, .bits = 42};
    CHECK(xr_lir_emit_value(module, block, &constant, &value) == XR_LIR_OK);
    XrLirValue divisor;
    constant.bits = 0;
    CHECK(xr_lir_emit_value(module, block, &constant, &divisor) == XR_LIR_OK);
    XrLirValue operands[] = {value, divisor};
    XrLirInstruction division = {.op = XR_LIR_DIV, .type = XR_LIR_I64,
        .operands = operands, .operand_count = 2};
    CHECK(xr_lir_emit_value(module, block, &division, &value) == XR_LIR_OK);
    static const char last_point[] = "last-instruction.xr";
    XrLirInstruction ret = {.op = XR_LIR_RET, .type = XR_LIR_UNIT, .operands = &value, .operand_count = 1,
        .source = {last_point, sizeof(last_point) - 1, 9, 2, 9, 2}};
    CHECK(xr_lir_set_terminator(module, block, &ret) == XR_LIR_OK);
    CHECK(xr_lir_module_finish(module, NULL) == XR_LIR_OK);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrCompileResources *resources = sdk_ledger(&limits);
    XrLirCRequest request = {module, entry, resources, "publication-fault", NULL};
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic;
    if (argc == 2) {
        corrupt_text = true;
        (void) xr_lir_emit_c(&request, &output, &diagnostic);
        puts("UNEXPECTED_PUBLICATION");
        return 1;
    }
    for (unsigned point = 0; point < 5; ++point) {
        fail_workspace = point == 0;
        fail_text = point == 1;
        fail_divisors = point >= 2;
        divisor_attempt = 0;
        failed_divisor_attempt = point >= 2 ? point - 1 : 0;
        injected = false;
        CHECK(xr_lir_emit_c(&request, &output, &diagnostic) == XR_LIR_C_OUT_OF_MEMORY);
        CHECK(injected && !output.bytes && !output.length && !output.entry_result);
        CHECK(diagnostic.status == XR_LIR_C_OUT_OF_MEMORY);
        if (fail_divisors)
            CHECK(diagnostic.function == entry.id && !diagnostic.instruction && !diagnostic.source.path);
        fail_workspace = fail_text = fail_divisors = false;
        CHECK(xr_lir_emit_c(&request, &output, &diagnostic) == XR_LIR_C_OK);
        xr_lir_c_output_free(&output);
    }
    control_boundaries(&request);
    output = memory_boundaries(&request);
    xr_lir_module_destroy(module);
    xr_compile_resources_release(resources);
    memset(&request, 0xa5, sizeof(request));
    CHECK(strstr(output.bytes, "xray_lir_entry(void)") && output.entry_result == XR_LIR_I64);
    xr_lir_c_output_free(&output);
    CHECK(!output.bytes && !output.length && !output.entry_result && !runtime_live && !runtime_bytes);
    literal_memory_boundaries();
    fixed_memory_boundaries();
    cell_memory_boundaries();
    map_literal_memory_boundaries();
    puts("representative C workspace/text failures and cancellation passed");
    puts("output survives module, caller memory reference, control/context destruction; physical zero PASS");
    return 0;
}
