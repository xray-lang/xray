/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XIR_CHANNEL_SELECT_FIXTURE_H
#define XIR_CHANNEL_SELECT_FIXTURE_H
#include "runtime/native/xnative_channel.h"
#include "runtime/native/xnative_string_backing_ops.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)

typedef struct Fixture {
    XrtBillingOwner *billing;
    XrtBackingTypes strings;
    XrtChannelTypes endpoints;
    XrtValuePlan *integer, *string;
} Fixture;
static XrtBillingStats fixture_init(Fixture *f) {
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &f->billing));
    XrtBillingStats initial = xrt_billing_owner_stats(f->billing);
    OK(xrt_backing_types_init(f->billing, &f->strings));
    OK(xrt_channel_types_init(f->billing, &f->endpoints));
    XrtValuePlanSpec integer = {.kind=XRT_VALUE_I64, .size=sizeof(int64_t), .alignment=_Alignof(int64_t)};
    size_t owner = 0;
    XrtValuePlanSpec string = {.kind=XRT_VALUE_STRING, .size=sizeof(void *), .alignment=_Alignof(void *),
        .owned_offsets=&owner, .owned_count=1};
    OK(xrt_value_plan_new(f->billing, &integer, &f->integer));
    OK(xrt_value_plan_new(f->billing, &string, &f->string));
    return initial;
}

static void fixture_drop(Fixture *f, XrtBillingStats initial) {
    xrt_value_plan_drop(f->integer);
    xrt_value_plan_drop(f->string);
    xrt_channel_types_drop(&f->endpoints);
    xrt_backing_types_drop(&f->strings);
    XrtBillingStats final = xrt_billing_owner_stats(f->billing);
    CHECK(initial.bytes == final.bytes && initial.blocks == final.blocks);
    xrt_billing_owner_drop(f->billing);
}
#endif
