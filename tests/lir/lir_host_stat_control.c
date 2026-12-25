#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "os/os_time.h"
#include "runtime/native/xnative_blocking.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_values.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "host stat control:%d: %s\n", __LINE__, #expr); \
        exit(2); \
    } \
} while (0)

typedef enum HostStatPhase {
    HOST_STAT_START,
    HOST_STAT_SCRATCH,
    HOST_STAT_SCRATCH_RELEASED,
    HOST_STAT_FOUND
} HostStatPhase;

typedef enum HostStatMode {
    HOST_STAT_RUN,
    HOST_STAT_WITHDRAW_FOUND,
    HOST_STAT_FAIL_ALLOCATION,
    HOST_PEER_RETRY
} HostStatMode;

typedef struct HostRequest {
    XrtHostExecutionControl control;
    XrtBillingOwner *billing;
    size_t baseline;
    HostStatPhase phase;
    HostStatMode mode;
    _Atomic(bool) withdrawn;
} HostRequest;

static bool request_current(void *context) {
    HostRequest *request = context;
    /* The scheduler's monitor asks too, on a thread that runs no code of the
       execution. The other threads follow the phases of the operation. */
    if (!xrt_value_root_active()) return !atomic_load_explicit(&request->withdrawn, memory_order_relaxed);
    CHECK(xrt_execution_host_control() == &request->control);
    if (request->mode == HOST_PEER_RETRY) return true;
    if (!request->billing) {
        CHECK(xrt_native_values_prepare(xrt_value_root_active(), &request->billing) == XRT_MANAGED_OK);
        CHECK(xrt_billing_owner_retain(request->billing));
        request->baseline = xrt_billing_owner_stats(request->billing).blocks;
        return true;
    }

    /* Both providers release their path scratch before the runtime asks a last
       time, with the metadata at hand and no result made. Observe that
       transition without counting polls. */
    size_t blocks = xrt_billing_owner_stats(request->billing).blocks;
    if (request->phase == HOST_STAT_START && blocks > request->baseline) {
        request->phase = HOST_STAT_SCRATCH;
    } else if (request->phase == HOST_STAT_SCRATCH && blocks == request->baseline) {
        request->phase = HOST_STAT_SCRATCH_RELEASED;
    } else if (request->phase == HOST_STAT_SCRATCH_RELEASED) {
        CHECK(blocks == request->baseline);
        request->phase = HOST_STAT_FOUND;
        /* The query still makes the numbers that it answers with. */
        if (request->mode == HOST_STAT_FAIL_ALLOCATION)
            xrt_billing_owner_fail_after(request->billing, 1);
    }
    if (request->mode != HOST_STAT_WITHDRAW_FOUND || request->phase != HOST_STAT_FOUND) return true;
    atomic_store_explicit(&request->withdrawn, true, memory_order_relaxed);
    return false;
}

/* Intercept only the hosted file observer. The scheduler and the pipe read
 * run normally, and the host withholds the byte until the peer runs. */
static void observe_file_enter(void *context) {
    XrtBlockingCall *call = context;
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    HostRequest *request = control && control->current == request_current ? control->context : NULL;
    if (!request || request->mode != HOST_PEER_RETRY || strcmp(call->operation, "__fileRead") != 0) {
        xrt_blocking_enter(context);
        return;
    }

    XrtScheduler *s = xrt_execution_tasks();
    CHECK(call->policy == XRT_BLOCKING_PEER && s && s->core && s->requested_workers == 1);
    CHECK(!request->billing && xrt_billing_owner_retain(s->billing));
    request->billing = s->billing;
    xrt_sched_lock(s);
    uint64_t rounds = xrt_sched_monitor_rounds(s);
    xrt_billing_owner_fail_after(s->billing, 0);
    xrt_blocking_enter(context);
    CHECK(call->runner && xrt_sched_threads(s) == 1);
    xrt_sched_unlock(s);

    /* Deny both the initial handoff and subsequent monitor attempts.
     * Restoring the budget does not signal the sleeping monitor. */
    uint64_t start = xr_time_monotonic_ns();
    while (xrt_sched_monitor_rounds(s) - rounds < 3) {
        CHECK(xr_time_monotonic_ns() - start < UINT64_C(5000000000));
        xr_thread_sleep_ms(1);
    }
    CHECK(xrt_sched_threads(s) == 1);
    xrt_billing_owner_fail_after(s->billing, SIZE_MAX);
}

#define xrt_blocking_enter observe_file_enter
#include "runtime/native/xnative_host_file.c"
#undef xrt_blocking_enter

#if defined(XR_TEST_NATIVE_STAT)
/* Use the same module state and generated invocation as the standalone entry. */
#define main generated_main
#include "generated.c"
#undef main

typedef struct NativeInvocation {
    XrtModuleState *state;
    int64_t result;
} NativeInvocation;

static void invoke_native(void *context) {
    NativeInvocation *invocation = context;
    xrl_invoke(&invocation->result, invocation->state);
}

