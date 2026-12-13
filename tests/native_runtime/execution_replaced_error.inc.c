/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * execution_replaced_error.inc.c - Cross-root replacement and publication rollback
 */
#include "shared/xr_value_format_core.h"

/* Seventeen ordinary Strings exceed the publication's local capacity.
 * The last String belongs to the outgoing literal set. */
enum { REPLACED_FIELDS = 18 };
enum WorkerSource { REPLACED, WORKER_BORROW, WORKER_TAKE };
typedef struct ReplacedProbe {
    enum WorkerSource source;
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
/* TaskResult.Error preserves both the enum identity and a nonzero tag,
 * even when no fields are present. Construction never consumes a status. */
typedef struct OrdinalProbe {
    ReplacedProbe base;
    size_t allowance;
} OrdinalProbe;
static void ordinal_body(OrdinalProbe *probe, bool publish) {
    ReplacedProbe *base = &probe->base;
    const XrtValueImageType type = {.kind=XRT_VALUE_SUM, .size=1, .alignment=1, .sum_tag_size=1, .variant_count=2};
    const XrtValueImageVariant variants[2] = {{0}, {0}};
    const XrtValueImage image = {.types=&type, .type_count=1, .variants=variants, .variant_count=2};
    const uint32_t row[] = {XR_ERROR_METADATA_VERSION, XR_ERROR_METADATA_IMAGE_IDS, XR_ERROR_METADATA_ENUM,
        100, 1, 1, 1, 2, 0};
    for (size_t i=0; i < sizeof(row)/sizeof(row[0]); ++i) replaced_word(base, row[i]);
    replaced_name(base, 'm');
    replaced_name(base, 'E');
    replaced_name(base, 'A');
    replaced_word(base, 0);
    replaced_name(base, 'B');
    replaced_word(base, 0);
    replaced_word(base, 1);

    if (publish) {
        uint8_t error = 1;
        CHECK(xrt_fail_uncaught_error(xrt_exec_current(), &image, base->metadata, base->used,
            &error, sizeof(error)) == XRT_STATUS_ERROR);
        return;
    }
    /* Warm the failure descriptor before denying either allocation. */
    XrtManagedHeader *ordinal = NULL;
    CHECK(xrt_failure_snapshot(xrt_value_root_active(), (XrtTaskResult){.kind=XRT_TASK_ERROR, .value=1},
        &ordinal) == XRT_MANAGED_OK);
    CHECK(xrt_native_task_error_ordinal(ordinal, 2, 1) == 1);
    xrt_managed_drop(ordinal);
    XrtExec *exec = xrt_exec_current();
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
    if (vm_death_name) xrt_billing_owner_fail_after(base->billing, probe->allowance);
#endif
    if (!vm_death_name) CHECK(xrt_fail_cancel(exec, 1) == XRT_STATUS_CANCEL);
    uint8_t metadata[sizeof(base->metadata)], error = 1;
    memcpy(metadata, base->metadata, base->used);
    XrtManagedHeader *saved = xrt_native_error_snapshot(&image, metadata, base->used, &error, sizeof(error), 1);
    CHECK(error == 1 && exec->status == XRT_STATUS_CANCEL);
    XrtExecutionFailure pending = {0};
    xrt_exec_take(exec, &pending);
    CHECK(pending.kind == XRT_FAILURE_VALUE && pending.detail.value.status == XR_XIR_VALUE_CANCELLED);
    xrt_execution_failure_drop(&pending);
    error = 0;
    memset(metadata, 0, base->used);
    const XrtTaskResult *result = xrt_task_failure_snapshot_borrow(saved);
    CHECK(result && result->kind == XRT_TASK_ERROR && result->failure &&
        result->failure->kind == XRT_FAILURE_UNCAUGHT_ERROR);
    CHECK(xrt_native_task_error_ordinal(saved, 2, 1) == 1);
    CHECK(!xrt_native_error_payload(saved, metadata, base->used, 0, 1));
    const uint8_t *data = xrt_native_error_payload(saved, base->metadata, base->used, 1, 1);
    CHECK(data && *data == 1 && exec->status == XRT_STATUS_OK);
    xrt_managed_drop(saved);
}

static void constructed_ordinal(void *context) { ordinal_body(context, false); }
static void pipe_business_error(void *context) { ordinal_body(context, true); }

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
    XrtExec *exec = xrt_exec_current();
    if (probe->saturated) atomic_store_explicit(&fields[9]->references, INT32_MAX, memory_order_relaxed);
    if (vm_death_name) {
        XrtManagedHeader *message = xrt_native_string_create("cleanup", 7, 1);
        xrt_replaced_error_enter(&image, probe->metadata, probe->used, fields, sizeof(fields));
        for (unsigned i = 0; i < REPLACED_FIELDS; ++i) xrt_managed_drop(fields[i]);
        xrt_fatal_message_take(exec, &message, 434, 1);
    }
    XrtManagedHeader *owners[REPLACED_FIELDS];
    memcpy(owners, fields, sizeof(fields));
    if (probe->source == REPLACED) {
        CHECK(xrt_fail_cancel(exec, 1) == XRT_STATUS_CANCEL);
        CHECK(xrt_fail_replace_error(exec, &image, probe->metadata, probe->used, fields, sizeof(fields))
            == XRT_STATUS_CANCEL);
    } else {
        uint8_t metadata[sizeof(probe->metadata)];
        memcpy(metadata, probe->metadata, probe->used);
        if (probe->source == WORKER_BORROW) {
            const XrtErrorClassPlans plans = {&image, NULL, xrt_native_error_sum_plan};
            XrtManagedHeader *saved = xrt_error_snapshot(&image, metadata, probe->used, fields, sizeof(fields), 1, &plans);
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
            XrtBillingStats held = xrt_billing_owner_stats(probe->billing);
            xrt_billing_owner_fail_after(probe->billing, 0);
            CHECK(xrt_managed_publish(probe->billing, saved) == XRT_MANAGED_OOM);
            xrt_billing_owner_fail_after(probe->billing, SIZE_MAX);
            CHECK(xrt_billing_owner_stats(probe->billing).blocks == held.blocks);
#endif
            CHECK(xr_signed_rc_read(&saved->references) == 1);
            for (unsigned i=0; i < REPLACED_FIELDS - 1; ++i) CHECK(xr_signed_rc_read(&owners[i]->references) == 2);
            CHECK(xrt_managed_thaw(&saved) == XRT_MANAGED_OK);
            const uint8_t *payload = xrt_native_error_payload(saved, metadata, probe->used, sizeof(fields), 1);
            const XrtStringBacking *copy = NULL;
            CHECK(payload);
            memcpy(&copy, payload + slots[REPLACED_FIELDS - 1].offset, sizeof(copy));
            CHECK(copy && !xr_signed_rc_immortal(&copy->managed.references) &&
                xr_signed_rc_immortal(&fields[REPLACED_FIELDS - 1]->references));
            CHECK(copy->length == 5 && !memcmp(copy->bytes, "key\xc3\xa9", 5));
            xrt_managed_drop(saved);
            for (unsigned i=0; i < REPLACED_FIELDS - 1; ++i) CHECK(xr_signed_rc_read(&owners[i]->references) == 1);
            CHECK(xrt_fail_worker_error(exec, &image, metadata, probe->used, fields, sizeof(fields), &plans)
                == XRT_STATUS_ERROR);
            CHECK(!memcmp(fields, owners, sizeof(fields)));
        } else {
            CHECK(xrt_native_worker_error_take(exec, &image, metadata, probe->used, fields, sizeof(fields))
                == XRT_STATUS_ERROR);
            for (unsigned i = 0; i < REPLACED_FIELDS; ++i) CHECK(!fields[i]);
        }
        memset(metadata, 0, sizeof(metadata));
    }
    XrtExecutionFailure pending = {0};
    xrt_exec_take(exec, &pending);
    if (probe->source == REPLACED) CHECK(pending.kind == XRT_FAILURE_VALUE && pending.replaced);
    else CHECK(pending.kind == XRT_FAILURE_UNCAUGHT_ERROR && pending.detail.error && !pending.replaced);
    if (probe->source != WORKER_TAKE)
        for (unsigned i = 0; i < REPLACED_FIELDS; ++i) xrt_managed_drop(fields[i]);
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
    XrtBillingStats before = xrt_billing_owner_stats(probe->billing);
    xrt_billing_owner_fail_after(probe->billing, 0);
    CHECK(xrt_execution_failure_publish(&pending, probe->billing, true) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(probe->billing, SIZE_MAX);
    CHECK(xrt_billing_owner_stats(probe->billing).blocks == before.blocks);
    for (unsigned i = 0; i < REPLACED_FIELDS - 1; ++i) CHECK(xr_signed_rc_read(&owners[i]->references) == 1);
#endif
    CHECK(xrt_execution_failure_publish(&pending, probe->billing, true) == XRT_MANAGED_OK);
    for (unsigned i = 0; i < REPLACED_FIELDS - 1; ++i) CHECK(xr_signed_rc_read(&owners[i]->references) == -1);
    CHECK(xrt_fail_rethrow_take(exec, &pending) == (probe->source == REPLACED ? XRT_STATUS_CANCEL : XRT_STATUS_ERROR));
}
static void replaced_receiver(void *context) {
    ReplacedProbe *probe = context;
    XrtManagedHeader *saved = NULL;
    XrtExecutionFailure error = {0};
    if (probe->source == REPLACED) {
        error = (XrtExecutionFailure){.kind=XRT_FAILURE_UNCAUGHT_ERROR, .detail.error=probe->failure.replaced};
        probe->failure.replaced = NULL;
        xrt_execution_failure_drop(&probe->failure);
    } else {
        error = probe->failure;
        probe->failure = (XrtExecutionFailure){0};
    }
    CHECK(xrt_failure_snapshot(xrt_execution_tasks()->values, xrt_task_failure_result(&error), &saved) == XRT_MANAGED_OK);
    xrt_execution_failure_drop(&error);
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
/* The second union member carries a readonly class. The producer's
 * stack, image and plan cache all retire before the second root reads it. */
typedef struct WorkerClassProbe {
    ReplacedProbe base;
    size_t first, selected;
    const XrtValuePlan *plan;
    bool construct;
    XrtManagedHeader *saved[2];
} WorkerClassProbe;

static XrtManagedStatus constructed_class_plan(const void *image, uint32_t type, const XrtValuePlan **empty) {
    return xrt_native_values_bound_class_plan(xrt_value_root_active(), image, type, empty);
}

static void worker_class_producer(void *context) {
    WorkerClassProbe *probe = context;
    ReplacedProbe *base = &probe->base;
    typedef struct ErrorUnion { uint8_t tag; XrtManagedHeader *object; } ErrorUnion;
    const size_t offset = 0;
    const XrtValueImageSlot slots[] = {
        {.type=1, .name_length=3}, {.type=3}, {.type=4, .offset=offsetof(ErrorUnion, object)},
        {.type=5, .offset=offsetof(ErrorUnion, object)}
    };
    const XrtValueImageVariant variants[] = {{.field_count=1}, {.field_count=1}, {.first_field=1, .field_count=1}};
    const XrtValueImageType member = {.kind=XRT_VALUE_SUM, .size=sizeof(void *), .alignment=_Alignof(void *),
        .dynamic_owners=1, .first_field=1, .field_count=1, .variant_count=1};
    const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_STRING, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1},
        {.kind=XRT_VALUE_RECORD, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1, .field_count=1},
        {.kind=XRT_VALUE_CLASS, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1, .element=2},
        member, member,
        {.kind=XRT_VALUE_SUM, .size=sizeof(ErrorUnion), .alignment=_Alignof(ErrorUnion), .dynamic_owners=1,
            .first_field=2, .field_count=2, .sum_tag_size=1, .sum_payload=offsetof(ErrorUnion, object),
            .first_variant=1, .variant_count=2}
    };
    const XrtValueImage image = {.types=types, .type_count=6, .slots=slots, .slot_count=4,
        .variants=variants, .variant_count=3, .owned_offsets=&offset, .owned_count=1, .names="raw", .name_bytes=3};
    const uint32_t header[] = {XR_ERROR_METADATA_VERSION, XR_ERROR_METADATA_IMAGE_IDS, XR_ERROR_METADATA_UNION,
        102, sizeof(ErrorUnion), 6, 1, 2, 4, offsetof(ErrorUnion, object), 5, offsetof(ErrorUnion, object)};
    for (size_t i=0; i < sizeof(header)/sizeof(header[0]); ++i) replaced_word(base, header[i]);
    for (uint32_t n=0; n<2; ++n) {
        if (n) probe->selected = base->used;
        else probe->first = base->used;
        const uint32_t row[] = {XR_ERROR_METADATA_VERSION, XR_ERROR_METADATA_IMAGE_IDS, XR_ERROR_METADATA_ENUM,
            100+n, sizeof(void *), 4+n, 0, 1, 0};
        for (size_t i=0; i < sizeof(row)/sizeof(row[0]); ++i) replaced_word(base, row[i]);
        replaced_name(base, 'm');
        replaced_name(base, n ? 'E' : 'D');
        replaced_name(base, 'V');
        replaced_word(base, 1);
        replaced_word(base, 3);
        replaced_word(base, 0);
        replaced_name(base, 'b');
        replaced_name(base, 'B');
        replaced_word(base, 1);
        replaced_word(base, n);
    }
    XrtManagedHeader *text = xrt_native_string_create("ab\0c", 4, 1);
    XrtManagedHeader *object = xrt_native_class_create(&image, 3, &text, 1);
    xrt_managed_drop(text);
    CHECK(xrt_native_values_bound_class_plan(xrt_value_root_current(1), &image, 3, &probe->plan) == XRT_MANAGED_OK);
    CHECK(xrt_value_plan_retain((XrtValuePlan *)probe->plan));
    XrtExec *exec = xrt_exec_current();
    if (probe->construct) {
        ErrorUnion error = {.object=object};
        uint8_t metadata[sizeof(base->metadata)];
        memcpy(metadata, base->metadata, base->used);
        XrtManagedHeader *local = xrt_native_error_snapshot(&image, metadata, base->used, &error, sizeof(error), 1);
        CHECK(xrt_managed_publish(base->billing, local) == XRT_MANAGED_TRANSFER);
        CHECK(xr_signed_rc_read(&local->references) == 1 && xr_signed_rc_read(&object->references) == 2);
        xrt_managed_drop(local);
        CHECK(xr_signed_rc_read(&object->references) == 1);
        error.tag = 1;
        const XrtErrorClassPlans plans = {&image, constructed_class_plan, xrt_native_error_sum_plan};
        probe->saved[0] = xrt_native_error_snapshot(&image, metadata, base->used, &error, sizeof(error), 0);
        probe->saved[1] = xrt_error_snapshot(&image, metadata, base->used, &error, sizeof(error), 1, &plans);
        CHECK(error.tag == 1 && error.object == object && xr_signed_rc_read(&object->references) == 3);
        memset(metadata, 0, sizeof(metadata));
        xrt_managed_drop(error.object);
        for (size_t i=0; i<2; ++i) {
            CHECK(xrt_managed_publish(base->billing, probe->saved[i]) == XRT_MANAGED_OK);
            CHECK(xr_signed_rc_read(&probe->saved[i]->references) == -1);
        }
        CHECK(xr_signed_rc_read(&object->references) == -2 && exec->status == XRT_STATUS_OK);
        return;
    }
    for (uint8_t n=0; n<2; ++n) {
        ErrorUnion error = {.tag=n, .object=object};
        if (!n) CHECK(xrt_managed_retain(object));
        CHECK(xrt_native_worker_error_take(exec, &image, base->metadata, base->used, &error, sizeof(error))
            == XRT_STATUS_ERROR);
        for (size_t j=0; j<sizeof(error); ++j) CHECK(!((uint8_t *)&error)[j]);
        XrtExecutionFailure pending = {0};
        xrt_exec_take(exec, &pending);
        CHECK(pending.kind == XRT_FAILURE_UNCAUGHT_ERROR && pending.detail.error);
        if (!n) {
            CHECK(xrt_execution_failure_publish(&pending, base->billing, false) == XRT_MANAGED_TRANSFER);
            CHECK(xrt_execution_failure_publish(&pending, base->billing, true) == XRT_MANAGED_TRANSFER);
            xrt_execution_failure_drop(&pending);
            CHECK(xr_signed_rc_read(&object->references) == 1);
        } else {
            CHECK(xrt_execution_failure_publish(&pending, base->billing, true) == XRT_MANAGED_OK);
            CHECK(xr_signed_rc_read(&object->references) == -1);
            CHECK(xrt_fail_rethrow_take(exec, &pending) == XRT_STATUS_ERROR);
        }
    }
}

