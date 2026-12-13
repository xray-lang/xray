/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_value_plan.c - Metered immutable descriptions and inline leaf owners
 *
 * KEY CONCEPT:
 *   Plan dependencies are sealed metadata owners. Payload copying retains all
 *   leaves before publication; physical object retirement stays in the kernel.
 */
#include "xnative_value_plan.h"
#include "xnative_status.h"
#include "xnative_task.h"
#include "xray_native_task_array.h"
#include "xnative_values.h"
#include "xnative_channel.h"
#include "xnative_host_file.h"
#include "base/xplatform.h"
#include "xnative_connect.h"
#include "xnative_net_listener.h"
#include "xnative_buffer_storage.h"
#include "xnative_host_stat.h"
#include "xnative_tls_context_storage.h"
#include "shared/xnative_declaration.h"
#include "xnative_managed_root.h"
#include "xnative_backing_types.h"
#include "xnative_map_backing.h"
#include "xnative_array_backing.h"
#include "xnative_class_array.h"
#include "xray_native_array_slice.h"
#include "xray_native_function.h"
#include "base/xchecks.h"
#include "base/xmax_align.h"
#include "base/xmalloc.h"
#include <stdalign.h>
#include <string.h>

struct XrtValuePlan {
    _Atomic(int32_t) references;
    /* Established once by the native environment factory. The plan owns the
     * code lease and outlives every Env that can receive this entry. */
    _Atomic(const void *) native_entry;
    bool checked_leaf_owners;
    bool class_payload_only;
    bool callback_enum;
    bool collection_union;
    bool local_channel;
    /* Nesting of dynamic sums and nullable gates, including this plan. */
    uint32_t owner_depth;
    XrtBillingOwner *billing;
    size_t allocation_bytes, dependency_count;
    XrtValuePlan **dependencies;
    XrtValuePlanSpec view;
    /* A recursive Array handle borrows its element plan from the group
     * owner. The sum keeps the handle alive with the same reference count. */
    XrtValuePlan *group_owner;
    XrtValuePlan *group_array;
    /* Only a last-release metadata owner uses these continuation fields. */
    XrtValuePlan *retirement_parent;
    size_t retirement_next;
};
_Static_assert(sizeof(XrtValuePlan) % alignof(XrtValueSlotSpec) == 0 &&
    sizeof(XrtValueSlotSpec) % alignof(XrtValueParameterSpec) == 0 &&
    sizeof(XrtValueParameterSpec) % alignof(XrtValuePlan *) == 0,
    "one metadata block preserves all receiving vector alignments");

static bool lease_valid(XrtManagedLease lease) {
    return (lease.retain && lease.drop) || (!lease.context && !lease.retain && !lease.drop);
}
static bool signature_empty(XrtValueSignatureSpec signature) {
    return !signature.parameters && !signature.parameter_count && !signature.result && !signature.flags && !signature.throws;
}
XR_UNUSED static bool name_valid(const char *name, size_t length) { return (name != NULL) == (length != 0); }
static bool extent_add(size_t *bytes, size_t count, size_t stride) {
    if (count > (SIZE_MAX - *bytes) / stride) return false;
    *bytes += count * stride;
    return true;
}
static XrtManagedStatus plan_extent(const XrtValuePlanSpec *spec, size_t *bytes, size_t *dependencies) {
    *bytes = sizeof(XrtValuePlan);
    *dependencies = 0;
    if (!extent_add(bytes, spec->owned_count, sizeof(size_t)) ||
        !extent_add(bytes, spec->field_count, sizeof(XrtValueSlotSpec)) ||
        !extent_add(bytes, spec->sum.variant_count, sizeof(XrtValueSumVariantSpec)) ||
        !extent_add(bytes, spec->capture_count, sizeof(XrtValueSlotSpec)) ||
        !extent_add(bytes, spec->signature.parameter_count, sizeof(XrtValueParameterSpec)) ||
        !extent_add(dependencies, spec->field_count, 1) || !extent_add(dependencies, spec->capture_count, 1) ||
        !extent_add(dependencies, spec->signature.parameter_count, 1) ||
        !extent_add(dependencies, spec->nullable.element != NULL, 1) ||
        !extent_add(dependencies, spec->signature.result != NULL, 1) ||
        !extent_add(dependencies, spec->entry.signature != NULL, 1) ||
        !extent_add(dependencies, spec->element != NULL, 1) ||
        !extent_add(dependencies, spec->class_parent != NULL, 1) ||
        !extent_add(bytes, *dependencies, sizeof(XrtValuePlan *))) return XRT_MANAGED_OVERFLOW;
    for (size_t i = 0; i < spec->field_count + spec->capture_count; ++i) {
        XrtValueSlotSpec slot = i < spec->field_count ? spec->fields[i] : spec->captures[i - spec->field_count];
        XRT_PROVEN(name_valid(slot.name, slot.name_length), "a field or capture names itself");
        if (!extent_add(bytes, slot.name_length, 1)) return XRT_MANAGED_OVERFLOW;
    }
    for (size_t i = 0; i < spec->signature.parameter_count; ++i) {
        XrtValueParameterSpec parameter = spec->signature.parameters[i];
        XRT_PROVEN(name_valid(parameter.name, parameter.name_length), "a parameter names itself");
        if (!extent_add(bytes, parameter.name_length, 1)) return XRT_MANAGED_OVERFLOW;
    }
    return XRT_MANAGED_OK;
}
static bool pointer_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_JSON_CONTAINER || xrt_value_kind_is_atomic(kind) || kind == XRT_VALUE_PANIC_INFO || kind == XRT_VALUE_ERASED_ERROR ||
        xrt_value_kind_is_iterator(kind) || kind == XRT_VALUE_STRING || xrt_value_kind_is_channel_endpoint(kind) || xrt_value_kind_is_array(kind) || kind == XRT_VALUE_MAP_STRING_I64 ||
        kind == XRT_VALUE_MAP_STRING_STRING || kind == XRT_VALUE_MAP_STRING_JSON_SCALAR ||
        kind == XRT_VALUE_MAP_STRING_RECORD || kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64 ||
        kind == XRT_VALUE_CELL || kind == XRT_VALUE_SET_I64 || kind == XRT_VALUE_CLASS;
}
static bool scalar_layout(XrtValueKind kind, size_t *size, size_t *alignment) {
    switch (kind) {
        case XRT_VALUE_UNIT: *size = 0; *alignment = 1; return true;
        case XRT_VALUE_BOOL: case XRT_VALUE_I8: case XRT_VALUE_U8: *size = *alignment = 1; return true;
        case XRT_VALUE_I16: case XRT_VALUE_U16: *size = *alignment = 2; return true;
        case XRT_VALUE_I32: case XRT_VALUE_U32: case XRT_VALUE_F32: *size = *alignment = 4; return true;
        case XRT_VALUE_RUNE: case XRT_VALUE_I64: case XRT_VALUE_U64: case XRT_VALUE_F64:
            *size = *alignment = 8; return true;
        default: return false;
    }
}
static XrtBackingArrayKind array_backing_kind(XrtValueKind kind) {
    switch (kind) {
    case XRT_VALUE_ARRAY_I64: return XRT_BACKING_ARRAY_I64;
    case XRT_VALUE_ARRAY_STRING: return XRT_BACKING_ARRAY_STRING;
    case XRT_VALUE_ARRAY_U8: return XRT_BACKING_ARRAY_U8;
    case XRT_VALUE_ARRAY_F64: return XRT_BACKING_ARRAY_F64;
    case XRT_VALUE_ARRAY_BOOL: return XRT_BACKING_ARRAY_BOOL;
    default: return XRT_BACKING_ARRAY_COUNT;
    }
}
static XrtBackingArrayKind writable_class_array_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_ARRAY_I64 || kind == XRT_VALUE_ARRAY_U8 ||
        kind == XRT_VALUE_ARRAY_F64 || kind == XRT_VALUE_ARRAY_STRING ?
        array_backing_kind(kind) : XRT_BACKING_ARRAY_COUNT;
}

static bool nullable_array_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_ARRAY_INLINE || array_backing_kind(kind) != XRT_BACKING_ARRAY_COUNT;
}

static bool nullable_map_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_MAP_STRING_I64 || kind == XRT_VALUE_MAP_STRING_STRING ||
        kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64 ||
        kind == XRT_VALUE_MAP_STRING_JSON_SCALAR || kind == XRT_VALUE_MAP_STRING_RECORD;
}

static const XrtValuePlan *nullable_leaf(const XrtValuePlan *plan) {
    while (plan->view.kind == XRT_VALUE_NULLABLE) plan = plan->view.nullable.element;
    return plan;
}

static bool readonly_class_map_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64;
}

static bool optional_readonly_class_map(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_NULLABLE &&
        readonly_class_map_kind(spec->nullable.element->view.kind);
}

static bool managed_nullable(const XrtValuePlan *plan, bool named) {
    plan = nullable_leaf(plan);
    XrtValueKind kind = plan->view.kind;
    return kind == XRT_VALUE_STRING || kind == XRT_VALUE_CLASS || xrt_value_kind_is_channel_endpoint(kind) || xrt_value_kind_has_fields(kind) ||
        nullable_array_kind(kind) || (named && (kind == XRT_VALUE_MAP_STRING_JSON_SCALAR ||
            kind == XRT_VALUE_MAP_STRING_STRING || kind == XRT_VALUE_MAP_STRING_BOOL ||
            kind == XRT_VALUE_MAP_STRING_F64 || plan->view.json_scalar));
}
static bool record_nested_array(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_ARRAY_INLINE && spec->element &&
        xrt_value_plan_nested_array_element(&spec->element->view);
}

static bool record_scalar_map_array(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_ARRAY_INLINE && spec->element &&
        xrt_value_kind_is_scalar_map(spec->element->view.kind);
}

static bool record_inline_scalar_array(const XrtValuePlanSpec *spec) {
    return record_nested_array(spec) || (spec->kind == XRT_VALUE_ARRAY_INLINE && spec->element &&
        xrt_value_plan_nullable_array_payload(&spec->element->view) != XRT_VALUE_KIND_COUNT);
}

static bool class_string_matrix(const XrtValuePlanSpec *spec) {
    return record_nested_array(spec) && spec->element->view.kind == XRT_VALUE_ARRAY_STRING;
}

static bool class_reference_array(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_ARRAY_INLINE && spec->element &&
        spec->element->view.kind == XRT_VALUE_CLASS && !spec->element->view.class_storage;
}

static bool class_recursive_array(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_ARRAY_INLINE && xrt_value_plan_is_recursive_array_sum(spec->element);
}

static bool inline_record_array(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_ARRAY_INLINE && spec->element && !spec->element->class_payload_only &&
        spec->element->view.kind == XRT_VALUE_RECORD;
}
static bool class_record_array(const XrtValuePlanSpec *spec) {
    if (!inline_record_array(spec)) return false;
    const XrtValuePlanSpec *row = &spec->element->view;
    for (size_t i = 0; i < row->field_count; ++i)
        if (!xrt_value_array_sum_field(row->fields[i].type->view.kind) &&
            !row->fields[i].type->callback_enum) return false;
    return true;
}
static bool class_inline_array(const XrtValuePlanSpec *spec) {
    return class_string_matrix(spec) || class_reference_array(spec) || class_record_array(spec) || class_recursive_array(spec);
}

static bool record_checked_array(const XrtValuePlanSpec *spec) {
    if (spec->kind == XRT_VALUE_ARRAY_BOOL || spec->kind == XRT_VALUE_ARRAY_F64 ||
        spec->kind == XRT_VALUE_ARRAY_STRING) return true;
    return record_inline_scalar_array(spec) || record_scalar_map_array(spec) ||
        (spec->kind == XRT_VALUE_ARRAY_INLINE && spec->element &&
        spec->element->view.json_scalar && spec->element->view.sum.variant_count == XR_XIR_JSON_ARM_COUNT);
}

/* Byte Arrays also occur as leaves of a nested row. Validate their producer
 * before copying ownership into a record or tuple, like the other row kinds. */
static bool record_checked_array_owner(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_ARRAY_U8 || record_checked_array(spec) || inline_record_array(spec);
}

static bool record_map_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_MAP_STRING_I64 || kind == XRT_VALUE_MAP_STRING_STRING ||
        readonly_class_map_kind(kind) || kind == XRT_VALUE_MAP_STRING_JSON_SCALAR ||
        kind == XRT_VALUE_MAP_STRING_RECORD;
}

static bool optional_record_map_field(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_NULLABLE &&
        spec->nullable.element->view.kind == XRT_VALUE_MAP_STRING_RECORD;
}

XR_FUNCDEF bool xrt_value_plan_has_local_channel(const XrtValuePlan *plan) {
    return plan && plan->local_channel;
}

static bool plan_local_channel(const XrtValuePlanSpec *spec) {
    if (xrt_value_kind_is_local_channel(spec->kind) || xrt_value_plan_has_local_channel(spec->element) ||
        xrt_value_plan_has_local_channel(spec->nullable.element)) return true;
    for (size_t f = 0; f < spec->field_count; ++f)
        if (xrt_value_plan_has_local_channel(spec->fields[f].type)) return true;
    return false;
}

static bool plan_has_checked_leaf_owners(const XrtValuePlanSpec *spec) {
    if (spec->kind == XRT_VALUE_MAP_STRING_BOOL || spec->kind == XRT_VALUE_MAP_STRING_F64 ||
        spec->kind == XRT_VALUE_MAP_STRING_I64 ||
        record_inline_scalar_array(spec) || record_scalar_map_array(spec) ||
        xrt_value_kind_is_atomic(spec->kind) ||
        xrt_value_kind_is_channel_endpoint(spec->kind) || xrt_value_kind_is_task_array(spec->kind)) return true;
    if (spec->kind == XRT_VALUE_NULLABLE) {
        const XrtValuePlan *element = spec->nullable.element;
        return element->checked_leaf_owners || nullable_array_kind(element->view.kind) ||
            nullable_map_kind(element->view.kind);
    }
    if (xrt_value_kind_has_fields(spec->kind)) {
        for (size_t i = 0; i < spec->field_count; ++i)
            if (spec->fields[i].type->checked_leaf_owners ||
                record_map_kind(spec->fields[i].type->view.kind) ||
                record_checked_array_owner(&spec->fields[i].type->view) ||
                class_reference_array(&spec->fields[i].type->view) ||
                class_recursive_array(&spec->fields[i].type->view) || class_record_array(&spec->fields[i].type->view)) return true;
    }
    return false;
}
XR_FUNC bool xrt_value_spec_optional_i64(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_NULLABLE && spec->nullable.element && spec->nullable.element->view.kind == XRT_VALUE_I64;
}

static bool scalar_optional(const XrtValuePlan *plan) {
    do {
        plan = plan->view.nullable.element;
    } while (plan->view.kind == XRT_VALUE_NULLABLE);
    return plan->view.kind == XRT_VALUE_I64 || plan->view.kind == XRT_VALUE_BOOL ||
        plan->view.kind == XRT_VALUE_F64;
}

static bool class_optional_enum(const XrtValuePlanSpec *spec) {
    if (spec->kind != XRT_VALUE_NULLABLE || !spec->nullable.element) return false;
    const XrtValuePlan *element = spec->nullable.element;
    return xrt_value_plan_is_recursive_array_sum(element) || xrt_value_spec_payloadless_sum(&element->view) ||
        xrt_value_plan_array_sum(&element->view, false);
}
static bool class_only_field(const XrtValuePlanSpec *spec) {
    return class_optional_enum(spec) || xrt_value_spec_optional_i64(spec) ||
        xrt_value_spec_payloadless_sum(spec) || spec->json_scalar;
}
static bool writable_class_scalar(const XrtValuePlanSpec *spec) {
    return xrt_class_scalar_field_supported(spec->kind) || class_only_field(spec);
}
static bool writable_class_map(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_MAP_STRING_STRING || spec->kind == XRT_VALUE_MAP_STRING_JSON_SCALAR;
}
static bool writable_class_string(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_STRING || (spec->kind == XRT_VALUE_NULLABLE &&
        spec->nullable.element->view.kind == XRT_VALUE_STRING);
}
static bool writable_class_reference(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_CLASS && !spec->class_storage && !spec->task_local_key;
}
static bool clearable_class_reference(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_NULLABLE && spec->nullable.element &&
        writable_class_reference(&spec->nullable.element->view);
}
static bool class_string_value_valid(const XrtManagedHeader *owner, uint8_t present) {
    return present == 1 ? xrt_backing_string_matches(owner) : !present && !owner;
}
static bool plan_has_class_only_fields(const XrtValuePlanSpec *spec) {
    if (spec->kind != XRT_VALUE_RECORD || spec->record_scalar_optionals || spec->record_json_fields ||
        spec->record_array_rows) return false;
    for (size_t i = 0; i < spec->field_count; ++i) {
        const XrtValueSlotSpec *field = &spec->fields[i];
        const XrtValuePlanSpec *member = &field->type->view;
        if (xrt_value_kind_is_atomic(member->kind) || class_only_field(member) || class_reference_array(member) ||
            class_recursive_array(member) || class_record_array(member) || xrt_value_plan_is_recursive_array_sum(field->type) ||
            ((field->flags & XRT_VALUE_FIELD_MUTABLE) &&
                (writable_class_map(member) || class_string_matrix(member) ||
                    (writable_class_reference(member) || clearable_class_reference(member))))) return true;
    }
    return false;
}
/* Called once after sum validation. Neither record construction nor class
 * array edits need to rescan the arms of a referenced type. */
