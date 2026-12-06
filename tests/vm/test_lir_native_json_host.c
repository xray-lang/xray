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
extern bool xray_lir_matches_json(const XrtNativeJsonHostValue *);
extern XrtExecutionStatus xray_lir_take_other_json(XrtValueRoot *, XrtExecutionFailure *, XrtNativeJsonHostValue **);
extern bool xray_lir_matches_other_json(const XrtNativeJsonHostValue *);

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
    CHECK(xrt_billing_owner_stats(billing).blocks > baseline.blocks);
    CHECK(xray_lir_matches_json(value) && !xray_lir_matches_other_json(value));
    CHECK(xray_lir_take_json(&producer, &failure, &value) == XRT_EXECUTION_INVALID && !failure.kind);
    xrt_native_json_host_drop(&value);
    CHECK(!value && !xray_lir_matches_json(value));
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
