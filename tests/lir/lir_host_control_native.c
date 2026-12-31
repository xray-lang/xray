/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_host_control_native.c - Client that runs a program's C under the host, in the image of test_lir_host_control.py
 */
/* The module state and the invocation are those of the standalone entry. */
typedef struct NativeInvocation {
    XrtModuleState *state;
    int64_t result;
} NativeInvocation;

static void invoke_native(void *context) {
    NativeInvocation *invocation = context;
    xrl_invoke(&invocation->result, invocation->state);
}

static XrXirValueStatus run_native(const char *path, const char *stdlib_path,
    const XrtHostExecutionControl *control) {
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
        &root, control);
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

int main(int argc, char **argv) {
    return run_host_control(argc, argv, run_native);
}