static bool record_callback_enum(const XrtValuePlanSpec *spec) {
    if (spec->kind != XRT_VALUE_SUM || spec->owned_count) return false;
    if (spec->dynamic_owners) {
        bool callback = false;
        for (size_t i = 0; i < spec->sum.variant_count; ++i) {
            XrtValueSumVariantSpec arm = spec->sum.variants[i];
            for (size_t n = 0; n < arm.field_count; ++n) {
                const XrtValuePlanSpec *field = &spec->fields[arm.field_begin + n].type->view;
                if (field->kind != XRT_VALUE_FUNCTION) continue;
                if (arm.field_count != 1 || !(field->signature.flags & XRT_VALUE_SENDABLE) ||
                    (field->signature.flags & XRT_VALUE_C_ABI)) return false;
                callback = true;
            }
        }
        return callback;
    }
    return false;
}
static bool record_payload_enum(const XrtValuePlan *plan) {
    if (plan->callback_enum) return true;
    const XrtValuePlanSpec *spec = &plan->view;
    size_t tag = spec->sum.tag_size;
    /* The admitted sum plan fixes payload offsets and the aggregate extent.
     * A fieldless alternative requires a real, canonical tag. */
    if (spec->kind != XRT_VALUE_SUM || spec->field_count != 1 ||
        spec->sum.variant_count <= 1 || spec->owned_count ||
        !xrt_payloadless_sum_layout(spec->sum.variant_count, tag, tag, tag)) return false;
    XrtValueKind payload = spec->fields[0].type->view.kind;
    return spec->dynamic_owners ? payload == XRT_VALUE_ARRAY_STRING : payload == XRT_VALUE_RUNE;
}
static bool record_field(const XrtValuePlan *plan, bool named, bool scalar_optionals) {
    if (plan->class_payload_only) return false;
    XrtValueKind kind = plan->view.kind;
    return kind == XRT_VALUE_I64 || kind == XRT_VALUE_BOOL || kind == XRT_VALUE_F64 || kind == XRT_VALUE_RUNE ||
        plan->view.json_scalar || (!named && (kind == XRT_VALUE_U8 || kind == XRT_VALUE_MAP_STRING_JSON_SCALAR ||
            kind == XRT_VALUE_MAP_STRING_I64 || kind == XRT_VALUE_MAP_STRING_STRING ||
            readonly_class_map_kind(kind) || kind == XRT_VALUE_MAP_STRING_RECORD ||
            (kind == XRT_VALUE_NULLABLE && plan->view.nullable.element->view.kind == XRT_VALUE_MAP_STRING_STRING) ||
            optional_readonly_class_map(&plan->view) ||
            kind == XRT_VALUE_ARRAY_BOOL || kind == XRT_VALUE_ARRAY_F64 || kind == XRT_VALUE_ARRAY_STRING ||
            record_nested_array(&plan->view) || record_scalar_map_array(&plan->view) ||
            class_reference_array(&plan->view) || class_record_array(&plan->view) ||
            xrt_value_spec_payloadless_sum(&plan->view))) ||
        class_recursive_array(&plan->view) || xrt_value_plan_is_recursive_array_sum(plan) ||
        kind == XRT_VALUE_STRING || kind == XRT_VALUE_ARRAY_I64 || kind == XRT_VALUE_ARRAY_U8 ||
        xrt_value_kind_is_channel_endpoint(kind) || xrt_value_kind_has_fields(kind) ||
        (kind == XRT_VALUE_CLASS && (named || !plan->view.class_storage)) ||
        (named && (kind == XRT_VALUE_ARRAY_STRING || kind == XRT_VALUE_FIXED_INT ||
            xrt_value_kind_is_atomic(kind) ||
            record_map_kind(kind) || record_checked_array(&plan->view) || xrt_value_kind_is_task_array(kind) ||
            class_only_field(&plan->view) ||
            class_reference_array(&plan->view) || class_record_array(&plan->view) || record_payload_enum(plan))) ||
        (kind == XRT_VALUE_NULLABLE && ((named && optional_record_map_field(&plan->view)) ||
            (!named && class_optional_enum(&plan->view)) || managed_nullable(plan, named) ||
            (scalar_optionals ? scalar_optional(plan) : xrt_value_spec_optional_i64(&plan->view))));
}
/* The task timeout carrier pairs its owner-free error union with a flag.
 * Both arms contain fieldless enums and can be copied as ordinary bytes. */
static bool timeout_tuple_union(const XrtValuePlanSpec *parent,const XrtValueSlotSpec *slots) {
    if (parent->kind!=XRT_VALUE_TUPLE || parent->field_count!=2 || !slots[0].type || !slots[1].type ||
        slots[1].type->view.kind!=XRT_VALUE_BOOL) return false;
    const XrtValuePlanSpec *sum=&slots[0].type->view;
    return sum->kind==XRT_VALUE_SUM && xrt_value_spec_owner_free(sum) &&
        sum->sum.variant_count==2 && sum->field_count==2 && sum->sum.variants[0].field_count==1 &&
        sum->sum.variants[1].field_count==1 &&
        xrt_value_spec_payloadless_sum(&sum->fields[0].type->view) &&
        xrt_value_spec_payloadless_sum(&sum->fields[1].type->view);
}

static bool capture_type(const XrtValuePlan *plan) {
    XrtValueKind kind = plan->view.kind;
    return kind == XRT_VALUE_BOOL || kind == XRT_VALUE_I64 || kind == XRT_VALUE_U8 ||
        kind == XRT_VALUE_U64 || kind == XRT_VALUE_F64 || kind == XRT_VALUE_FUNCTION || kind == XRT_VALUE_STRING ||
        kind == XRT_VALUE_MAP_STRING_I64 || kind == XRT_VALUE_CELL || kind == XRT_VALUE_ATOMIC_I64 || xrt_value_plan_json_capture(&plan->view);
}
static bool zero_bytes_are_null(void);
static uint32_t slot_owner_depth(const XrtValueSlotSpec *, size_t count);

static bool layout_slots(const XrtValuePlanSpec *spec, const XrtValueSlotSpec *slots, size_t count, bool record) {
    const bool extended_record_fields = spec->record_scalar_optionals || spec->record_json_fields || spec->record_array_rows;
    if (extended_record_fields && !count) return false;
    /* Portable C has no empty structure. Its one private padding byte carries
     * no language field and is shared with bytecode's physical home. A declared
     * align(N) pads that home and raises the record's alignment. */
    if (record && !count)
        return spec->kind == XRT_VALUE_RECORD && !spec->owned_count && !spec->dynamic_owners && spec->alignment &&
            (spec->alignment & (spec->alignment - 1)) == 0 && spec->size == spec->alignment;
    bool named = spec->kind == XRT_VALUE_RECORD;
    bool timeout_union = record && timeout_tuple_union(spec,slots);
    bool dynamic = false, scalar_optional_field = false, json_field = false, array_rows = false;
    size_t end = 0, alignment = 1, owned = 0;
    for (size_t i = 0; i < count; ++i) {
        XrtValueSlotSpec field = slots[i];
        bool snapshot = field.type && spec->record_array_rows && inline_record_array(&field.type->view);
        if (!field.type || (record ? (!snapshot && !record_field(field.type,named,spec->record_scalar_optionals) && !(timeout_union && !i)) ||
            named != (field.name_length != 0) :
            !capture_type(field.type))) return false;
        const XrtValuePlanSpec *type = &field.type->view;
        if (extended_record_fields) {
            /* A value-record extension authorizes only the exact fields
             * certified by its own flag. Class-only rows remain separate. */
            if ((type->json_scalar && !spec->record_json_fields) ||
                (xrt_value_spec_optional_i64(type) && !spec->record_scalar_optionals) ||
                xrt_value_kind_is_atomic(type->kind) || xrt_value_spec_payloadless_sum(type) ||
                class_optional_enum(type) || class_reference_array(type) || class_recursive_array(type) ||
                (inline_record_array(type) && (!snapshot || field.flags)) ||
                xrt_value_plan_is_recursive_array_sum(field.type) ||
                (field.flags && (writable_class_map(type) || class_string_matrix(type) ||
                    (writable_class_reference(type) || clearable_class_reference(type))))) return false;
            scalar_optional_field |= type->kind == XRT_VALUE_NULLABLE && scalar_optional(field.type);
            json_field |= type->json_scalar;
            array_rows |= snapshot;
        }
        dynamic |= type->dynamic_owners;
        if (field.flags && (!named || field.flags != XRT_VALUE_FIELD_MUTABLE ||
            (writable_class_array_kind(type->kind) == XRT_BACKING_ARRAY_COUNT && !class_inline_array(type) &&
                !writable_class_scalar(type) && !writable_class_string(type) && !writable_class_map(type) &&
                !(writable_class_reference(type) || clearable_class_reference(type)))))
            return false;
        if (type->alignment > alignment) alignment = type->alignment;
        if (end > SIZE_MAX - (type->alignment - 1)) return false;
        size_t offset = (end + type->alignment - 1) & ~(type->alignment - 1);
        if (field.offset != offset || offset > spec->size || type->size > spec->size - offset) return false;
        end = offset + type->size;
        for (size_t n = 0; n < type->owned_count; ++n) {
            if (owned == spec->owned_count || spec->owned_offsets[owned++] != offset + type->owned_offsets[n]) return false;
        }
    }
    /* A record declaration may raise its alignment above what its fields need;
     * offsets stay natural, so only the total extent is padded to that promise. */
    size_t required = named && spec->alignment > alignment ? spec->alignment : alignment;
    if (!required || (required & (required - 1))) return false;
    return (!spec->record_scalar_optionals || scalar_optional_field) &&
        (!spec->record_json_fields || json_field) && spec->record_array_rows == array_rows && dynamic == spec->dynamic_owners &&
        (!dynamic || zero_bytes_are_null()) &&
        owned == spec->owned_count && required == spec->alignment &&
        end <= SIZE_MAX - (required - 1) && spec->size == ((end + required - 1) & ~(required - 1));
}
static bool signature_payload_valid(const XrtValuePlan *plan) {
    if (!plan || plan->class_payload_only || plan->view.kind == XRT_VALUE_JSON_CONTAINER) return false;
    while (plan->view.kind == XRT_VALUE_NULLABLE)
        plan = plan->view.nullable.element;
    return plan->view.kind != XRT_VALUE_MAP_STRING_RECORD &&
        (!plan->view.dynamic_owners || plan->view.json_scalar || xrt_value_kind_has_fields(plan->view.kind));
}
static bool signature_fieldless(const XrtValuePlan *plan) {
    return plan && plan->view.kind == XRT_VALUE_SUM && !plan->view.field_count &&
        !plan->view.owned_count && !plan->view.dynamic_owners;
}
static bool signature_error_valid(const XrtValueSignatureSpec *signature, const XrtValuePlan *error) {
    if (signature->flags & XRT_VALUE_C_ABI) return false;
    if (signature->result->view.kind != XRT_VALUE_UNIT)
        return signature->result->view.kind == XRT_VALUE_RECORD && signature_fieldless(error);
    bool scoped_bytes = signature->parameter_count == 1 && signature->parameters &&
        signature->parameters[0].type &&
        signature->parameters[0].type->view.kind == XRT_VALUE_MUTABLE_WINDOW_U8;
    if ((signature->parameter_count && !scoped_bytes) ||
        error->view.kind != XRT_VALUE_SUM || !error->view.sum.variant_count)
        return false;
    for (size_t i = 0; i < error->view.field_count; ++i)
        if (!xrt_value_plain_error_field(error->view.fields[i].type->view.kind)) return false;
    return true;
}
static bool signature_valid(const XrtValueSignatureSpec *signature, const XrtValuePlan *error) {
    if (!signature_payload_valid(signature->result) || signature->throws != (error != NULL) ||
        (error && !signature_error_valid(signature, error)) ||
        (signature->flags & ~(XRT_VALUE_NO_SUSPEND | XRT_VALUE_C_ABI | XRT_VALUE_SENDABLE)) ||
        ((signature->flags & XRT_VALUE_C_ABI) && (!(signature->flags & XRT_VALUE_NO_SUSPEND) ||
            (signature->flags & XRT_VALUE_SENDABLE)))) return false;
    for (size_t i = 0; i < signature->parameter_count; ++i) {
        XrtValueParameterSpec parameter = signature->parameters[i];
        if (!signature_payload_valid(parameter.type)) return false;
        bool scoped_bytes = parameter.type->view.kind == XRT_VALUE_MUTABLE_WINDOW_U8;
        if ((scoped_bytes && (signature->parameter_count != 1 || signature->result->view.kind != XRT_VALUE_UNIT ||
                (signature->flags & XRT_VALUE_C_ABI) || parameter.mode != XR_PARAM_READ || parameter.escaping)) ||
            (error && (parameter.mode != XR_PARAM_READ || parameter.escaping ||
                (parameter.type->view.kind != XRT_VALUE_STRING && parameter.type->view.kind != XRT_VALUE_BOOL &&
                 parameter.type->view.kind != XRT_VALUE_I64 &&
                 !scoped_bytes && !signature_fieldless(parameter.type)))) ||
            !xr_param_mode_is_valid(parameter.mode) ||
            (parameter.escaping && parameter.type->view.kind != XRT_VALUE_FUNCTION) ||
            (parameter.mode == XR_PARAM_REF && parameter.type->view.kind != XRT_VALUE_CELL &&
                !(signature->parameter_count == 1 && !error && !(signature->flags & XRT_VALUE_C_ABI) &&
                    ((parameter.type->view.kind == XRT_VALUE_CLASS && signature->result->view.kind == XRT_VALUE_UNIT) ||
                     (parameter.type->view.kind == XRT_VALUE_I64 &&
                        (signature->result->view.kind == XRT_VALUE_I64 || signature->result->view.kind == XRT_VALUE_BOOL))))) ||
            (parameter.type->view.kind == XRT_VALUE_CELL && parameter.mode != XR_PARAM_REF)) return false;
    }
    return true;
}
static bool nullable_valid(const XrtValuePlanSpec *spec) {
    const XrtValuePlan *element = spec->nullable.element;
    if (!element || element->class_payload_only || spec->nullable.tag_offset ||
        spec->nullable.payload_offset != element->view.alignment ||
        spec->alignment != element->view.alignment || element->view.size > SIZE_MAX - spec->nullable.payload_offset)
        return false;
    XrtValueKind kind = element->view.kind;
    size_t scalar_size, scalar_alignment;
    if (!scalar_layout(kind, &scalar_size, &scalar_alignment) && kind != XRT_VALUE_STRING && !xrt_value_kind_has_fields(kind) &&
        kind != XRT_VALUE_CLASS && kind != XRT_VALUE_NULLABLE && kind != XRT_VALUE_FIXED_INT && kind != XRT_VALUE_SUM &&
        kind != XRT_VALUE_PANIC_INFO && kind != XRT_VALUE_ERASED_ERROR && !nullable_map_kind(kind) &&
        !nullable_array_kind(kind) && !xrt_value_kind_is_channel_endpoint(kind)) return false;
    size_t end = spec->nullable.payload_offset + element->view.size;
    if (end > SIZE_MAX - (spec->alignment - 1) ||
        spec->size != ((end + spec->alignment - 1) & ~(spec->alignment - 1)) ||
        spec->owned_count != element->view.owned_count || spec->dynamic_owners != element->view.dynamic_owners)
        return false;
    for (size_t i = 0; i < spec->owned_count; ++i)
        if (spec->owned_offsets[i] != spec->nullable.payload_offset + element->view.owned_offsets[i]) return false;
    return true;
}
static bool host_stat_optional_i64(const XrtValuePlanSpec *spec) {
    XrtValuePlanSpec element;
    return spec->kind == XRT_VALUE_NULLABLE && spec->size == sizeof(XrtHostStatOptionalI64) &&
        spec->alignment == _Alignof(XrtHostStatOptionalI64) &&
        spec->nullable.tag_offset == offsetof(XrtHostStatOptionalI64, present) &&
        spec->nullable.payload_offset == offsetof(XrtHostStatOptionalI64, value) &&
        xrt_value_plan_view(spec->nullable.element, &element) == XRT_MANAGED_OK && element.kind == XRT_VALUE_I64;
}

XR_FUNC bool xrt_host_stat_row_matches(const XrtValuePlanSpec *spec) {
    static const size_t offsets[] = {offsetof(XrtHostStatRow, size), offsetof(XrtHostStatRow, mode),
        offsetof(XrtHostStatRow, mtime), offsetof(XrtHostStatRow, atime), offsetof(XrtHostStatRow, ctime),
        offsetof(XrtHostStatRow, uid), offsetof(XrtHostStatRow, gid), offsetof(XrtHostStatRow, is_file),
        offsetof(XrtHostStatRow, is_dir), offsetof(XrtHostStatRow, is_symlink), offsetof(XrtHostStatRow, device),
        offsetof(XrtHostStatRow, inode)};
    if (!spec || spec->kind != XRT_VALUE_RECORD || spec->owned_count || spec->size != sizeof(XrtHostStatRow) ||
        spec->alignment != _Alignof(XrtHostStatRow) || !spec->fields ||
        spec->field_count != sizeof(offsets) / sizeof(*offsets)) return false;
    _Static_assert(sizeof(offsets) / sizeof(*offsets) == XR_NATIVE_FILE_STAT_FIELD_COUNT,
        "the immutable file metadata row and its governed schema match");
    for (uint32_t i = 0; i < XR_NATIVE_FILE_STAT_FIELD_COUNT; ++i) {
        const XrtValueSlotSpec *slot = &spec->fields[i];
        XrtValuePlanSpec field;
        if (slot->flags || slot->offset != offsets[i] ||
            xrt_value_plan_view(slot->type, &field) != XRT_MANAGED_OK || field.owned_count) return false;
        XrNativeTypeTerm type = field.kind == XRT_VALUE_I64 ? XR_NATIVE_TERM_I64 :
            field.kind == XRT_VALUE_BOOL ? XR_NATIVE_TERM_BOOL :
            host_stat_optional_i64(&field) ? XR_NATIVE_TERM_NULLABLE_I64 : XR_NATIVE_TERM_UNADMITTED;
        if (type == XR_NATIVE_TERM_UNADMITTED || xr_native_file_stat_field(i, slot->name, slot->name_length) != type)
            return false;
    }
    return true;
}

