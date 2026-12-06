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
#include "xray_native_task_array.h"
#include "xnative_values.h"
#include "xnative_channel.h"
#include "xnative_host_file.h"
#include "xnative_host_stat.h"
#include "shared/xnative_declaration.h"
#include "xnative_managed_root.h"
#include "xnative_backing_types.h"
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
    bool checked_leaf_owners;
    bool class_payload_only;
    /* Nesting of dynamic sums and nullable gates, including this plan. */
    uint32_t owner_depth;
    XrtBillingOwner *billing;
    size_t allocation_bytes, dependency_count;
    XrtValuePlan **dependencies;
    XrtValuePlanSpec view;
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
    return xrt_value_kind_is_atomic(kind) || kind == XRT_VALUE_PANIC_INFO || kind == XRT_VALUE_ERASED_ERROR ||
        kind == XRT_VALUE_STRING || xrt_value_kind_is_channel_endpoint(kind) || xrt_value_kind_is_array(kind) || kind == XRT_VALUE_MAP_STRING_I64 ||
        kind == XRT_VALUE_MAP_STRING_STRING || kind == XRT_VALUE_CELL || kind == XRT_VALUE_SET_I64 || kind == XRT_VALUE_CLASS;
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
    default: return XRT_BACKING_ARRAY_COUNT;
    }
}
static XrtBackingArrayKind writable_class_array_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_ARRAY_I64 || kind == XRT_VALUE_ARRAY_U8 || kind == XRT_VALUE_ARRAY_STRING ?
        array_backing_kind(kind) : XRT_BACKING_ARRAY_COUNT;
}

static bool nullable_array_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_ARRAY_INLINE || array_backing_kind(kind) != XRT_BACKING_ARRAY_COUNT;
}

