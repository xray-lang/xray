/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_buffer_storage.h"
#include "xnative_managed.h"
#include "xnative_managed_root.h"
#include "base/xmax_align.h"
#include "shared/xnative_declaration.h"
#include "base/xsigned_rc.h"
#include "base/xchecks.h"

typedef struct XrtBufferBytes {
    XrtManagedHeader header;
    _Alignas(XrMaxAlignment) size_t capacity;
} XrtBufferBytes;

/* Pointers keep this record alive without retaining the Storage or bytes. */
typedef struct XrtBufferOrigin {
    _Atomic(int32_t) references;
    _Atomic(bool) live;
    XrtBillingOwner *billing;
    uint64_t generation;
} XrtBufferOrigin;

typedef struct XrtBufferPointer {
    XrtManagedHeader header;
    XrtBufferOrigin *origin;
    uint64_t generation;
    size_t offset;
} XrtBufferPointer;

typedef struct XrtBufferStorage {
    XrtManagedHeader header;
    XrtManagedHeader *allocation;
    _Atomic(XrtBufferOrigin *) origin;
    size_t length, alignment, displacement;
    uint64_t generation;
} XrtBufferStorage;

static const XrtRuntimeTypeSpec buffer_bytes_spec = {.fixed_size=sizeof(XrtBufferBytes),
    .alignment=_Alignof(XrtBufferBytes),.capacity_offset=offsetof(XrtBufferBytes, capacity),.stride=1};

static void buffer_origin_drop(XrtBufferOrigin *origin) {
    if (!origin) return;
    XrSignedRcRelease released = xr_signed_rc_release(&origin->references);
    XR_CHECK(released != XR_SIGNED_RC_INVALID, "a Buffer origin follows its owning handles");
    if (released != XR_SIGNED_RC_LAST) return;
    XrtBillingOwner *billing = origin->billing;
    xrt_managed_metadata_free(billing, origin, sizeof(*origin));
    xrt_billing_owner_drop(billing);
}

static void buffer_storage_drop(XrtManagedHeader *owner, void *context) {
    (void)context;
    XrtBufferStorage *storage = (XrtBufferStorage *)owner;
    XrtBufferOrigin *origin = atomic_load_explicit(&storage->origin, memory_order_acquire);
    if (origin) atomic_store_explicit(&origin->live, false, memory_order_release);
    xrt_managed_drop(storage->allocation);
    buffer_origin_drop(origin);
}

static XrtManagedStatus buffer_storage_owners(XrtManagedHeader *owner, void *context,
    XrtManagedOwnerVisitor visit, void *visitor) {
    (void)context;
    return visit(visitor, &((XrtBufferStorage *)owner)->allocation);
}

static void buffer_pointer_drop(XrtManagedHeader *owner, void *context) {
    (void)context;
    buffer_origin_drop(((XrtBufferPointer *)owner)->origin);
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_bind(XrtBillingOwner *billing, XrtManagedLease identity,
    XrtManagedOps **empty) {
    const XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(XrtBufferStorage),.alignment=_Alignof(XrtBufferStorage),
        .capacity_offset=SIZE_MAX,.drop_payload=buffer_storage_drop,.code=identity};
    XrtRuntimeTypePlan *physical = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_dynamic(billing, &spec, buffer_storage_owners, &physical);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, physical, empty);
    xrt_runtime_type_plan_drop(physical);
    return status;
}

XR_FUNC XrtManagedStatus xrt_buffer_pointer_bind(XrtBillingOwner *billing, XrtManagedLease identity,
    XrtManagedOps **empty) {
    const XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(XrtBufferPointer),.alignment=_Alignof(XrtBufferPointer),
        .capacity_offset=SIZE_MAX,.drop_payload=buffer_pointer_drop,.code=identity};
    XrtRuntimeTypePlan *physical = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new(billing, &spec, &physical);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, physical, empty);
    xrt_runtime_type_plan_drop(physical);
    return status;
}

static bool buffer_binding(XrtBoundClass binding, uint32_t storage) {
    XrtValuePlanSpec spec;
    return xrt_value_plan_view(binding.plan, &spec) == XRT_MANAGED_OK &&
        spec.kind == XRT_VALUE_CLASS && spec.class_storage == storage &&
        xrt_class_ops_match(binding.ops, binding.plan);
}