static bool class_payload_valid(const XrtValuePlanSpec *spec) {
    if (!spec->element || spec->element->view.kind != XRT_VALUE_RECORD || spec->element->local_channel ||
        spec->element->view.record_scalar_optionals || spec->element->view.record_json_fields ||
        spec->element->view.record_array_rows)
        return false;
    if (spec->class_storage == XR_NATIVE_DECLARATION_FILE_STAT)
        return !spec->class_parent && xrt_host_stat_row_matches(&spec->element->view);
    if (spec->class_storage) {
        bool storage = spec->class_storage == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE ||
            spec->class_storage == XR_NATIVE_DECLARATION_FILE_STORAGE ||
            spec->class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE ||
            spec->class_storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE ||
            spec->class_storage == XR_NATIVE_DECLARATION_BUFFER_STORAGE ||
            spec->class_storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR ||
            spec->class_storage == XR_NATIVE_DECLARATION_BUFFER_PTR ||
            spec->class_storage == XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE;
        return storage && !spec->class_parent && !spec->element->view.field_count;
    }
    const XrtValuePlanSpec *payload = &spec->element->view;
    for (size_t i = 0; i < payload->field_count; ++i) {
        const XrtValueSlotSpec *field = &payload->fields[i];
        const XrtValuePlanSpec *member = &field->type->view;
        const XrtValueKind leaf = nullable_leaf(field->type)->view.kind;
        if (member->kind == XRT_VALUE_FIXED_INT || record_payload_enum(field->type) ||
            xrt_value_kind_is_task_array(member->kind) ||
            (record_inline_scalar_array(member) && !class_string_matrix(member)) ||
            member->kind == XRT_VALUE_MAP_STRING_RECORD ||
            optional_record_map_field(member) ||
            (readonly_class_map_kind(leaf) && field->flags) ||
            (leaf == XRT_VALUE_MAP_STRING_F64 && member->kind != XRT_VALUE_MAP_STRING_F64 &&
                !optional_readonly_class_map(member))) return false;
    }
    if (!spec->class_parent) return true;
    const XrtValuePlanSpec *parent = &spec->class_parent->view;
    if (parent->kind != XRT_VALUE_CLASS || parent->class_storage || parent->element == spec->element) return false;
    const XrtValuePlanSpec *base = &parent->element->view;
    if (base->field_count > payload->field_count) return false;
    for (size_t i = 0; i < base->field_count; ++i) {
        XrtValueSlotSpec inherited = base->fields[i], concrete = payload->fields[i];
        if (inherited.type != concrete.type || inherited.offset != concrete.offset || inherited.flags != concrete.flags ||
            inherited.name_length != concrete.name_length ||
            memcmp(inherited.name, concrete.name, inherited.name_length)) return false;
    }
    return true;
}
static bool zero_bytes_are_null(void) {
    unsigned char zero[sizeof(XrtManagedHeader *)] = {0};
    XrtManagedHeader *owner = (XrtManagedHeader *)(uintptr_t)1;
    memcpy(&owner, zero, sizeof(owner));
    return owner == NULL;
}
static uint32_t slot_owner_depth(const XrtValueSlotSpec *slots, size_t count) {
    uint32_t deepest = 0;
    for (size_t i = 0; i < count; ++i)
        if (slots[i].type->owner_depth > deepest) deepest = slots[i].type->owner_depth;
    return deepest + 1;
}
/* Source types can nest owner-bearing values without bound, while the owner
 * walks recurse once per level, so plan construction caps this depth. */
static uint32_t spec_owner_depth(const XrtValuePlanSpec *spec) {
    return !spec->dynamic_owners ? 0 : spec->kind == XRT_VALUE_NULLABLE ?
        spec->nullable.element->owner_depth + 1 : spec->kind == XRT_VALUE_ENVIRONMENT ?
        slot_owner_depth(spec->captures, spec->capture_count) : slot_owner_depth(spec->fields, spec->field_count);
}
static bool sum_valid(const XrtValuePlanSpec *spec) {
    const XrtValueSumSpec *sum = &spec->sum;
    if (!sum->variants || !sum->variant_count || sum->tag_offset) return false;
    if (sum->tag_size != 0 && sum->tag_size != 1 && sum->tag_size != 2 && sum->tag_size != 4) return false;
    size_t alignment = sum->tag_size ? sum->tag_size : 1;
    size_t payload = sum->payload_offset, fields = 0, extent = 0;
    bool dynamic = false;
    for (size_t v = 0; v < sum->variant_count; ++v) {
        XrtValueSumVariantSpec variant = sum->variants[v];
        if (variant.field_begin != fields || variant.field_count > SIZE_MAX - fields ||
            fields + variant.field_count > spec->field_count) return false;
        size_t end = payload;
        for (size_t f = 0; f < variant.field_count; ++f) {
            const XrtValueSlotSpec *slot = &spec->fields[fields + f];
            if (!slot->type || slot->type->class_payload_only || slot->name || slot->name_length || slot->flags) return false;
            const XrtValuePlanSpec *child = &slot->type->view;
            if (!child->size || !child->alignment || (slot->type->checked_leaf_owners &&
                child->kind != XRT_VALUE_RECORD && !record_inline_scalar_array(child) &&
                !xrt_value_plan_collection_union(spec)) ||
                (child->kind == XRT_VALUE_JSON_CONTAINER && !spec->json_scalar)) return false;
            if (!xrt_value_spec_owner_free(child)) dynamic = true;
            if (child->alignment > alignment) alignment = child->alignment;
            if (end > SIZE_MAX - (child->alignment - 1)) return false;
            size_t offset = (end + child->alignment - 1) & ~(child->alignment - 1);
            if (slot->offset != offset || child->size > SIZE_MAX - offset) return false;
            end = offset + child->size;
        }
        fields += variant.field_count;
        if (end > extent) extent = end;
    }
    if (fields != spec->field_count) return false;
    if (payload != ((sum->tag_size + alignment - 1) & ~(alignment - 1))) return false;
    if (spec->alignment != alignment) return false;
    if (extent > SIZE_MAX - (alignment - 1)) return false;
    if (spec->size != xrt_value_sum_size(extent, alignment)) return false;
    /* Owners in overlapping variants have no fixed offsets, so a sum never
     * lists static owners. Owned fields make it dynamic. Empty is all-zero
     * bytes: tag zero selects variant zero, whose fields are empty when zero
     * by the same rule, down to owner slots that read as NULL. */
    if (spec->owned_count || spec->dynamic_owners != dynamic) return false;
    return !dynamic || zero_bytes_are_null();
}
/* Fixed storage repeats one unsigned scalar element. Its extent and alignment
 * are the element's, so a wider element never restates a second layout rule. */
static bool fixed_int_valid(const XrtValuePlanSpec *spec) {
    XrtValuePlanSpec element;
    if (!spec->element || !spec->count || spec->count > 65535 ||
        xrt_value_plan_view(spec->element, &element) != XRT_MANAGED_OK) return false;
    return xrt_value_kind_is_fixed_element(element.kind) && !element.owned_count &&
        element.size && element.size <= 8 &&
        spec->size == spec->count * element.size && spec->alignment == element.alignment;
}
static bool net_wrapper_storage_valid(const XrtValuePlanSpec *spec) {
    if (spec->kind != XRT_VALUE_CLASS || spec->class_parent || spec->class_storage || !spec->element) return false;
    const XrtValuePlanSpec *row = &spec->element->view;
    if (row->kind != XRT_VALUE_RECORD || row->field_count != 1 || !row->fields || row->dynamic_owners ||
        row->owned_count != 1 || row->size != sizeof(XrtManagedHeader *)) return false;
    const XrtValueSlotSpec *field = row->fields;
    return !field->flags && !field->offset && field->name && field->name_length == sizeof("_storage")-1 &&
        !memcmp(field->name, "_storage", sizeof("_storage")-1) && field->type && field->type->view.kind == XRT_VALUE_CLASS &&
        (spec->net_wrapper_storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE ||
         spec->net_wrapper_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE) &&
        field->type->view.class_storage == spec->net_wrapper_storage;
}

static bool task_key_class_valid(const XrtValuePlanSpec *spec) {
    if (spec->kind!=XRT_VALUE_CLASS || spec->class_parent || spec->class_storage || !spec->element) return false;
    const XrtValuePlanSpec *row=&spec->element->view;
    if (row->kind!=XRT_VALUE_RECORD || row->field_count!=1) return false;
    const XrtValueSlotSpec *field=row->fields;
    return !field->flags && field->name_length==sizeof("_default")-1 &&
        !memcmp(field->name,"_default",field->name_length) && xrt_value_task_key_leaf(field->type->view.kind);
}
static bool context_class_valid(const XrtValuePlanSpec *spec) {
    if (spec->kind!=XRT_VALUE_CLASS || spec->class_parent || spec->class_storage || spec->task_local_key ||
        !spec->element) return false;
    const XrtValuePlanSpec *row=&spec->element->view;
    if (row->kind!=XRT_VALUE_RECORD || row->field_count!=1 || row->owned_count || row->dynamic_owners) return false;
    const XrtValueSlotSpec *field=row->fields;
    return !field->flags && field->name_length==sizeof("_chain")-1 &&
        !memcmp(field->name,"_chain",field->name_length) && field->type->view.kind==XRT_VALUE_I64;
}
static bool json_scalar_sum_valid(const XrtValuePlanSpec *spec) {
    const XrtValueSumSpec *sum = &spec->sum;
    const size_t last_arm = sum->variant_count == XR_XIR_JSON_ARM_COUNT ? XR_XIR_JSON_OBJECT_ARM :
        sum->variant_count == XR_XIR_JSON_STRING_ARM + 1u ? XR_XIR_JSON_STRING_ARM : XR_XIR_JSON_F64_ARM;
    if (sum->variant_count != last_arm + 1u || sum->tag_size != 1 ||
        spec->field_count != last_arm || spec->owned_count || spec->dynamic_owners != (last_arm >= XR_XIR_JSON_STRING_ARM) ||
        sum->variants[XR_XIR_JSON_NULL_ARM].field_count) return false;
    for (size_t arm = XR_XIR_JSON_BOOL_ARM; arm <= last_arm; ++arm) {
        size_t field = arm - XR_XIR_JSON_BOOL_ARM;
        if (sum->variants[arm].field_begin != field || sum->variants[arm].field_count != 1 ||
            spec->fields[field].type->view.kind != xrt_value_json_scalar_arm_kind((XrXirJsonArm)arm))
            return false;
    }
    return true;
}

XR_UNUSED static bool spec_valid(const XrtValuePlanSpec *spec, bool recursive_array) {
    if (!spec->alignment || spec->alignment > XR_ALIGNMENT_LIMIT || (spec->alignment & (spec->alignment - 1)) ||
        spec->size % spec->alignment || !lease_valid(spec->code) ||
        (spec->dynamic_owners && spec->kind != XRT_VALUE_SUM && spec->kind != XRT_VALUE_NULLABLE &&
            spec->kind != XRT_VALUE_ENVIRONMENT &&
            !xrt_value_kind_has_fields(spec->kind)) ||
        (spec->json_scalar && spec->kind != XRT_VALUE_SUM) ||
        ((spec->record_scalar_optionals || spec->record_json_fields || spec->record_array_rows) &&
            spec->kind != XRT_VALUE_RECORD) ||
        (spec->net_wrapper_storage && !net_wrapper_storage_valid(spec)) ||
        (spec->task_local_key && !task_key_class_valid(spec)) ||
        (spec->context_snapshot && !context_class_valid(spec)) ||
        (!xrt_value_kind_has_fields(spec->kind) && spec->kind != XRT_VALUE_SUM && spec->field_count) ||
        (spec->kind != XRT_VALUE_ENVIRONMENT && (spec->capture_count || spec->entry.signature || spec->entry.ordinal)) ||
        (spec->kind != XRT_VALUE_FUNCTION && !signature_empty(spec->signature)) ||
        (spec->kind != XRT_VALUE_NULLABLE && (spec->nullable.element || spec->nullable.tag_offset || spec->nullable.payload_offset)) ||
        (spec->kind != XRT_VALUE_SUM && (spec->sum.variants || spec->sum.variant_count ||
            spec->sum.tag_offset || spec->sum.tag_size || spec->sum.payload_offset)) ||
        (spec->kind != XRT_VALUE_CELL && spec->kind != XRT_VALUE_ARRAY_INLINE &&
            spec->kind != XRT_VALUE_CLASS && spec->kind != XRT_VALUE_FIXED_INT &&
            spec->kind != XRT_VALUE_MAP_STRING_JSON_SCALAR && spec->kind != XRT_VALUE_MAP_STRING_RECORD &&
            spec->kind != XRT_VALUE_FUNCTION && spec->element) ||
        (spec->kind != XRT_VALUE_CLASS && (spec->class_parent || spec->class_storage)) ||
        (spec->kind != XRT_VALUE_FIXED_INT && spec->count)) return false;
    for (size_t i = 0; i < spec->owned_count; ++i) {
        size_t offset = spec->owned_offsets[i];
        if (spec->alignment < alignof(XrtManagedHeader *) || offset % alignof(XrtManagedHeader *) ||
            offset > spec->size || sizeof(XrtManagedHeader *) > spec->size - offset ||
            (i && offset - spec->owned_offsets[i - 1] < sizeof(XrtManagedHeader *)) ||
            (i && offset < spec->owned_offsets[i - 1])) return false;
    }
    if (spec->kind == XRT_VALUE_ARRAY_INLINE && (!spec->element || spec->element->class_payload_only ||
        !spec->element->view.size ||
        (!recursive_array && !xrt_value_plan_inline_array_element(&spec->element->view)))) return false;
    if (spec->kind == XRT_VALUE_MAP_STRING_JSON_SCALAR &&
        (!spec->element || !spec->element->view.json_scalar)) return false;
    if (spec->kind == XRT_VALUE_MAP_STRING_RECORD) {
        XrtValuePlanSpec element;
        if (!xrt_value_plan_fixed_record(spec->element, &element)) return false;
    }
    if (spec->kind == XRT_VALUE_CLASS && !class_payload_valid(spec)) return false;
    if (spec->kind == XRT_VALUE_SUM)
        return sum_valid(spec) && (!spec->json_scalar || json_scalar_sum_valid(spec));
    if (pointer_kind(spec->kind))
        return spec->size == sizeof(XrtManagedHeader *) && spec->alignment == alignof(XrtManagedHeader *) &&
            spec->owned_count == 1 && !spec->owned_offsets[0] &&
            (spec->kind != XRT_VALUE_CELL || (spec->element &&
                (spec->element->view.kind == XRT_VALUE_I64 || spec->element->view.kind == XRT_VALUE_MAP_STRING_I64)));
    if (spec->kind == XRT_VALUE_FUNCTION) return spec->size == sizeof(XrtFunction) &&
        spec->alignment == alignof(XrtFunction) && spec->owned_count == 1 &&
        spec->owned_offsets[0] == offsetof(XrtFunction, owner) && signature_valid(&spec->signature, spec->element);
    if (xrt_value_kind_has_fields(spec->kind)) return layout_slots(spec, spec->fields, spec->field_count, true);
    if (spec->kind == XRT_VALUE_NULLABLE) return nullable_valid(spec);
    if (spec->kind == XRT_VALUE_ENVIRONMENT) return spec->entry.signature &&
        spec->entry.signature->view.kind == XRT_VALUE_FUNCTION &&
        ((!(spec->entry.signature->view.signature.flags & XRT_VALUE_C_ABI) &&
            !spec->entry.signature->view.signature.throws) || !spec->capture_count) &&
        layout_slots(spec, spec->captures, spec->capture_count, false);
    if (spec->owned_count) return false;
    if (xrt_value_kind_is_window(spec->kind))
        return spec->size == sizeof(XrtReadonlyArraySlice) && spec->alignment == alignof(XrtReadonlyArraySlice);
    if (spec->kind == XRT_VALUE_FIXED_INT) return fixed_int_valid(spec);
    size_t size = 0, alignment = 0;
    return scalar_layout(spec->kind, &size, &alignment) && spec->size == size && spec->alignment == alignment;
}
static char *copy_name(char **next, const char *name, size_t length) {
    if (!length) return NULL;
    char *result = *next;
    memcpy(result, name, length);
    *next += length;
    return result;
}
static bool dependency_take(XrtValuePlan *plan, const XrtValuePlan *dependency) {
    if (!dependency || dependency->group_owner == plan || plan->group_owner == dependency) return true;
    if (!xrt_value_plan_retain((XrtValuePlan *)dependency)) return false;
    plan->dependencies[plan->dependency_count++] = (XrtValuePlan *)dependency;
    return true;
}
static bool copy_dependencies(XrtValuePlan *plan, char *names) {
    XrtValuePlanSpec *view = &plan->view;
    XrtValueSlotSpec *fields = (XrtValueSlotSpec *)view->fields, *captures = (XrtValueSlotSpec *)view->captures;
    for (size_t i = 0; i < view->field_count + view->capture_count; ++i) {
        XrtValueSlotSpec *slot = i < view->field_count ? &fields[i] : &captures[i - view->field_count];
        slot->name = copy_name(&names, slot->name, slot->name_length);
        if (!dependency_take(plan, slot->type)) return false;
    }
    XrtValueParameterSpec *parameters = (XrtValueParameterSpec *)view->signature.parameters;
    for (size_t i = 0; i < view->signature.parameter_count; ++i) {
        parameters[i].name = copy_name(&names, parameters[i].name, parameters[i].name_length);
        if (!dependency_take(plan, parameters[i].type)) return false;
    }
    return dependency_take(plan, view->nullable.element) && dependency_take(plan, view->signature.result) &&
        dependency_take(plan, view->entry.signature) && dependency_take(plan, view->element) &&
        dependency_take(plan, view->class_parent);
}
XR_UNUSED static bool plan_vectors_present(const XrtValuePlanSpec *spec) {
    return spec && ((spec->owned_count != 0) == (spec->owned_offsets != NULL)) &&
        ((spec->field_count != 0) == (spec->fields != NULL)) &&
        ((spec->capture_count != 0) == (spec->captures != NULL)) &&
        ((spec->sum.variant_count != 0) == (spec->sum.variants != NULL)) &&
        ((spec->signature.parameter_count != 0) == (spec->signature.parameters != NULL));
}

