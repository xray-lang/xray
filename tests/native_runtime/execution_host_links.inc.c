/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * execution_host_links.inc.c - Exercise realpath presentation at publication
 */
typedef struct RealpathProbe {
    const char *raw, *expected;
    XrOsIoStatus host_status;
    XrXirValueStatus failure;
    bool fail_projection;
    bool saw_provider;
    bool cancel_in_projection;
    unsigned polls_after_provider;
} RealpathProbe;

static RealpathProbe *realpath_probe;

static XrOsIoStatus observed_realpath(const XrOsIoPolicy *policy, XrOsPathSpan path,
    bool (*current)(void *), XrOsFileMetadataOwner *owner, XrOsFileLinkText *answer) {
    XrOsIoStatus status = xr_os_io_path_realpath(policy, path, current, owner, answer);
    RealpathProbe *probe = realpath_probe;
    if (!probe) return status;
    CHECK(status == XR_OS_IO_OK && answer->text && !owner->handle);
    probe->saw_provider = true;
    policy->free(policy->context, answer->text);
    *answer = (XrOsFileLinkText){0};
    if (probe->host_status != XR_OS_IO_OK) return probe->host_status;
    if (!probe->raw) return XR_OS_IO_OK;

    size_t length = strlen(probe->raw);
    void *copy = NULL;
    CHECK(policy->alloc(policy->context, length + 1, &copy) == XR_OS_IO_OK);
    memcpy(copy, probe->raw, length + 1);
    *answer = (XrOsFileLinkText){copy, length};
    if (probe->fail_projection) {
        XrtBillingOwner *billing = NULL;
        CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
        xrt_billing_owner_fail_after(billing, 0);
    }
    return XR_OS_IO_OK;
}

#define xr_os_io_path_realpath observed_realpath
#include "../../src/runtime/native/xnative_host_links.c"
#undef xr_os_io_path_realpath

static void realpath_text(const XrtManagedHeader *owner, const char *expected) {
    CHECK(xrt_backing_string_matches(owner));
    const XrtStringBacking *value = (const XrtStringBacking *)owner;
    CHECK(value->length == strlen(expected) && !memcmp(value->bytes, expected, value->length));
}

static void realpath_publish(void *context) {
    const RealpathProbe *probe = context;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &frame)) || !slot_text(frame, 0, ".", 1)) return;
    XrtManagedHeader *result = xrt_io_realpath((const XrtStringBacking *)host_environment_slot(frame, 0), 1);
    CHECK(probe->failure == XR_XIR_VALUE_OK && xrt_exec_current()->status == XRT_STATUS_OK);
    if (probe->cancel_in_projection) CHECK(!result && xr_io_refusal() == XR_IO_WITHDRAWN);
    if (probe->expected) realpath_text(result, probe->expected);
    else CHECK(!result);
    xrt_managed_drop(result);
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

static bool realpath_one_shot_current(void *context) {
    RealpathProbe *probe = context;
    return !probe->saw_provider || ++probe->polls_after_provider != 1;
}

static void managed_realpath_projection(void) {
    RealpathProbe cases[] = {
        {.raw="\\\\?\\C:\\", .expected="C:\\"},
        {.raw="\\\\?\\c:\\Dir Space\\\xe4\xb8\xad", .expected="c:\\Dir Space\\\xe4\xb8\xad"},
        {.raw="\\\\?\\UNC\\host.example\\C$\\leaf", .expected="\\\\host.example\\C$\\leaf"},
        {.raw="\\\\?\\UNC\\server", .expected="\\\\?\\UNC\\server"},
        {.raw="\\\\?\\UNC\\server\\..", .expected="\\\\?\\UNC\\server\\.."},
        {.raw="\\\\?\\C:\\trailing.", .expected="\\\\?\\C:\\trailing."},
        {.raw="\\\\?\\C:\\Dir \\leaf", .expected="\\\\?\\C:\\Dir \\leaf"},
        {.raw="\\\\?\\C:\\NUL .txt", .expected="\\\\?\\C:\\NUL .txt"},
        {.raw="\\\\?\\C:\\COM\xc2\xb9", .expected="\\\\?\\C:\\COM\xc2\xb9"},
        {.raw="\\\\?\\C:\\a\\..\\b", .expected="\\\\?\\C:\\a\\..\\b"},
        {.raw="\\\\?\\C:\\a\\\\b", .expected="\\\\?\\C:\\a\\\\b"},
        {.raw="\\\\?\\C:\\a/b", .expected="\\\\?\\C:\\a/b"},
        {.raw="\\\\?\\GLOBALROOT\\Device\\HarddiskVolume1\\file",
            .expected="\\\\?\\GLOBALROOT\\Device\\HarddiskVolume1\\file"},
        {.raw="\\\\?\\Volume{1234}\\file", .expected="\\\\?\\Volume{1234}\\file"},
        {.raw=NULL},
        {.host_status=XR_OS_IO_IO, .failure=XR_XIR_VALUE_IO},
        {.host_status=XR_OS_IO_CANCELLED},
        {.raw="\\\\?\\C:\\file", .fail_projection=true, .failure=XR_XIR_VALUE_OOM},
    };
    XrtLocationOwner *owner = locations("realpath.xr");
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        realpath_probe = &cases[i];
        if (cases[i].failure == XR_XIR_VALUE_IO || cases[i].failure == XR_XIR_VALUE_OOM) {
            VM_FATAL(xrt_run_embedded_owned(owner, &failure, realpath_publish, &cases[i], &values),
                cases[i].failure == XR_XIR_VALUE_IO ? VALUE_AT(10,"realpath.xr") : VALUE_AT(3,"realpath.xr"));
            realpath_probe = NULL;
            continue;
        }
        XrtExecutionStatus status = cases[i].failure == XR_XIR_VALUE_OK
            ? xrt_run_process_owned(owner, &failure, realpath_publish, &cases[i], &values)
            : xrt_run_embedded_owned(owner, &failure, realpath_publish, &cases[i], &values);
        realpath_probe = NULL;
        CHECK(cases[i].saw_provider && xrt_value_root_empty(&values));
        if (cases[i].failure == XR_XIR_VALUE_OK) CHECK(status == XRT_EXECUTION_COMPLETED);
        else {
            CHECK(status == XRT_EXECUTION_FAILURE && failure.kind == XRT_FAILURE_VALUE);
            CHECK(failure.detail.value.status == cases[i].failure && failure.detail.value.source_id == 1);
        }
        xrt_execution_failure_drop(&failure);
    }
    char long_path[4200] = "\\\\?\\C:\\";
    for (size_t i = 7; i < sizeof(long_path) - 1; ++i) long_path[i] = i % 2 ? 'a' : '\\';
    RealpathProbe cancelled = {.raw=long_path, .cancel_in_projection=true};
    const XrtHostExecutionControl control = {realpath_one_shot_current, &cancelled};
    XrtValueRoot values = {0};
    XrtExecutionFailure failure = {0};
    realpath_probe = &cancelled;
    CHECK(xrt_run_embedded_owned_controlled(owner, &failure, realpath_publish, &cancelled, &values,
        &control) == XRT_EXECUTION_COMPLETED);
    realpath_probe = NULL;
    CHECK(cancelled.saw_provider && cancelled.polls_after_provider == 1 && xrt_value_root_empty(&values));
    xrt_locations_release(owner);
}