static void check_worker_class_snapshot(WorkerClassProbe *probe, XrtManagedHeader *saved) {
    ReplacedProbe *base = &probe->base;
    CHECK(!xrt_native_error_payload(saved, base->metadata + probe->first, probe->selected - probe->first, 0, 1));
    const void *data = xrt_native_error_payload(saved, base->metadata + probe->selected,
        base->used - probe->selected, sizeof(void *), 1);
    CHECK(data);
    const XrtManagedHeader *object = NULL, *text = NULL;
    memcpy(&object, data, sizeof(object));
    CHECK(xrt_class_string_field_borrow(object, probe->plan, 0, &text) == XRT_MANAGED_OK);
    const XrtStringBacking *backing = (const XrtStringBacking *)text;
    CHECK(backing && backing->length == 4 && !memcmp(backing->bytes, "ab\0c", 4));
    xrt_managed_drop(saved);
}

static void *constructed_class_receiver(void *context) {
    WorkerClassProbe *probe = context;
    for (size_t i=0; i<2; ++i) check_worker_class_snapshot(probe, probe->saved[i]);
    xrt_value_plan_drop((XrtValuePlan *)probe->plan);
    probe->base.received = true;
    return NULL;
}

static void worker_class_receiver(void *context) {
    WorkerClassProbe *probe = context;
    ReplacedProbe *base = &probe->base;
    XrtManagedHeader *saved = NULL;
    CHECK(xrt_failure_snapshot(xrt_execution_tasks()->values, xrt_task_failure_result(&base->failure), &saved) == XRT_MANAGED_OK);
    xrt_execution_failure_drop(&base->failure);
    check_worker_class_snapshot(probe, saved);
    xrt_value_plan_drop((XrtValuePlan *)probe->plan);
    base->received = true;
}

