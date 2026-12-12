/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_module_state.c - Stable fixed-value bindings under one execution owner
 *
 * KEY CONCEPT:
 *   Value plans describe actual inline bytes and real Header owners. A complete
 *   replacement is published before any previous owner can run its destructor.
 */
#include "xnative_module_state.h"
#include "xnative_values.h"
#include "xnative_task.h"
#include "xnative_task_record.h"
#include "xnative_execution.h"
#include "xnative_array_backing.h"
#include "xnative_map_backing.h"
#include "xnative_channel.h"
#include "xnative_capture_backing.h"
#include "xnative_status.h"
#include "xray_native_function.h"
#include "xray_native_task_array.h"
#include "xray_native_values.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include "shared/xerror_codes.h"
#include "base/xsigned_rc.h"
#include "base/xmax_align.h"
#include <stdalign.h>
#include <stdatomic.h>
#include <string.h>

typedef struct ModuleType {
    const XrtValuePlan *plan;
    XrtValuePlanSpec spec;
    size_t depth;
    bool supported;
    bool local_byte_sender_array;
    size_t byte_sender_offset;
} ModuleType;
struct XrtModuleLayout {
    _Atomic(int32_t) references;
    XrtBillingOwner *billing;
    size_t bytes, scratch_size, dynamic_size, max_leaves, depth;
    XrtValueImagePlans *plans;
    XrtModuleLayoutView view;
    ModuleType *types;
    uint32_t *slot_counts;
};
enum { MODULE_EMPTY, MODULE_INITIALIZING, MODULE_READY };
enum { SLOT_CONSTRUCTED = 1u, SLOT_PUBLISHED = 2u };
struct XrtModuleRef { XrtModuleState *state; uint32_t slot; uint8_t required_flags; };
typedef struct ModuleValidation {
    XrtValuePlanSpec spec;
    uint8_t *value;
    size_t next;
    const XrtValuePlan *plan;
} ModuleValidation;
struct XrtModuleState {
    XrtModuleState *owner;
    XrtModuleLayout *layout;
    XrtBillingOwner *billing;
    XrtLiteralRegistry literals;
    size_t bytes;
    uint8_t *payload, *scratch, *dynamic, *flags, *modules;
    uint32_t *construction, *publication, *remaining;
    _Atomic(uint32_t) *published_at;
    _Atomic(uint32_t) committed_publications;
    XrtModuleRef *initializers, *published;
    ModuleValidation *validation;
    XrtExternalOwner *destinations, *sources;
    XrtPlaceEdge *edges;
    /* Value objects of immutable members: immortal until this state drops. */
    XrtManagedHeader **immortal;
    size_t immortal_count, immortal_capacity;
    uint32_t construction_count, publication_count;
    bool busy, scratch_busy;
};

static bool module_extent(size_t *bytes, size_t count, size_t stride) {
    if (stride && count > (SIZE_MAX - *bytes) / stride) return false;
    *bytes += count * stride;
    return true;
}
static bool module_align(size_t *bytes, size_t alignment) {
    if (!alignment || (alignment & (alignment - 1)) || *bytes > SIZE_MAX - (alignment - 1)) return false;
    *bytes = (*bytes + alignment - 1) & ~(alignment - 1);
    return true;
}
static bool module_part(uint8_t *base, size_t *offset, size_t count, size_t stride,
    size_t alignment, void **output) {
    if (!module_align(offset, alignment)) return false;
    if (base && output) *output = base + *offset;
    return module_extent(offset, count, stride);
}
#include "xnative_module_layout.inc.c"