/* Allocate receiving rows privately. Facts and references are installed only
 * after all views used in validation have been materialized. */
static XrtManagedStatus plan_allocate(XrtBillingOwner *billing, const XrtValuePlanSpec *spec,
    size_t bytes, size_t dependencies, XrtValuePlan **empty, char **names) {
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    if (spec->code.retain && !spec->code.retain(spec->code.context)) {
        xrt_billing_owner_drop(billing);
        return XRT_MANAGED_REFCOUNT;
    }
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, bytes, &memory);
    if (status != XRT_MANAGED_OK) {
        if (spec->code.drop) spec->code.drop(spec->code.context);
        xrt_billing_owner_drop(billing);
        return status;
    }
    XrtValuePlan *plan = memory;
    atomic_init(&plan->references, -1);
    atomic_init(&plan->native_entry, NULL);
    plan->checked_leaf_owners = false;
    plan->collection_union = false;
    plan->local_channel = false;
    plan->class_payload_only = false;
    plan->callback_enum = false;
    plan->owner_depth = 0;
    plan->group_owner = NULL;
    plan->group_array = NULL;
    plan->billing = billing;
    plan->allocation_bytes = bytes;
    plan->dependency_count = 0;
    plan->view = *spec;
    plan->retirement_parent = NULL;
    plan->retirement_next = 0;
    unsigned char *next = (unsigned char *)(plan + 1);
    if (spec->owned_count) memcpy(next, spec->owned_offsets, spec->owned_count * sizeof(size_t));
    plan->view.owned_offsets = spec->owned_count ? (size_t *)next : NULL;
    next += spec->owned_count * sizeof(size_t);
    if (spec->field_count) memcpy(next, spec->fields, spec->field_count * sizeof(XrtValueSlotSpec));
    plan->view.fields = spec->field_count ? (XrtValueSlotSpec *)next : NULL;
    next += spec->field_count * sizeof(XrtValueSlotSpec);
    if (spec->sum.variant_count) memcpy(next, spec->sum.variants,
        spec->sum.variant_count * sizeof(XrtValueSumVariantSpec));
    plan->view.sum.variants = spec->sum.variant_count ? (XrtValueSumVariantSpec *)next : NULL;
    next += spec->sum.variant_count * sizeof(XrtValueSumVariantSpec);
    if (spec->capture_count) memcpy(next, spec->captures, spec->capture_count * sizeof(XrtValueSlotSpec));
    plan->view.captures = spec->capture_count ? (XrtValueSlotSpec *)next : NULL;
    next += spec->capture_count * sizeof(XrtValueSlotSpec);
    if (spec->signature.parameter_count) memcpy(next, spec->signature.parameters, spec->signature.parameter_count * sizeof(XrtValueParameterSpec));
    plan->view.signature.parameters = spec->signature.parameter_count ? (XrtValueParameterSpec *)next : NULL;
    next += spec->signature.parameter_count * sizeof(XrtValueParameterSpec);
    plan->dependencies = dependencies ? (XrtValuePlan **)next : NULL;
    next += dependencies * sizeof(XrtValuePlan *);
    *names = (char *)next;
    *empty = plan;
    return XRT_MANAGED_OK;
}

static void plan_facts(XrtValuePlan *plan) {
    const XrtValuePlanSpec *spec = &plan->view;
    plan->checked_leaf_owners = plan_has_checked_leaf_owners(spec);
    plan->callback_enum = record_callback_enum(spec);
    plan->collection_union = xrt_value_plan_collection_union(spec);
    plan->local_channel = plan_local_channel(spec);
    /* Class construction checks these tags before publishing the payload. The
     * bare row cannot be embedded through a transport that omits that check. */
    plan->class_payload_only = plan_has_class_only_fields(spec);
    plan->owner_depth = spec_owner_depth(spec);
}

/* Raw bytecode cannot rely on the compiler's layout proof. Reuse the
 * plan predicates before construction, including the two reciprocal
 * rows of a recursive group. Neither temporary plan escapes. */
XR_FUNCDEF bool xrt_value_plan_admits_image_row(const XrtValuePlanSpec *spec,
    const XrtValuePlanSpec *array, XrtValueSlotSpec *scratch) {
    if (!plan_vectors_present(spec)) return false;
    if (!array) return spec_valid(spec, false);
    if (!plan_vectors_present(array) || array->kind != XRT_VALUE_ARRAY_INLINE || array->element ||
        spec->kind != XRT_VALUE_SUM || !spec->dynamic_owners || spec->json_scalar ||
        !spec->field_count || scratch != spec->fields) return false;
    size_t variants = spec->sum.variant_count;
    if (!variants || spec->sum.tag_size != (variants == 1 ? 0u : variants <= 256 ? 1u : variants <= 65536 ? 2u : 4u))
        return false;
    XrtValuePlan sum = {.view=*spec}, handle = {.view=*array};
    handle.view.element = &sum;
    if (!spec_valid(&handle.view, true)) return false;
    bool recursive = false;
    for (size_t n = 0; n < spec->field_count; ++n) {
        const XrtValuePlan *field = scratch[n].type;
        if (!field) recursive = true;
        else if (!xrt_value_array_sum_field(field->view.kind) &&
            (field->local_channel || (!class_reference_array(&field->view) &&
                (field->view.kind != XRT_VALUE_CLASS || field->view.class_storage)))) return false;
    }
    if (!recursive) return false;
    for (size_t n = 0; n < spec->field_count; ++n) if (!scratch[n].type) scratch[n].type = &handle;
    bool valid = spec_valid(spec, false);
    for (size_t n = 0; n < spec->field_count; ++n) if (scratch[n].type == &handle) scratch[n].type = NULL;
    return valid;
}

XR_FUNCDEF XrtManagedStatus xrt_value_plan_new(XrtBillingOwner *billing, const XrtValuePlanSpec *spec, XrtValuePlan **empty) {
    /* Plans come from compiled code or verified bytecode images. */
    XRT_PROVEN(billing && empty && !*empty && plan_vectors_present(spec),
        "a value plan spec lists exactly its declared tables");
    size_t bytes = 0, dependencies = 0;
    XrtManagedStatus status = plan_extent(spec, &bytes, &dependencies);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(spec_valid(spec, false), "a value plan spec describes one valid layout");
    if (spec_owner_depth(spec) > XRT_VALUE_OWNER_DEPTH_LIMIT) return XRT_MANAGED_LIMIT;
    XrtValuePlan *plan = NULL;
    char *names = NULL;
    status = plan_allocate(billing, spec, bytes, dependencies, &plan, &names);
    if (status != XRT_MANAGED_OK) return status;
    plan_facts(plan);
    if (!copy_dependencies(plan, names)) { xrt_value_plan_drop(plan); return XRT_MANAGED_REFCOUNT; }
    XR_CHECK(plan->dependency_count == dependencies, "every ordinary receiving edge owns one reference");
    *empty = plan;
    return XRT_MANAGED_OK;
}

static XrtValuePlan *plan_reference_owner(XrtValuePlan *plan) {
    return plan && plan->group_owner ? plan->group_owner : plan;
}

XR_FUNCDEF bool xrt_value_plan_retain(XrtValuePlan *plan) {
    XrtValuePlan *owner = plan_reference_owner(plan);
    return owner && xr_signed_rc_retain(&owner->references);
}

/* Admit a single finite layout cycle through a pointer-sized Array handle.
 * A null field plan names that handle within this private construction only. */
XR_FUNCDEF XrtManagedStatus xrt_value_plan_recursive_array_sum_new(XrtBillingOwner *billing,
    const XrtValuePlanSpec *spec, const XrtValuePlanSpec *array_spec,
    XrtValuePlan **empty_sum, XrtValuePlan **empty_array) {
    /* Recursive groups come from compiled code or verified bytecode images. */
    XRT_PROVEN(billing && empty_sum && empty_array && empty_sum != empty_array && !*empty_sum && !*empty_array &&
        plan_vectors_present(spec) && spec->kind == XRT_VALUE_SUM && spec->dynamic_owners &&
        !spec->json_scalar && !spec->owned_count && !spec->code.context && !spec->code.retain && !spec->code.drop &&
        plan_vectors_present(array_spec) && array_spec->kind == XRT_VALUE_ARRAY_INLINE && !array_spec->element &&
        !array_spec->field_count && !array_spec->capture_count && !array_spec->signature.parameter_count &&
        !array_spec->sum.variant_count && !array_spec->code.context && !array_spec->code.retain &&
        !array_spec->code.drop, "a recursive group pairs one owning sum with its handle-free Array");
    size_t variants = spec->sum.variant_count;
    size_t tag_size = variants == 1 ? 0 : variants <= 256 ? 1 : variants <= 65536 ? 2 : 4;
    XRT_PROVEN(variants && variants <= UINT32_MAX && spec->sum.tag_size == tag_size,
        "a recursive sum has variants and the tag width they need");
    (void)tag_size;
    size_t bytes = 0, dependencies = 0;
    XrtManagedStatus status = plan_extent(spec, &bytes, &dependencies);
    if (status != XRT_MANAGED_OK) return status;
    size_t backedges = 0;
    for (size_t n = 0; n < spec->field_count; ++n) {
        const XrtValuePlan *field = spec->fields[n].type;
        if (!field) ++backedges;
        else XRT_PROVEN(xrt_value_array_sum_field(field->view.kind) ||
            (!field->local_channel && (class_reference_array(&field->view) ||
                (field->view.kind == XRT_VALUE_CLASS && !field->view.class_storage))),
            "a recursive sum field has an admitted family");
    }
    XRT_PROVEN(backedges, "a recursive sum refers back to its Array at least once");
    XrtValuePlan *sum = NULL, *array = NULL;
    char *names = NULL, *array_names = NULL;
    status = plan_allocate(billing, spec, bytes, dependencies, &sum, &names);
    if (status != XRT_MANAGED_OK) return status;
    XrtValuePlanSpec handle = *array_spec;
    handle.element = sum;
    XRT_PROVEN(spec_valid(&handle, true), "the recursive Array handle describes one valid layout");
    status = plan_extent(&handle, &bytes, &dependencies);
    if (status == XRT_MANAGED_OK) status = plan_allocate(billing, &handle, bytes, dependencies, &array, &array_names);
    if (status == XRT_MANAGED_OK) {
        sum->group_array = array;
        array->group_owner = sum;
        XrtValueSlotSpec *fields = (XrtValueSlotSpec *)sum->view.fields;
        for (size_t n = 0; n < sum->view.field_count; ++n) if (!fields[n].type) fields[n].type = array;
        XRT_PROVEN(spec_valid(&sum->view, false), "the closed recursive sum describes one valid layout");
        plan_facts(array);
        plan_facts(sum);
        if (sum->owner_depth > XRT_VALUE_OWNER_DEPTH_LIMIT) status = XRT_MANAGED_LIMIT;
        else if (!copy_dependencies(sum, names)) status = XRT_MANAGED_REFCOUNT;
    }
    if (status != XRT_MANAGED_OK) { xrt_value_plan_drop(sum); return status; }
    XR_CHECK(xrt_value_plan_retain(array), "the completed group publishes two references");
    *empty_sum = sum;
    *empty_array = array;
    return XRT_MANAGED_OK;
}
static bool plan_last(XrtValuePlan *plan) {
    XrSignedRcRelease result = xr_signed_rc_release(&plan->references);
    XR_CHECK(result != XR_SIGNED_RC_INVALID, "immutable metadata references cannot underflow");
    return result == XR_SIGNED_RC_LAST;
}
XR_FUNCDEF void xrt_value_plan_drop(XrtValuePlan *plan) {
    plan = plan_reference_owner(plan);
    if (!plan || !plan_last(plan)) return;
    XrtValuePlan *current = plan;
    while (current) {
        if (current->retirement_next < current->dependency_count) {
            XrtValuePlan *child = plan_reference_owner(current->dependencies[current->retirement_next++]);
            if (plan_last(child)) {
                child->retirement_parent = current;
                current = child;
            }
        } else {
            XrtValuePlan *parent = current->retirement_parent;
            XrtBillingOwner *billing = current->billing;
            XrtManagedLease code = current->view.code;
            size_t bytes = current->allocation_bytes;
            if (current->group_array) {
                XrtValuePlan *array = current->group_array;
                xrt_managed_metadata_free(billing, array, array->allocation_bytes);
                xrt_billing_owner_drop(billing);
            }
            xrt_managed_metadata_free(billing, current, bytes);
            if (code.drop) code.drop(code.context);
            xrt_billing_owner_drop(billing);
            current = parent;
        }
    }
}
XR_FUNCDEF bool xrt_value_plan_bind_native_entry(XrtValuePlan *plan, const void *entry) {
    if (!plan || plan->view.kind != XRT_VALUE_ENVIRONMENT || !entry) return false;
    const void *expected = NULL;
    return atomic_compare_exchange_strong_explicit(&plan->native_entry, &expected, entry,
        memory_order_acq_rel, memory_order_acquire) || expected == entry;
}

XR_FUNCDEF bool xrt_value_plan_matches_native_entry(const XrtValuePlan *plan, const void *entry) {
    return plan && entry && plan->view.kind == XRT_VALUE_ENVIRONMENT &&
        atomic_load_explicit(&plan->native_entry, memory_order_acquire) == entry;
}

