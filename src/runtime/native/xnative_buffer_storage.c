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

typedef struct XrtBufferBytes {
    XrtManagedHeader header;
    _Alignas(XrMaxAlignment) size_t capacity;
} XrtBufferBytes;

typedef struct XrtBufferStorage {
    XrtManagedHeader header;
    XrtManagedHeader *allocation;
    size_t length, alignment, displacement;
} XrtBufferStorage;

static const XrtRuntimeTypeSpec buffer_bytes_spec = {.fixed_size=sizeof(XrtBufferBytes),
    .alignment=_Alignof(XrtBufferBytes),.capacity_offset=offsetof(XrtBufferBytes, capacity),.stride=1};

XR_FUNC XrtManagedStatus xrt_buffer_storage_bind(XrtBillingOwner *billing, XrtManagedLease identity,
    XrtManagedOps **empty) {
    size_t child = offsetof(XrtBufferStorage, allocation);
    const XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(XrtBufferStorage),.alignment=_Alignof(XrtBufferStorage),
        .capacity_offset=SIZE_MAX,.child_offsets=&child,.child_count=1,.code=identity};
    XrtRuntimeTypePlan *physical = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new(billing, &spec, &physical);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, physical, empty);
    xrt_runtime_type_plan_drop(physical);
    return status;
}

static bool buffer_storage_binding(XrtBoundClass binding) {
    XrtValuePlanSpec spec;
    return xrt_value_plan_view(binding.plan, &spec) == XRT_MANAGED_OK &&
        spec.kind == XRT_VALUE_CLASS && spec.class_storage == XR_NATIVE_DECLARATION_BUFFER_STORAGE &&
        xrt_class_ops_match(binding.ops, binding.plan);
}

static const XrtBufferStorage *buffer_storage(const XrtManagedHeader *owner, XrtBoundClass binding) {
    return owner && buffer_storage_binding(binding) && owner->ops == binding.ops ?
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
        !buffer_storage_binding(binding) || !xrt_managed_frame_uses_billing(frame, binding.ops->billing))
        return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *occupied = NULL;
    XrtManagedStatus status = xrt_managed_slot_borrow(frame, temporary, &occupied);
    if (status != XRT_MANAGED_OK || occupied) return XRT_MANAGED_ARGUMENT;
    XrtManagedPending pending = {0};
    XrtManagedHeader *owner = NULL;
    status = xrt_managed_prepare(binding.ops, sizeof(XrtBufferStorage), &pending);
    if (status == XRT_MANAGED_OK) {
        XrtBufferStorage *storage = (XrtBufferStorage *)pending.value;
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