static const ModuleType *module_slot_type(const XrtModuleState *state, uint32_t slot) {
    return &state->layout->types[state->layout->view.slots[slot].type - 1];
}
XR_FUNCDEF XrtManagedStatus xrt_module_state_plan(const XrtModuleState *state, uint32_t type,
    const XrtValuePlan **empty) {
    XRT_PROVEN(state, "a State plan query names its State");
    return xrt_module_layout_plan(state->layout, type, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_module_state_json_map(const XrtModuleState *state,
    uint32_t type, XrtBoundJsonMap *empty) {
    return xrt_module_layout_json_map(state ? state->layout : NULL, type, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_module_state_record_map(const XrtModuleState *state,
    uint32_t type, XrtBoundRecordMap *empty) {
    return xrt_module_layout_record_map(state ? state->layout : NULL, type, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_module_state_inline_array(const XrtModuleState *state,
    uint32_t type, XrtBoundInlineArray *empty) {
    return xrt_module_layout_inline_array(state ? state->layout : NULL, type, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_module_state_class(const XrtModuleState *state, uint32_t type, XrtBoundClass *empty) {
    return xrt_module_layout_class(state ? state->layout : NULL, type, empty);
}
static void *module_payload(const XrtModuleState *state, uint32_t slot) {
    return state->payload + state->layout->view.slots[slot].offset;
}
static bool module_reference_valid(const XrtModuleRef *reference) {
    if (!reference || !reference->state || !reference->state->layout ||
        reference->slot >= reference->state->layout->view.slot_count) return false;
    XrtModuleState *state = reference->state;
    return (reference == &state->initializers[reference->slot] && reference->required_flags == SLOT_CONSTRUCTED) ||
        (reference == &state->published[reference->slot] && reference->required_flags == SLOT_PUBLISHED);
}
static bool module_slot_mutable(const XrtModuleState *state, uint32_t slot) {
    return (state->layout->view.slots[slot].flags & XRT_MODULE_SLOT_MUTABLE) != 0;
}
static bool module_slot_accessible(const XrtModuleState *state, uint32_t slot) {
    if (!module_slot_type(state, slot)->local_byte_sender_array) return true;
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!scheduler) return true; /* A synchronous host uses its explicitly owned State. */
    const XrtTask *task = xrt_task_current(scheduler);
    return task ? task->root_continuation : xrt_execution_root_driver(scheduler);
}
XRAY_API bool xrt_module_reference_ready(const XrtModuleRef *reference) {
    if (!module_reference_valid(reference)) return false;
    const XrtModuleState *state = reference->state;
    uint32_t slot = reference->slot;
    if (!module_slot_accessible(state, slot)) return false;
    if (reference->required_flags == SLOT_CONSTRUCTED || module_slot_mutable(state, slot))
        return (state->flags[slot] & reference->required_flags) == reference->required_flags;
    /* Read the slot ticket before acquiring the commit that protects its
     * payload. A writer gives every member the same ticket and commits once. */
    uint32_t ticket = atomic_load_explicit(&state->published_at[slot], memory_order_relaxed);
    return ticket && ticket <= atomic_load_explicit(&state->committed_publications, memory_order_acquire);
}
/* A published immutable slot is never replaced and keeps its bytes until the
 * state drops, so readers on any thread take no exclusion: its fields form a
 * frozen domain, with neither a busy flag nor a cell guard. */
static bool module_frozen_slot(const XrtModuleRef *reference) {
    return reference->required_flags == SLOT_PUBLISHED && !module_slot_mutable(reference->state, reference->slot);
}
/* A String reference can be passed before a member's initializer runs.
 * Check readiness at the actual access, before any owner is read or edited. */
static XrtManagedStatus module_binding_guard(void *context, XrtPlaceAction action) {
    const XrtModuleRef *reference = context;
    if (!xrt_module_reference_ready(reference)) return XRT_MANAGED_UNINITIALIZED;
    XRT_PROVEN(action != XRT_PLACE_MOVE_FROM &&
        (action != XRT_PLACE_REPLACE ||
         (reference->state->layout->view.slots[reference->slot].flags & XRT_MODULE_SLOT_MUTABLE)),
        "a lent State binding is ready and compiled actions respect its mutability");
    (void)reference; (void)action;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus module_byte_sender_array_copy_guard(void *context, XrtPlaceAction action) {
    XRT_PROVEN(action == XRT_PLACE_COPY_FROM, "a byte-sender State Array is only copied out of its place");
    return module_binding_guard(context, action);
}
static XrtModuleStatus module_external_owner(const XrtModuleRef *reference, size_t leaf,
    XrtExternalOwner *out, bool checked_replacement) {
    XRT_PROVEN(out && module_reference_valid(reference), "a State binding has a reference and output");
    XRT_PROVEN(module_slot_accessible(reference->state, reference->slot),
        "the compiler confines byte-sender State members to the root execution");
    XrtModuleState *state = reference->state;
    const ModuleType *type = module_slot_type(state, reference->slot);
    const XrtValuePlanSpec *spec = &type->spec;
    XRT_PROVEN(leaf < spec->owned_count, "a State binding names an owned leaf");
    /* The ordinary external place may take an independent snapshot. Only
     * the checked State replacement publishes this local-channel array. */
    XrtManagedStatus (*guard)(void *, XrtPlaceAction) = type->local_byte_sender_array && !checked_replacement ?
        module_byte_sender_array_copy_guard : module_binding_guard;
    *out = (XrtExternalOwner){(XrtManagedHeader **)((uint8_t *)module_payload(state, reference->slot) +
        spec->owned_offsets[leaf]), module_frozen_slot(reference) ? NULL : &state->busy,
        guard, (void *)reference, NULL};
    return XRT_MANAGED_OK;
}
XRAY_API XrtModuleStatus xrt_module_external_owner(const XrtModuleRef *reference, size_t leaf,
    XrtExternalOwner *out) {
    return module_external_owner(reference, leaf, out, false);
}

/* The caller has admitted the complete typed binding, including its immutable
 * backend entry and code lifetime. Storage validation cannot authenticate an
 * opaque foreign entry or infer signature identity from a plan address. */
XR_UNUSED static bool module_function_valid(const void *value) {
    XrtFunction function;
    memcpy(&function, value, sizeof(function));
    if (!function.entry || !function.owner) return false;
    XrtEnvironmentBorrow environment = {0};
    if (xrt_environment_borrow_owned(function.owner, &environment) != XRT_MANAGED_OK) return false;
    XrtValuePlanSpec shape, signature;
    return function.environment == (uintptr_t)environment.payload &&
        xrt_value_plan_view(environment.plan, &shape) == XRT_MANAGED_OK &&
        xrt_value_plan_view(shape.entry.signature, &signature) == XRT_MANAGED_OK &&
        signature.kind == XRT_VALUE_FUNCTION;
}
XR_UNUSED static bool module_owners_empty(const XrtValuePlanSpec *spec, const uint8_t *value) {
    for (size_t i = 0; i < spec->owned_count; ++i) {
        XrtManagedHeader *owner;
        memcpy(&owner, value + spec->owned_offsets[i], sizeof(owner));
        if (owner) return false;
    }
    return true;
}
XR_UNUSED static XrtManagedHeader *module_owner_at(const uint8_t *value) {
    XrtManagedHeader *owner;
    memcpy(&owner, value, sizeof(owner));
    return owner;
}
XR_UNUSED static bool module_failure_valid(const uint8_t *value, XrtValueKind kind) {
    const XrtTaskResult *result = xrt_task_failure_snapshot_borrow(module_owner_at(value));
    return result && result->kind == (kind == XRT_VALUE_PANIC_INFO ? XRT_TASK_PANIC : XRT_TASK_ERROR);
}
XR_UNUSED static bool module_rune_valid(const uint8_t *value) {
    int64_t rune; memcpy(&rune, value, sizeof(rune));
    return rune >= 0 && rune <= 0x10ffff && (rune < 0xd800 || rune > 0xdfff);
}
/* Owner-only bookkeeping precedes any State write. Values come from compiled
 * code, so their representation is proved; the walk still clears the bytes of
 * an absent Nullable so equal values store equal bytes. */
XR_UNUSED static bool module_leaf_valid(const XrtValuePlanSpec *spec, const XrtValuePlan *plan, const uint8_t *value) {
    if (spec->kind == XRT_VALUE_PANIC_INFO || spec->kind == XRT_VALUE_ERASED_ERROR)
        return module_failure_valid(value, spec->kind);
    if (spec->kind == XRT_VALUE_BOOL) return *value <= 1;
    if (spec->kind == XRT_VALUE_RUNE) return module_rune_valid(value);
    if (spec->kind == XRT_VALUE_STRING) return xrt_backing_string_matches(module_owner_at(value));
    if (xrt_value_kind_is_scalar_array(spec->kind) || spec->kind == XRT_VALUE_MAP_STRING_I64 ||
        spec->kind == XRT_VALUE_SET_I64) return xrt_backing_collection_matches(module_owner_at(value), spec->kind);
    if (spec->kind == XRT_VALUE_MAP_STRING_STRING) return xrt_map_string_value_matches(module_owner_at(value));
    if (spec->kind == XRT_VALUE_MAP_STRING_JSON_SCALAR)
        return xrt_map_json_value_matches(module_owner_at(value), spec->element);
    if (spec->kind == XRT_VALUE_ARRAY_INLINE)
        return xrt_array_backing_inline_matches(module_owner_at(value), spec->element);
    if (xrt_value_kind_is_task_array(spec->kind)) return xrt_task_array_matches(module_owner_at(value), spec->kind);
    if (xrt_value_kind_is_atomic(spec->kind)) return xrt_native_atomic_matches(module_owner_at(value), spec->kind);
    if (xrt_value_kind_is_channel_endpoint(spec->kind))
        return xrt_channel_endpoint_matches(module_owner_at(value), spec->kind);
    if (spec->kind == XRT_VALUE_CLASS) return xrt_class_backing_assignable(module_owner_at(value), plan);
    if (spec->kind == XRT_VALUE_FUNCTION) return module_function_valid(value);
    return true;
}
XR_UNUSED static bool module_local_senders_valid(const XrtModuleState *state, const ModuleType *type,
    const XrtManagedHeader *owner) {
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    if (array->length > array->capacity || array->length > INT64_MAX) return false;
    for (size_t i = 0; i < array->length; ++i) {
        const void *row = NULL;
        if (xrt_array_backing_inline_at(array, type->spec.element, (int64_t)i, &row) != XRT_MANAGED_OK) return false;
        XrtManagedHeader *sender;
        memcpy(&sender, (const uint8_t *)row + type->byte_sender_offset, sizeof(sender));
        if (!xrt_channel_byte_sender_owned_by(sender, state->billing)) return false;
    }
    return true;
}
/* Traverse retained plans with a bounded, preallocated stack. No recursive
 * callbacks, compiler pool queries or independent physical layout are needed. */
static void module_validate(XrtModuleState *state, const ModuleType *type, void *value) {
    size_t depth = 1;
    if (type->local_byte_sender_array) {
        XrtManagedHeader *owner;
        memcpy(&owner, value, sizeof(owner));
        XRT_PROVEN(xrt_array_backing_inline_matches(owner, type->spec.element) &&
            module_local_senders_valid(state, type, owner), "a local sender Array holds this State's senders");
        (void)owner;
        return;
    }
    state->validation[0] = (ModuleValidation){type->spec, value, 0, type->plan};
    while (depth) {
        ModuleValidation *top = &state->validation[depth - 1];
        XrtValuePlanSpec *spec = &top->spec;
        const XrtValuePlan *child = NULL;
        uint8_t *payload = NULL;
        if (xrt_value_kind_has_fields(spec->kind)) {
            if (top->next < spec->field_count) {
                const XrtValueSlotSpec *field = &spec->fields[top->next++];
                child = field->type; payload = top->value + field->offset;
            }
        } else if (spec->kind == XRT_VALUE_NULLABLE && !top->next++) {
            uint8_t tag = top->value[spec->nullable.tag_offset];
            XRT_PROVEN(tag <= 1, "an admitted Nullable tag is zero or one");
            if (tag) { child = spec->nullable.element; payload = top->value + spec->nullable.payload_offset; }
            else {
                XRT_PROVEN(module_owners_empty(spec, top->value), "an absent Nullable owns nothing");
                memset(top->value, 0, spec->size);
                for (size_t i = 0; i < spec->owned_count; ++i)
                    *(XrtManagedHeader **)(top->value + spec->owned_offsets[i]) = NULL;
            }
        } else if (spec->json_scalar) {
            XRT_PROVEN(xrt_value_json_input_valid(top->plan, top->value), "compiled code stores admitted JSON values");
        } else if (spec->kind == XRT_VALUE_SUM) {
            uint32_t tag = xrt_value_sum_tag(spec,top->value);
            XRT_PROVEN(tag < spec->sum.variant_count, "an admitted sum tag names a variant");
            const XrtValueSumVariantSpec *variant = &spec->sum.variants[tag];
            if (top->next < variant->field_count) {
                const XrtValueSlotSpec *field = &spec->fields[variant->field_begin + top->next++];
                child = field->type;
                payload = top->value + field->offset;
            }
        } else XRT_PROVEN(module_leaf_valid(spec, top->plan, top->value), "compiled code stores admitted values");
        if (child) {
            XR_CHECK(depth < state->layout->depth, "the earlier-row type DAG bounds validation depth");
            ModuleValidation *next = &state->validation[depth++];
            next->value = payload; next->next = 0; next->plan = child;
            XR_CHECK(xrt_value_plan_view(child, &next->spec) == XRT_MANAGED_OK,
                "the retained module layout owns every child plan");
        } else --depth;
    }
}
XR_UNUSED static bool module_overlaps(const void *a, size_t as, const void *b, size_t bs) {
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return (x <= y ? y - x < as : x - y < bs) && as && bs;
}
static XrtManagedStatus module_prepare_copy(XrtModuleState *state, const ModuleType *type, const void *value) {
    const XrtValuePlanSpec *spec = &type->spec;
    XRT_PROVEN((value || !spec->size) && (!value || (uintptr_t)value % spec->alignment == 0) &&
        !module_overlaps(value, spec->size, state->scratch, state->layout->scratch_size),
        "a State write copies an aligned value from outside the scratch row");
    if (spec->size) memcpy(state->scratch, value, spec->size);
    module_validate(state, type, state->scratch);
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (spec->dynamic_owners) {
        if (status == XRT_MANAGED_OK) status = xrt_value_copy_empty(type->plan,state->scratch,state->dynamic);
        /* scratch already holds the validated bytes. Transfer the retained
         * references by clearing the staging copy without releasing them. */
        xrt_value_zero(type->plan,status == XRT_MANAGED_OK ? state->dynamic : state->scratch);
        return status;
    }
    size_t retained = 0;
    if (status == XRT_MANAGED_OK) {
        for (; retained < spec->owned_count; ++retained) {
            XrtManagedHeader *owner;
            memcpy(&owner, state->scratch + spec->owned_offsets[retained], sizeof(owner));
            if (owner && !xrt_managed_retain(owner)) { status = XRT_MANAGED_REFCOUNT; break; }
        }
    }
    if (status != XRT_MANAGED_OK) {
        for (size_t i = 0; i < retained; ++i) {
            XrtManagedHeader *owner;
            memcpy(&owner, state->scratch + spec->owned_offsets[i], sizeof(owner));
            xrt_managed_drop(owner);
        }
        xrt_value_zero(type->plan, state->scratch);
    }
    return status;
}
static void module_nonowners(const XrtValuePlanSpec *spec, uint8_t *to, const uint8_t *from) {
    size_t previous = 0;
    for (size_t i = 0; i <= spec->owned_count; ++i) {
        size_t end = i == spec->owned_count ? spec->size : spec->owned_offsets[i];
        if (from) memcpy(to + previous, from + previous, end - previous);
        else memset(to + previous, 0, end - previous);
        previous = end + sizeof(XrtManagedHeader *);
    }
}
typedef struct ModulePublication { XrtModuleState *state; const ModuleType *type; void *destination; } ModulePublication;
static void module_publish_bytes(void *context) {
    ModulePublication *publication = context;
    module_nonowners(&publication->type->spec, publication->destination, publication->state->scratch);
    module_nonowners(&publication->type->spec, publication->state->scratch, NULL);
}
static XrtManagedStatus module_scratch_guard(void *context, XrtPlaceAction action) {
    (void)context;
    XRT_PROVEN(action == XRT_PLACE_MOVE_FROM, "the scratch row is only moved from");
    (void)action;
    return XRT_MANAGED_OK;
}
XRAY_API XrtModuleStatus xrt_module_replace(XrtModuleRef *reference, const void *value) {
    XRT_PROVEN(xrt_module_reference_ready(reference) && !reference->state->busy &&
        (reference->state->layout->view.slots[reference->slot].flags & XRT_MODULE_SLOT_MUTABLE),
        "compiled code replaces a ready mutable member outside any State operation");
    XrtModuleState *state = reference->state;
    const ModuleType *type = module_slot_type(state, reference->slot);
    state->busy = true;
    XrtManagedStatus status = module_prepare_copy(state, type, value);
    if (status == XRT_MANAGED_OK && type->spec.dynamic_owners) {
        void *destination = module_payload(state,reference->slot);
        memcpy(state->dynamic,destination,type->spec.size);
        memcpy(destination,state->scratch,type->spec.size);
        xrt_value_zero(type->plan,state->scratch);
        xrt_value_drop(type->plan,state->dynamic);
        state->busy = false;
        return XRT_MANAGED_OK;
    }
    state->busy = false;
    if (status != XRT_MANAGED_OK) return status;
    for (size_t i = 0; i < type->spec.owned_count; ++i) {
        XR_CHECK(module_external_owner(reference, i, &state->destinations[i], true) == XRT_MANAGED_OK,
            "validated State replacement keeps its exact destination place");
        state->sources[i] = (XrtExternalOwner){(XrtManagedHeader **)(state->scratch + type->spec.owned_offsets[i]),
            &state->scratch_busy, module_scratch_guard, state, NULL};
        state->edges[i] = (XrtPlaceEdge){.destination={.external=&state->destinations[i], .nulls=XRT_PLACE_NULLABLE},
            .source={.external=&state->sources[i], .nulls=XRT_PLACE_NULLABLE},
            .transfer=XRT_PLACE_TRANSFER_MOVE};
    }
    ModulePublication context = {state, type, module_payload(state, reference->slot)};
    XrtPlacePublication publication = {module_publish_bytes, &context};
    if (!type->spec.owned_count) state->busy = true;
    status = xrt_place_edge_transfer(state->edges, type->spec.owned_count, &publication);
    if (!type->spec.owned_count) state->busy = false;
    state->busy = true;
    xrt_value_drop(type->plan, state->scratch);
    state->busy = false;
    return status;
}

static bool module_state_storage(XrtModuleState *state, const XrtModuleLayout *layout, size_t *bytes) {
    uint8_t *base = (uint8_t *)state;
    void *part = NULL;
    *bytes = 2 * sizeof(XrtModuleState);
#define MODULE_PART(field,n,t,a) do { \
    if (!module_part(base, bytes, (n), sizeof(t), (a), &part)) return false; \
    if (state) state->field = part; \
} while (0)
    size_t payload = layout->view.payload_size ? layout->view.payload_size : 1;
    size_t scratch = layout->scratch_size ? layout->scratch_size : 1;
    MODULE_PART(payload, payload, uint8_t, layout->view.payload_alignment);
    MODULE_PART(scratch, scratch, uint8_t, layout->view.payload_alignment);
    MODULE_PART(dynamic, layout->dynamic_size, uint8_t, layout->view.payload_alignment);
    MODULE_PART(flags, layout->view.slot_count, uint8_t, alignof(uint8_t));
    MODULE_PART(published_at, layout->view.slot_count, _Atomic(uint32_t), alignof(_Atomic(uint32_t)));
    MODULE_PART(modules, layout->view.module_count, uint8_t, alignof(uint8_t));
    MODULE_PART(construction, layout->view.slot_count, uint32_t, alignof(uint32_t));
    MODULE_PART(publication, layout->view.slot_count, uint32_t, alignof(uint32_t));
    MODULE_PART(remaining, layout->view.module_count, uint32_t, alignof(uint32_t));
    MODULE_PART(initializers, layout->view.slot_count, XrtModuleRef, alignof(XrtModuleRef));
    MODULE_PART(published, layout->view.slot_count, XrtModuleRef, alignof(XrtModuleRef));
    MODULE_PART(validation, layout->depth, ModuleValidation, alignof(ModuleValidation));
    MODULE_PART(destinations, layout->max_leaves, XrtExternalOwner, alignof(XrtExternalOwner));
    MODULE_PART(sources, layout->max_leaves, XrtExternalOwner, alignof(XrtExternalOwner));
    MODULE_PART(edges, layout->max_leaves, XrtPlaceEdge, alignof(XrtPlaceEdge));
#undef MODULE_PART
    return true;
}
XRAY_API XrtModuleStatus xrt_module_state_new(XrtModuleLayout *layout, XrtBillingOwner *billing,
    XrtModuleState **out) {
    XRT_PROVEN(layout && billing && out && !*out, "a State has a layout, billing owner and empty output");
    size_t bytes;
    if (!module_state_storage(NULL, layout, &bytes)) return XRT_MANAGED_OVERFLOW;
    if (!xrt_module_layout_retain(layout)) return XRT_MANAGED_REFCOUNT;
    if (!xrt_billing_owner_retain(billing)) { xrt_module_layout_drop(&layout); return XRT_MANAGED_REFCOUNT; }
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate_aligned(
        billing, bytes, layout->view.payload_alignment, &memory);
    if (status != XRT_MANAGED_OK) {
        xrt_module_layout_drop(&layout); xrt_billing_owner_drop(billing); return status;
    }
    memset(memory, 0, bytes);
    XrtModuleState *state = memory;
    *state = (XrtModuleState){.owner=state, .layout=layout, .billing=billing, .bytes=bytes};
    state[1] = (XrtModuleState){.layout=layout,.owner=state};
    atomic_init(&state->committed_publications, 0);
    xrt_literal_registry_init(&state->literals, billing);
    bool valid = module_state_storage(state, layout, &bytes);
    XR_CHECK(valid && bytes == state->bytes, "state vectors match their reserved extent");
    memcpy(state->remaining, layout->slot_counts, (size_t)layout->view.module_count * sizeof(uint32_t));
    for (uint32_t s = 0; s < layout->view.slot_count; ++s) {
        atomic_init(&state->published_at[s], 0);
        state->initializers[s] = (XrtModuleRef){state, s, SLOT_CONSTRUCTED};
        state->published[s] = (XrtModuleRef){state, s, SLOT_PUBLISHED};
        xrt_value_zero(module_slot_type(state, s)->plan, module_payload(state, s));
    }
    *out = state;
    return XRT_MANAGED_OK;
}
/* The non-owning worker view lives in the same allocation as its execution.
 * It shares the original published references and never exposes a writable
 * slot, an initializer or the owner's mutation workspaces. */
XRAY_API XrtModuleState *xrt_module_worker_view(const XrtModuleState *state) {
    return state ? state->owner + 1 : NULL;
}
XR_FUNCDEF bool xrt_module_state_read_only(const XrtModuleState *state) { return state && state->owner != state; }
XR_FUNCDEF XrtLiteralRegistry *xrt_module_literal_registry(const XrtModuleState *state) {
    return state ? &state->owner->literals : NULL;
}
XR_UNUSED static bool module_worker_slot(const XrtModuleState *state, uint32_t slot) {
    return slot < state->layout->view.slot_count && !module_slot_mutable(state, slot);
}

XRAY_API void xrt_module_state_clear(XrtModuleState *state) {
    if (!state || state->owner != state || state->busy) return;
    state->busy = true;
    atomic_store_explicit(&state->committed_publications, 0, memory_order_release);
    while (state->construction_count) {
        uint32_t slot = state->construction[--state->construction_count];
        if (state->flags[slot] == SLOT_CONSTRUCTED) {
            state->flags[slot] = 0;
            xrt_value_drop(module_slot_type(state, slot)->plan, module_payload(state, slot));
        }
    }
    while (state->publication_count) {
        uint32_t slot = state->publication[--state->publication_count];
        state->flags[slot] = 0;
        atomic_store_explicit(&state->published_at[slot], 0, memory_order_relaxed);
        xrt_value_drop(module_slot_type(state, slot)->plan, module_payload(state, slot));
    }
    memset(state->modules, 0, state->layout->view.module_count);
    memcpy(state->remaining, state->layout->slot_counts,
        (size_t)state->layout->view.module_count * sizeof(uint32_t));
    state->busy = false;
}
XRAY_API void xrt_module_state_drop(XrtModuleState **owner) {
    if (!owner || !*owner || (*owner)->owner != *owner || (*owner)->busy) return;
    XrtModuleState *state = *owner;
    *owner = NULL;
    xrt_module_state_clear(state);
    state->busy = true;
    XrtBillingOwner *billing = state->billing;
    size_t bytes = state->bytes;
    size_t alignment = state->layout->view.payload_alignment;
    /* Every value an immortal object holds was dropped above or is itself
     * immortal; literal Strings go last because immortal members share them. */
    xrt_managed_immortal_release(state->immortal, state->immortal_count);
    if (state->immortal)
        xrt_managed_metadata_free(billing, state->immortal, state->immortal_capacity * sizeof(*state->immortal));
    xrt_literal_registry_dispose(&state->literals);
    xrt_module_layout_drop(&state->layout);
    xrt_managed_metadata_free_aligned(billing, state, bytes, alignment);
    xrt_billing_owner_drop(billing);
}
XR_UNUSED static bool module_dependencies_ready(const XrtModuleState *state, uint32_t module) {
    XrtModuleSpec spec = state->layout->view.modules[module];
    for (uint32_t d = 0; d < spec.dependency_count; ++d)
        if (state->modules[state->layout->view.dependencies[spec.first_dependency + d]] != MODULE_READY) return false;
    return true;
}
/* Initializers run in the compiler's acyclic module order, once each. */
XRAY_API XrtModuleStatus xrt_module_begin(XrtModuleState *state, uint32_t module) {
    XRT_PROVEN(state && state->owner == state && !state->busy && module < state->layout->view.module_count &&
        state->modules[module] == MODULE_EMPTY && module_dependencies_ready(state, module),
        "a module begins once, after its dependencies");
    state->modules[module] = MODULE_INITIALIZING;
    return XRT_MANAGED_OK;
}
XRAY_API XrtModuleStatus xrt_module_ready(XrtModuleState *state, uint32_t module) {
    XRT_PROVEN(state && state->owner == state && !state->busy && module < state->layout->view.module_count &&
        state->modules[module] == MODULE_INITIALIZING && !state->remaining[module],
        "a module is ready after its initializer published every member");
    state->modules[module] = MODULE_READY;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus module_initial_copy(XrtModuleState *state, uint32_t slot, const void *value) {
    const ModuleType *type = module_slot_type(state, slot);
    state->busy = true;
    XrtManagedStatus status = module_prepare_copy(state, type, value);
    if (status == XRT_MANAGED_OK) {
        if (type->spec.size) memcpy(module_payload(state, slot), state->scratch, type->spec.size);
        xrt_value_zero(type->plan, state->scratch);
    }
    state->busy = false;
    return status;
}
XRAY_API XrtModuleStatus xrt_module_construct(XrtModuleState *state, uint32_t slot,
    const void *value, XrtModuleRef **out) {
    XRT_PROVEN(state && state->owner == state && !state->busy && out && !*out &&
        slot < state->layout->view.slot_count, "construction names an owned State slot and empty output");
    const XrtModuleSlotSpec *spec = &state->layout->view.slots[slot];
    XRT_PROVEN((spec->flags & XRT_MODULE_SLOT_MUTABLE) && !state->flags[slot] &&
        state->modules[spec->module] == MODULE_INITIALIZING, "its initializer constructs a mutable member once");
    XRT_PROVEN(module_slot_accessible(state, slot),
        "the compiler confines byte-sender State members to the root execution");
    XrtManagedStatus status = module_initial_copy(state, slot, value);
    if (status != XRT_MANAGED_OK) return status;
    state->flags[slot] = SLOT_CONSTRUCTED;
    state->construction[state->construction_count++] = slot;
    *out = &state->initializers[slot];
    return XRT_MANAGED_OK;
}
/* Owner-only bookkeeping precedes one release for all immutable members. */
static void module_commit_slots(XrtModuleState *state, uint32_t first, uint32_t count, uint32_t module) {
    XR_CHECK(count <= state->layout->view.slot_count - state->publication_count,
        "each admitted slot publishes once between clears");
    uint32_t ticket = state->publication_count + count;
    for (uint32_t n = 0; n < count; ++n) {
        uint32_t slot = first + n;
        state->flags[slot] = SLOT_CONSTRUCTED | SLOT_PUBLISHED;
        state->publication[state->publication_count++] = slot;
        if (!module_slot_mutable(state, slot))
            atomic_store_explicit(&state->published_at[slot], ticket, memory_order_relaxed);
    }
    state->remaining[module] -= count;
    atomic_store_explicit(&state->committed_publications, ticket, memory_order_release);
}

XRAY_API XrtModuleStatus xrt_module_publish(XrtModuleRef *reference) {
    XRT_PROVEN(xrt_module_reference_ready(reference) && !reference->state->busy &&
        reference->required_flags == SLOT_CONSTRUCTED, "publication names a constructed member");
    XrtModuleState *state = reference->state;
    uint32_t slot = reference->slot;
    const XrtModuleSlotSpec *spec = &state->layout->view.slots[slot];
    XRT_PROVEN(state->flags[slot] == SLOT_CONSTRUCTED && state->modules[spec->module] == MODULE_INITIALIZING,
        "its initializer publishes a member once");
    module_commit_slots(state, slot, 1, spec->module);
    return XRT_MANAGED_OK;
}
static XrtManagedStatus module_immortal_reserve(XrtModuleState *state, size_t extra) {
    if (extra <= state->immortal_capacity - state->immortal_count) return XRT_MANAGED_OK;
    size_t capacity = state->immortal_capacity ? state->immortal_capacity : 8;
    while (capacity - state->immortal_count < extra) {
        if (capacity > SIZE_MAX / 2 / sizeof(*state->immortal)) return XRT_MANAGED_OVERFLOW;
        capacity *= 2;
    }
    void *storage = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(state->billing, capacity * sizeof(*state->immortal), &storage);
    if (status != XRT_MANAGED_OK) return status;
    if (state->immortal_count) memcpy(storage, state->immortal, state->immortal_count * sizeof(*state->immortal));
    if (state->immortal)
        xrt_managed_metadata_free(state->billing, state->immortal, state->immortal_capacity * sizeof(*state->immortal));
    state->immortal = storage;
    state->immortal_capacity = capacity;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus module_immortalize(XrtModuleState *state, const XrtValuePlan *plan, const void *payload) {
    XrtManagedImmortal marking = {.marked={.billing=state->billing}, .shared={.billing=state->billing}};
    XrtManagedStatus status = xrt_value_prepare_immortal(plan, payload, &marking);
    size_t marked = marking.marked.count;
    if (status == XRT_MANAGED_OK) status = module_immortal_reserve(state, marked);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_immortal_discard(&marking);
        return status;
    }
    status = xrt_managed_immortal_commit(&marking,
        state->immortal ? state->immortal + state->immortal_count : NULL);
    if (status == XRT_MANAGED_OK) state->immortal_count += marked;
    return status;
}
XRAY_API XrtModuleStatus xrt_module_initialize(XrtModuleState *state, uint32_t slot, const void *value) {
    XRT_PROVEN(state && state->owner == state && !state->busy && slot < state->layout->view.slot_count,
        "initialization names an owned State slot");
    const XrtModuleSlotSpec *spec = &state->layout->view.slots[slot];
    XRT_PROVEN(!(spec->flags & XRT_MODULE_SLOT_MUTABLE) && !state->flags[slot] &&
        state->modules[spec->module] == MODULE_INITIALIZING, "its initializer sets an immutable member once");
    XrtManagedStatus status = module_initial_copy(state, slot, value);
    if (status != XRT_MANAGED_OK) return status;
    /* Any worker may read an immutable member. Its value objects become
     * immortal before the slot is visible and stay until the state drops;
     * objects whose identity matters get shared counts instead. */
    const ModuleType *type = module_slot_type(state, slot);
    status = module_immortalize(state, type->plan, module_payload(state, slot));
    if (status != XRT_MANAGED_OK) {
        state->busy = true;
        xrt_value_drop(type->plan, module_payload(state, slot));
        state->busy = false;
        return status;
    }
    module_commit_slots(state, slot, 1, spec->module);
    return XRT_MANAGED_OK;
}
static XrtModuleStatus module_initialize_scalar_group(XrtModuleState *state, uint32_t first,
    uint32_t count, const void *values, size_t value_size, bool i64_only) {
    XRT_PROVEN(state && state->owner == state && !state->busy && count && values &&
        first < state->layout->view.slot_count && count <= state->layout->view.slot_count - first,
        "a scalar group names owned State slots and values");
    size_t bytes = 0, alignment = 1;
    uint32_t module = state->layout->view.slots[first].module;
    XRT_PROVEN(state->modules[module] == MODULE_INITIALIZING, "its initializer sets a scalar group");
    bool initialize = false;
    for (uint32_t n = 0; n < count; ++n) {
        uint32_t slot = first + n;
        const XrtModuleSlotSpec *spec = &state->layout->view.slots[slot];
        uint8_t required = spec->flags & XRT_MODULE_SLOT_MUTABLE ? SLOT_CONSTRUCTED : 0;
        const XrtValuePlanSpec *type = &module_slot_type(state, slot)->spec;
        XrtValueKind kind = type->kind;
        bool optional_i64 = !i64_only && xrt_value_spec_optional_i64(type);
        XRT_PROVEN(spec->module == module && state->flags[slot] == required &&
            (kind == XRT_VALUE_I64 ||
                (!i64_only && (kind == XRT_VALUE_BOOL || kind == XRT_VALUE_F64 || optional_i64))),
            "a compiled scalar group covers scalar members of one module");
        (void)required;
        if (!module_align(&bytes, spec->alignment)) return XRT_MANAGED_OVERFLOW;
        const unsigned char *field = (const unsigned char *)values + bytes;
        XRT_PROVEN(bytes <= value_size && spec->size <= value_size - bytes &&
            (kind != XRT_VALUE_BOOL || field[0] <= 1) && (!optional_i64 || field[type->nullable.tag_offset] <= 1),
            "a compiled scalar group packs admitted values");
        (void)kind; (void)optional_i64; (void)field;
        bytes += spec->size;
        if (alignment < spec->alignment) alignment = spec->alignment;
        initialize |= !(spec->flags & XRT_MODULE_SLOT_MUTABLE);
    }
    if (!module_align(&bytes, alignment)) return XRT_MANAGED_OVERFLOW;
    XRT_PROVEN(value_size == bytes, "a compiled scalar group has its exact packed size");
    /* Sources may alias any mutable binding: snapshot the entire group before
     * publishing an immutable member. Reservation failure changes no slot. */
    state->busy = true;
    void *prepared = NULL;
    XrtManagedStatus status = initialize ? xrt_managed_metadata_allocate(state->billing, bytes, &prepared) : XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK) {
        if (initialize) memcpy(prepared, values, bytes);
        size_t offset = 0;
        for (uint32_t n = 0; n < count; ++n) {
            const XrtModuleSlotSpec *slot = &state->layout->view.slots[first + n];
            (void)module_align(&offset, slot->alignment); /* proved in preflight */
            if (!(slot->flags & XRT_MODULE_SLOT_MUTABLE)) {
                void *destination = module_payload(state, first + n);
                const unsigned char *field = (const unsigned char *)prepared + offset;
                const XrtValuePlanSpec *type = &module_slot_type(state, first + n)->spec;
                if (type->kind == XRT_VALUE_NULLABLE && !field[type->nullable.tag_offset])
                    memset(destination, 0, slot->size);
                else memcpy(destination, field, slot->size);
            }
            offset += slot->size;
        }
        module_commit_slots(state, first, count, module);
        if (initialize) xrt_managed_metadata_free(state->billing, prepared, bytes);
    }
    state->busy = false;
    return status;
}
XRAY_API XrtModuleStatus xrt_module_initialize_i64_group(XrtModuleState *state, uint32_t first,
    uint32_t count, const void *values, size_t value_size) {
    return module_initialize_scalar_group(state, first, count, values, value_size, true);
}
XRAY_API XrtModuleStatus xrt_module_initialize_scalar_group(XrtModuleState *state, uint32_t first,
    uint32_t count, const void *values, size_t value_size) {
    return module_initialize_scalar_group(state, first, count, values, value_size, false);
}
XRAY_API XrtModuleStatus xrt_module_initialize_channel_pair(XrtModuleState *state, uint32_t first,
    const void *values, size_t value_size) {
    XrtManagedHeader *owners[2];
    XRT_PROVEN(state && state->owner == state && !state->busy && values && value_size == sizeof(owners) &&
        first < state->layout->view.slot_count && state->layout->view.slot_count - first >= 2,
        "a channel pair names two owned State slots");
    uint32_t module = state->layout->view.slots[first].module;
    XRT_PROVEN(state->modules[module] == MODULE_INITIALIZING, "its initializer sets a channel pair");
    memcpy(owners, values, sizeof(owners));
    bool text = module_slot_type(state, first)->spec.kind == XRT_VALUE_SENDER_STRING;
    const XrtValueKind kinds[] = {text ? XRT_VALUE_SENDER_STRING : XRT_VALUE_SENDER_I64,
        text ? XRT_VALUE_RECEIVER_STRING : XRT_VALUE_RECEIVER_I64};
    for (uint32_t n = 0; n < 2; ++n) {
        const XrtModuleSlotSpec *slot = &state->layout->view.slots[first + n];
        XRT_PROVEN(slot->module == module && !slot->flags && !state->flags[first + n] &&
            module_slot_type(state, first + n)->spec.kind == kinds[n] &&
            xrt_channel_endpoint_matches(owners[n], kinds[n]), "a channel pair holds its two endpoints");
        (void)slot;
    }
    (void)kinds;
    if (!xrt_managed_retain(owners[0])) return XRT_MANAGED_REFCOUNT;
    if (!xrt_managed_retain(owners[1])) {
        xrt_managed_drop(owners[0]);
        return XRT_MANAGED_REFCOUNT;
    }
    /* Workers copy these endpoints too. Channels keep ordinary counts, so
     * both switch to the shared band; a failure leaves both owned here. */
    XrtManagedStatus status = xrt_managed_publish(state->billing, owners[0]);
    if (status == XRT_MANAGED_OK) status = xrt_managed_publish(state->billing, owners[1]);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(owners[1]);
        xrt_managed_drop(owners[0]);
        return status;
    }
    for (uint32_t n = 0; n < 2; ++n) {
        memcpy(module_payload(state, first + n), &owners[n], sizeof(owners[n]));
    }
    module_commit_slots(state, first, 2, module);
    return XRT_MANAGED_OK;
}
XRAY_API XrtModuleStatus xrt_module_initialize_channel_i64_pair(XrtModuleState *state, uint32_t first,
    const void *values, size_t value_size) {
    XRT_PROVEN(state && first < state->layout->view.slot_count &&
        module_slot_type(state, first)->spec.kind == XRT_VALUE_SENDER_I64, "an I64 channel pair starts with its Sender");
    return xrt_module_initialize_channel_pair(state, first, values, value_size);
}
XRAY_API XrtModuleStatus xrt_module_reference(XrtModuleState *state, uint32_t slot, XrtModuleRef **out) {
    if (xrt_module_state_read_only(state)) {
        XRT_PROVEN(module_worker_slot(state, slot), "a worker only reaches immutable members");
        state = state->owner;
    }
    XRT_PROVEN(state && state->owner == state && out && !*out && slot < state->layout->view.slot_count &&
        (!module_slot_mutable(state, slot) || !state->busy), "a reference names a State slot outside any operation");
    XrtModuleRef *reference = &state->published[slot];
    XRT_PROVEN(xrt_module_reference_ready(reference), "a published reference is ready");
    *out = reference;
    return XRT_MANAGED_OK;
}
/* Both backends check readiness before any borrow, so an initializer that
 * reaches a later member reports the uninitialized-read panic instead. */
XRAY_API XrtModuleStatus xrt_module_borrow(const XrtModuleRef *reference, const void **out) {
    XRT_PROVEN(out && xrt_module_reference_ready(reference) &&
        (!module_slot_mutable(reference->state, reference->slot) || !reference->state->busy),
        "a borrowed member is ready and outside any State operation");
    *out = module_payload(reference->state, reference->slot);
    return XRT_MANAGED_OK;
}
XRAY_API XrtModuleStatus xrt_module_copy(const XrtModuleRef *reference, void *empty) {
    XRT_PROVEN(xrt_module_reference_ready(reference), "a copied member is ready");
    bool frozen = module_frozen_slot(reference);
    XRT_PROVEN(frozen || !reference->state->busy, "a mutable member is copied outside any State operation");
    XrtModuleState *state = reference->state;
    const ModuleType *type = module_slot_type(state, reference->slot);
    XRT_PROVEN((empty || !type->spec.size) && (uintptr_t)empty % type->spec.alignment == 0 &&
        !module_overlaps(empty, type->spec.size, state, state->bytes) && module_owners_empty(&type->spec, empty),
        "a State copy fills an aligned empty value outside the State");
    /* A published immutable member was validated when it was stored and
     * never changes; copy it in place rather than through shared scratch. */
    if (frozen) return xrt_value_copy_empty(type->plan, module_payload(state, reference->slot), empty);
    state->busy = true;
    XrtManagedStatus status = module_prepare_copy(state, type, module_payload(state, reference->slot));
    if (status == XRT_MANAGED_OK) {
        if (type->spec.dynamic_owners) {
            status = xrt_value_move_empty(type->plan, state->scratch, empty);
            if (status != XRT_MANAGED_OK) xrt_value_drop(type->plan, state->scratch);
        } else {
            if (type->spec.size) memcpy(empty, state->scratch, type->spec.size);
            xrt_value_zero(type->plan, state->scratch);
        }
    }
    state->busy = false;
    return status;
}
XRAY_API XrtModuleStatus xrt_module_reference_access(const XrtModuleRef *reference, XrtModuleAccess *out) {
    XRT_PROVEN(out && module_reference_valid(reference), "an access view has a reference and output");
    /* A main task can bind metadata for a root-local slot. Access depends
     * on the running task, so reference_ready checks it on every use,
     * including uses of metadata cached by a different task. */
    XrtModuleState *state = reference->state;
    const XrtModuleSlotSpec *slot = &state->layout->view.slots[reference->slot];
    const ModuleType *type = module_slot_type(state, reference->slot);
    *out = (XrtModuleAccess){.reference=(XrtModuleRef *)reference, .payload=module_payload(state, reference->slot),
        .size=type->spec.size, .alignment=type->spec.alignment, .type=slot->type, .kind=type->spec.kind,
        .is_mutable=(slot->flags & XRT_MODULE_SLOT_MUTABLE) != 0};
    return XRT_MANAGED_OK;
}
XRAY_API XrtModuleStatus xrt_module_access(const XrtModuleState *state, uint32_t slot, XrtModuleAccess *out) {
    /* Functions that reach State are never go targets, so a worker view only
     * names immutable members. */
    if (xrt_module_state_read_only(state)) {
        XRT_PROVEN(module_worker_slot(state, slot), "a worker only reaches immutable members");
        state = state->owner;
    }
    XRT_PROVEN(state && state->layout && slot < state->layout->view.slot_count, "an access names a State slot");
    return xrt_module_reference_access(&state->published[slot], out);
}
XRAY_API void xrt_module_require(XrtModuleStatus status, uint32_t source_id) {
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}
XRAY_API uint8_t xrt_module_status(XrtModuleStatus status, uint32_t source_id) {
    return status == XRT_MANAGED_OK ? 0 : (uint8_t)xrt_fail_managed(xrt_exec_current(), status, source_id);
}
/* Section 11.6 orders initializers but cannot see every call: an earlier
 * initializer may reach a later value of its own module. */
XRAY_API_NORET void xrt_module_uninitialized(uint32_t source_id) {
    xrt_typed_panic(XR_ERR_MOD_UNINITIALIZED, source_id);
}