XR_FUNCDEF XrtManagedStatus xrt_value_plan_view(const XrtValuePlan *plan, XrtValuePlanSpec *view) {
    XRT_PROVEN(plan && view, "a plan view names its plan and output");
    *view = plan->view;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF bool xrt_value_plan_is_recursive_array_sum(const XrtValuePlan *plan) {
    return plan && plan->group_array;
}
XR_FUNCDEF bool xrt_value_plan_fixed_record(const XrtValuePlan *plan, XrtValuePlanSpec *view) {
    return xrt_value_plan_view(plan, view) == XRT_MANAGED_OK && view->kind == XRT_VALUE_RECORD &&
        !plan->class_payload_only && !view->dynamic_owners && view->alignment &&
        sizeof(XrtManagedHeader) % view->alignment == 0 && view->size <= SIZE_MAX - sizeof(XrtManagedHeader);
}
static bool plan_lease_retain(void *plan) { return xrt_value_plan_retain(plan); }
static void plan_lease_drop(void *plan) { xrt_value_plan_drop(plan); }
XR_FUNCDEF XrtManagedLease xrt_value_plan_lease(XrtValuePlan *plan) {
    return plan ? (XrtManagedLease){plan, plan_lease_retain, plan_lease_drop} : (XrtManagedLease){0};
}
static size_t class_payload_offset(const XrtValuePlanSpec *row) {
    return (sizeof(XrtManagedHeader) + row->alignment - 1) & ~(row->alignment - 1);
}
static void class_dynamic_drop(XrtManagedHeader *box, void *context);
static XrtManagedStatus class_dynamic_owners(XrtManagedHeader *box, void *context,
    XrtManagedOwnerVisitor visit, void *visitor_context);
static XrtManagedStatus inline_payload_backing_bind(XrtBillingOwner *billing,
    const XrtValuePlanSpec *payload, size_t trailing, size_t *shifted_offsets, XrtManagedLease code, XrtManagedOps **empty) {
    XRT_PROVEN(billing && payload && empty && !*empty && payload->alignment &&
        (!payload->owned_count || (payload->owned_offsets && shifted_offsets)), "an inline payload binds into an empty home");
    size_t prefix = class_payload_offset(payload);
    size_t bytes = prefix;
    if (!extent_add(&bytes, payload->size, 1) || !extent_add(&bytes, trailing, 1)) return XRT_MANAGED_OVERFLOW;
    for (size_t i = 0; i < payload->owned_count; ++i)
        shifted_offsets[i] = prefix + payload->owned_offsets[i];
    size_t alignment = payload->alignment > alignof(XrtManagedHeader) ? payload->alignment : alignof(XrtManagedHeader);
    XrtRuntimeTypeSpec physical = {.fixed_size=bytes, .alignment=alignment,
        .capacity_offset=SIZE_MAX, .child_offsets=payload->owned_count ? shifted_offsets : NULL,
        .child_count=payload->owned_count, .code=code};
    XrtRuntimeTypePlan *received = NULL;
    XrtManagedStatus status;
    if (payload->dynamic_owners) {
        physical.drop_payload = class_dynamic_drop;
        status = xrt_runtime_type_plan_new_dynamic(billing, &physical, class_dynamic_owners, &received);
    } else {
        status = xrt_runtime_type_plan_new(billing, &physical, &received);
    }
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, received, empty);
    xrt_runtime_type_plan_drop(received);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_inline_payload_backing_bind(XrtBillingOwner *billing,
    const XrtValuePlanSpec *payload, size_t *shifted_offsets, XrtManagedLease code, XrtManagedOps **empty) {
    XRT_PROVEN(payload && !payload->dynamic_owners && payload->alignment &&
        !(sizeof(XrtManagedHeader) % payload->alignment), "an inline payload follows the header without padding");
    return inline_payload_backing_bind(billing, payload, 0, shifted_offsets, code, empty);
}
static XrtManagedHeader *payload_child(const void *payload, size_t offset);

static bool class_plan_retain(void *plan) {
    return plan && ((XrtValuePlan *)plan)->view.kind == XRT_VALUE_CLASS && xrt_value_plan_retain(plan);
}
static void class_plan_drop(void *plan) { xrt_value_plan_drop(plan); }
#include "xnative_protected_slot.inc.c"
static XrtManagedLease tls_context_storage_lease(const XrtValuePlan *plan) {
    if (!plan || plan->view.kind != XRT_VALUE_CLASS ||
            plan->view.class_storage != XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE)
        return (XrtManagedLease){0};
    return (XrtManagedLease){(void *)plan, class_plan_retain, class_plan_drop};
}
static void tls_context_drop(XrtManagedHeader *header, void *unused) {
    (void)unused;
    XrtTlsContext *context = (XrtTlsContext *)header;
    if (context->retire) {
        context->retire(context);
        xrt_billing_finalizer_unregister(header->ops->billing);
    }
}
XR_FUNCDEF XrtManagedStatus xrt_tls_context_bind(XrtBillingOwner *billing, const XrtValuePlan *plan,
    XrtManagedOps **empty) {
    XrtManagedLease identity = tls_context_storage_lease(plan);
    if (!identity.context) return XRT_MANAGED_ARGUMENT;
    const XrtRuntimeTypeSpec schema = {.fixed_size=sizeof(XrtTlsContext), .alignment=alignof(XrtTlsContext),
        .capacity_offset=SIZE_MAX, .drop_payload=tls_context_drop, .code=identity};
    XrtRuntimeTypePlan *type = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new(billing, &schema, &type);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, type, empty);
    xrt_runtime_type_plan_drop(type);
    return status;
}
XR_FUNCDEF bool xrt_tls_context_ops_match(const XrtManagedOps *ops, const XrtValuePlan *plan) {
    XrtManagedLease identity = tls_context_storage_lease(plan);
    if (!identity.context) return false;
    const XrtRuntimeTypeSpec *schema = xrt_managed_ops_producer_spec(ops, identity.retain, identity.drop);
    return schema && schema->code.context == plan && schema->fixed_size == sizeof(XrtTlsContext) &&
        schema->drop_payload == tls_context_drop;
}
static bool class_has_guards(const XrtValuePlanSpec *payload) {
    for (size_t i = 0; i < payload->field_count; ++i)
        if (payload->fields[i].flags & XRT_VALUE_FIELD_MUTABLE) return true;
    return false;
}
static void class_dynamic_drop(XrtManagedHeader *box, void *context) {
    const XrtValuePlan *payload = ((const XrtValuePlan *)context)->view.element;
    xrt_value_drop(payload, (unsigned char *)box + class_payload_offset(&payload->view));
}
static XrtManagedStatus class_dynamic_owners(XrtManagedHeader *box, void *context,
    XrtManagedOwnerVisitor visit, void *visitor_context) {
    const XrtValuePlan *payload = ((const XrtValuePlan *)context)->view.element;
    return xrt_value_additional_owners_traverse(payload, (unsigned char *)box + class_payload_offset(&payload->view),
        visit, visitor_context);
}
static const XrtValuePlan *class_backing_plan(const XrtManagedHeader *owner);
static int64_t context_chain(const XrtManagedHeader *box, const XrtValuePlan *class_plan) {
    const XrtValuePlanSpec *row = &class_plan->view.element->view;
    int64_t chain = 0;
    memcpy(&chain, (const unsigned char *)box + class_payload_offset(row) + row->fields[0].offset, sizeof(chain));
    return chain;
}
static void context_drop(XrtManagedHeader *box, void *context) {
    xrt_task_context_release(context_chain(box, context));
}
static XrtManagedStatus context_owners(XrtManagedHeader *box, void *context,
    XrtManagedOwnerVisitor visit, void *visitor_context) {
    return xrt_task_context_owners(context_chain(box, context), visit, visitor_context);
}
/* A Context owns its chain through the integer field: the plan's destructor
 * releases it and publication reaches every key and value on it. */
static XrtManagedStatus context_backing_bind(XrtBillingOwner *billing, const XrtValuePlanSpec *payload,
    XrtManagedLease code, XrtManagedOps **empty) {
    size_t bytes = class_payload_offset(payload);
    if (!extent_add(&bytes, payload->size, 1)) return XRT_MANAGED_OVERFLOW;
    size_t alignment = payload->alignment > alignof(XrtManagedHeader) ? payload->alignment : alignof(XrtManagedHeader);
    XrtRuntimeTypeSpec physical = {.fixed_size=bytes, .alignment=alignment, .capacity_offset=SIZE_MAX,
        .drop_payload=context_drop, .code=code};
    XrtRuntimeTypePlan *received = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_dynamic(billing, &physical, context_owners, &received);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, received, empty);
    xrt_runtime_type_plan_drop(received);
    return status;
}
XR_FUNCDEF bool xrt_class_context_chain(const XrtManagedHeader *owner, int64_t *chain) {
    const XrtValuePlan *actual = class_backing_plan(owner);
    if (!chain || !actual || !actual->view.context_snapshot) return false;
    *chain = context_chain(owner, actual);
    return true;
}
XR_FUNCDEF XrtManagedStatus xrt_class_backing_bind(XrtBillingOwner *billing,
    const XrtValuePlan *class_plan, XrtManagedOps **empty) {
    XRT_PROVEN(class_plan && class_plan->view.kind == XRT_VALUE_CLASS, "a class backing binds a class plan");
    XrtManagedLease identity = {(void *)class_plan, class_plan_retain, class_plan_drop};
    if (class_plan->view.context_snapshot) {
        if (!billing || !empty || *empty) return XRT_MANAGED_ARGUMENT;
        return context_backing_bind(billing, &class_plan->view.element->view, identity, empty);
    }
    if (class_plan->view.class_storage == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE)
        return protected_slot_bind(billing, identity, empty);
    if (class_plan->view.class_storage == XR_NATIVE_DECLARATION_FILE_STORAGE)
        return xrt_host_file_bind(billing, identity, empty);
    if (class_plan->view.class_storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE)
        return xrt_host_connect_bind(billing, identity, empty);
    if (class_plan->view.class_storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE)
        return xrt_listener_bind(billing, identity, empty);
    if (class_plan->view.class_storage == XR_NATIVE_DECLARATION_BUFFER_STORAGE)
        return xrt_buffer_storage_bind(billing, identity, empty);
    if (class_plan->view.class_storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR ||
        class_plan->view.class_storage == XR_NATIVE_DECLARATION_BUFFER_PTR)
        return xrt_buffer_pointer_bind(billing, identity, empty);
    XRT_PROVEN(class_plan->view.class_storage != XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE,
        "a TLS context class binds through its own entry");
    const XrtValuePlanSpec *payload = &class_plan->view.element->view;
    size_t guards = 0;
    if (class_has_guards(payload) && !extent_add(&guards, payload->field_count, sizeof(bool)))
        return XRT_MANAGED_OVERFLOW;
    size_t local_offsets[8], *offsets = local_offsets;
    size_t bytes = 0;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (payload->owned_count > sizeof(local_offsets) / sizeof(*local_offsets)) {
        void *memory = NULL;
        if (!extent_add(&bytes, payload->owned_count, sizeof(*offsets))) return XRT_MANAGED_OVERFLOW;
        status = xrt_managed_metadata_allocate(billing, bytes, &memory);
        if (status != XRT_MANAGED_OK) return status;
        offsets = memory;
    }
    status = inline_payload_backing_bind(billing, payload, guards, offsets, identity, empty);
    if (bytes) xrt_managed_metadata_free(billing, offsets, bytes);
    return status;
}
typedef struct ClassConstruction {
    const XrtValuePlan *payload;
    const void *row;
    size_t pinned;
    bool context;
} ClassConstruction;
static XrtManagedStatus class_initialize(XrtManagedHeader *pending, void *context) {
    ClassConstruction *construction = context;
    const XrtValuePlanSpec *payload = &construction->payload->view;
    unsigned char *row = (unsigned char *)pending + class_payload_offset(payload);
    if (class_has_guards(payload)) {
        bool *guards = (bool *)(row + payload->size);
        for (size_t i = 0; i < payload->field_count; ++i) guards[i] = false;
    }
    if (payload->dynamic_owners) {
        memcpy(row, construction->row, payload->size);
        construction->pinned = 0;
        return XRT_MANAGED_OK;
    }
    XrtManagedStatus status = xrt_value_copy_empty(construction->payload, construction->row, row);
    /* The chain was borrowed from the running task: the new Context owns it from here. */
    if (status == XRT_MANAGED_OK && construction->context) {
        int64_t chain = 0;
        memcpy(&chain, row + payload->fields[0].offset, sizeof(chain));
        xrt_task_context_retain(chain);
    }
    return status;
}
static void class_finish(void *context) {
    ClassConstruction *construction = context;
    xrt_value_unpin_prefix(construction->payload, construction->row, &construction->pinned);
    XR_CHECK(!construction->pinned, "class input pins retire exactly once");
}
static bool class_leaf_matches(const XrtValuePlan *plan, const XrtManagedHeader *owner, bool receiving_class) {
    XrtValueKind kind = plan->view.kind;
    if (xrt_value_kind_is_task_array(kind)) return xrt_task_array_matches(owner,kind);
    if (xrt_value_kind_is_atomic(kind)) return xrt_native_atomic_matches(owner,kind);
    if (xrt_value_kind_is_channel_endpoint(kind)) return xrt_channel_endpoint_matches(owner,kind);
    if (kind == XRT_VALUE_STRING) return owner != NULL;
    if (kind == XRT_VALUE_CLASS) return xrt_class_backing_assignable(owner, plan);
    if (kind == XRT_VALUE_ARRAY_INLINE)
        return receiving_class && class_reference_array(&plan->view) ?
            xrt_array_backing_inline_exact_class_rows(owner, plan->view.element) :
            xrt_array_backing_inline_matches(owner, plan->view.element);
    if (kind == XRT_VALUE_MAP_STRING_I64 || kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64)
        return xrt_backing_collection_matches(owner, kind);
    if (kind == XRT_VALUE_MAP_STRING_STRING) return xrt_map_string_value_matches(owner);
    if (kind == XRT_VALUE_MAP_STRING_JSON_SCALAR) return xrt_map_json_value_matches(owner, plan->view.element);
    if (kind == XRT_VALUE_MAP_STRING_RECORD) return xrt_map_record_value_plan(owner) == plan->view.element;
    if (kind == XRT_VALUE_ARRAY_RUNE) return xrt_backing_array_matches(owner, XRT_BACKING_ARRAY_RUNE);
    XrtBackingArrayKind array_kind = array_backing_kind(kind);
    return array_kind != XRT_BACKING_ARRAY_COUNT && xrt_backing_array_matches(owner, array_kind);
}
static const XrtValueSlotSpec *class_payload_field_at(const XrtValuePlanSpec *plan, size_t offset) {
    size_t first = 0, end = plan->field_count;
    while (first < end) {
        size_t middle = first + (end - first) / 2;
        if (plan->fields[middle].offset <= offset) first = middle + 1;
        else end = middle;
    }
    return first ? &plan->fields[first - 1] : NULL;
}
/* The plan's leaves are already ordered in physical address order. Follow
 * each leaf's containing fields without walking or stacking owner-free
 * subtrees. An inactive Nullable consumes its entire null-owner range.
 * Class construction validates all owners; inline transfers validate selected
 * Array backings, Map fields and typed channel endpoints. */
static bool aggregate_owners_match(const XrtValuePlan *type, const unsigned char *row, bool class_field) {
    const XrtValuePlanSpec *plan = &type->view;
    for (size_t leaf = 0; leaf < plan->owned_count;) {
        const XrtValuePlan *part = type;
        const unsigned char *bytes = row;
        size_t offset = plan->owned_offsets[leaf];
        bool check_leaf = class_field;
        for (;;) {
            const XrtValuePlanSpec *shape = &part->view;
            if (xrt_value_kind_has_fields(shape->kind)) {
                const XrtValueSlotSpec *field = class_payload_field_at(shape, offset);
                if (!field) return false;
                offset -= field->offset; bytes += field->offset; part = field->type;
            } else if (shape->kind == XRT_VALUE_NULLABLE && (class_field || part->checked_leaf_owners)) {
                uint8_t tag = bytes[shape->nullable.tag_offset];
                if (tag > 1) return false;
                if (!tag) break;
                offset -= shape->nullable.payload_offset; bytes += shape->nullable.payload_offset;
                part = shape->nullable.element;
                check_leaf |= nullable_array_kind(part->view.kind);
            } else break;
        }
        const XrtValuePlanSpec *shape = &part->view;
        if (shape->kind == XRT_VALUE_NULLABLE && (class_field || part->checked_leaf_owners)) {
            if (!shape->owned_count || shape->owned_count > plan->owned_count - leaf ||
                offset != shape->owned_offsets[0]) return false;
            for (size_t i = 0; i < shape->owned_count; ++i)
                if (payload_child(bytes, shape->owned_offsets[i])) return false;
            leaf += shape->owned_count;
        } else {
            if ((check_leaf || record_map_kind(shape->kind) || record_checked_array_owner(shape) ||
                class_reference_array(shape) || class_record_array(shape) || class_recursive_array(shape) || xrt_value_kind_is_channel_endpoint(shape->kind) ||
                xrt_value_kind_is_task_array(shape->kind)) &&
                (offset || !class_leaf_matches(part, payload_child(bytes, 0), class_field))) return false;
            ++leaf;
        }
    }
    return true;
}
XR_FUNCDEF bool xrt_payloadless_sum_tag_valid(const XrtValuePlanSpec *member, const void *bytes) {
    uint32_t tag;
    switch (member->sum.tag_size) {
        case 0: return true;
        case 1: tag = *(const unsigned char *)bytes; break;
        case 2: {
            uint16_t value;
            memcpy(&value, bytes, sizeof(value));
            tag = value;
            break;
        }
        case 4: memcpy(&tag, bytes, sizeof(tag)); break;
        default: return false;
    }
    return tag < member->sum.variant_count;
}

XR_FUNCDEF bool xrt_value_json_input_valid(const XrtValuePlan *plan, const void *input) {
    if (!input || (plan && !plan->view.json_scalar)) return false;
    const unsigned char *bytes = input;
    const uint32_t tag = bytes[0];
    const size_t payload = _Alignof(uint64_t);
    if (tag >= (plan ? plan->view.sum.variant_count : XR_XIR_JSON_ARM_COUNT)) return false;
    if (tag == XR_XIR_JSON_BOOL_ARM) return bytes[payload] <= 1;
    if (!xrt_value_json_owns(tag)) return true;
    XrtManagedHeader *owner = payload_child(bytes, payload);
    if (tag == XR_XIR_JSON_STRING_ARM) return xrt_backing_string_matches(owner);
    const XrtValuePlan *element = tag == XR_XIR_JSON_ARRAY_ARM ?
        xrt_array_backing_inline_element(owner) : xrt_map_json_value_plan(owner);
    return plan ? element == plan : element && element->view.json_scalar &&
        element->view.sum.variant_count == XR_XIR_JSON_ARM_COUNT;
}

static bool owner_tags_valid(const XrtValuePlan *plan, const unsigned char *payload, bool live);

static bool class_sum_value_valid(const XrtValuePlan *plan, const unsigned char *bytes) {
    const XrtValuePlanSpec *type = &plan->view;
    if (type->json_scalar) return xrt_value_json_input_valid(plan, bytes);
    if (class_optional_enum(type)) {
        uint8_t present = bytes[type->nullable.tag_offset];
        const unsigned char *inner = bytes + type->nullable.payload_offset;
        const XrtValuePlanSpec *element = &type->nullable.element->view;
        if (present > 1) return false;
        if (!present || xrt_value_plan_is_recursive_array_sum(type->nullable.element))
            return owner_tags_valid(plan, bytes, true);
        return xrt_value_spec_payloadless_sum(element) ? xrt_payloadless_sum_tag_valid(element, inner) :
            xrt_array_backing_sum_row_valid(element, inner);
    }
    return !xrt_value_spec_payloadless_sum(type) || xrt_payloadless_sum_tag_valid(type, bytes);
}

/* Every field of a class row holds a valid value of its declared type. */
XR_UNUSED static bool class_row_valid(const XrtValuePlan *payload, const void *row) {
    for (size_t i = 0; i < payload->view.field_count; ++i) {
        const XrtValueSlotSpec *field = &payload->view.fields[i];
        const XrtValuePlanSpec *member = &field->type->view;
        const unsigned char *bytes = (const unsigned char *)row + field->offset;
        if ((field->flags & XRT_VALUE_FIELD_MUTABLE) && writable_class_string(member)) {
            uint8_t present = member->kind == XRT_VALUE_NULLABLE ? bytes[member->nullable.tag_offset] : 1;
            if (!class_string_value_valid(payload_child(bytes, member->owned_offsets[0]), present)) return false;
            continue;
        }
        if (!member->owned_count) {
            if (xrt_value_spec_optional_i64(member) && bytes[member->nullable.tag_offset] > 1) return false;
            if (!class_sum_value_valid(field->type, bytes)) return false;
            continue;
        }
        bool matched = pointer_kind(member->kind) ? class_leaf_matches(field->type, payload_child(bytes, 0), true) :
            aggregate_owners_match(field->type, bytes, true);
        if (!matched) return false;
    }
    return true;
}
/* Owners the row borrows stay pinned while synchronous allocator callbacks
 * run, and are unpinned whether or not construction succeeds. */
