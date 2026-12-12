/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_values.h"
#include "xray_native_channel.h"
#include "xray_native_runtime.h"
#include "xray_native_values.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)
typedef enum { FRAME, ALLOCATION, PROJECTION } FaultSite;
extern const XrtSourceMap xrt_standalone_source_map;
static FaultSite fault_site;
static bool checked_frame, injected;
static unsigned cleanups, failures;
static XrtManagedHeader *receiver;

static XrtBillingOwner *active_billing(void) {
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    return billing;
}

static XrtManagedStatus mark_checked_frame(XrtManagedRoot **root) {
    if (fault_site == FRAME && !injected) checked_frame = true;
    return xrt_native_managed_root_checked(root);
}

static XrtManagedStatus observe_frame(XrtManagedRoot *root, const XrtManagedFrameSpec *spec,
    XrtManagedFrame **empty, void **payload) {
    if (!checked_frame) return xrt_managed_frame_enter_payload(root, spec, empty, payload);
    checked_frame = false;
    XrtBillingOwner *billing = active_billing();
    xrt_billing_owner_fail_after(billing, 0);
    XrtManagedStatus status = xrt_managed_frame_enter_payload(root, spec, empty, payload);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(status == XRT_MANAGED_OOM && !*empty && !*payload);
    injected = true;
    return status;
}

static XrtManagedStatus observe_construct(int64_t capacity, XrtValueKind element, uint32_t origin,
    XrtManagedHeader **sender_out, XrtManagedHeader **receiver_out) {
    CHECK(element == XRT_VALUE_I64 && capacity == 3 && !injected);
    if (fault_site == PROJECTION) {
        XrtManagedStatus status = xrt_native_channel_new_checked(capacity, element, origin, sender_out, receiver_out);
        CHECK(status == XRT_MANAGED_OK && *sender_out && *receiver_out);
        receiver = *receiver_out;
        return status;
    }
    CHECK(fault_site == ALLOCATION);
    const XrtChannelTypes *types = NULL;
    XrtValuePlan *plan = NULL;
    CHECK(xrt_native_values_channel_i64(xrt_value_root_active(), &types, &plan) == XRT_MANAGED_OK);
    XrtBillingOwner *billing = active_billing();
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 1);
    XrtManagedStatus status = xrt_native_channel_new_checked(capacity, element, origin, sender_out, receiver_out);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(status == XRT_MANAGED_OOM && before.bytes == after.bytes && before.blocks == after.blocks);
    CHECK(!*sender_out && !*receiver_out);
    injected = true;
    return status;
}

static XrtManagedStatus observe_projection(const XrtInlineValueHome *home,
    const XrtInlineValueSpec *spec, const void *source) {
    if (injected || !receiver || !source || spec->owned_count != 1 || spec->size != sizeof(receiver))
        return xrt_inline_value_replace(home, spec, source);
    XrtManagedHeader *incoming = NULL;
    memcpy(&incoming, source, sizeof(incoming));
    if (incoming != receiver) return xrt_inline_value_replace(home, spec, source);
    int32_t prior = atomic_exchange(&receiver->references, INT32_MAX);
    XrtManagedStatus status = xrt_inline_value_replace(home, spec, source);
    int32_t after = atomic_exchange(&receiver->references, prior);
    CHECK(status == XRT_MANAGED_REFCOUNT && after == INT32_MAX);
    injected = true;
    return status;
}

static void observe_cleanup(const char *bytes, size_t size, uint32_t source) {
    CHECK(size == 7 && !memcmp(bytes, "cleanup", size) && injected && !failures && !cleanups);
    ++cleanups;
    xrt_print_string(bytes, size, source);
}
/* The fault is a physical failure outside every recovery boundary, which
 * ends the program where it is reported: the awaiting task never resumes. */
static void observe_result(int64_t result, uint32_t source) {
    (void)result; (void)source;
    CHECK(!"a physical failure outside every recovery boundary ends the program");
}
static _Noreturn void observe_raise(XrtManagedStatus status, uint32_t source) {
    CHECK(injected && cleanups == 1 && !failures && source && source <= xrt_standalone_source_map.count);
    CHECK(status == (fault_site == PROJECTION ? XRT_MANAGED_REFCOUNT : XRT_MANAGED_OOM));
    CHECK(xrt_standalone_source_map.locations[source - 1].line == 3);
    ++failures;
    fputs("failure observed\n", stdout);
    fflush(stdout);
    xrt_native_managed_failure(status, source);
}

#define xrt_native_managed_root_checked mark_checked_frame
#define xrt_managed_frame_enter_payload observe_frame
#define xrt_native_channel_new_checked observe_construct
#define xrt_inline_value_replace observe_projection
#define xrt_print_string observe_cleanup
#define xrt_print_i64 observe_result
#define xrt_native_managed_failure observe_raise
#define main task_program_main
#include "task_program.inc"
#undef main

int main(int argc, char **argv) {
    CHECK(argc == 2);
    if (!strcmp(argv[1], "frame")) fault_site = FRAME;
    else if (!strcmp(argv[1], "allocation")) fault_site = ALLOCATION;
    else {
        CHECK(!strcmp(argv[1], "projection"));
        fault_site = PROJECTION;
    }
    (void)task_program_main(1, argv);
    CHECK(!"a physical failure outside every recovery boundary ends the program");
    return 1;
}
