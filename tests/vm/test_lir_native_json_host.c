/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_native_json_host.c - Host lifetime of real generated JSON results
 */
#include "runtime/native/xnative_json_host.h"
#include "runtime/native/xnative_values.h"
#include "shared/xr_value_format_core.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { fprintf(stderr, "%d: %s\n", __LINE__, #condition); return 1; } \
} while (0)

extern XrtExecutionStatus xray_lir_take_json(XrtValueRoot *, XrtExecutionFailure *, XrtNativeJsonHostValue **);
extern XrtExecutionStatus xray_lir_receive_json(XrtValueRoot *, XrtExecutionFailure *,
    const XrtNativeJsonHostValue *, int64_t *);
extern XrtExecutionStatus xray_lir_take_other_json(XrtValueRoot *, XrtExecutionFailure *, XrtNativeJsonHostValue **);
extern XrtExecutionStatus xray_lir_receive_other_json(XrtValueRoot *, XrtExecutionFailure *,
    const XrtNativeJsonHostValue *, int64_t *);

typedef struct Message {
    char bytes[96];
    size_t length;
} Message;

static int capture_message(void *context, const void *bytes, size_t length) {
    Message *message = context;
    if (length > sizeof(message->bytes) - message->length) return 0;
    memcpy(message->bytes + message->length, bytes, length);
    message->length += length;
    return 1;
}

int main(void) {
    XrtValueRoot producer = {0};
    XrtExecutionFailure failure = {0};
    XrtNativeJsonHostValue *value = NULL;
    XrtBillingOwner *billing = NULL, *empty = NULL;
    CHECK(xrt_native_values_prepare(&producer, &billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &empty) == XRT_MANAGED_OK);
    XrtBillingStats baseline = xrt_billing_owner_stats(empty);
    xrt_billing_owner_drop(empty);
    CHECK(xray_lir_take_json(&producer, &failure, &value) == XRT_EXECUTION_COMPLETED);
    CHECK(value && !failure.kind && xrt_value_root_empty(&producer));
    XrtBillingStats held = xrt_billing_owner_stats(billing);
    CHECK(held.blocks > baseline.blocks);
    CHECK(xray_lir_take_json(&producer, &failure, &value) == XRT_EXECUTION_INVALID && !failure.kind);
    XrtValueRoot consumer = {0};
    int64_t number = -1;
    CHECK(xray_lir_receive_other_json(&consumer, &failure, value, &number) == XRT_EXECUTION_INVALID);
    CHECK(number == -1 && !failure.kind && xrt_value_root_empty(&consumer));
    XrtValueRoot limited = {.byte_limit=1};
    CHECK(xray_lir_receive_json(&limited, &failure, value, &number) == XRT_EXECUTION_FAILURE);
    CHECK(number == -1 && xrt_value_root_empty(&limited) && failure.kind == XRT_FAILURE_VALUE &&
        failure.detail.value.status == XR_XIR_VALUE_MEMORY_LIMIT);
    xrt_execution_failure_drop(&failure);

    XrtValueRoot exhausted = {0};
    XrtBillingOwner *exhausted_billing = NULL;
    CHECK(xrt_native_values_prepare(&exhausted, &exhausted_billing) == XRT_MANAGED_OK &&
        xrt_billing_owner_retain(exhausted_billing));
    xrt_billing_owner_fail_after(exhausted_billing, 0);
    CHECK(xray_lir_receive_json(&exhausted, &failure, value, &number) == XRT_EXECUTION_FAILURE);
    CHECK(number == -1 && xrt_value_root_empty(&exhausted) && failure.kind == XRT_FAILURE_VALUE &&
        failure.detail.value.status == XR_XIR_VALUE_OOM);
    xrt_execution_failure_drop(&failure);
    XrtBillingStats exhausted_retired = xrt_billing_owner_stats(exhausted_billing);
    CHECK(exhausted_retired.bytes == baseline.bytes && exhausted_retired.blocks == baseline.blocks);
    xrt_billing_owner_drop(exhausted_billing);
    XrtBillingStats still_held = xrt_billing_owner_stats(billing);
    CHECK(still_held.bytes == held.bytes && still_held.blocks == held.blocks);

    for (size_t i = 0; i < 2; ++i) {
        number = -1;
        CHECK(xray_lir_receive_json(&consumer, &failure, value, &number) == XRT_EXECUTION_COMPLETED);
        CHECK(number == 719 && !failure.kind && xrt_value_root_empty(&consumer));
        XrtBillingStats returned = xrt_billing_owner_stats(billing);
        CHECK(returned.bytes == held.bytes && returned.blocks == held.blocks);
    }
    xrt_native_json_host_drop(&value);
    CHECK(!value && xray_lir_receive_json(&consumer, &failure, value, &number) == XRT_EXECUTION_INVALID);
    XrtBillingStats retired = xrt_billing_owner_stats(billing);
    CHECK(retired.bytes == baseline.bytes && retired.blocks == baseline.blocks);
    xrt_billing_owner_drop(billing);

    XrtValueRoot rejected = {0};
    CHECK(xray_lir_take_other_json(&rejected, &failure, &value) == XRT_EXECUTION_FAILURE);
    CHECK(!value && xrt_value_root_empty(&rejected) && failure.kind == XRT_FAILURE_TRY_ASSERT);
    const XrtSourceLocation *where = xrt_try_assert_location(failure.detail.assertion);
    CHECK(where && where->line == 7 && where->column == 12);
    Message message = {0};
    const XrValueFormatSink sink = {&message, capture_message};
    const char expected[] = "[Uncaught Panic] E0446: try! failed: ParseError.InvalidSyntax\n";
    CHECK(xrt_try_assert_format(failure.detail.assertion, &sink) && message.length == sizeof(expected) - 1 &&
        memcmp(message.bytes, expected, message.length) == 0);
    xrt_execution_failure_drop(&failure);
    return 0;
}
