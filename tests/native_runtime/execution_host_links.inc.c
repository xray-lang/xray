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
    enum { RESULT, STAGE, PATH, SLOT_COUNT };
    static const size_t owned[] = {0, offsetof(XrtHostNullableOwner, owner)};
    static const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_STRING, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1},
        {.kind=XRT_VALUE_NULLABLE, .size=sizeof(XrtHostNullableOwner), .alignment=_Alignof(XrtHostNullableOwner),
            .owned_count=1, .first_owned=1, .nullable_element=1, .nullable_payload=offsetof(XrtHostNullableOwner, owner)},
    };
    static const XrtValueImage image = {.types=types, .type_count=2, .owned_offsets=owned, .owned_count=2};
    const size_t owner = offsetof(XrtHostNullableOwner, owner);
    const size_t offsets[] = {owner, sizeof(XrtHostNullableOwner) + owner, SIZE_MAX};
    const XrtManagedFrameSpec spec = {.slot_count=SLOT_COUNT, .payload_size=2 * sizeof(XrtHostNullableOwner),
        .payload_alignment=_Alignof(XrtHostNullableOwner), .owned_offsets=offsets};
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    if (!managed_ok(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload))) return;
    if (!slot_text(frame, PATH, ".", 1)) return;
    const XrtNativeHostTextResult call = {&image, 2, host_environment_slot(frame, PATH)};
    if (probe->cancel_in_projection) {
        XrtHostNullableOwner *value = payload;
        if (!slot_text(frame, RESULT, "prior", 5)) return;
        value->present = 1;
        XrtManagedHeader *made = NULL;
        XrtHostLinkResult cancelled = xrt_host_link_text_publish(call.operand, true, 1, &made);
        CHECK(cancelled.host == XR_OS_IO_CANCELLED && cancelled.managed == XRT_MANAGED_OK);
        CHECK(!made && value->present && !host_environment_slot(frame, STAGE));
        realpath_text(host_environment_slot(frame, RESULT), "prior");
        if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
        return;
    }
    XrtManagedHeader *result = xrt_native_host_text_result(XR_NATIVE_CALLABLE_IO_REALPATH, &call, 1);
    if (probe->failure != XR_XIR_VALUE_OK) {
        CHECK(!result && xrt_exec_current()->status != XRT_STATUS_OK);
        CHECK(!host_environment_slot(frame, STAGE) && !host_environment_slot(frame, RESULT));
        if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
        return;
    }
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    slot_keep(frame, RESULT, result);
    ((XrtHostNullableOwner *)payload)->present = result != NULL;
    CHECK(probe->failure == XR_XIR_VALUE_OK);
    const XrtHostNullableOwner *value = payload;
    CHECK(!host_environment_slot(frame, STAGE));
    if (probe->expected) {
        CHECK(value->present);
        realpath_text(host_environment_slot(frame, RESULT), probe->expected);
    } else CHECK(!value->present && !host_environment_slot(frame, RESULT));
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
        {.host_status=XR_OS_IO_CANCELLED, .failure=XR_XIR_VALUE_CANCELLED},
        {.raw="\\\\?\\C:\\file", .fail_projection=true, .failure=XR_XIR_VALUE_OOM},
    };
    XrtLocationOwner *owner = locations("realpath.xr");
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        realpath_probe = &cases[i];
        if (cases[i].failure == XR_XIR_VALUE_IO || cases[i].failure == XR_XIR_VALUE_OOM) {
            VM_FATAL(xrt_run_embedded_host_text(owner, &failure, realpath_publish, &cases[i], &values),
                cases[i].failure == XR_XIR_VALUE_IO ? VALUE_AT(10,"realpath.xr") : VALUE_AT(3,"realpath.xr"));
            realpath_probe = NULL;
            continue;
        }
        XrtExecutionStatus status = cases[i].failure == XR_XIR_VALUE_OK
            ? xrt_run_process_owned(owner, &failure, realpath_publish, &cases[i], &values, true)
            : xrt_run_embedded_host_text(owner, &failure, realpath_publish, &cases[i], &values);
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