static bool managed_nullable(const XrtValuePlan *plan) {
    while (plan->view.kind == XRT_VALUE_NULLABLE) plan = plan->view.nullable.element;
    XrtValueKind kind = plan->view.kind;
    return kind == XRT_VALUE_STRING || kind == XRT_VALUE_CLASS || xrt_value_kind_is_channel_endpoint(kind) || xrt_value_kind_has_fields(kind) ||
        nullable_array_kind(kind);
}
static bool plan_has_checked_leaf_owners(const XrtValuePlanSpec *spec) {
    if (xrt_value_kind_is_atomic(spec->kind) || xrt_value_kind_is_channel_endpoint(spec->kind) || xrt_value_kind_is_task_array(spec->kind)) return true;
    if (spec->kind == XRT_VALUE_NULLABLE) {
        const XrtValuePlan *element = spec->nullable.element;
        return element->checked_leaf_owners || nullable_array_kind(element->view.kind);
    }
    if (xrt_value_kind_has_fields(spec->kind)) {
        for (size_t i = 0; i < spec->field_count; ++i)
            if (spec->fields[i].type->checked_leaf_owners) return true;
    }
    return false;
}
static bool optional_i64(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_NULLABLE && spec->nullable.element->view.kind == XRT_VALUE_I64;
}
static bool class_only_field(const XrtValuePlanSpec *spec) {
    return optional_i64(spec) || xrt_value_spec_payloadless_sum(spec);
}
static bool writable_class_scalar(const XrtValuePlanSpec *spec) {
    return xrt_class_scalar_field_supported(spec->kind) || class_only_field(spec);
}
static bool writable_class_string(const XrtValuePlanSpec *spec) {
    return spec->kind == XRT_VALUE_STRING || (spec->kind == XRT_VALUE_NULLABLE &&
        spec->nullable.element->view.kind == XRT_VALUE_STRING);
}
static bool class_string_value_valid(const XrtManagedHeader *owner, uint8_t present) {
    return present == 1 ? xrt_backing_string_matches(owner) : !present && !owner;
}
static bool plan_has_class_only_fields(const XrtValuePlanSpec *spec) {
    if (spec->kind != XRT_VALUE_RECORD) return false;
    for (size_t i = 0; i < spec->field_count; ++i)
        if (class_only_field(&spec->fields[i].type->view)) return true;
    return false;
}
static bool record_field(const XrtValuePlan *plan, bool named) {
    if (plan->class_payload_only || plan->view.dynamic_owners) return false;
    XrtValueKind kind = plan->view.kind;
    return kind == XRT_VALUE_I64 || kind == XRT_VALUE_BOOL || kind == XRT_VALUE_F64 ||
        kind == XRT_VALUE_STRING || kind == XRT_VALUE_ARRAY_I64 || xrt_value_kind_is_channel_endpoint(kind) || xrt_value_kind_has_fields(kind) ||
        (kind == XRT_VALUE_CLASS && (named || !plan->view.class_storage)) ||
        (named && (kind == XRT_VALUE_ARRAY_U8 || kind == XRT_VALUE_ARRAY_STRING ||
            class_only_field(&plan->view))) ||
        (kind == XRT_VALUE_NULLABLE && (managed_nullable(plan) || optional_i64(&plan->view)));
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
        kind == XRT_VALUE_U64 || kind == XRT_VALUE_F64 || kind == XRT_VALUE_FUNCTION ||
        kind == XRT_VALUE_MAP_STRING_I64 || kind == XRT_VALUE_CELL;
}
static bool layout_slots(const XrtValuePlanSpec *spec, const XrtValueSlotSpec *slots, size_t count, bool record) {
    /* Portable C has no empty structure. Its one private padding byte carries
     * no language field and is shared with bytecode's physical home. A declared
     * align(N) pads that home and raises the record's alignment. */
    if (record && !count)
        return spec->kind == XRT_VALUE_RECORD && !spec->owned_count && spec->alignment &&
            (spec->alignment & (spec->alignment - 1)) == 0 && spec->size == spec->alignment;
    bool named = spec->kind == XRT_VALUE_RECORD;
    bool timeout_union = record && timeout_tuple_union(spec,slots);
    size_t end = 0, alignment = 1, owned = 0;
    for (size_t i = 0; i < count; ++i) {
        XrtValueSlotSpec field = slots[i];
        if (!field.type || (record ? (!record_field(field.type,named) && !(timeout_union && !i)) ||
            named != (field.name_length != 0) :
            !capture_type(field.type))) return false;
        const XrtValuePlanSpec *type = &field.type->view;
        if (field.flags && (!named || field.flags != XRT_VALUE_FIELD_MUTABLE ||
            (writable_class_array_kind(type->kind) == XRT_BACKING_ARRAY_COUNT &&
                !writable_class_scalar(type) && !writable_class_string(type))))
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
    return owned == spec->owned_count && required == spec->alignment &&
        end <= SIZE_MAX - (required - 1) && spec->size == ((end + required - 1) & ~(required - 1));
}
static bool signature_valid(const XrtValueSignatureSpec *signature) {
    if (!signature->result || signature->result->class_payload_only || signature->result->view.dynamic_owners ||
        signature->throws ||
        (signature->flags & ~(XRT_VALUE_NO_SUSPEND | XRT_VALUE_C_ABI)) ||
        ((signature->flags & XRT_VALUE_C_ABI) && !(signature->flags & XRT_VALUE_NO_SUSPEND))) return false;
    for (size_t i = 0; i < signature->parameter_count; ++i) {
        XrtValueParameterSpec parameter = signature->parameters[i];
        if (!parameter.type || parameter.type->class_payload_only || parameter.type->view.dynamic_owners ||
            !xr_param_mode_is_valid(parameter.mode) ||
            (parameter.escaping && parameter.type->view.kind != XRT_VALUE_FUNCTION) ||
            ((parameter.mode == XR_PARAM_REF) != (parameter.type->view.kind == XRT_VALUE_CELL))) return false;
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
        kind != XRT_VALUE_PANIC_INFO && !nullable_array_kind(kind) && !xrt_value_kind_is_channel_endpoint(kind)) return false;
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
    if (!spec->element || spec->element->view.kind != XRT_VALUE_RECORD) return false;
    if (spec->class_storage == XR_NATIVE_DECLARATION_FILE_STAT)
        return !spec->class_parent && xrt_host_stat_row_matches(&spec->element->view);
    if (spec->class_storage)
        return spec->class_storage == XR_NATIVE_DECLARATION_FILE_STORAGE && !spec->class_parent &&
            !spec->element->view.field_count;
    if (!spec->class_parent) return true;
    const XrtValuePlanSpec *parent = &spec->class_parent->view;
    if (parent->kind != XRT_VALUE_CLASS || parent->class_storage || parent->element == spec->element) return false;
    const XrtValuePlanSpec *base = &parent->element->view, *payload = &spec->element->view;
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
static uint32_t sum_owner_depth(const XrtValuePlanSpec *spec) {
    uint32_t deepest = 0;
    for (size_t f = 0; f < spec->field_count; ++f)
        if (spec->fields[f].type->owner_depth > deepest) deepest = spec->fields[f].type->owner_depth;
    return deepest + 1;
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
            if (!child->size || !child->alignment || slot->type->checked_leaf_owners) return false;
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
static bool task_key_class_valid(const XrtValuePlanSpec *spec) {
    if (spec->kind!=XRT_VALUE_CLASS || spec->class_parent || spec->class_storage || !spec->element) return false;
    const XrtValuePlanSpec *row=&spec->element->view;
    if (row->kind!=XRT_VALUE_RECORD || row->field_count!=1) return false;
    const XrtValueSlotSpec *field=row->fields;
    return !field->flags && field->name_length==sizeof("_default")-1 &&
        !memcmp(field->name,"_default",field->name_length) && xrt_value_task_key_leaf(field->type->view.kind);
}
static bool json_scalar_sum_valid(const XrtValuePlanSpec *spec) {
    const XrtValueSumSpec *sum = &spec->sum;
    if (sum->variant_count != XR_XIR_JSON_F64_ARM + 1u || sum->tag_size != 1 ||
        spec->field_count != XR_XIR_JSON_F64_ARM || !xrt_value_spec_owner_free(spec) ||
        sum->variants[XR_XIR_JSON_NULL_ARM].field_count) return false;
    for (size_t arm = XR_XIR_JSON_BOOL_ARM; arm <= XR_XIR_JSON_F64_ARM; ++arm) {
        size_t field = arm - XR_XIR_JSON_BOOL_ARM;
        if (sum->variants[arm].field_begin != field || sum->variants[arm].field_count != 1 ||
            spec->fields[field].type->view.kind != xrt_value_json_scalar_arm_kind((XrXirJsonArm)arm))
            return false;
    }
    return true;
}

XR_UNUSED static bool spec_valid(const XrtValuePlanSpec *spec) {
    if (!spec->alignment || spec->alignment > XR_ALIGNMENT_LIMIT || (spec->alignment & (spec->alignment - 1)) ||
        spec->size % spec->alignment || !lease_valid(spec->code) ||
        (spec->dynamic_owners && spec->kind != XRT_VALUE_SUM && spec->kind != XRT_VALUE_NULLABLE) ||
        (spec->json_scalar && spec->kind != XRT_VALUE_SUM) ||
        (spec->task_local_key && !task_key_class_valid(spec)) ||
        (!xrt_value_kind_has_fields(spec->kind) && spec->kind != XRT_VALUE_SUM && spec->field_count) ||
        (spec->kind != XRT_VALUE_ENVIRONMENT && (spec->capture_count || spec->entry.signature || spec->entry.ordinal)) ||
        (spec->kind != XRT_VALUE_FUNCTION && !signature_empty(spec->signature)) ||
        (spec->kind != XRT_VALUE_NULLABLE && (spec->nullable.element || spec->nullable.tag_offset || spec->nullable.payload_offset)) ||
        (spec->kind != XRT_VALUE_SUM && (spec->sum.variants || spec->sum.variant_count ||
            spec->sum.tag_offset || spec->sum.tag_size || spec->sum.payload_offset)) ||
        (spec->kind != XRT_VALUE_CELL && spec->kind != XRT_VALUE_ARRAY_INLINE &&
            spec->kind != XRT_VALUE_CLASS && spec->kind != XRT_VALUE_FIXED_INT && spec->element) ||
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
        !xrt_value_inline_array_element_supported(spec->element->view.kind, spec->element->view.class_storage))) return false;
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
        spec->owned_offsets[0] == offsetof(XrtFunction, owner) && signature_valid(&spec->signature);
    if (xrt_value_kind_has_fields(spec->kind)) return layout_slots(spec, spec->fields, spec->field_count, true);
    if (spec->kind == XRT_VALUE_NULLABLE) return nullable_valid(spec);
    if (spec->kind == XRT_VALUE_ENVIRONMENT) return spec->entry.signature &&
        spec->entry.signature->view.kind == XRT_VALUE_FUNCTION &&
        (!(spec->entry.signature->view.signature.flags & XRT_VALUE_C_ABI) || !spec->capture_count) &&
        layout_slots(spec, spec->captures, spec->capture_count, false);
    if (spec->owned_count) return false;
    if (spec->kind == XRT_VALUE_SLICE_I64 || spec->kind == XRT_VALUE_SLICE_U8)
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
    if (!dependency) return true;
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
XR_FUNCDEF XrtManagedStatus xrt_value_plan_new(XrtBillingOwner *billing, const XrtValuePlanSpec *spec, XrtValuePlan **empty) {
    /* Plans come from compiled code or verified bytecode images. */
    XRT_PROVEN(billing && spec && empty && !*empty &&
        (spec->owned_count != 0) == (spec->owned_offsets != NULL) &&
        (spec->field_count != 0) == (spec->fields != NULL) &&
        (spec->capture_count != 0) == (spec->captures != NULL) &&
        (spec->signature.parameter_count != 0) == (spec->signature.parameters != NULL),
        "a value plan spec lists exactly its declared tables");
    size_t bytes = 0, dependencies = 0;
    XrtManagedStatus status = plan_extent(spec, &bytes, &dependencies);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(spec_valid(spec), "a value plan spec describes one valid layout");
    /* Source types can nest owner-bearing sums and Nullables without bound,
     * while the owner walk recurses once per level, so the depth is a limit. */
    uint32_t owner_depth = !spec->dynamic_owners ? 0 : spec->kind == XRT_VALUE_NULLABLE ?
        spec->nullable.element->owner_depth + 1 : sum_owner_depth(spec);
    if (owner_depth > XRT_VALUE_OWNER_DEPTH_LIMIT) return XRT_MANAGED_LIMIT;
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    if (spec->code.retain && !spec->code.retain(spec->code.context)) {
        xrt_billing_owner_drop(billing);
        return XRT_MANAGED_REFCOUNT;
    }
    void *memory = NULL;
    status = xrt_managed_metadata_allocate(billing, bytes, &memory);
    if (status != XRT_MANAGED_OK) {
        if (spec->code.drop) spec->code.drop(spec->code.context);
        xrt_billing_owner_drop(billing);
        return status;
    }
    XrtValuePlan *plan = memory;
    atomic_init(&plan->references, -1);
    plan->checked_leaf_owners = plan_has_checked_leaf_owners(spec);
    /* Class construction checks these tags before publishing the payload. The
     * bare row cannot be embedded through a transport that omits that check. */
    plan->class_payload_only = plan_has_class_only_fields(spec);
    plan->owner_depth = owner_depth;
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
    if (!copy_dependencies(plan, (char *)next)) { xrt_value_plan_drop(plan); return XRT_MANAGED_REFCOUNT; }
    XR_CHECK(plan->dependency_count == dependencies, "every receiving metadata edge owns exactly one reference");
    *empty = plan;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF bool xrt_value_plan_retain(XrtValuePlan *plan) { return plan && xr_signed_rc_retain(&plan->references); }
static bool plan_last(XrtValuePlan *plan) {
    XrSignedRcRelease result = xr_signed_rc_release(&plan->references);
    XR_CHECK(result != XR_SIGNED_RC_INVALID, "immutable metadata references cannot underflow");
    return result == XR_SIGNED_RC_LAST;
}
XR_FUNCDEF void xrt_value_plan_drop(XrtValuePlan *plan) {
    if (!plan || !plan_last(plan)) return;
    XrtValuePlan *current = plan;
    while (current) {
        if (current->retirement_next < current->dependency_count) {
            XrtValuePlan *child = current->dependencies[current->retirement_next++];
            if (plan_last(child)) {
                child->retirement_parent = current;
                current = child;
            }
        } else {
            XrtValuePlan *parent = current->retirement_parent;
            XrtBillingOwner *billing = current->billing;
            XrtManagedLease code = current->view.code;
            size_t bytes = current->allocation_bytes;
            xrt_managed_metadata_free(billing, current, bytes);
            if (code.drop) code.drop(code.context);
            xrt_billing_owner_drop(billing);
            current = parent;
        }
    }
}
XR_FUNCDEF XrtManagedStatus xrt_value_plan_view(const XrtValuePlan *plan, XrtValuePlanSpec *view) {
    XRT_PROVEN(plan && view, "a plan view names its plan and output");
    *view = plan->view;
    return XRT_MANAGED_OK;
}
static bool plan_lease_retain(void *plan) { return xrt_value_plan_retain(plan); }
static void plan_lease_drop(void *plan) { xrt_value_plan_drop(plan); }
XR_FUNCDEF XrtManagedLease xrt_value_plan_lease(XrtValuePlan *plan) {
    return plan ? (XrtManagedLease){plan, plan_lease_retain, plan_lease_drop} : (XrtManagedLease){0};
}
static size_t class_payload_offset(const XrtValuePlanSpec *row) {
    return (sizeof(XrtManagedHeader) + row->alignment - 1) & ~(row->alignment - 1);
}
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
    XrtManagedStatus status = xrt_runtime_type_plan_new(billing, &physical, &received);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, received, empty);
    xrt_runtime_type_plan_drop(received);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_inline_payload_backing_bind(XrtBillingOwner *billing,
    const XrtValuePlanSpec *payload, size_t *shifted_offsets, XrtManagedLease code, XrtManagedOps **empty) {
    XRT_PROVEN(payload && payload->alignment && !(sizeof(XrtManagedHeader) % payload->alignment),
        "an inline payload follows the header without padding");
    return inline_payload_backing_bind(billing, payload, 0, shifted_offsets, code, empty);
}
static XrtManagedHeader *payload_child(const void *payload, size_t offset);

static bool class_plan_retain(void *plan) {
    return plan && ((XrtValuePlan *)plan)->view.kind == XRT_VALUE_CLASS && xrt_value_plan_retain(plan);
}
static void class_plan_drop(void *plan) { xrt_value_plan_drop(plan); }
static bool class_has_guards(const XrtValuePlanSpec *payload) {
    for (size_t i = 0; i < payload->field_count; ++i)
        if (payload->fields[i].flags & XRT_VALUE_FIELD_MUTABLE) return true;
    return false;
}
XR_FUNCDEF XrtManagedStatus xrt_class_backing_bind(XrtBillingOwner *billing,
    const XrtValuePlan *class_plan, XrtManagedOps **empty) {
    XRT_PROVEN(class_plan && class_plan->view.kind == XRT_VALUE_CLASS, "a class backing binds a class plan");
    XrtManagedLease identity = {(void *)class_plan, class_plan_retain, class_plan_drop};
    if (class_plan->view.class_storage == XR_NATIVE_DECLARATION_FILE_STORAGE)
        return xrt_host_file_bind(billing, identity, empty);
    const XrtValuePlanSpec *payload = &class_plan->view.element->view;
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
    size_t guards = 0;
    if (class_has_guards(payload) && !extent_add(&guards, payload->field_count, sizeof(bool)))
        status = XRT_MANAGED_OVERFLOW;
    if (status == XRT_MANAGED_OK) status = inline_payload_backing_bind(billing, payload, guards, offsets, identity, empty);
    if (bytes) xrt_managed_metadata_free(billing, offsets, bytes);
    return status;
}
typedef struct ClassConstruction {
    const XrtValuePlan *payload;
    const void *row;
} ClassConstruction;
static XrtManagedStatus class_initialize(XrtManagedHeader *pending, void *context) {
    const ClassConstruction *construction = context;
    const XrtValuePlanSpec *payload = &construction->payload->view;
    unsigned char *row = (unsigned char *)pending + class_payload_offset(payload);
    if (class_has_guards(payload)) {
        bool *guards = (bool *)(row + payload->size);
        for (size_t i = 0; i < payload->field_count; ++i) guards[i] = false;
    }
    return xrt_value_copy_empty(construction->payload, construction->row, row);
}
static void class_finish(void *context) {
    /* Inputs borrow existing owners and need no retirement. */
    (void)context;
}
static bool class_leaf_matches(const XrtValuePlan *plan, const XrtManagedHeader *owner) {
    XrtValueKind kind = plan->view.kind;
    if (xrt_value_kind_is_task_array(kind)) return xrt_task_array_matches(owner,kind);
    if (xrt_value_kind_is_atomic(kind)) return xrt_native_atomic_matches(owner,kind);
    if (xrt_value_kind_is_channel_endpoint(kind)) return xrt_channel_endpoint_matches(owner,kind);
    if (kind == XRT_VALUE_STRING) return owner != NULL;
    if (kind == XRT_VALUE_CLASS) return xrt_class_backing_assignable(owner, plan);
    if (kind == XRT_VALUE_ARRAY_INLINE) return xrt_array_backing_inline_matches(owner, plan->view.element);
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
 * Class construction validates all owners; inline transfers validate the
 * nullable Array backings and the direction and payload of channel endpoints. */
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
            if ((check_leaf || xrt_value_kind_is_channel_endpoint(shape->kind) || xrt_value_kind_is_task_array(shape->kind)) &&
                (offset || !class_leaf_matches(part, payload_child(bytes, 0)))) return false;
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
            if (optional_i64(member) && bytes[member->nullable.tag_offset] > 1) return false;
            if (xrt_value_spec_payloadless_sum(member) && !xrt_payloadless_sum_tag_valid(member, bytes)) return false;
            continue;
        }
        bool matched = pointer_kind(member->kind) ? class_leaf_matches(field->type, payload_child(bytes, 0)) :
            aggregate_owners_match(field->type, bytes, true);
        if (!matched) return false;
    }
    return true;
}
static XrtManagedStatus class_create(XrtManagedOps *ops, const void *row, uint32_t storage,
    const XrtValuePlan *expected, XrtManagedHeader **empty) {
    const XrtRuntimeTypeSpec *physical = xrt_managed_ops_producer_spec(ops, class_plan_retain, class_plan_drop);
    XRT_PROVEN(physical, "class Ops come from the class producer");
    const XrtValuePlan *plan = physical->code.context;
    XRT_PROVEN(plan->view.class_storage == storage && (!expected || plan == expected), "a class row matches its bound plan");
    XRT_PROVEN(row && !((uintptr_t)row % plan->view.element->view.alignment), "a class row is aligned");
    XRT_PROVEN(class_row_valid(plan->view.element, row), "every class field holds a value of its declared type");
    ClassConstruction context = {plan->view.element,row};
    const XrtManagedSlotConstruction construction = {class_initialize,class_finish,&context};
    return xrt_managed_construct(ops, physical->fixed_size, &construction, empty);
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
XR_FUNCDEF bool xrt_class_task_key_backing(const XrtManagedHeader *owner) {
    const XrtValuePlan *actual=class_backing_plan(owner);
    return actual && actual->view.task_local_key;
}
XR_FUNCDEF bool xrt_class_backing_matches(const XrtManagedHeader *owner, const XrtValuePlan *expected) {
    return expected && class_backing_plan(owner) == expected;
}
XR_FUNCDEF bool xrt_class_backing_assignable(const XrtManagedHeader *owner, const XrtValuePlan *expected) {
    return class_backing_view(owner, expected) != NULL;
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
    XRT_PROVEN(!(slot->flags & XRT_VALUE_FIELD_MUTABLE) || writable_class_scalar(&slot->type->view),
        "only immutable or scalar fields are borrowed");
    const void *payload = (const unsigned char *)owner + class_payload_offset(row) + slot->offset;
    XRT_PROVEN(!xrt_value_spec_payloadless_sum(&slot->type->view) ||
        xrt_payloadless_sum_tag_valid(&slot->type->view, payload), "a stored sum tag names a variant");
    *empty_type = slot->type;
    *empty_payload = payload;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_class_scalar_field_write(XrtManagedHeader *owner,
    const XrtValuePlan *expected, size_t index, const void *bytes, size_t size) {
    const XrtValueSlotSpec *slot;
    const XrtValuePlanSpec *row;
    XrtManagedStatus status = class_field_slot(owner, expected, index, &slot, &row);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValuePlanSpec *type = &slot->type->view;
    XRT_PROVEN((slot->flags & XRT_VALUE_FIELD_MUTABLE) && writable_class_scalar(type) &&
        bytes && size == type->size && (type->kind != XRT_VALUE_BOOL || *(const uint8_t *)bytes <= 1) &&
        (!xrt_value_spec_payloadless_sum(type) || xrt_payloadless_sum_tag_valid(type, bytes)),
        "a scalar write stores a valid value of the mutable field's type");
    /* These values have no owners and the class is executor-confined. */
    unsigned char *destination = (unsigned char *)owner + class_payload_offset(row) + slot->offset;
    if (optional_i64(type)) {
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

typedef struct ClassStringField {
    const XrtValuePlanSpec *type;
    XrtManagedSlotLocation location;
    uint8_t *tag;
} ClassStringField;

static XrtManagedStatus class_string_field(const XrtClassFieldAccess *access, bool nullable,
    ClassStringField *output) {
    XRT_PROVEN(access, "a field access names its field");
    const XrtValueSlotSpec *slot;
    const XrtValuePlanSpec *row;
    XrtManagedStatus status = class_field_slot(access->instance, access->plan, access->index, &slot, &row);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValuePlanSpec *type = &slot->type->view;
    XRT_PROVEN((slot->flags & XRT_VALUE_FIELD_MUTABLE) && writable_class_string(type) &&
        nullable == (type->kind == XRT_VALUE_NULLABLE), "a String field access matches the mutable field's type");
    unsigned char *payload = (unsigned char *)access->instance + class_payload_offset(row);
    unsigned char *bytes = payload + slot->offset;
    bool *guards = (bool *)(payload + row->size);
    *output = (ClassStringField){.type=type,
        .location={.owner=(XrtManagedHeader **)(bytes + type->owned_offsets[0]), .busy=&guards[access->index]},
        .tag=nullable ? bytes + type->nullable.tag_offset : NULL};
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_class_string_field_copy(const XrtClassFieldAccess *access,
    uint8_t *present, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a field copy fills an empty home");
    bool nullable = present != NULL;
    ClassStringField source;
    XrtManagedStatus status = class_string_field(access, nullable, &source);
    if (status != XRT_MANAGED_OK) return status;
    /* The receiver stores the copy after the field guard is released, so a
     * reused home holding the instance's last reference retires it unguarded. */
    status = xrt_managed_domain_enter(source.location);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *value = *source.location.owner;
    uint8_t tag = nullable ? *source.tag : 1;
    XRT_PROVEN(class_string_value_valid(value, tag), "a String field holds a String or None");
    if (value && !xrt_managed_retain(value)) status = XRT_MANAGED_REFCOUNT;
    else {
        *empty = value;
        if (present) *present = tag;
    }
    xrt_managed_domain_leave(source.location);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_class_string_field_replace(const XrtClassFieldAccess *access,
    const XrtManagedHeader *incoming, uint8_t present, bool nullable) {
    ClassStringField field;
    XrtManagedStatus status = class_string_field(access, nullable, &field);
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

/* A typed Array field always holds an Array of its declared element kind. */
static XrtManagedStatus class_array_i64_preflight(void *context, XrtPlaceAction action) {
    (void)action; (void)context;
    XRT_PROVEN(xrt_backing_array_matches(*(XrtManagedHeader *const *)context, XRT_BACKING_ARRAY_I64), "an Array<i64> field");
    return XRT_MANAGED_OK;
}
static XrtManagedStatus class_array_u8_preflight(void *context, XrtPlaceAction action) {
    (void)action; (void)context;
    XRT_PROVEN(xrt_backing_array_matches(*(XrtManagedHeader *const *)context, XRT_BACKING_ARRAY_U8), "an Array<u8> field");
    return XRT_MANAGED_OK;
}
static XrtManagedStatus class_array_string_preflight(void *context, XrtPlaceAction action) {
    (void)action; (void)context;
    XRT_PROVEN(xrt_backing_array_matches(*(XrtManagedHeader *const *)context, XRT_BACKING_ARRAY_STRING),
        "an Array<String> field");
    return XRT_MANAGED_OK;
}
/* The admitted writable class is executor-confined. Its live receiver owns
 * both the field and its guard, including when another binding shares it. */
XR_FUNCDEF XrtManagedStatus xrt_class_array_binding(const XrtClassFieldAccess *access, XrtExternalOwner *output,
    XrtBackingArrayKind *kind) {
    XRT_PROVEN(access && output, "an Array field binding names its field and output");
    const XrtValuePlanSpec *row;
    const XrtValueSlotSpec *field;
    XrtManagedStatus status = class_field_slot(access->instance, access->plan, access->index, &field, &row);
    if (status != XRT_MANAGED_OK) return status;
    XrtBackingArrayKind field_kind = writable_class_array_kind(field->type->view.kind);
    XRT_PROVEN((field->flags & XRT_VALUE_FIELD_MUTABLE) && field_kind != XRT_BACKING_ARRAY_COUNT,
        "an Array field binding names a mutable Array field");
    unsigned char *payload = (unsigned char *)access->instance + class_payload_offset(row);
    XrtManagedHeader **slot = (XrtManagedHeader **)(payload + field->offset);
    bool *guards = (bool *)(payload + row->size);
    static XrtManagedStatus (*const preflight[])(void *, XrtPlaceAction) = {
        [XRT_BACKING_ARRAY_I64]=class_array_i64_preflight,
        [XRT_BACKING_ARRAY_STRING]=class_array_string_preflight,
        [XRT_BACKING_ARRAY_U8]=class_array_u8_preflight
    };
    *output = (XrtExternalOwner){.owner=slot, .busy=&guards[access->index],
        .preflight=preflight[field_kind], .context=slot};
    if (kind) *kind = field_kind;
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
/* Plan construction caps dynamic nesting at XRT_VALUE_OWNER_DEPTH_LIMIT, which
 * bounds both recursions below. */
static bool owner_tags_valid(const XrtValuePlan *plan, const unsigned char *payload) {
    const XrtValuePlanSpec *view = &plan->view;
    if (!view->dynamic_owners) return true;
    if (view->kind == XRT_VALUE_NULLABLE) {
        uint8_t present = payload[view->nullable.tag_offset];
        return !present || (present == 1 && owner_tags_valid(view->nullable.element, payload + view->nullable.payload_offset));
    }
    uint32_t tag = xrt_value_sum_tag(view, payload);
    if (tag >= view->sum.variant_count) return false;
    XrtValueSumVariantSpec variant = view->sum.variants[tag];
    for (size_t f = 0; f < variant.field_count; ++f) {
        const XrtValueSlotSpec *field = &view->fields[variant.field_begin + f];
        if (!owner_tags_valid(field->type, payload + field->offset)) return false;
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
    XrtValueSumVariantSpec variant = view->sum.variants[xrt_value_sum_tag(view, payload)];
    for (size_t f = 0; f < variant.field_count; ++f) {
        const XrtValueSlotSpec *field = &view->fields[variant.field_begin + f];
        if (!owner_walk(field->type, payload + field->offset, visit, context)) return false;
    }
    return true;
}
XR_FUNCDEF XrtManagedStatus xrt_value_owners_visit(const XrtValuePlan *plan, void *payload,
    XrtValueOwnerVisit visit, void *context) {
    XRT_PROVEN(payload_valid(plan, payload) && visit && owner_tags_valid(plan, payload), "a visited payload is a valid value");
    owner_walk(plan, payload, visit, context);
    return XRT_MANAGED_OK;
}
static bool add_publication_owner(void *context, XrtManagedHeader **owner) {
    return xrt_managed_publication_add(context, payload_child(owner, 0)) == XRT_MANAGED_OK;
}
XR_UNUSED static bool publication_payload_valid(const XrtValuePlan *plan, const void *payload) {
    return payload_valid(plan, payload) && owner_tags_valid(plan, payload) &&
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
} ValueThaw;
static bool thaw_owner(void *context, XrtManagedHeader **owner) {
    ValueThaw *thaw = context;
    thaw->status = xrt_managed_thaw(owner);
    return thaw->status == XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_value_thaw(const XrtValuePlan *plan, void *payload) {
    XRT_PROVEN(publication_payload_valid(plan, payload), "a thawed payload is a valid value");
    ValueThaw thaw = {XRT_MANAGED_OK};
    owner_walk(plan, payload, thaw_owner, &thaw);
    return thaw.status;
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
    return owner_tags_valid(plan, payload) && owner_walk(plan, payload, owner_found, NULL);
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
    if (plan->view.dynamic_owners) return owner_tags_valid(plan, source) && dynamic_empty(plan, empty);
    for (size_t i = 0; i < plan->view.owned_count; ++i)
        if (payload_child(empty, plan->view.owned_offsets[i])) return false;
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
        XR_CHECK(owner_tags_valid(plan, payload), "a live dynamic value selects real variants");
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
