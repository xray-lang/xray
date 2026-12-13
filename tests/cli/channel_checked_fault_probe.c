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

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); exit(2); } } while (0)
typedef enum { FRAME, ALLOCATION, PROJECTION } FaultSite;
extern const XrtSourceMap xrt_standalone_source_map;
static FaultSite fault_site;
static bool checked_frame, injected;
static XrtManagedHeader *receiver;

static XrtBillingOwner *active_billing(void) {
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_active(), &billing) == XRT_MANAGED_OK);
    return billing;
}

static XrtManagedRoot *mark_checked_frame(uint32_t source) {
    if (fault_site == FRAME && !injected && source && source <= xrt_standalone_source_map.count &&
        xrt_standalone_source_map.locations[source - 1].line == 3) checked_frame = true;
    return xrt_native_managed_root(source);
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

static void observe_construct(int64_t capacity, XrtValueKind element, XrtManagedHeader **sender_out,
    XrtManagedHeader **receiver_out, uint32_t origin) {
    CHECK(element == XRT_VALUE_I64 && capacity == 3 && !injected);
    if (fault_site == PROJECTION) {
        xrt_native_channel_new(capacity, element, sender_out, receiver_out, origin);
        CHECK(*sender_out && *receiver_out);
        receiver = *receiver_out;
        return;
    }
    CHECK(fault_site == ALLOCATION);
    const XrtChannelTypes *types = NULL;
    XrtValuePlan *plan = NULL;
    CHECK(xrt_native_values_channel_i64(xrt_value_root_active(), &types, &plan) == XRT_MANAGED_OK);
    XrtBillingOwner *billing = active_billing();
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 1);
    XrtManagedStatus status = xrt_native_values_channel_new(xrt_value_root_active(), element, capacity,
        origin, sender_out, receiver_out);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(status == XRT_MANAGED_OOM && before.bytes == after.bytes && before.blocks == after.blocks);
    CHECK(!*sender_out && !*receiver_out);
    injected = true;
    CHECK(origin && origin <= xrt_standalone_source_map.count &&
        xrt_standalone_source_map.locations[origin - 1].line == 3);
    /* Replay the refused allocation through the public, fatal constructor. */
    xrt_billing_owner_fail_after(billing, 1);
    fputs("failure observed\n", stdout);
    fflush(stdout);
    xrt_native_channel_new(capacity, element, sender_out, receiver_out, origin);
    CHECK(false);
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

static XR_NORET void observe_failure(XrtExec *exec, XrtManagedStatus status, uint32_t source) {
    CHECK(exec == xrt_exec_current());
    CHECK(injected && source && source <= xrt_standalone_source_map.count);
    CHECK(status == (fault_site == PROJECTION ? XRT_MANAGED_REFCOUNT : XRT_MANAGED_OOM));
    CHECK(xrt_standalone_source_map.locations[source - 1].line == 3);
    fputs("failure observed\n", stdout);
    fflush(stdout);
    xrt_fatal_managed(exec, status, source);
}

#define xrt_native_managed_root mark_checked_frame
#define xrt_managed_frame_enter_payload observe_frame
#define xrt_native_channel_new observe_construct
#define xrt_inline_value_replace observe_projection
static void observe_print(const XrtPrintPiece *pieces, uint32_t count, uint32_t source) {
    (void)pieces;
    (void)count;
    (void)source;
    CHECK(!"physical failure cannot run guest cleanup or resume await");
}
#define xrt_print_line observe_print
#define xrt_fatal_managed observe_failure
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
    CHECK(!"a refused channel allocation must terminate the process");
    return 1;
}
