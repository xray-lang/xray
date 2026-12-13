/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * execution_replaced_error.inc.c - Cross-root replacement and publication rollback
 */
#include "shared/xr_value_format_core.h"

/* Together the message and 16 ordinary Strings exceed the publication's
 * local capacity. The last String belongs to the outgoing literal set. */
enum { REPLACED_FIELDS = 17 };
typedef struct ReplacedProbe {
    XrtBillingOwner *billing;
    XrtExecutionFailure failure;
    uint8_t metadata[512];
    size_t used;
    bool saturated, received;
} ReplacedProbe;

static void replaced_word(ReplacedProbe *probe, uint32_t word) {
    CHECK(probe->used <= sizeof(probe->metadata) - 4);
    for (unsigned n = 0; n < 4; ++n) probe->metadata[probe->used++] = (uint8_t)(word >> (8 * n));
}
static void replaced_name(ReplacedProbe *probe, char letter) {
    replaced_word(probe, 1);
    CHECK(probe->used < sizeof(probe->metadata));
    probe->metadata[probe->used++] = (uint8_t)letter;
}
static void replaced_producer(void *context) {
    ReplacedProbe *probe = context;
    XrtManagedHeader *fields[REPLACED_FIELDS] = {0};
    XrtValueImageSlot slots[REPLACED_FIELDS] = {0};
    size_t offset = 0;
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_STRING, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1},
        {.kind=XRT_VALUE_SUM, .size=sizeof(fields), .alignment=_Alignof(void *), .dynamic_owners=1,
            .field_count=REPLACED_FIELDS, .variant_count=1}
    };
    const XrtValueImageVariant variant = {.field_count=REPLACED_FIELDS};
    const XrtValueImage image = {.types=types, .type_count=2, .slots=slots, .slot_count=REPLACED_FIELDS,
        .variants=&variant, .variant_count=1, .owned_offsets=&offset, .owned_count=1};
    const uint32_t header[] = {XR_ERROR_METADATA_VERSION, XR_ERROR_METADATA_IMAGE_IDS, XR_ERROR_METADATA_ENUM,
        100, sizeof(fields), 2, 0, 1, 0};
    for (size_t i = 0; i < sizeof(header) / sizeof(header[0]); ++i) replaced_word(probe, header[i]);
    replaced_name(probe, 'm');
    replaced_name(probe, 'E');
    replaced_name(probe, 'V');
    replaced_word(probe, REPLACED_FIELDS);
    for (uint32_t i = 0; i < REPLACED_FIELDS; ++i) {
        slots[i] = (XrtValueImageSlot){.type=1, .offset=i * sizeof(void *)};
        replaced_word(probe, 1);
        replaced_word(probe, (uint32_t)slots[i].offset);
        replaced_name(probe, (char)('a' + i));
        fields[i] = i == REPLACED_FIELDS - 1 ? xrt_native_literal_keep(&literal_set, 1, "key\xc3\xa9", 5, 1) :
            xrt_native_string_create("ab\0c", 4, 1);
        CHECK(fields[i]);
    }
    replaced_word(probe, 1);
    XrtManagedHeader *message = xrt_native_string_create("cleanup", 7, 1);
    XrtExec *exec = xrt_exec_current();
    CHECK(message && xrt_fail_message_take(exec, &message, 434, 1) == XRT_STATUS_PANIC && !message);
    if (probe->saturated) atomic_store_explicit(&fields[9]->references, INT32_MAX, memory_order_relaxed);
    XrtStatus status = xrt_fail_replace_error(exec, &image, probe->metadata, probe->used, fields, sizeof(fields));
    if (probe->saturated) {
        CHECK(status == XRT_STATUS_FATAL && xr_signed_rc_read(&fields[9]->references) == INT32_MAX);
        atomic_store_explicit(&fields[9]->references, 1, memory_order_relaxed);
        for (unsigned i = 0; i < REPLACED_FIELDS - 1; ++i) CHECK(xr_signed_rc_read(&fields[i]->references) == 1);
    } else CHECK(status == XRT_STATUS_PANIC);
    for (unsigned i = 0; i < REPLACED_FIELDS; ++i) xrt_managed_drop(fields[i]);
    if (probe->saturated) return;

    XrtExecutionFailure pending = {0};
    xrt_exec_take(exec, &pending);
    CHECK(pending.kind == XRT_FAILURE_MESSAGE_PANIC && pending.replaced);
    XrtManagedHeader *text = pending.detail.message.message;
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
    XrtBillingStats before = xrt_billing_owner_stats(probe->billing);
    xrt_billing_owner_fail_after(probe->billing, 0);
    CHECK(xrt_execution_failure_publish(&pending, probe->billing, true) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(probe->billing, SIZE_MAX);
    CHECK(xrt_billing_owner_stats(probe->billing).blocks == before.blocks && xr_signed_rc_read(&text->references) == 1);
    for (unsigned i = 0; i < REPLACED_FIELDS - 1; ++i) CHECK(xr_signed_rc_read(&fields[i]->references) == 1);
#endif
    CHECK(xrt_execution_failure_publish(&pending, probe->billing, true) == XRT_MANAGED_OK);
    CHECK(xr_signed_rc_read(&text->references) == -1);
    for (unsigned i = 0; i < REPLACED_FIELDS - 1; ++i) CHECK(xr_signed_rc_read(&fields[i]->references) == -1);
    CHECK(xrt_fail_rethrow_take(exec, &pending) == XRT_STATUS_PANIC);
}
static void replaced_receiver(void *context) {
    ReplacedProbe *probe = context;
    XrtManagedHeader *panic = NULL;
    CHECK(xrt_failure_snapshot(xrt_execution_tasks()->values, xrt_task_failure_result(&probe->failure), &panic) == XRT_MANAGED_OK);
    xrt_execution_failure_drop(&probe->failure);
    XrtManagedHeader *saved = xrt_native_panic_info_replaced_error(panic, 1);
    xrt_managed_drop(panic);
    CHECK(saved);
    const uint8_t *data = xrt_native_error_payload(saved, probe->metadata, probe->used, REPLACED_FIELDS * sizeof(void *), 1);
    CHECK(data);
    for (unsigned i = 0; i < REPLACED_FIELDS; ++i) {
        const XrtStringBacking *field = NULL;
        memcpy(&field, data + i * sizeof(field), sizeof(field));
        CHECK(field);
        if (i == REPLACED_FIELDS - 1) CHECK(field->length == 5 && !memcmp(field->bytes, "key\xc3\xa9", 5) &&
            !xr_signed_rc_immortal(&field->managed.references));
        else CHECK(field->length == 4 && !memcmp(field->bytes, "ab\0c", 4));
    }
    xrt_managed_drop(saved);
    probe->received = true;
}
static void managed_replaced_error(void) {
    XrtLocationOwner *map = locations("replaced.xr");
    for (unsigned n = 0; n < 2; ++n) {
        ReplacedProbe probe = {.saturated=n != 0};
        XrtValueRoot root = {0};
        CHECK(xrt_native_values_prepare(&root, &probe.billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(probe.billing));
        CHECK(xrt_run_embedded_owned(map, &probe.failure, replaced_producer, &probe, &root) == XRT_EXECUTION_FAILURE);
        CHECK(xrt_value_root_empty(&root));
        if (probe.saturated) {
            CHECK(probe.failure.kind == XRT_FAILURE_VALUE &&
                probe.failure.detail.value.status == XR_XIR_VALUE_REFCOUNT_LIMIT && !probe.failure.replaced);
            xrt_execution_failure_drop(&probe.failure);
        } else {
            XrtExecutionFailure failure = {0};
            CHECK(xrt_run_embedded(map, &failure, replaced_receiver, &probe) == XRT_EXECUTION_COMPLETED && probe.received);
        }
        CHECK(xrt_billing_owner_stats(probe.billing).blocks == 1);
        xrt_billing_owner_drop(probe.billing);
    }
    xrt_locations_release(map);
}
