/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * header_client.c - A client of the installed headers, compiled as C11 and as C++17
 */
#include "xray_native_runtime.h"
#include "xray_native_values.h"
#include "xray_native_array.h"
#include "xray_native_managed_root.h"
#include "xray_native_map.h"
#include "xray_native_place.h"
#include "xray_native_state.h"
#ifdef XRT_NORETURN
#error header macro leaked
#endif
#ifdef __cplusplus
#include <type_traits>
template<class T, class = void> struct Complete : std::false_type {};
template<class T> struct Complete<T, decltype(void(sizeof(T)))> : std::true_type {};
static_assert(!Complete<XrtManagedHeader>::value, "C++ cannot make a header with C atomics");
static_assert(!Complete<XrtStringBacking>::value, "C++ borrows the storage of a string");
extern "C"
#endif
int xray_header_values(void);
const XrtSourceMap xrt_standalone_source_map = {NULL, 0, NULL, 0};
static void (*const leaf)(XrtExec *, uint32_t, uint32_t) = xrt_fatal_arithmetic;
static void (*const text)(const XrtPrintPiece *, uint32_t, uint32_t) = xrt_print_line;
static uint32_t (*const rune)(XrtExec *, int64_t, uint32_t) = xrt_native_rune_from_i64;
static void (*const validate)(XrtExec *, uint64_t, uint32_t) = xrt_native_rune_validate;
typedef bool (*RuneQuery)(XrtExec *, uint64_t, uint32_t);
static const RuneQuery properties[] = {xrt_native_rune_is_whitespace, xrt_native_rune_is_letter,
    xrt_native_rune_is_number, xrt_native_rune_is_alphanumeric};
static const XrtPrintPiece header = {"header", 6};
static int64_t (*const realtime)(uint32_t) = xrt_clock_realtime_nanos;
static int64_t (*const cpu)(uint32_t) = xrt_clock_process_cpu_nanos;
static int64_t (*const monotonic)(uint32_t) = xrt_clock_monotonic_nanos;
static int64_t (*const offset)(int64_t, uint32_t) = xrt_clock_utc_offset_at;

static void invoke(void *context) {
    int64_t before = monotonic(0);
    if (before <= 0 || realtime(0) <= 0 || cpu(0) < 0 || monotonic(0) < before ||
        offset(INT64_C(1700000000), 0) != offset(INT64_C(1700000000), 0)) return;
    XrtExec *exec = xrt_exec_current();
    uint64_t letter = rune(exec, 65, 0);
    validate(exec, letter, 0);
    if (letter != 65 || !properties[0](exec, 32, 0) || !properties[1](exec, letter, 0) ||
        !properties[2](exec, 48, 0) || !properties[3](exec, letter, 0) || properties[3](exec, 32, 0)) return;
    if (!xray_header_values()) return;
    text(&header, 1, 0);
    (void)leaf(xrt_exec_current(), *(uint32_t *)context, 0);
}
/* A host outside of any program makes and ends its own root and frame. */
static int managed_frame(void) {
    XrtBillingOwner *billing = NULL;
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    const XrtManagedFrameSpec spec = {1, 0, 1, NULL, NULL, 0, NULL};
    if (xrt_billing_owner_new(NULL, SIZE_MAX, &billing) != XRT_MANAGED_OK) return 2;
    if (xrt_managed_root_new(billing, &root) != XRT_MANAGED_OK) return 3;
    if (xrt_managed_frame_enter_layout(root, &spec, &frame) != XRT_MANAGED_OK) return 4;
    XrtPlace place = {frame, 0, NULL, XRT_PLACE_NULLABLE};
    const XrtManagedHeader *borrowed = NULL;
    if (xrt_place_borrow(place, &borrowed) != XRT_MANAGED_OK || borrowed) return 5;
    if (xrt_managed_frame_leave(root, frame) != XRT_MANAGED_OK) return 6;
    if (xrt_managed_root_destroy(&root) != XRT_MANAGED_OK || root) return 7;
    xrt_billing_owner_drop(billing);
    return 0;
}
int main(void) {
    uint32_t code = 421;
    int failed = managed_frame();
    if (failed) return failed;
    xrt_run_standalone(&xrt_standalone_source_map, invoke, &code, 0, NULL);
    return 77;
}
