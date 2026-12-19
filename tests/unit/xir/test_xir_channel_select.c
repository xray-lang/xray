/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "base/xresource_limits.h"
#include "../../native_runtime/proven_rejection.h"
#include "../../native_runtime/slot_support.h"
#include "xir/xxir_channel_select_arm.h"
#include "xir/xxir_generic.h"
#include "xir_channel_select_fixture.h"

static void endpoint_types(void) {
    const XrXirType rx_i64 = (XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    const XrXirType rx_string = (XrXirType)(rx_i64 + 1);
    const XrXirType tx_i64 = (XrXirType)(rx_i64 + 2);
    const XrXirType legacy = (XrXirType)(rx_i64 + 3);
    XrXirTypeNode nodes[] = {
        {.kind=XR_XIR_TYPE_RECEIVER, .element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_RECEIVER, .element=XR_XIR_STRING},
        {.kind=XR_XIR_TYPE_SENDER, .element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_CHANNEL, .element=XR_XIR_I64}
    };
    XrXirTypes types = {.nodes=nodes, .count=4};
    XrXirFunction function = {0};
    XrXirModule module = {.stage=XR_XIR_BUILT, .functions=&function, .function_count=1, .types=&types};
    XrXirCompileContext context = {.limits=xr_xir_compile_default_limits()};
    const XrCompileResourceLimits limits = XR_RESOURCE_DEFAULT_COMPILER_LIMITS;
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirConstraint sendable = {.markers=XR_XIR_CONSTRAINT_SENDABLE};
    XirChannelSelectOperandKind kind;
    CHECK(xr_xir_compile_type_constraints(&context, &module, 0, legacy, sendable) == XR_XIR_BAD_TYPE);
    CHECK(xir_channel_select_operand_type(&types, legacy, &kind) == XR_XIR_UNIT);
    CHECK(xir_channel_select_operand_type(&types, tx_i64, &kind) == XR_XIR_UNIT);
    CHECK(xir_channel_select_operand_type(&types, rx_i64, &kind) == rx_i64 && kind == XIR_SELECT_OPERAND_RECEIVE);
    CHECK(xir_channel_select_operand_type(&types, rx_string, &kind) == rx_string && kind == XIR_SELECT_OPERAND_RECEIVE);
    CHECK(xr_xir_channel_element(&types, rx_i64) == XR_XIR_I64);
    CHECK(xr_xir_channel_element(&types, rx_string) == XR_XIR_STRING);
    xr_compile_resources_release(context.resources);
}

static void mixed_select(Fixture *f, uint32_t pick) {
    XrtChannelPair integers = {0}, strings = {0};
    OK(xrt_channel_new(&f->endpoints, f->integer, 1, 0, &integers));
    OK(xrt_channel_new(&f->endpoints, f->string, 1, 0, &strings));
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    XrtManagedHeader *text = NULL;
    OK(xrt_managed_root_new(f->billing, &root));
    OK(xrt_managed_frame_enter(root, 1, &frame));
    OK(SLOT_INTO(frame, 0, xrt_string_backing_create(&f->strings, "nine", 4, 0, &slot_out)));
    OK(xrt_managed_slot_borrow(frame, 0, &text));
    XrtManagedHeader *identity = text;
    int64_t integer = 7;
    XrtChannelResult result;
    OK(xrt_channel_try_send(integers.sender, f->integer, &integer, &result)); CHECK(result == XRT_CHANNEL_SENT);
    OK(xrt_channel_try_send(strings.sender, f->string, &text, &result)); CHECK(result == XRT_CHANNEL_SENT);
    OK(xrt_managed_root_destroy(&root));
    xrt_managed_drop(integers.sender);
    xrt_managed_drop(strings.sender);
    XrtChannelArm arms[] = {{XRT_CHANNEL_ARM_RECEIVE, integers.receiver, f->integer, NULL},
        {XRT_CHANNEL_ARM_RECEIVE, strings.receiver, f->string, NULL}};
    XrtChannelSelection *selection = NULL;
    XrtBillingStats before = xrt_billing_owner_stats(f->billing);
    /* One-word payloads live in their arms: the selection is the only block. */
    for (size_t n = 0; n < 8; ++n) {
        xrt_billing_owner_fail_after(f->billing, n);
        XrtManagedStatus status = xrt_channel_select_new(f->billing, arms, 2, XRT_CHANNEL_WAIT, &selection);
        xrt_billing_owner_fail_after(f->billing, SIZE_MAX);
        if (status == XRT_MANAGED_OK) { CHECK(n == 1); break; }
        XrtBillingStats after = xrt_billing_owner_stats(f->billing);
        CHECK(status == XRT_MANAGED_OOM && !selection && before.bytes == after.bytes && before.blocks == after.blocks);
    }
    CHECK(selection);
    /* Keeping the losing receiver lets us verify the exact untouched
     * payload. The selection is now the sole owner of the winning endpoint. */
    xrt_managed_drop(pick ? strings.receiver : integers.receiver);
    XrtChannelWinner winner;
    xrt_billing_owner_fail_after(f->billing, 0);
    OK(xrt_channel_select_poll(selection, pick, false, &winner));
    CHECK(winner.choice == XRT_CHANNEL_SELECTED && winner.arm == pick && winner.result == XRT_CHANNEL_VALUE);
    integer = 0; text = NULL;
    if (pick) {
        REJECT_PROVEN("the received value is taken once with its element plan",
            xrt_channel_select_take(selection, f->integer, &integer));
        OK(xrt_channel_select_take(selection, f->string, &text));
        OK(xrt_channel_try_recv(integers.receiver, f->integer, &integer, &result));
        xrt_managed_drop(integers.receiver);
    } else {
        REJECT_PROVEN("the received value is taken once with its element plan",
            xrt_channel_select_take(selection, f->string, &text));
        OK(xrt_channel_select_take(selection, f->integer, &integer));
        OK(xrt_channel_try_recv(strings.receiver, f->string, &text, &result));
        xrt_managed_drop(strings.receiver);
    }
    xrt_billing_owner_fail_after(f->billing, SIZE_MAX);
    CHECK(result == XRT_CHANNEL_VALUE && integer == 7 && text == identity);
    xrt_channel_select_drop(selection);
    size_t bytes = 0, runes = 0;
    OK(xrt_string_backing_counts((const XrtStringBacking *)text, &bytes, &runes));
    CHECK(bytes == 4 && runes == 4);
    xrt_managed_drop(text);
}

static void exercise_mixed_select(void) {
    Fixture f = {0};
    XrtBillingStats initial = fixture_init(&f);
    CHECK(f.integer && f.string && f.integer != f.string);
    mixed_select(&f, 0);
    mixed_select(&f, 1);
    fixture_drop(&f, initial);
}

int main(int argc, char **argv) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && rejection_probe(argv[1])) {
        exercise_mixed_select();
        return 1;
    }
#endif
    (void)argv;
    CHECK(argc == 1);
    endpoint_types();
    exercise_mixed_select();
    return 0;
}