static const XrtBufferStorage *buffer_storage(const XrtManagedHeader *owner, XrtBoundClass binding) {
    return owner && buffer_binding(binding, XR_NATIVE_DECLARATION_BUFFER_STORAGE) && owner->ops == binding.ops ?
        (const XrtBufferStorage *)owner : NULL;
}

static XrtManagedStatus buffer_bytes(XrtBufferStorage *storage, size_t length, size_t alignment, bool zeroed) {
    if (!length) return XRT_MANAGED_OK;
    /* The raw block has fundamental alignment. Charge actual padding only
     * for stronger requests. The displacement stays relative to its owner. */
    size_t padding = alignment > _Alignof(XrtBufferBytes) ? alignment - _Alignof(XrtBufferBytes) : 0;
    if (padding > SIZE_MAX - sizeof(XrtBufferBytes) || length > SIZE_MAX - sizeof(XrtBufferBytes) - padding)
        return XRT_MANAGED_OVERFLOW;
    XrtManagedOps *ops = xrt_billing_kind_ops(storage->header.ops->billing, XRT_OWNER_KIND_BUFFER_BYTES,
        &buffer_bytes_spec);
    XrtManagedPending pending = {0};
    size_t extent = sizeof(XrtBufferBytes) + length + padding;
    XrtManagedStatus status = zeroed ? xrt_managed_prepare(ops, extent, &pending) :
        xrt_managed_prepare_scalar_tail(ops, extent, &pending);
    if (status == XRT_MANAGED_OK) {
        uintptr_t tail = (uintptr_t)((unsigned char *)pending.value + sizeof(XrtBufferBytes));
        size_t adjustment = alignment ? (size_t)(((uintptr_t)0 - tail) & (alignment - 1)) : 0;
        storage->displacement = sizeof(XrtBufferBytes) + adjustment;
        status = xrt_managed_commit(&pending, &storage->allocation);
    }
    xrt_managed_abort(&pending);
    return status;
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_allocate(XrtManagedFrame *frame, size_t temporary,
    XrtBoundClass binding, uint32_t callable, int64_t length, int64_t alignment) {
    bool aligned = callable == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ALIGNED;
    bool zeroed = callable == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ZEROED;
    if ((!aligned && !zeroed && callable != XR_NATIVE_CALLABLE_BUFFER_ALLOCATE) ||
        length < 0 || (uint64_t)length > SIZE_MAX || (aligned ?
            (alignment < (int64_t)sizeof(void *) || (uint64_t)alignment > SIZE_MAX ||
                (alignment & (alignment - 1))) : alignment != 0) ||
        !buffer_binding(binding, XR_NATIVE_DECLARATION_BUFFER_STORAGE) ||
        !xrt_managed_frame_uses_billing(frame, binding.ops->billing))
        return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *occupied = NULL;
    XrtManagedStatus status = xrt_managed_slot_borrow(frame, temporary, &occupied);
    if (status != XRT_MANAGED_OK || occupied) return XRT_MANAGED_ARGUMENT;
    XrtManagedPending pending = {0};
    XrtManagedHeader *owner = NULL;
    status = xrt_managed_prepare(binding.ops, sizeof(XrtBufferStorage), &pending);
    if (status == XRT_MANAGED_OK) {
        XrtBufferStorage *storage = (XrtBufferStorage *)pending.value;
        atomic_init(&storage->origin, NULL);
        storage->generation = 1;
        storage->length = (size_t)length;
        storage->alignment = (size_t)alignment;
        status = buffer_bytes(storage, storage->length, storage->alignment, zeroed);
    }
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, &owner);
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_adopt(frame, temporary, &owner);
    xrt_managed_drop(owner);
    xrt_managed_abort(&pending);
    return status;
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_length(const XrtManagedHeader *owner,
    XrtBoundClass binding, int64_t *length) {
    const XrtBufferStorage *storage = buffer_storage(owner, binding);
    if (!storage || !length) return XRT_MANAGED_ARGUMENT;
    *length = (int64_t)storage->length;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_bytes(const XrtManagedHeader *owner,
    XrtBoundClass binding, const uint8_t **bytes, size_t *length) {
    const XrtBufferStorage *storage = buffer_storage(owner, binding);
    if (!storage || !bytes || !length) return XRT_MANAGED_ARGUMENT;
    *bytes = storage->allocation ? (const uint8_t *)storage->allocation + storage->displacement : NULL;
    *length = storage->length;
    return XRT_MANAGED_OK;
}


static XrtManagedStatus buffer_origin_ensure(XrtBufferStorage *storage, XrtBufferOrigin **output) {
    XrtBufferOrigin *origin = atomic_load_explicit(&storage->origin, memory_order_acquire);
    if (!origin) {
        XrtBillingOwner *billing = storage->header.ops->billing;
        if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
        void *memory = NULL;
        XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(*origin), &memory);
        if (status != XRT_MANAGED_OK) {
            xrt_billing_owner_drop(billing);
            return status;
        }
        XrtBufferOrigin *prepared = memory;
        xr_signed_rc_initialize(&prepared->references);
        atomic_init(&prepared->live, true);
        prepared->billing = billing;
        prepared->generation = storage->generation;
        if (atomic_compare_exchange_strong_explicit(&storage->origin, &origin, prepared,
                memory_order_acq_rel, memory_order_acquire))
            origin = prepared;
        else buffer_origin_drop(prepared);
    }
    if (!xr_signed_rc_retain(&origin->references)) return XRT_MANAGED_REFCOUNT;
    *output = origin;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_borrow_pointer(XrtManagedFrame *frame, size_t temporary,
    XrtBoundClass pointer_type, const XrtManagedHeader *owner, XrtBoundClass storage_type) {
    const XrtBufferStorage *observed = buffer_storage(owner, storage_type);
    if (!observed || !buffer_binding(pointer_type, XR_NATIVE_DECLARATION_BUFFER_MUT_PTR) ||
        pointer_type.ops->billing != owner->ops->billing ||
        !xrt_managed_frame_uses_billing(frame, owner->ops->billing)) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *occupied = NULL;
    XrtManagedStatus status = xrt_managed_slot_borrow(frame, temporary, &occupied);
    if (status != XRT_MANAGED_OK || occupied) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *result = NULL;
    XrtManagedPending pending = {0};
    status = xrt_managed_prepare(pointer_type.ops, sizeof(XrtBufferPointer), &pending);
    if (status == XRT_MANAGED_OK) {
        XrtBufferPointer *pointer = (XrtBufferPointer *)pending.value;
        status = buffer_origin_ensure((XrtBufferStorage *)observed, &pointer->origin);
        if (status == XRT_MANAGED_OK) {
            pointer->generation = pointer->origin->generation;
            status = xrt_managed_commit(&pending, &result);
        }
    }
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_adopt(frame, temporary, &result);
    xrt_managed_abort(&pending);
    xrt_managed_drop(result);
    return status;
}

XR_FUNC XrtManagedStatus xrt_buffer_pointer_range(const XrtManagedHeader *value, XrtBoundClass pointer_type,
    const XrtManagedHeader *owner, XrtBoundClass storage_type, int64_t count, size_t *offset) {
    const XrtBufferStorage *storage = buffer_storage(owner, storage_type);
    if (!value || !storage || !offset || count < 0 || value->ops != pointer_type.ops ||
        !buffer_binding(pointer_type, XR_NATIVE_DECLARATION_BUFFER_MUT_PTR)) return XRT_MANAGED_ARGUMENT;
    const XrtBufferPointer *pointer = (const XrtBufferPointer *)value;
    XrtBufferOrigin *origin = pointer->origin;
    if (!origin || origin != atomic_load_explicit(&storage->origin, memory_order_acquire) ||
        !atomic_load_explicit(&origin->live, memory_order_acquire) ||
        pointer->generation != storage->generation || pointer->generation != origin->generation)
        return XRT_MANAGED_ARGUMENT;
    if (pointer->offset > storage->length || (uint64_t)count > storage->length - pointer->offset)
        return XRT_MANAGED_BOUNDS;
    *offset = pointer->offset;
    return XRT_MANAGED_OK;
}