static void managed_replaced_error(void) {
    XrtLocationOwner *map = locations("replaced.xr");
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
    for (size_t n=0; n<2; ++n) {
        OrdinalProbe probe = {.allowance=n};
        XrtValueRoot root = {0};
        CHECK(xrt_native_values_prepare(&root, &probe.base.billing) == XRT_MANAGED_OK);
        VM_FATAL(xrt_run_embedded_owned(map, &probe.base.failure, constructed_ordinal, &probe, &root),
            VALUE_AT(3, "replaced.xr"));
        CHECK(xrt_value_root_drain(&root) == XR_OS_IO_OK);
    }
#endif
    if (!vm_death_name) {
        OrdinalProbe probe = {0};
        XrtValueRoot root = {0};
        CHECK(xrt_native_values_prepare(&root, &probe.base.billing) == XRT_MANAGED_OK &&
            xrt_billing_owner_retain(probe.base.billing));
        CHECK(xrt_run_embedded_owned(map, &probe.base.failure, constructed_ordinal, &probe, &root) == XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&root) && xrt_billing_owner_stats(probe.base.billing).blocks == 1);
        xrt_billing_owner_drop(probe.base.billing);
    }
    for (unsigned n = 0; n < 2; ++n) {
        ReplacedProbe probe = {.saturated=n != 0};
        XrtValueRoot root = {0};
        CHECK(xrt_native_values_prepare(&root, &probe.billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(probe.billing));
        if (probe.saturated) {
            VM_FATAL(xrt_run_embedded_owned(map, &probe.failure, replaced_producer, &probe, &root),
                VM_VALUE_FAILURE(5,"unknown source"));
            CHECK(xrt_value_root_drain(&root) == XR_OS_IO_OK);
        } else {
            static const char expected[] = "[Uncaught Panic] E0434: cleanup\n[Replaced Error] E.V("
                "\"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", "
                "\"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"ab\0c\", \"key\xc3\xa9\")\n";
            if (vm_death_enter_bytes(__func__, __LINE__, 1, "-", expected, sizeof(expected) - 1)) {
                (void)xrt_run_embedded_owned(map, &probe.failure, replaced_producer, &probe, &root);
                exit(2);
            }
            if (!vm_death_name) {
                CHECK(xrt_run_embedded_owned(map, &probe.failure, replaced_producer, &probe, &root) == XRT_EXECUTION_FAILURE);
                CHECK(probe.failure.kind == XRT_FAILURE_VALUE && probe.failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
                CHECK(xrt_value_root_empty(&root));
                XrtExecutionFailure failure = {0};
                CHECK(xrt_run_embedded(map, &failure, replaced_receiver, &probe) == XRT_EXECUTION_COMPLETED && probe.received);
            } else CHECK(xrt_value_root_drain(&root) == XR_OS_IO_OK);
        }
        CHECK(xrt_billing_owner_stats(probe.billing).blocks == 1);
        xrt_billing_owner_drop(probe.billing);
    }
    for (unsigned n = WORKER_BORROW; !vm_death_name && n <= WORKER_TAKE; ++n) {
        ReplacedProbe probe = {.source=(enum WorkerSource)n};
        XrtValueRoot root = {0};
        CHECK(xrt_native_values_prepare(&root, &probe.billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(probe.billing));
        CHECK(xrt_run_embedded_owned(map, &probe.failure, replaced_producer, &probe, &root) == XRT_EXECUTION_FAILURE);
        CHECK(probe.failure.kind == XRT_FAILURE_UNCAUGHT_ERROR && xrt_value_root_empty(&root));
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded(map, &failure, replaced_receiver, &probe) == XRT_EXECUTION_COMPLETED && probe.received);
        CHECK(xrt_billing_owner_stats(probe.billing).blocks == 1);
        xrt_billing_owner_drop(probe.billing);
    }
    if (!vm_death_name) {
        WorkerClassProbe probe = {0};
        ReplacedProbe *base = &probe.base;
        XrtValueRoot root = {0};
        CHECK(xrt_native_values_prepare(&root, &base->billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(base->billing));
        CHECK(xrt_run_embedded_owned(map, &base->failure, worker_class_producer, &probe, &root) == XRT_EXECUTION_FAILURE);
        CHECK(base->failure.kind == XRT_FAILURE_UNCAUGHT_ERROR && xrt_value_root_empty(&root));
        XrtExecutionFailure failure = {0};
        CHECK(xrt_run_embedded(map, &failure, worker_class_receiver, &probe) == XRT_EXECUTION_COMPLETED && base->received);
        CHECK(xrt_billing_owner_stats(base->billing).blocks == 1);
        xrt_billing_owner_drop(base->billing);
    }
    if (!vm_death_name) {
        WorkerClassProbe probe = {.construct=true};
        ReplacedProbe *base = &probe.base;
        XrtValueRoot root = {0};
        CHECK(xrt_native_values_prepare(&root, &base->billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(base->billing));
        CHECK(xrt_run_embedded_owned(map, &base->failure, worker_class_producer, &probe, &root) == XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&root));
        xr_thread_t receiver;
        CHECK(xr_thread_create(&receiver, constructed_class_receiver, &probe));
        CHECK(xr_thread_join(receiver, NULL) == 0 && base->received);
        CHECK(xrt_billing_owner_stats(base->billing).blocks == 1);
        xrt_billing_owner_drop(base->billing);
    }
    xrt_locations_release(map);
}