static XrtManagedStatus class_create(XrtManagedOps *ops, const void *row, uint32_t storage,
    const XrtValuePlan *expected, XrtManagedHeader **empty) {
    const XrtRuntimeTypeSpec *physical = xrt_managed_ops_producer_spec(ops, class_plan_retain, class_plan_drop);
    XRT_PROVEN(physical, "class Ops come from the class producer");
    const XrtValuePlan *plan = physical->code.context;
    XRT_PROVEN(plan->view.class_storage == storage && (!expected || plan == expected), "a class row matches its bound plan");
    const XrtValuePlan *payload = plan->view.element;
    XRT_PROVEN(row && !((uintptr_t)row % payload->view.alignment), "a class row is aligned");
    XRT_PROVEN(class_row_valid(payload, row), "every class field holds a value of its declared type");
    ClassConstruction context = {.payload=payload,.row=row,.context=plan->view.context_snapshot};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (payload->view.dynamic_owners)
        status = xrt_value_pin_owners(payload, row, &context.pinned);
    const XrtManagedSlotConstruction construction = {class_initialize,class_finish,&context};
    if (status == XRT_MANAGED_OK) status = xrt_managed_construct(ops, physical->fixed_size, &construction, empty);
    class_finish(&context);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_class_create(XrtManagedOps *ops, const void *row, XrtManagedHeader **empty) {
    return class_create(ops, row, 0, NULL, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_host_stat_class_create(XrtBoundClass binding, const XrtHostStatRow *row,
    XrtManagedHeader **empty) {
    XRT_PROVEN(binding.plan, "a host stat class is bound");
    return class_create(binding.ops, row, XR_NATIVE_DECLARATION_FILE_STAT, binding.plan, empty);
}
static const XrtValuePlan *class_backing_plan(const XrtManagedHeader *owner) {
    const XrtRuntimeTypeSpec *physical = xrt_managed_producer_spec(owner, class_plan_retain, class_plan_drop);
    return physical ? physical->code.context : NULL;
}
static const XrtValuePlan *class_backing_view(const XrtManagedHeader *owner, const XrtValuePlan *expected) {
    if (!expected) return NULL;
    const XrtValuePlan *actual = class_backing_plan(owner);
    for (const XrtValuePlan *ancestor = actual; ancestor; ancestor = ancestor->view.class_parent)
        if (ancestor == expected) return actual;
    return NULL;
}
XR_FUNCDEF uint32_t xrt_class_net_backing_storage(const XrtManagedHeader *owner) {
    const XrtValuePlan *actual = class_backing_plan(owner);
    return actual ? actual->view.net_wrapper_storage : 0;
}
/* A ContextKey or a Context: the sealed prelude classes a task may take. */
XR_FUNCDEF bool xrt_class_task_argument_backing(const XrtManagedHeader *owner) {
    const XrtValuePlan *actual=class_backing_plan(owner);
    return actual && (actual->view.task_local_key || actual->view.context_snapshot);
}
XR_FUNCDEF bool xrt_class_backing_matches(const XrtManagedHeader *owner, const XrtValuePlan *expected) {
    return expected && class_backing_plan(owner) == expected;
}
XR_FUNCDEF bool xrt_capture_result_class_plan(const XrtValuePlan *plan) {
    if (!plan || plan->view.kind != XRT_VALUE_CLASS || plan->view.class_parent || plan->view.class_storage ||
        !plan->view.element) return false;
    const XrtValuePlanSpec *row = &plan->view.element->view;
    return row->kind == XRT_VALUE_RECORD && row->field_count == 2 && row->owned_count == 1 &&
        !row->dynamic_owners && !row->fields[0].flags && !row->fields[1].flags &&
        row->fields[0].type->view.kind == XRT_VALUE_ARRAY_U8 && row->fields[1].type->view.kind == XRT_VALUE_BOOL;
}
XR_FUNCDEF bool xrt_capture_result_class_backing(const XrtManagedHeader *owner) {
    return xrt_capture_result_class_plan(class_backing_plan(owner));
}
XR_FUNCDEF bool xrt_exec_result_class_plan(const XrtValuePlan *plan) {
    static const XrtValueKind kinds[] = {XRT_VALUE_ARRAY_U8, XRT_VALUE_ARRAY_U8, XRT_VALUE_I64,
        XRT_VALUE_BOOL, XRT_VALUE_BOOL};
    static const char *const names[] = {"stdout", "stderr", "exitCode", "stdoutTruncated", "stderrTruncated"};
    if (!plan || plan->view.kind != XRT_VALUE_CLASS || plan->view.class_parent || plan->view.class_storage ||
        !plan->view.element) return false;
    const XrtValuePlanSpec *row = &plan->view.element->view;
    if (row->kind != XRT_VALUE_RECORD || row->field_count != sizeof(kinds) / sizeof(kinds[0]) ||
        row->owned_count != 2 || row->dynamic_owners) return false;
    for (size_t i = 0; i < row->field_count; ++i) {
        const XrtValueSlotSpec *slot = &row->fields[i];
        size_t length = strlen(names[i]);
        if (slot->flags != XRT_VALUE_FIELD_MUTABLE || slot->type->view.kind != kinds[i] ||
            !slot->name || slot->name_length != length || memcmp(slot->name, names[i], length)) return false;
    }
    return true;
}
XR_FUNCDEF bool xrt_exec_result_class_backing(const XrtManagedHeader *owner) {
    return xrt_exec_result_class_plan(class_backing_plan(owner));
}
XR_FUNCDEF bool xrt_class_ops_match(const XrtManagedOps *ops, const XrtValuePlan *expected) {
    const XrtRuntimeTypeSpec *physical = NULL;
    return expected && (physical = xrt_managed_ops_producer_spec(ops, class_plan_retain, class_plan_drop)) != NULL &&
        physical->code.context == expected;
}
XR_FUNCDEF bool xrt_class_backing_storage(const XrtManagedHeader *owner, uint32_t native_id) {
    const XrtValuePlan *plan = class_backing_plan(owner);
    return plan && native_id && plan->view.class_storage == native_id;
}
XR_FUNCDEF bool xrt_class_backing_assignable(const XrtManagedHeader *owner, const XrtValuePlan *expected) {
    return class_backing_view(owner, expected) != NULL;
}
XR_UNUSED static bool parallel_plan_field(const XrtValueSlotSpec *field, const char *name, size_t length,
    XrtValueKind kind, uint32_t flags) {
    return field->type->view.kind == kind && field->flags == flags &&
        field->name_length == length && !memcmp(field->name, name, length);
}

XR_FUNC XrtManagedStatus xrt_plan_i64_class_fields(XrtManagedHeader *owner, const XrtValuePlan *plan,
    uint32_t lifecycle, uint32_t states, uint32_t empty, XrtPlanI64ClassFields *output) {
    /* The compiler binds this entry only to the library Plan class. */
    XRT_PROVEN(output && lifecycle == 2 && states == 1 && empty == 3 &&
        xrt_class_backing_matches(owner, plan) && !plan->view.class_storage && !plan->view.class_parent,
        "a Plan dispatch names the library Plan class and its fixed fields");
    const XrtValuePlanSpec *row = &plan->view.element->view;
    const XrtValueSlotSpec *fields = row->fields;
    XRT_PROVEN(row->field_count == 4 &&
        parallel_plan_field(&fields[0], "options", sizeof("options") - 1, XRT_VALUE_CLASS, 0) &&
        parallel_plan_field(&fields[states], "_states", sizeof("_states") - 1,
            XRT_VALUE_ARRAY_I64, XRT_VALUE_FIELD_MUTABLE) &&
        parallel_plan_field(&fields[lifecycle], "_lifecycle", sizeof("_lifecycle") - 1,
            XRT_VALUE_I64, XRT_VALUE_FIELD_MUTABLE) &&
        parallel_plan_field(&fields[empty], "_empty", sizeof("_empty") - 1, XRT_VALUE_ARRAY_I64, 0),
        "the Plan class has the library field layout");
    const XrtValuePlan *options = fields[0].type;
    const XrtValuePlanSpec *options_row = &options->view.element->view;
    XRT_PROVEN(!options->view.class_storage && !options->view.class_parent && options_row->field_count == 1 &&
        parallel_plan_field(&options_row->fields[0], "workers", sizeof("workers") - 1,
            XRT_VALUE_I64, XRT_VALUE_FIELD_MUTABLE), "the Plan options class has the library field layout");
    (void)options_row;

    unsigned char *payload = (unsigned char *)owner + class_payload_offset(row);
    bool *states_busy = (bool *)(payload + row->size) + states;
    XRT_PROVEN(!*states_busy && !((bool *)(payload + row->size))[lifecycle] &&
        xrt_class_backing_assignable(payload_child(payload, fields[0].offset), options),
        "a dispatched Plan holds its options and no borrow of its states or lifecycle");
    XrtManagedHeader *list = payload_child(payload, fields[states].offset);
    XrtManagedHeader *empty_list = payload_child(payload, fields[empty].offset);
    XRT_PROVEN(xrt_backing_array_matches(list, XRT_BACKING_ARRAY_I64) &&
        xrt_backing_array_matches(empty_list, XRT_BACKING_ARRAY_I64), "the Plan state fields hold i64 Arrays");
    (void)list;
    *output = (XrtPlanI64ClassFields){payload + fields[lifecycle].offset,
        (XrtManagedHeader **)(payload + fields[states].offset), empty_list, states_busy};
    return XRT_MANAGED_OK;
}

static XrtManagedStatus class_field_slot(const XrtManagedHeader *owner, const XrtValuePlan *expected,
    size_t index, const XrtValueSlotSpec **slot, const XrtValuePlanSpec **physical_row) {
    const XrtValuePlan *actual = class_backing_view(owner, expected);
    XRT_PROVEN(actual, "a field is read through the instance's class or an ancestor");
    const XrtValuePlanSpec *visible = &expected->view.element->view;
    if (index >= visible->field_count) return XRT_MANAGED_BOUNDS;
    /* The parent describes the field prefix. The concrete layout determines
     * payload alignment and the mutation guards stored after the field row. */
    *physical_row = &actual->view.element->view;
    *slot = &visible->fields[index];
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_class_field_borrow(const XrtManagedHeader *owner,
    const XrtValuePlan *expected, size_t index, const XrtValuePlan **empty_type, const void **empty_payload) {
    XRT_PROVEN(empty_type && !*empty_type && empty_payload && !*empty_payload, "a field borrow fills empty outputs");
    const XrtValueSlotSpec *slot;
    const XrtValuePlanSpec *row;
    XrtManagedStatus status = class_field_slot(owner, expected, index, &slot, &row);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValuePlanSpec *type = &slot->type->view;
    const unsigned char *fields = (const unsigned char *)owner + class_payload_offset(row);
    const void *payload = fields + slot->offset;
    if ((slot->flags & XRT_VALUE_FIELD_MUTABLE) && ((const bool *)(fields + row->size))[index])
        return XRT_MANAGED_ARGUMENT;
    if (writable_class_map(type)) {
        XRT_PROVEN(class_leaf_matches(slot->type, payload_child(payload, 0), false),
            "a borrowed Map field holds a Map of its type");
    } else {
        XRT_PROVEN(!(slot->flags & XRT_VALUE_FIELD_MUTABLE) || writable_class_scalar(type),
            "only immutable or scalar fields are borrowed");
        XRT_PROVEN(class_sum_value_valid(slot->type, payload), "a stored field value names a variant");
    }
    *empty_type = slot->type;
    *empty_payload = payload;
    return XRT_MANAGED_OK;
}

/* The caller owns the instance for this entire synchronous operation. */
static XrtManagedStatus class_edit_i64(unsigned char *destination, bool *busy, XrtClassI64Edit edit, void *context) {
    XrtManagedSlotLocation guard = {.busy=busy};
    XrtManagedStatus status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) return status;
    status = edit(context, (int64_t *)destination);
    xrt_managed_domain_leave(guard);
    return status;
}

static XrtManagedStatus class_store_i64(void *context, int64_t *destination) {
    *destination = *(const int64_t *)context;
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_class_i64_borrow_begin(const XrtClassFieldAccess *access, XrtClassI64Borrow *empty) {
    if (!access || !empty || empty->owner || empty->field || empty->busy) return XRT_MANAGED_ARGUMENT;
    const XrtValueSlotSpec *slot;
    const XrtValuePlanSpec *row;
    XrtManagedStatus status = class_field_slot(access->instance, access->plan, access->index, &slot, &row);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *owner = access->instance;
    if (!(slot->flags & XRT_VALUE_FIELD_MUTABLE) || slot->type->view.kind != XRT_VALUE_I64 ||
        class_backing_plan(owner)->view.class_storage || xr_signed_rc_read(&owner->references) <= 0)
        return XRT_MANAGED_ARGUMENT;
    unsigned char *fields = (unsigned char *)access->instance + class_payload_offset(row);
    if (!xrt_managed_retain(owner)) return XRT_MANAGED_REFCOUNT;
    bool *busy = (bool *)(fields + row->size) + access->index;
    status = xrt_managed_domain_enter((XrtManagedSlotLocation){.busy=busy});
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(owner);
        return status;
    }
    *empty = (XrtClassI64Borrow){owner, (int64_t *)(fields + slot->offset), busy};
    return XRT_MANAGED_OK;
}

XR_FUNCDEF void xrt_class_i64_borrow_end(XrtClassI64Borrow *borrow) {
    XR_CHECK(borrow && borrow->owner && borrow->field && borrow->busy, "a live integer field loan is required");
    XrtManagedHeader *owner = borrow->owner;
    xrt_managed_domain_leave((XrtManagedSlotLocation){.busy=borrow->busy});
    *borrow = (XrtClassI64Borrow){0};
    xrt_managed_drop(owner);
}

XR_FUNCDEF XrtManagedStatus xrt_class_edit_i64_field(const XrtClassFieldAccess *access,
    XrtClassI64Edit edit, void *context) {
    if (!edit) return XRT_MANAGED_ARGUMENT;
    XrtClassI64Borrow borrow = {0};
    XrtManagedStatus status = xrt_class_i64_borrow_begin(access, &borrow);
    if (status != XRT_MANAGED_OK) return status;
    status = edit(context, borrow.field);
    xrt_class_i64_borrow_end(&borrow);
    return status;
}

/* Borrow a String only for an immediate read from the live class. A
 * mutation guard protects the replaceable slot independently of its plan. */
XR_FUNCDEF XrtManagedStatus xrt_class_string_field_borrow(const XrtManagedHeader *owner,
    const XrtValuePlan *expected, size_t index, const XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a String field borrow fills an empty output");
    const XrtValueSlotSpec *slot;
    const XrtValuePlanSpec *row;
    XrtManagedStatus status = class_field_slot(owner, expected, index, &slot, &row);
    if (status != XRT_MANAGED_OK) return status;
    const unsigned char *fields = (const unsigned char *)owner + class_payload_offset(row);
    XRT_PROVEN(slot->type->view.kind == XRT_VALUE_STRING &&
        !((slot->flags & XRT_VALUE_FIELD_MUTABLE) && ((const bool *)(fields + row->size))[index]),
        "a borrowed String field is unguarded");
    const XrtManagedHeader *string = payload_child(fields + slot->offset, 0);
    XRT_PROVEN(class_string_value_valid(string, 1), "a String field holds a String");
    *empty = string;
    return XRT_MANAGED_OK;
}

typedef struct ClassReferenceSlot {
    const XrtValuePlan *type;
    XrtManagedHeader **owner;
} ClassReferenceSlot;

static XrtManagedStatus class_reference_copy_preflight(void *context, XrtPlaceAction action) {
    const ClassReferenceSlot *slot = context;
    XRT_PROVEN(action == XRT_PLACE_COPY_FROM && xrt_class_backing_assignable(*slot->owner, slot->type),
        "a class reference field is only copied and holds its declared class");
    (void)slot; (void)action;
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_class_reference_field_copy(const XrtClassFieldAccess *access,
    XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a field copy publishes into a true-empty output");
    XRT_PROVEN(access && access->plan && writable_class_reference(&access->plan->view),
        "a reference field copy names a writable class");
    const XrtValueSlotSpec *slot;
    const XrtValuePlanSpec *row;
    XrtManagedStatus status = class_field_slot(access->instance, access->plan, access->index, &slot, &row);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN((slot->flags & XRT_VALUE_FIELD_MUTABLE) && writable_class_reference(&slot->type->view),
        "a reference field copy reads a mutable class reference field");
    unsigned char *bytes = (unsigned char *)access->instance + class_payload_offset(row);
    bool *guards = (bool *)(bytes + row->size);
    ClassReferenceSlot reference = {.type=slot->type,.owner=(XrtManagedHeader **)(bytes + slot->offset)};
    XrtManagedSlotLocation guard = {.busy=&guards[access->index]};
    status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) return status;
    status = class_reference_copy_preflight(&reference, XRT_PLACE_COPY_FROM);
    if (status == XRT_MANAGED_OK) {
        if (xrt_managed_retain(*reference.owner)) *empty = *reference.owner;
        else status = XRT_MANAGED_REFCOUNT;
    }
    xrt_managed_domain_leave(guard);
    return status;
}

typedef struct ClassMapSlot {
    const XrtValuePlan *type;
    XrtManagedHeader **owner;
} ClassMapSlot;

static XrtManagedStatus class_map_slot_preflight(void *context, XrtPlaceAction action) {
    const ClassMapSlot *slot = context;
    XRT_PROVEN((action == XRT_PLACE_COPY_FROM || action == XRT_PLACE_REPLACE) &&
        class_leaf_matches(slot->type, *slot->owner, false), "a Map field is copied or replaced and holds its type");
    (void)slot; (void)action;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus class_map_field_replace(const XrtValueSlotSpec *slot, unsigned char *destination,
    bool *field_busy, const void *input) {
    XrtManagedHeader *incoming = payload_child(input, 0);
    bool incoming_busy = false;
    ClassMapSlot target = {slot->type, (XrtManagedHeader **)destination};
    ClassMapSlot source = {slot->type, &incoming};
    const XrtExternalOwner field = {.owner=target.owner,.busy=field_busy,
        .preflight=class_map_slot_preflight,.context=&target};
    const XrtExternalOwner replacement = {.owner=source.owner,.busy=&incoming_busy,
        .preflight=class_map_slot_preflight,.context=&source};
    return xrt_place_copy_replace((XrtPlace){.external=&field,.nulls=XRT_PLACE_NONNULL},
        (XrtPlace){.external=&replacement,.nulls=XRT_PLACE_NONNULL}, NULL);
}

static XrtManagedStatus class_optional_enum_replace(XrtBillingOwner *billing, const XrtValuePlan *plan,
    unsigned char *destination, const void *input) {
    void *retired = NULL;
    size_t size = plan->view.size;
    XrtManagedStatus status = xrt_managed_metadata_allocate_aligned(billing, size, plan->view.alignment, &retired);
    if (status != XRT_MANAGED_OK) return status;
    size_t pinned = 0;
    status = xrt_value_pin_owners(plan, input, &pinned);
    if (status == XRT_MANAGED_OK) {
        /* The new owners are already retained. Install their bytes before releasing the old arm. */
        memcpy(retired, destination, size);
        memmove(destination, input, size);
        xrt_value_drop(plan, retired);
    } else {
        xrt_value_unpin_prefix(plan, input, &pinned);
    }
    xrt_managed_metadata_free_aligned(billing, retired, size, plan->view.alignment);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_class_scalar_field_write(XrtManagedHeader *owner,
    const XrtValuePlan *expected, size_t index, const void *bytes, size_t size) {
    const XrtValueSlotSpec *slot;
    const XrtValuePlanSpec *row;
    XrtManagedStatus status = class_field_slot(owner, expected, index, &slot, &row);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValuePlanSpec *type = &slot->type->view;
    XRT_PROVEN((slot->flags & XRT_VALUE_FIELD_MUTABLE) && (writable_class_scalar(type) || writable_class_map(type)) &&
        bytes && size == type->size && (type->kind != XRT_VALUE_BOOL || *(const uint8_t *)bytes <= 1),
        "a field write stores a value of the mutable field's size");
    unsigned char *fields = (unsigned char *)owner + class_payload_offset(row);
    unsigned char *destination = fields + slot->offset;
    bool *busy = (bool *)(fields + row->size) + index;
    if (type->kind == XRT_VALUE_I64) {
        int64_t value;
        memcpy(&value, bytes, sizeof(value));
        return class_edit_i64(destination, busy, class_store_i64, &value);
    }
    if (writable_class_map(type))
        return class_map_field_replace(slot, destination, &((bool *)(fields + row->size))[index], bytes);
    XRT_PROVEN(class_sum_value_valid(slot->type, bytes), "a scalar write stores a valid value of the field's type");
    if (class_optional_enum(type))
        return class_optional_enum_replace(owner->ops->billing, slot->type, destination, bytes);
    /* The class is executor-confined. Retain the replacement before
     * publishing it and retiring the old active arm. */
    if (type->dynamic_owners) {
        uint64_t replacement[2] = {0};
        uint64_t retired[2];
        XRT_PROVEN(type->json_scalar && size == sizeof(replacement), "only a JSON scalar field holds dynamic owners");
        status = xrt_value_copy_empty(slot->type, bytes, replacement);
        if (status != XRT_MANAGED_OK) return status;
        memcpy(retired, destination, size);
        memcpy(destination, replacement, size);
        xrt_value_drop(slot->type, retired);
    } else if (xrt_value_spec_optional_i64(type)) {
        const unsigned char *input = bytes;
        uint8_t present = input[type->nullable.tag_offset];
        XRT_PROVEN(present <= 1, "an optional tag is zero or one");
        int64_t value = 0;
        if (present) memcpy(&value, input + type->nullable.payload_offset, sizeof(value));
        memset(destination, 0, size);
        destination[type->nullable.tag_offset] = present;
        if (present) memcpy(destination + type->nullable.payload_offset, &value, sizeof(value));
    } else {
        memmove(destination, bytes, size);
    }
    return XRT_MANAGED_OK;
}

typedef struct ClassOwnerField {
    const XrtValuePlanSpec *type;
    XrtManagedSlotLocation location;
    uint8_t *tag;
} ClassOwnerField;

static XrtManagedStatus class_owner_field(const XrtClassFieldAccess *access, bool nullable, bool reference,
    ClassOwnerField *output) {
    XRT_PROVEN(access && (!reference || (access->plan && writable_class_reference(&access->plan->view))),
        "a field access names its field, of a class with writable references for a reference field");
    const XrtValueSlotSpec *slot;
    const XrtValuePlanSpec *row;
    XrtManagedStatus status = class_field_slot(access->instance, access->plan, access->index, &slot, &row);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValuePlanSpec *type = &slot->type->view;
    XRT_PROVEN((slot->flags & XRT_VALUE_FIELD_MUTABLE) &&
        (reference ? clearable_class_reference(type) : writable_class_string(type)) &&
        nullable == (type->kind == XRT_VALUE_NULLABLE), "an owner field access matches the mutable field's type");
    unsigned char *payload = (unsigned char *)access->instance + class_payload_offset(row);
    unsigned char *bytes = payload + slot->offset;
    bool *guards = (bool *)(payload + row->size);
    *output = (ClassOwnerField){.type=type,
        .location={.owner=(XrtManagedHeader **)(bytes + type->owned_offsets[0]), .busy=&guards[access->index]},
        .tag=nullable ? bytes + type->nullable.tag_offset : NULL};
    return XRT_MANAGED_OK;
}

static bool class_optional_value_valid(const XrtManagedHeader *owner, uint8_t present, const XrtValuePlan *element) {
    return present == 1 ? xrt_class_backing_assignable(owner, element) : !present && !owner;
}
static bool class_owner_value_valid(const XrtManagedHeader *owner, uint8_t present, const XrtValuePlan *element) {
    return element ? class_optional_value_valid(owner, present, element) : class_string_value_valid(owner, present);
}

/* The copy and its presence are returned for the receiver to store after the
 * field guard is released, so a reused home holding the instance's last
 * reference retires it unguarded. */
static XrtManagedStatus class_owner_field_copy(const XrtClassFieldAccess *access, uint8_t *present,
    XrtManagedHeader **empty, bool reference) {
    XRT_PROVEN(empty && !*empty, "a field copy fills an empty home");
    bool nullable = present != NULL;
    ClassOwnerField source;
    XrtManagedStatus status = class_owner_field(access, nullable, reference, &source);
    if (status != XRT_MANAGED_OK) return status;
    /* An atomically published receiver cannot be cleared. Readers of such a
     * field retain its immutable snapshot without writing the object's guard. */
    if (reference && xr_signed_rc_read(&access->instance->references) < 0) source.location.busy = NULL;
    const XrtValuePlan *element = reference ? source.type->nullable.element : NULL;
    status = xrt_managed_domain_enter(source.location);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *value = *source.location.owner;
    uint8_t tag = nullable ? *source.tag : 1;
    bool valid = class_owner_value_valid(value, tag, element);
    XRT_PROVEN(valid, "an owner field holds a value of its type or None");
    (void)valid;
    if (value && !xrt_managed_retain(value)) status = XRT_MANAGED_REFCOUNT;
    else {
        *empty = value;
        if (present) *present = tag;
    }
    xrt_managed_domain_leave(source.location);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_class_string_field_copy(const XrtClassFieldAccess *access,
    uint8_t *present, XrtManagedHeader **empty) {
    return class_owner_field_copy(access, present, empty, false);
}
XR_FUNCDEF XrtManagedStatus xrt_class_optional_reference_copy(const XrtClassFieldAccess *access,
    XrtManagedHeader **empty) {
    uint8_t present = 0;
    return class_owner_field_copy(access, &present, empty, true);
}
XR_FUNCDEF XrtManagedStatus xrt_class_reference_field_clear(const XrtClassFieldAccess *access) {
    ClassOwnerField field;
    XrtManagedStatus status = class_owner_field(access, true, true, &field);
    if (status != XRT_MANAGED_OK) return status;
    if (xr_signed_rc_read(&access->instance->references) <= 0) return XRT_MANAGED_ARGUMENT;
    status = xrt_managed_domain_enter(field.location);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *old = *field.location.owner;
    if (class_optional_value_valid(old, *field.tag, field.type->nullable.element)) {
        *field.location.owner = NULL;
        *field.tag = 0;
    } else status = XRT_MANAGED_ARGUMENT;
    xrt_managed_domain_leave(field.location);
    /* The child's final release may reenter the now empty field. */
    if (status == XRT_MANAGED_OK) xrt_managed_drop(old);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_class_string_field_replace(const XrtClassFieldAccess *access,
    const XrtManagedHeader *incoming, uint8_t present, bool nullable) {
    ClassOwnerField field;
    XrtManagedStatus status = class_owner_field(access, nullable, false, &field);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN((nullable || present == 1) && class_string_value_valid(incoming, present),
        "a String field receives a String or, when Nullable, None");
    status = xrt_managed_domain_enter(field.location);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *replacement = (XrtManagedHeader *)incoming;
    XrtManagedHeader *retired = NULL;
    XRT_PROVEN(class_string_value_valid(*field.location.owner, nullable ? *field.tag : 1),
        "a String field holds a String or None");
    if (replacement && !xrt_managed_retain(replacement)) status = XRT_MANAGED_REFCOUNT;
    else {
        retired = *field.location.owner;
        *field.location.owner = replacement;
        if (nullable) *field.tag = present;
    }
    xrt_managed_domain_leave(field.location);
    xrt_managed_drop(retired);
    return status;
}

/* A typed Array field always holds an Array of its declared element. */
static XrtManagedStatus class_array_preflight(void *context, XrtPlaceAction action) {
    (void)action; (void)context;
    XRT_PROVEN(((const XrtClassArrayBinding *)context)->element ?
        xrt_array_backing_inline_matches(*((const XrtClassArrayBinding *)context)->field.owner,
            ((const XrtClassArrayBinding *)context)->element) :
        xrt_backing_array_matches(*((const XrtClassArrayBinding *)context)->field.owner,
            ((const XrtClassArrayBinding *)context)->kind), "an Array field holds its declared element");
    return XRT_MANAGED_OK;
}
/* The admitted writable class is executor-confined. Its live receiver owns
 * both the field and its guard, including when another binding shares it. */
XR_FUNCDEF XrtManagedStatus xrt_class_array_binding(const XrtClassFieldAccess *access, XrtClassArrayBinding *output) {
    XRT_PROVEN(access && output, "an Array field binding names its field and output");
    const XrtValuePlanSpec *row;
    const XrtValueSlotSpec *field;
    XrtManagedStatus status = class_field_slot(access->instance, access->plan, access->index, &field, &row);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValuePlanSpec *member = &field->type->view;
    XrtBackingArrayKind kind = writable_class_array_kind(member->kind);
    const XrtValuePlan *element = class_inline_array(member) ? member->element : NULL;
    XRT_PROVEN((field->flags & XRT_VALUE_FIELD_MUTABLE) && (kind != XRT_BACKING_ARRAY_COUNT || element),
        "an Array field binding names a mutable Array field");
    unsigned char *payload = (unsigned char *)access->instance + class_payload_offset(row);
    XrtManagedHeader **slot = (XrtManagedHeader **)(payload + field->offset);
    bool *guards = (bool *)(payload + row->size);
    *output = (XrtClassArrayBinding){
        .field={.owner=slot, .busy=&guards[access->index], .preflight=class_array_preflight, .context=output},
        .kind=kind, .element=element
    };
    return XRT_MANAGED_OK;
}
static bool payload_valid(const XrtValuePlan *plan, const void *payload) {
    return plan && (!plan->view.size || (payload && (uintptr_t)payload % plan->view.alignment == 0));
}
static XrtManagedHeader *payload_child(const void *payload, size_t offset) {
    XrtManagedHeader *child = NULL;
    memcpy(&child, (const unsigned char *)payload + offset, sizeof(child));
    return child;
}
static void payload_clear(void *payload, size_t offset) {
    XrtManagedHeader *empty = NULL;
    memcpy((unsigned char *)payload + offset, &empty, sizeof(empty));
}
XR_FUNCDEF uint32_t xrt_value_sum_tag(const XrtValuePlanSpec *view, const unsigned char *payload) {
    const unsigned char *bytes = payload + view->sum.tag_offset;
    uint16_t wide = 0;
    uint32_t widest = 0;
    switch (view->sum.tag_size) {
    case 1: return bytes[0];
    case 2: memcpy(&wide, bytes, sizeof(wide)); return wide;
    case 4: memcpy(&widest, bytes, sizeof(widest)); return widest;
    default: return 0;
    }
}
static const XrtValueSlotSpec *dynamic_owner_slots(const XrtValuePlanSpec *view, size_t *count) {
    if (view->kind == XRT_VALUE_ENVIRONMENT) {
        *count = view->capture_count;
        return view->captures;
    }
    *count = view->field_count;
    return xrt_value_kind_has_fields(view->kind) ? view->fields : NULL;
}
/* Plan construction caps dynamic nesting at XRT_VALUE_OWNER_DEPTH_LIMIT, which
 * bounds both recursions below. */
static bool owner_tags_valid(const XrtValuePlan *plan, const unsigned char *payload, bool live) {
    const XrtValuePlanSpec *view = &plan->view;
    if (live && plan->group_owner)
        return xrt_array_backing_inline_matches(payload_child(payload, 0), view->element);
    if (live && view->json_scalar) return xrt_value_json_input_valid(plan, payload);
    if (!view->dynamic_owners) return true;
    if (view->kind == XRT_VALUE_NULLABLE) {
        uint8_t present = payload[view->nullable.tag_offset];
        const XrtValuePlan *element = view->nullable.element;
        const unsigned char *inner = payload + view->nullable.payload_offset;
        if (element->view.json_scalar && element->view.sum.variant_count == XR_XIR_JSON_ARM_COUNT) {
            const uint8_t tag = inner[element->view.sum.tag_offset];
            /* Absence has no inner arm. An explicit JSON null has no owner. */
            if ((!present && tag != XR_XIR_JSON_NULL_ARM) ||
                (tag == XR_XIR_JSON_NULL_ARM && payload_child(inner, element->view.sum.payload_offset)))
                return false;
        }
        if (present)
            return present == 1 && owner_tags_valid(element, inner, live);
        for (size_t i = 0; i < view->owned_count; ++i)
            if (payload_child(payload, view->owned_offsets[i])) return false;
        return true;
    }
    size_t count;
    const XrtValueSlotSpec *slots = dynamic_owner_slots(view, &count);
    if (slots) {
        for (size_t f = 0; f < count; ++f) {
            const XrtValueSlotSpec *field = &slots[f];
            if (!owner_tags_valid(field->type, payload + field->offset, live)) return false;
        }
        return true;
    }
    uint32_t tag = xrt_value_sum_tag(view, payload);
    if (tag >= view->sum.variant_count) return false;
    if (live && plan->collection_union) {
        const XrtValueSlotSpec *field = &view->fields[tag];
        XrtValueKind kind = field->type->view.kind;
        if (kind == XRT_VALUE_I64) return true;
        XrtManagedHeader *owner = payload_child(payload, field->offset);
        return kind == XRT_VALUE_STRING ? xrt_backing_string_matches(owner) : class_leaf_matches(field->type, owner, false);
    }
    XrtValueSumVariantSpec variant = view->sum.variants[tag];
    for (size_t f = 0; f < variant.field_count; ++f) {
        const XrtValueSlotSpec *field = &view->fields[variant.field_begin + f];
        const XrtValuePlan *child = field->type;
        const unsigned char *inner = payload + field->offset;
        if (!owner_tags_valid(child, inner, live)) return false;
        if (live && child->view.kind == XRT_VALUE_CLASS &&
            !xrt_class_backing_assignable(payload_child(inner, 0), child)) return false;
        if (live && plan->group_array) {
            XrtValueKind kind = child->view.kind;
            if (kind == XRT_VALUE_STRING && !xrt_backing_string_matches(payload_child(inner, 0))) return false;
            if (xrt_value_kind_is_scalar_array(kind) &&
                !xrt_backing_array_matches(payload_child(inner, 0), xrt_backing_array_kind_from_value(kind))) return false;
            if (class_reference_array(&child->view) &&
                !xrt_array_backing_inline_matches(payload_child(inner, 0), child->view.element)) return false;
        } else if (live && child->view.kind == XRT_VALUE_ARRAY_STRING &&
            !xrt_backing_array_matches(payload_child(inner, 0), XRT_BACKING_ARRAY_STRING)) return false;
        /* Validate exact backing plans for the selected sum arm. */
        if (live && child->checked_leaf_owners &&
            (child->view.kind == XRT_VALUE_RECORD || record_inline_scalar_array(&child->view)) &&
            !aggregate_owners_match(child, inner, false)) return false;
    }
    return true;
}
/* Every tag on the path was checked first. False means visit stopped. */
static bool owner_walk(const XrtValuePlan *plan, unsigned char *payload, XrtValueOwnerVisit visit, void *context) {
    const XrtValuePlanSpec *view = &plan->view;
    if (!view->dynamic_owners) {
        for (size_t i = 0; i < view->owned_count; ++i) {
            size_t offset = view->owned_offsets[i];
            if (payload_child(payload, offset) && !visit(context, (XrtManagedHeader **)(payload + offset)))
                return false;
        }
        return true;
    }
    if (view->kind == XRT_VALUE_NULLABLE)
        return !payload[view->nullable.tag_offset] ||
            owner_walk(view->nullable.element, payload + view->nullable.payload_offset, visit, context);
    size_t count;
    const XrtValueSlotSpec *slots = dynamic_owner_slots(view, &count);
    if (slots) {
        for (size_t f = 0; f < count; ++f) {
            const XrtValueSlotSpec *field = &slots[f];
            if (!owner_walk(field->type, payload + field->offset, visit, context)) return false;
        }
        return true;
    }
    XrtValueSumVariantSpec variant = view->sum.variants[xrt_value_sum_tag(view, payload)];
    for (size_t f = 0; f < variant.field_count; ++f) {
        const XrtValueSlotSpec *field = &view->fields[variant.field_begin + f];
        if (!owner_walk(field->type, payload + field->offset, visit, context)) return false;
    }
    return true;
}
XR_FUNCDEF XrtManagedStatus xrt_value_owners_visit(const XrtValuePlan *plan, void *payload,
    XrtValueOwnerVisit visit, void *context) {
    XRT_PROVEN(payload_valid(plan, payload) && visit && owner_tags_valid(plan, payload, false),
        "a visited payload is a valid value");
    owner_walk(plan, payload, visit, context);
    return XRT_MANAGED_OK;
}
typedef struct ManagedOwnerTraverse {
    XrtManagedOwnerVisitor visit;
    void *context;
    XrtManagedStatus status;
} ManagedOwnerTraverse;
static bool managed_owner_traverse(void *context, XrtManagedHeader **owner) {
    ManagedOwnerTraverse *walk = context;
    walk->status = walk->visit(walk->context, owner);
    return walk->status == XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_value_owners_traverse(const XrtValuePlan *plan, void *payload,
    XrtManagedOwnerVisitor visit, void *context) {
    XRT_PROVEN(visit && payload_valid(plan, payload) && owner_tags_valid(plan, payload, true),
        "a traversed payload is a valid value");
    ManagedOwnerTraverse walk = {visit, context, XRT_MANAGED_OK};
    owner_walk(plan, payload, managed_owner_traverse, &walk);
    return walk.status;
}
static bool additional_owners_walk(const XrtValuePlan *plan, unsigned char *payload,
    XrtValueOwnerVisit visit, void *context) {
    const XrtValuePlanSpec *spec = &plan->view;
    if (!spec->dynamic_owners) return true;
    if (spec->kind == XRT_VALUE_NULLABLE)
        return !payload[spec->nullable.tag_offset] ||
            additional_owners_walk(spec->nullable.element, payload + spec->nullable.payload_offset, visit, context);
    size_t count;
    const XrtValueSlotSpec *slots = dynamic_owner_slots(spec, &count);
    if (!slots) return owner_walk(plan, payload, visit, context);
    for (size_t i = 0; i < count; ++i) {
        const XrtValueSlotSpec *field = &slots[i];
        if (!additional_owners_walk(field->type, payload + field->offset, visit, context)) return false;
    }
    return true;
}
XR_FUNCDEF XrtManagedStatus xrt_value_additional_owners_traverse(const XrtValuePlan *plan, void *payload,
    XrtManagedOwnerVisitor visit, void *context) {
    XRT_PROVEN(visit && payload_valid(plan, payload) && owner_tags_valid(plan, payload, true),
        "a traversed payload is a valid value");
    ManagedOwnerTraverse walk = {visit, context, XRT_MANAGED_OK};
    additional_owners_walk(plan, payload, managed_owner_traverse, &walk);
    return walk.status;
}
static bool add_publication_owner(void *context, XrtManagedHeader **owner) {
    return xrt_managed_publication_add(context, payload_child(owner, 0)) == XRT_MANAGED_OK;
}
XR_UNUSED static bool publication_payload_valid(const XrtValuePlan *plan, const void *payload) {
    return payload_valid(plan, payload) && owner_tags_valid(plan, payload, true) &&
        (plan->view.kind != XRT_VALUE_MAP_STRING_RECORD ||
            xrt_map_record_value_plan(payload_child(payload, 0)) == plan->view.element) &&
        (!plan->checked_leaf_owners || aggregate_owners_match(plan, payload, false));
}
XR_FUNCDEF XrtManagedStatus xrt_value_prepare_publication(const XrtValuePlan *plan, const void *payload,
    XrtManagedPublication *publication) {
    XRT_PROVEN(publication && publication->billing && publication_payload_valid(plan, payload),
        "a published payload is a valid value");
    /* The owner walk only reads the selected payload on this path. */
    owner_walk(plan, (unsigned char *)(uintptr_t)payload, add_publication_owner, publication);
    return publication->status;
}
XR_FUNCDEF XrtManagedStatus xrt_value_publish(const XrtValuePlan *plan, const void *payload,
    XrtBillingOwner *billing) {
    XRT_PROVEN(publication_payload_valid(plan, payload), "a published payload is a valid value");
    if (!plan->view.dynamic_owners && plan->view.owned_count <= 1) {
        XrtManagedHeader *owner = plan->view.owned_count ? payload_child(payload, plan->view.owned_offsets[0]) : NULL;
        return xrt_managed_publish(billing, owner);
    }
    XrtManagedPublication publication = {.billing=billing};
    owner_walk(plan, (unsigned char *)(uintptr_t)payload, add_publication_owner, &publication);
    return xrt_managed_publication_commit(&publication);
}
static bool add_immortal_owner(void *context, XrtManagedHeader **owner) {
    return xrt_managed_immortal_add(context, payload_child(owner, 0)) == XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_value_prepare_immortal(const XrtValuePlan *plan, const void *payload,
    XrtManagedImmortal *marking) {
    XRT_PROVEN(marking && marking->marked.billing && publication_payload_valid(plan, payload),
        "a marked payload is a valid value");
    /* The owner walk only reads the selected payload on this path. */
    owner_walk(plan, (unsigned char *)(uintptr_t)payload, add_immortal_owner, marking);
    return marking->marked.status != XRT_MANAGED_OK ? marking->marked.status : marking->shared.status;
}
typedef struct ValueThaw {
    XrtManagedStatus status;
    bool shared;
} ValueThaw;
static bool thaw_owner(void *context, XrtManagedHeader **owner) {
    ValueThaw *thaw = context;
    thaw->status = thaw->shared ? xrt_managed_thaw_shared(owner) : xrt_managed_thaw(owner);
    return thaw->status == XRT_MANAGED_OK;
}
static XrtManagedStatus value_thaw(const XrtValuePlan *plan, void *payload, bool shared) {
    XRT_PROVEN(publication_payload_valid(plan, payload), "a thawed payload is a valid value");
    ValueThaw thaw = {.status=XRT_MANAGED_OK,.shared=shared};
    owner_walk(plan, payload, thaw_owner, &thaw);
    return thaw.status;
}
XR_FUNCDEF XrtManagedStatus xrt_value_thaw(const XrtValuePlan *plan, void *payload) {
    return value_thaw(plan, payload, false);
}
XR_FUNCDEF XrtManagedStatus xrt_value_thaw_json_result(const XrtValuePlan *plan, void *payload) {
    XRT_PROVEN(plan && xrt_value_plan_json_capture(&plan->view), "a JSON result thaws through its capture plan");
    return value_thaw(plan, payload, true);
}
static bool owner_found(void *context, XrtManagedHeader **owner) {
    (void)context; (void)owner;
    return false;
}
typedef struct OwnerCount {
    size_t done, limit;
} OwnerCount;
static bool owner_retain(void *context, XrtManagedHeader **owner) {
    OwnerCount *count = context;
    if (!xrt_managed_retain(payload_child(owner, 0))) return false;
    ++count->done;
    return true;
}
static bool owner_release_retained(void *context, XrtManagedHeader **owner) {
    OwnerCount *count = context;
    if (count->done == count->limit) return false;
    xrt_managed_drop(payload_child(owner, 0));
    return ++count->done < count->limit;
}
XR_FUNCDEF XrtManagedStatus xrt_value_pin_owners(const XrtValuePlan *plan, const void *payload,
    size_t *pinned) {
    XRT_PROVEN(pinned && publication_payload_valid(plan, payload), "a pinned payload is a valid value");
    OwnerCount count = {*pinned, SIZE_MAX};
    bool complete = owner_walk(plan, (unsigned char *)(uintptr_t)payload, owner_retain, &count);
    *pinned = count.done;
    return complete ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;
}

XR_FUNCDEF void xrt_value_unpin_prefix(const XrtValuePlan *plan, const void *payload, size_t *pinned) {
    if (!*pinned) return;
    OwnerCount count = {0, *pinned};
    owner_walk(plan, (unsigned char *)(uintptr_t)payload, owner_release_retained, &count);
    *pinned -= count.done;
}
static bool owner_retire(void *context, XrtManagedHeader **owner) {
    (void)context;
    XrtManagedHeader *child = payload_child(owner, 0);
    payload_clear(owner, 0);
    xrt_managed_drop(child);
    return true;
}
/* A dynamic payload is empty when the walk finds no owner; an out-of-range
 * tag makes it not empty. */
static bool dynamic_empty(const XrtValuePlan *plan, void *payload) {
    return owner_tags_valid(plan, payload, false) && owner_walk(plan, payload, owner_found, NULL);
}
XR_FUNCDEF XrtManagedStatus xrt_value_zero(const XrtValuePlan *plan, void *payload) {
    XRT_PROVEN(payload_valid(plan, payload), "a zeroed payload is a valid home");
    /* For a dynamic plan the zero bytes are the empty value; validation
     * checked that they read as NULL owners. */
    if (plan->view.size) memset(payload, 0, plan->view.size);
    for (size_t i = 0; i < plan->view.owned_count; ++i) payload_clear(payload, plan->view.owned_offsets[i]);
    return XRT_MANAGED_OK;
}
XR_UNUSED static bool transfer_valid(const XrtValuePlan *plan, const void *source, void *empty) {
    if (!payload_valid(plan, source) || !payload_valid(plan, empty)) return false;
    uintptr_t left = (uintptr_t)source, right = (uintptr_t)empty;
    if (plan->view.size && (left < right ? right - left : left - right) < plan->view.size) return false;
    if (plan->view.dynamic_owners)
        return publication_payload_valid(plan, source) && dynamic_empty(plan, empty);
    if (plan->view.json_scalar) return xrt_value_json_input_valid(plan, source);
    for (size_t i = 0; i < plan->view.owned_count; ++i)
        if (payload_child(empty, plan->view.owned_offsets[i])) return false;
    if (plan->view.kind == XRT_VALUE_MAP_STRING_RECORD)
        return xrt_map_record_value_plan(payload_child(source, 0)) == plan->view.element;
    return !plan->checked_leaf_owners || aggregate_owners_match(plan, source, false);
}
XR_FUNCDEF XrtManagedStatus xrt_value_copy_empty(const XrtValuePlan *plan, const void *source, void *empty) {
    XRT_PROVEN(transfer_valid(plan, source, empty), "a copy reads a valid value into a separate empty home");
    if (plan->view.dynamic_owners) {
        /* The walk only reads owner slots of source; retain changes counts,
         * never the payload bytes. */
        unsigned char *bytes = (unsigned char *)(uintptr_t)source;
        OwnerCount retained = {0, SIZE_MAX};
        if (!owner_walk(plan, bytes, owner_retain, &retained)) {
            OwnerCount released = {0, retained.done};
            if (retained.done) owner_walk(plan, bytes, owner_release_retained, &released);
            XR_CHECK(released.done == retained.done, "a failed copy releases exactly what it retained");
            XR_CHECK(xrt_value_zero(plan, empty) == XRT_MANAGED_OK, "a failed copy leaves a canonical empty receiving payload");
            return XRT_MANAGED_REFCOUNT;
        }
        if (plan->view.size) memcpy(empty, source, plan->view.size);
        return XRT_MANAGED_OK;
    }
    size_t retained = 0;
    for (; retained < plan->view.owned_count; ++retained) {
        XrtManagedHeader *child = payload_child(source, plan->view.owned_offsets[retained]);
        if (child && !xrt_managed_retain(child)) break;
    }
    if (retained != plan->view.owned_count) {
        while (retained) xrt_managed_drop(payload_child(source, plan->view.owned_offsets[--retained]));
        XR_CHECK(xrt_value_zero(plan, empty) == XRT_MANAGED_OK, "a failed copy leaves a canonical empty receiving payload");
        return XRT_MANAGED_REFCOUNT;
    }
    if (plan->view.size) memcpy(empty, source, plan->view.size);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_value_move_empty(const XrtValuePlan *plan, void *source, void *empty) {
    XRT_PROVEN(transfer_valid(plan, source, empty), "a move reads a valid value into a separate empty home");
    if (plan->view.size) memcpy(empty, source, plan->view.size);
    return xrt_value_zero(plan, source);
}
XR_FUNCDEF void xrt_value_home_drop(const void *plan, void *home) {
    xrt_value_drop(plan, home);
}
XR_FUNCDEF void xrt_value_drop(const XrtValuePlan *plan, void *payload) {
    XR_CHECK(payload_valid(plan, payload), "inline retirement borrows a live plan and matching payload");
    if (plan->view.dynamic_owners) {
        XR_CHECK(owner_tags_valid(plan, payload, false), "a live dynamic value selects real variants");
        owner_walk(plan, payload, owner_retire, NULL);
        XR_CHECK(xrt_value_zero(plan, payload) == XRT_MANAGED_OK, "retired inline values have no hidden owners");
        return;
    }
    for (size_t i = 0; i < plan->view.owned_count; ++i) {
        size_t offset = plan->view.owned_offsets[i];
        XrtManagedHeader *child = payload_child(payload, offset);
        payload_clear(payload, offset);
        xrt_managed_drop(child);
    }
    XR_CHECK(xrt_value_zero(plan, payload) == XRT_MANAGED_OK, "retired inline values have no hidden owners");
}
XR_UNUSED static bool inline_spec_valid(const XrtInlineValueSpec *spec) {
    if (!spec || !spec->alignment || (spec->alignment & (spec->alignment - 1)) ||
        (spec->owned_count && !spec->owned_offsets)) return false;
    size_t previous = 0;
    for (size_t i = 0; i < spec->owned_count; ++i) {
        size_t offset = spec->owned_offsets[i];
        if (offset < previous || offset % _Alignof(XrtManagedHeader *) || offset > spec->size ||
            sizeof(XrtManagedHeader *) > spec->size - offset) return false;
        previous = offset + sizeof(XrtManagedHeader *);
    }
    return true;
}
static bool inline_within(const void *payload, size_t extent, const void *value, size_t size) {
    uintptr_t begin = (uintptr_t)payload, address = (uintptr_t)value;
    return address >= begin && address - begin <= extent && size <= extent - (address - begin);
}
/* The home's value lies in its frame's payload and its owner fields are the
 * frame slots from first_owner on. */
XR_UNUSED static bool inline_home_valid(const XrtInlineValueHome *home, const XrtInlineValueSpec *spec) {
    void *payload = NULL; size_t extent = 0;
    (void)xrt_managed_frame_payload(home->frame, &payload, &extent);
    if (!inline_within(payload, extent, home->value, spec->size) || home->first_owner > SIZE_MAX - spec->owned_count)
        return false;
    for (size_t i = 0; i < spec->owned_count; ++i) {
        XrtManagedSlotLocation value = {0};
        (void)xrt_managed_slot_location(home->frame, home->first_owner + i, &value);
        if ((const void *)value.owner != (const unsigned char *)home->value + spec->owned_offsets[i]) return false;
    }
    return true;
}
/* Usual inline values have few owned leaves; their replaced owners are held
 * on the stack. Wider values allocate one table. */
#define INLINE_STACK_OWNERS 16u
XRAY_API XrtManagedStatus xrt_inline_value_replace(const XrtInlineValueHome *home,
    const XrtInlineValueSpec *spec, const void *source) {
    XRT_PROVEN(home && inline_spec_valid(spec) && (!spec->size || (home->value &&
        !((uintptr_t)home->value % spec->alignment))), "an inline home is aligned for its value");
    if (!spec->owned_count) {
        if (spec->size) {
            if (source) memmove(home->value, source, spec->size);
            else memset(home->value, 0, spec->size);
        }
        return XRT_MANAGED_OK;
    }
    XRT_PROVEN(inline_home_valid(home, spec), "an inline home's owners are its frame slots");
    XrtManagedStatus status = XRT_MANAGED_OK;
    XrtManagedHeader *table[INLINE_STACK_OWNERS], **old = table;
    if (spec->owned_count > INLINE_STACK_OWNERS) {
        if (spec->owned_count > SIZE_MAX / sizeof(*old)) return XRT_MANAGED_OVERFLOW;
        old = xr_malloc(spec->owned_count * sizeof(*old));
        if (!old) return XRT_MANAGED_OOM;
    }
    /* Every incoming leaf is retained before any destination byte changes. */
    size_t retained = 0;
    for (; source && retained < spec->owned_count; ++retained) {
        XrtManagedHeader *child = payload_child(source, spec->owned_offsets[retained]);
        if (child && !xrt_managed_retain(child)) break;
    }
    if (source && retained < spec->owned_count) {
        while (retained) xrt_managed_drop(payload_child(source, spec->owned_offsets[--retained]));
        status = XRT_MANAGED_REFCOUNT;
    } else {
        for (size_t i = 0; i < spec->owned_count; ++i) old[i] = payload_child(home->value, spec->owned_offsets[i]);
        if (source) memmove(home->value, source, spec->size);
        else memset(home->value, 0, spec->size);
        for (size_t i = 0; i < spec->owned_count; ++i) xrt_managed_drop(old[i]);
    }
    if (old != table) xr_free(old);
    return status;
}