static XrXirValueStatus run_program(const char *path, const char *stdlib_path, HostRequest *request) {
    (void)path;
    (void)stdlib_path;
    XrtValueRoot root = {0};
    XrtBillingOwner *billing = NULL;
    XrtModuleLayout *layout = NULL;
    NativeInvocation invocation = {.result = 1};
    CHECK(xrt_native_values_prepare(&root, &billing) == XRT_MANAGED_OK);
    CHECK(xrt_module_layout_new(billing, &xrl_state_spec, (XrtManagedLease){0}, &layout) == XRT_MANAGED_OK);
    CHECK(xrt_module_state_new(layout, billing, &invocation.state) == XRT_MANAGED_OK);
    xrt_module_layout_drop(&layout);
    xrt_native_values_use_state(&root, invocation.state, xrl_state_spec.values);
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(xrt_standalone_source_map.locations, xrt_standalone_source_map.count, &locations) ==
        XRT_LOCATION_OK);
    XrtExecutionFailure failure = {0};
    XrtExecutionStatus status = xrt_run_embedded_owned_controlled(locations, &failure, invoke_native, &invocation,
        &root, &request->control);
    CHECK(xrt_value_root_empty(&root));
    xrt_module_state_drop(&invocation.state);
    XrXirValueStatus result = XR_XIR_VALUE_OK;
    if (status == XRT_EXECUTION_COMPLETED) {
        CHECK(invocation.result == 0);
    } else {
        CHECK(status == XRT_EXECUTION_FAILURE && failure.kind == XRT_FAILURE_VALUE && invocation.result == 1);
        result = failure.detail.value.status;
        xrt_value_failure_report(result, xrt_locations_get(locations, failure.detail.value.source_id));
    }
    xrt_execution_failure_drop(&failure);
    xrt_locations_release(locations);
    return result;
}
#else
#include "lir/xlir_source.h"
#include "vm/register/xrbc_lir.h"

static XrXirValueStatus run_program(const char *path, const char *stdlib_path, HostRequest *request) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {0};
    char *root = NULL;
    CHECK(xr_compile_module_identity_script_authority_from_source(resources, path, &authority, &root) == XR_MODULE_OK);
    const XrLirSourceRequest source = {resources, path, stdlib_path, false, &authority, NULL, XR_XIR_HOST_TARGET, false, XR_OVERFLOW_CHECKS_OFF};
    XrLirSourceFailure failure = {0};
    XrLirLowered lowered = {0};
    CHECK(xr_lir_compile_source(&source, &lowered, &failure) == XR_LIR_SOURCE_OK);
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_source_failure_free(&failure);
    xr_lir_lowered_free(&lowered);
    xr_compile_resources_free(root);
    xr_compile_resources_release(resources);

    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run_controlled(execution, &request->control);
    CHECK(outcome);
    uint64_t bits = 1;
    XrXirValueStatus result = XR_XIR_VALUE_OK;
    if (xr_rbc_outcome_status(outcome) == XR_RBC_OK) {
        CHECK(xr_rbc_outcome_bits(outcome, &bits) && bits == 0);
    } else {
        uint32_t source_id = 0;
        const XrtLocationOwner *locations = NULL;
        CHECK(!xr_rbc_outcome_bits(outcome, &bits));
        CHECK(xr_rbc_outcome_value_failure(outcome, &result, &source_id, &locations));
        xrt_value_failure_report(result, xrt_locations_get(locations, source_id));
    }
    CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK && !execution);
    xr_rbc_outcome_free(&outcome);
    xr_rbc_program_destroy(program);
    return result;
}
#endif

int main(int argc, char **argv) {
    CHECK(argc == 4);
    HostStatMode mode = HOST_STAT_RUN;
    if (strcmp(argv[3], "withdraw") == 0) mode = HOST_STAT_WITHDRAW_FOUND;
    else if (strcmp(argv[3], "fail-allocation") == 0) mode = HOST_STAT_FAIL_ALLOCATION;
    else if (strcmp(argv[3], "retry-peer") == 0) mode = HOST_PEER_RETRY;
    else CHECK(strcmp(argv[3], "run") == 0);
    HostRequest request = {.mode = mode};
    request.control = (XrtHostExecutionControl){request_current, &request};
    XrXirValueStatus status = run_program(argv[1], argv[2], &request);
    CHECK(!xrt_execution_host_control() && !xrt_value_root_active());
    CHECK(request.billing && xrt_billing_owner_stats(request.billing).blocks == 1);
    xrt_billing_owner_drop(request.billing);
    /* Allocation failure must have terminated inside the guest. A withdrawn
     * query is an ordinary refusal, so every other execution completes. */
    CHECK(mode != HOST_STAT_FAIL_ALLOCATION);
    CHECK(status == XR_XIR_VALUE_OK);
    if (mode != HOST_PEER_RETRY) {
        CHECK(request.phase >= HOST_STAT_SCRATCH_RELEASED);
        CHECK(mode == HOST_STAT_RUN || request.phase == HOST_STAT_FOUND);
    }
    return 0;
}
