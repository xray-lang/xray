/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_buffer_storage.h"
#include "xnative_managed.h"
#include "xnative_managed_root.h"
#include "xnative_status.h"
#include "base/xmax_align.h"
#include "shared/xnative_declaration.h"
#include "base/xsigned_rc.h"
#include "base/xchecks.h"
#include "os/os_thread.h"
#include <string.h>

typedef struct XrtBufferBytes {
    XrtManagedHeader header;
    _Alignas(XrMaxAlignment) size_t capacity;
} XrtBufferBytes;

typedef struct XrtBufferStorage XrtBufferStorage;

/* A counted operation guards temporary access through the weak Storage link.
 * Retirement prevents new operations and waits for the admitted ones to leave. */
typedef struct XrtBufferOrigin {
    _Atomic(int32_t) references;
    _Atomic(uint32_t) state;
    XrtBillingOwner *billing;
    XrtBufferStorage *storage;
    uint64_t generation;
} XrtBufferOrigin;
#define BUFFER_POINTER_RETIRED (UINT32_C(1) << 31)

typedef struct XrtBufferPointer {
    XrtManagedHeader header;
    XrtBufferOrigin *origin;
    uint64_t generation;
    uintptr_t offset;
} XrtBufferPointer;

struct XrtBufferStorage {
    XrtManagedHeader header;
    XrtManagedHeader *allocation;
    _Atomic(XrtBufferOrigin *) origin;
    _Atomic(uint32_t) access;
    size_t length, alignment, displacement;
    uint64_t generation;
};

/* One exclusive owner or a counted set of independent shared loans. */
#define XRT_BUFFER_EXCLUSIVE UINT32_MAX

static bool buffer_access_begin(XrtBufferStorage *storage, bool writable) {
    uint32_t count = atomic_load_explicit(&storage->access, memory_order_acquire);
    do {
        if (writable ? count != 0 : count >= XRT_BUFFER_EXCLUSIVE - 1) return false;
    } while (!atomic_compare_exchange_weak_explicit(&storage->access, &count,
        writable ? XRT_BUFFER_EXCLUSIVE : count + 1, memory_order_acq_rel, memory_order_acquire));
    return true;
}

static void buffer_access_end(XrtBufferStorage *storage, bool writable) {
    uint32_t previous = writable ? atomic_exchange_explicit(&storage->access, 0, memory_order_release) :
        atomic_fetch_sub_explicit(&storage->access, 1, memory_order_release);
    XR_CHECK(writable ? previous == XRT_BUFFER_EXCLUSIVE : previous && previous < XRT_BUFFER_EXCLUSIVE,
        "a Buffer access releases its exact live claim");
}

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

static void buffer_origin_invalidate(XrtBufferStorage *storage) {
    XrtBufferOrigin *origin = atomic_exchange_explicit(&storage->origin, NULL, memory_order_acq_rel);
    if (!origin) return;
    uint32_t previous = atomic_fetch_or_explicit(&origin->state, BUFFER_POINTER_RETIRED, memory_order_acq_rel);
    XR_CHECK(!(previous & BUFFER_POINTER_RETIRED), "one owning Buffer retires its origin once");
    if (previous) {
        while (atomic_load_explicit(&origin->state, memory_order_acquire) != BUFFER_POINTER_RETIRED)
            xr_thread_yield();
    }
    buffer_origin_drop(origin);
}

static void buffer_storage_drop(XrtManagedHeader *owner, void *context) {
    (void)context;
    XrtBufferStorage *storage = (XrtBufferStorage *)owner;
    buffer_origin_invalidate(storage);
    XR_CHECK(!atomic_load_explicit(&storage->access, memory_order_acquire),
        "a surviving Buffer loan owns its storage");
    xrt_managed_drop(storage->allocation);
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
    XrtManagedStatus status = xrt_runtime_type_plan_new_handle(billing, &spec, &physical);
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

/* Every byte a Buffer exposes has a defined value: the first copied bytes come
 * from source and the rest are zero. */
static XrtManagedStatus buffer_bytes(XrtBillingOwner *billing, size_t length, size_t alignment,
    const unsigned char *source, size_t copied, XrtManagedHeader **allocation, size_t *displacement) {
    if (!length) return XRT_MANAGED_OK;
    /* The raw block has fundamental alignment. Charge actual padding only
     * for stronger requests. The displacement stays relative to its owner. */
    size_t padding = alignment > _Alignof(XrtBufferBytes) ? alignment - _Alignof(XrtBufferBytes) : 0;
    if (padding > SIZE_MAX - sizeof(XrtBufferBytes) || length > SIZE_MAX - sizeof(XrtBufferBytes) - padding)
        return XRT_MANAGED_OVERFLOW;
    XrtManagedOps *ops = xrt_billing_kind_ops(billing, XRT_OWNER_KIND_BUFFER_BYTES, &buffer_bytes_spec);
    XrtManagedPending pending = {0};
    size_t extent = sizeof(XrtBufferBytes) + length + padding;
    XrtManagedStatus status = xrt_managed_prepare_scalar_tail(ops, extent, &pending);
    if (status == XRT_MANAGED_OK) {
        unsigned char *tail = (unsigned char *)pending.value + sizeof(XrtBufferBytes);
        size_t adjustment = alignment ? (size_t)(((uintptr_t)0 - (uintptr_t)tail) & (alignment - 1)) : 0;
        if (copied) memcpy(tail + adjustment, source, copied);
        memset(tail + adjustment + copied, 0, length - copied);
        status = xrt_managed_commit(&pending, allocation);
        if (status == XRT_MANAGED_OK) *displacement = sizeof(XrtBufferBytes) + adjustment;
    }
    xrt_managed_abort(&pending);
    return status;
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_allocate(XrtBoundClass binding, uint32_t callable, int64_t length,
    int64_t alignment, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a Storage allocation has an empty output");
    bool aligned = callable == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ALIGNED;
    /* Only the mem module reaches these callables, and it rejects a negative
     * length and an invalid alignment before allocating. */
    XRT_PROVEN((aligned || callable == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE ||
            callable == XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ZEROED) &&
        length >= 0 && (uint64_t)length <= SIZE_MAX && (aligned ?
            (alignment >= (int64_t)sizeof(void *) && (uint64_t)alignment <= SIZE_MAX &&
                !(alignment & (alignment - 1))) : alignment == 0) &&
        buffer_binding(binding, XR_NATIVE_DECLARATION_BUFFER_STORAGE),
        "a Storage allocation names its callable, a checked length, a valid alignment and its class");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(binding.ops, sizeof(XrtBufferStorage), &pending);
    if (status == XRT_MANAGED_OK) {
        XrtBufferStorage *storage = (XrtBufferStorage *)pending.value;
        atomic_init(&storage->origin, NULL);
        atomic_init(&storage->access, 0);
        storage->generation = 1;
        storage->length = (size_t)length;
        storage->alignment = (size_t)alignment;
        status = buffer_bytes(binding.ops->billing, storage->length, storage->alignment, NULL, 0,
            &storage->allocation, &storage->displacement);
    }
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
    xrt_managed_abort(&pending);
    return status;
}

static unsigned char *buffer_storage_data(const XrtBufferStorage *storage) {
    return storage->allocation ? (unsigned char *)storage->allocation + storage->displacement : NULL;
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_length(const XrtManagedHeader *owner,
    XrtBoundClass binding, int64_t *length) {
    XrtBufferStorage *storage = (XrtBufferStorage *)buffer_storage(owner, binding);
    XRT_PROVEN(storage && length, "a length read names a Storage of its class and an output");
    if (!buffer_access_begin(storage, false)) return XRT_MANAGED_ARGUMENT;
    *length = (int64_t)storage->length;
    buffer_access_end(storage, false);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_bytes(const XrtManagedHeader *owner,
    XrtBoundClass binding, const uint8_t **bytes, size_t *length) {
    XrtBufferStorage *storage = (XrtBufferStorage *)buffer_storage(owner, binding);
    XRT_PROVEN(storage && bytes && length, "a byte read names a Storage of its class and its outputs");
    if (!buffer_access_begin(storage, false)) return XRT_MANAGED_ARGUMENT;
    *bytes = buffer_storage_data(storage);
    *length = storage->length;
    buffer_access_end(storage, false);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_resize(const XrtManagedHeader *owner, XrtBoundClass binding,
    int64_t length, bool *changed) {
    XrtBufferStorage *storage = (XrtBufferStorage *)buffer_storage(owner, binding);
    XRT_PROVEN(storage && changed && length >= 0 && (uint64_t)length <= SIZE_MAX,
        "a resize names a Storage of its class and a checked length");
    if (!buffer_access_begin(storage, true)) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (storage->generation == UINT64_MAX) status = XRT_MANAGED_OVERFLOW;
    else if ((size_t)length != storage->length) {
        XrtManagedHeader *replacement = NULL;
        size_t displacement = 0;
        size_t copied = (size_t)length < storage->length ? (size_t)length : storage->length;
        status = buffer_bytes(owner->ops->billing, (size_t)length, storage->alignment,
            buffer_storage_data(storage), copied, &replacement, &displacement);
        if (status == XRT_MANAGED_OK) {
            XrtManagedHeader *previous = storage->allocation;
            buffer_origin_invalidate(storage);
            storage->allocation = replacement;
            storage->length = (size_t)length;
            storage->displacement = displacement;
            xrt_managed_drop(previous);
        }
    } else buffer_origin_invalidate(storage);
    if (status == XRT_MANAGED_OK) {
        ++storage->generation;
        *changed = true;
    }
    buffer_access_end(storage, true);
    return status;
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
        atomic_init(&prepared->state, 0);
        prepared->billing = billing;
        prepared->storage = storage;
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

XR_FUNC XrtManagedStatus xrt_buffer_storage_borrow_pointer(XrtBoundClass pointer_type, const XrtManagedHeader *owner,
    XrtBoundClass storage_type, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a borrowed pointer has an empty output");
    XrtBufferStorage *storage = (XrtBufferStorage *)buffer_storage(owner, storage_type);
    XRT_PROVEN(storage && buffer_binding(pointer_type, XR_NATIVE_DECLARATION_BUFFER_MUT_PTR) &&
        pointer_type.ops->billing == owner->ops->billing,
        "a borrowed pointer names a Storage and a pointer class of one billing");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(pointer_type.ops, sizeof(XrtBufferPointer), &pending);
    if (status == XRT_MANAGED_OK) {
        XrtBufferPointer *pointer = (XrtBufferPointer *)pending.value;
        if (!buffer_access_begin(storage, false)) status = XRT_MANAGED_ARGUMENT;
        else {
            status = buffer_origin_ensure(storage, &pointer->origin);
            buffer_access_end(storage, false);
        }
        if (status == XRT_MANAGED_OK) {
            pointer->generation = pointer->origin->generation;
            status = xrt_managed_commit(&pending, empty);
        }
    }
    xrt_managed_abort(&pending);
    return status;
}

static const XrtBufferPointer *buffer_pointer(const XrtManagedHeader *owner, XrtBoundClass binding, bool writable) {
    return owner && owner->ops == binding.ops &&
        (buffer_binding(binding, XR_NATIVE_DECLARATION_BUFFER_MUT_PTR) ||
            (!writable && buffer_binding(binding, XR_NATIVE_DECLARATION_BUFFER_PTR))) ?
        (const XrtBufferPointer *)owner : NULL;
}

static void buffer_pointer_operation_end(XrtBufferOrigin *origin) {
    uint32_t previous = atomic_fetch_sub_explicit(&origin->state, 1, memory_order_release);
    XR_CHECK(previous & (BUFFER_POINTER_RETIRED - 1), "a Buffer pointer releases its own operation");
}

static XrtBufferStorage *buffer_pointer_operation_begin(const XrtBufferPointer *pointer, bool writable) {
    XrtBufferOrigin *origin = pointer->origin;
    if (!origin || origin->generation != pointer->generation) return NULL;

    uint32_t state = atomic_load_explicit(&origin->state, memory_order_acquire);
    do {
        if (state >= BUFFER_POINTER_RETIRED - 1) return NULL;
    } while (!atomic_compare_exchange_weak_explicit(&origin->state, &state, state + 1,
        memory_order_acq_rel, memory_order_acquire));

    /* Access on Storage is a nonblocking claim. Resize obtains its exclusive
     * access before retirement and can wait here only while we stop touching
     * the bytes. Drop likewise leaves the payload until the operation ends. */
    XrtBufferStorage *storage = origin->storage;
    if (!buffer_access_begin(storage, writable)) {
        buffer_pointer_operation_end(origin);
        return NULL;
    }
    return storage;
}

static void buffer_pointer_access_end(const XrtBufferPointer *pointer, XrtBufferStorage *storage, bool writable) {
    buffer_access_end(storage, writable);
    buffer_pointer_operation_end(pointer->origin);
}

XR_FUNC XrtManagedStatus xrt_buffer_pointer_load(const XrtManagedHeader *owner, XrtBoundClass binding,
    int64_t offset, uint8_t *output) {
    const XrtBufferPointer *pointer = buffer_pointer(owner, binding, false);
    XRT_PROVEN(pointer && output, "a load names a pointer of its class and an output");
    XrtBufferStorage *storage = buffer_pointer_operation_begin(pointer, false);
    if (!storage) return XRT_MANAGED_ARGUMENT;
    uintptr_t address = (uintptr_t)buffer_storage_data(storage) + pointer->offset + (uintptr_t)offset;
    *output = *(const uint8_t *)address;
    buffer_pointer_access_end(pointer, storage, false);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_buffer_pointer_store(const XrtManagedHeader *owner, XrtBoundClass binding,
    int64_t offset, uint8_t value) {
    const XrtBufferPointer *pointer = buffer_pointer(owner, binding, true);
    XRT_PROVEN(pointer, "a store names a writable pointer of its class");
    XrtBufferStorage *storage = buffer_pointer_operation_begin(pointer, true);
    if (!storage) return XRT_MANAGED_ARGUMENT;
    uintptr_t address = (uintptr_t)buffer_storage_data(storage) + pointer->offset + (uintptr_t)offset;
    *(uint8_t *)address = value;
    buffer_pointer_access_end(pointer, storage, true);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_buffer_pointer_copy(const XrtManagedHeader *destination, XrtBoundClass destination_type,
    const XrtManagedHeader *source, XrtBoundClass source_type, int64_t length, bool overlapping) {
    /* The count comes from source code; a negative count is out of range. */
    if (length < 0 || (uint64_t)length > SIZE_MAX) return XRT_MANAGED_BOUNDS;
    const XrtBufferPointer *to = buffer_pointer(destination, destination_type, true);
    const XrtBufferPointer *from = buffer_pointer(source, source_type, false);
    XRT_PROVEN(to && from && destination_type.ops->billing == source_type.ops->billing,
        "a copy names a writable destination and a source pointer of one billing");

    XrtBufferStorage *writer = buffer_pointer_operation_begin(to, true);
    if (!writer) return XRT_MANAGED_ARGUMENT;
    bool same_origin = to->origin == from->origin;
    /* A same-origin copy uses one exclusive claim for both addresses. A
     * distinct source tries to take a shared claim and releases the writer
     * on failure. Concurrent opposite copies never wait on either claim. */
    XrtBufferStorage *reader = same_origin ?
        (from->generation == to->generation ? writer : NULL) : buffer_pointer_operation_begin(from, false);
    if (reader && length) {
        void *target = (void *)((uintptr_t)buffer_storage_data(writer) + to->offset);
        const void *input = (const void *)((uintptr_t)buffer_storage_data(reader) + from->offset);
        if (overlapping) memmove(target, input, (size_t)length);
        else memcpy(target, input, (size_t)length);
    }
    XrtManagedStatus status = reader ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
    if (reader && !same_origin) buffer_pointer_access_end(from, reader, false);
    buffer_pointer_access_end(to, writer, true);
    return status;
}

static XrtManagedStatus buffer_pointer_derive(XrtBoundClass result_type, const XrtBufferPointer *source,
    int64_t displacement, bool readonly, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a derived pointer has an empty output");
    XRT_PROVEN(source && source->origin && result_type.ops->billing == source->header.ops->billing,
        "a derived pointer names a borrowed source pointer of its billing");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(result_type.ops, sizeof(XrtBufferPointer), &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtBufferStorage *storage = readonly ? NULL : buffer_pointer_operation_begin(source, false);
    if (!readonly && !storage) status = XRT_MANAGED_ARGUMENT;
    else if (!xr_signed_rc_retain(&source->origin->references)) status = XRT_MANAGED_REFCOUNT;
    else {
        XrtBufferPointer *derived = (XrtBufferPointer *)pending.value;
        derived->origin = source->origin;
        derived->generation = source->generation;
        derived->offset = source->offset + (uintptr_t)displacement;
    }
    if (storage) buffer_pointer_access_end(source, storage, false);
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
    xrt_managed_abort(&pending);
    return status;
}

XR_FUNC XrtManagedStatus xrt_buffer_pointer_offset(XrtBoundClass type, const XrtManagedHeader *owner,
    int64_t displacement, XrtManagedHeader **empty) {
    return buffer_pointer_derive(type, buffer_pointer(owner, type, false), displacement, false, empty);
}

XR_FUNC XrtManagedStatus xrt_buffer_pointer_readonly(XrtBoundClass type, const XrtManagedHeader *owner,
    XrtBoundClass source_type, XrtManagedHeader **empty) {
    XRT_PROVEN(buffer_binding(type, XR_NATIVE_DECLARATION_BUFFER_PTR), "a readonly pointer names the readonly pointer class");
    return buffer_pointer_derive(type, buffer_pointer(owner, source_type, false), 0, true, empty);
}

static XrtManagedStatus buffer_pointer_range(const XrtManagedHeader *value, XrtBoundClass pointer_type,
    const XrtBufferStorage *storage, int64_t count, size_t *offset) {
    const XrtBufferPointer *pointer = buffer_pointer(value, pointer_type, true);
    XRT_PROVEN(pointer, "a window range names a writable pointer of its class");
    /* The count comes from source code; a negative count is out of range. */
    if (count < 0) return XRT_MANAGED_BOUNDS;
    XrtBufferOrigin *origin = pointer->origin;
    if (!origin || origin != atomic_load_explicit(&storage->origin, memory_order_acquire) ||
        pointer->generation != storage->generation || pointer->generation != origin->generation)
        return XRT_MANAGED_ARGUMENT;
    if (pointer->offset > storage->length || (uint64_t)count > storage->length - pointer->offset)
        return XRT_MANAGED_BOUNDS;
    *offset = pointer->offset;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_buffer_pointer_range(const XrtManagedHeader *value, XrtBoundClass pointer_type,
    const XrtManagedHeader *owner, XrtBoundClass storage_type, int64_t count, size_t *offset) {
    XrtBufferStorage *storage = (XrtBufferStorage *)buffer_storage(owner, storage_type);
    XRT_PROVEN(storage && offset, "a pointer range names a Storage of its class and an output");
    if (!buffer_access_begin(storage, false)) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = buffer_pointer_range(value, pointer_type, storage, count, offset);
    buffer_access_end(storage, false);
    return status;
}

typedef struct XrtBufferLoan {
    XrtManagedHeader header;
    XrtManagedHeader *storage;
    size_t start, count;
    uint64_t generation;
    bool writable;
} XrtBufferLoan;

static void buffer_loan_drop(XrtManagedHeader *header, void *context) {
    (void)context;
    XrtBufferLoan *loan = (XrtBufferLoan *)header;
    if (!loan->storage) return;
    XrtBufferStorage *storage = (XrtBufferStorage *)loan->storage;
    buffer_access_end(storage, loan->writable);
    xrt_managed_drop(loan->storage);
}

static XrtManagedStatus buffer_loan_owners(XrtManagedHeader *header, void *context,
    XrtManagedOwnerVisitor visit, void *visitor) {
    (void)context;
    return visit(visitor, &((XrtBufferLoan *)header)->storage);
}

static const XrtRuntimeTypeSpec buffer_loan_spec = {.fixed_size=sizeof(XrtBufferLoan),
    .alignment=_Alignof(XrtBufferLoan),.capacity_offset=SIZE_MAX,.drop_payload=buffer_loan_drop};

static XrtManagedStatus buffer_window_bind(const XrtInlineValueHome *home, XrtBufferStorage *storage, bool writable,
    const XrtManagedHeader *pointer, XrtBoundClass pointer_type, int64_t count) {
    XrtBillingOwner *billing = storage->header.ops->billing;
    XRT_PROVEN(home && xrt_managed_frame_uses_billing(home->frame, billing), "a Buffer window binds into a frame of its billing");
    XrtManagedOps *ops = xrt_billing_kind_ops_dynamic(billing, XRT_OWNER_KIND_BUFFER_LOAN, &buffer_loan_spec,
        buffer_loan_owners);
    XrtManagedHeader *loan = NULL;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(ops, sizeof(XrtBufferLoan), &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtBufferLoan *record = (XrtBufferLoan *)pending.value;
    if (!xrt_managed_retain(&storage->header)) status = XRT_MANAGED_REFCOUNT;
    else if (!buffer_access_begin(storage, writable)) {
        xrt_managed_drop(&storage->header);
        status = XRT_MANAGED_ARGUMENT;
    } else {
        record->storage = &storage->header;
        record->writable = writable;
        record->generation = storage->generation;
        if (writable)
            status = buffer_pointer_range(pointer, pointer_type, storage, count, &record->start);
        record->count = writable ? (size_t)count : storage->length;
        if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, &loan);
    }
    if (status == XRT_MANAGED_OK) {
        const XrtInlineValueSpec spec = xrt_array_slice_bundle_spec();
        if (writable) {
            const XrtMutableWindowBundle bundle = {.value={loan,record->start,record->count},.hold=loan};
            status = xrt_inline_value_replace(home, &spec, &bundle);
        } else {
            const XrtReadonlyWindowBundle bundle = {.value={loan,record->start,record->count},.hold=loan};
            status = xrt_inline_value_replace(home, &spec, &bundle);
        }
    }
    xrt_managed_abort(&pending);
    xrt_managed_drop(loan);
    return status;
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_mutable_window(const XrtInlineValueHome *home,
    const XrtManagedHeader *owner, XrtBoundClass storage_type,
    const XrtManagedHeader *pointer, XrtBoundClass pointer_type, int64_t count) {
    XrtBufferStorage *storage = (XrtBufferStorage *)buffer_storage(owner, storage_type);
    XRT_PROVEN(storage, "a mutable window names a Storage of its class");
    return buffer_window_bind(home, storage, true, pointer, pointer_type, count);
}

XR_FUNC XrtManagedStatus xrt_buffer_storage_readonly_window(const XrtInlineValueHome *home,
    const XrtManagedHeader *owner, XrtBoundClass storage_type) {
    XrtBufferStorage *storage = (XrtBufferStorage *)buffer_storage(owner, storage_type);
    XRT_PROVEN(storage, "a readonly window names a Storage of its class");
    return buffer_window_bind(home, storage, false, NULL, (XrtBoundClass){0}, 0);
}

XR_UNUSED static bool buffer_access_claimed(const XrtBufferStorage *storage, bool writable) {
    uint32_t access = atomic_load_explicit(&storage->access, memory_order_acquire);
    return writable ? access == XRT_BUFFER_EXCLUSIVE : access && access != XRT_BUFFER_EXCLUSIVE;
}

static XrtManagedStatus buffer_loan_bounds(const XrtManagedHeader *owner, bool writable,
    size_t start, size_t count, unsigned char **data) {
    XRT_PROVEN(xrt_managed_owner_kind(owner, XRT_OWNER_KIND_BUFFER_LOAN), "a loan window views a Buffer loan");
    const XrtBufferLoan *loan = (const XrtBufferLoan *)owner;
    const XrtBufferStorage *storage = (const XrtBufferStorage *)loan->storage;
    /* The loan holds its access claim until it drops, so no resize can
     * advance the generation underneath it. */
    XRT_PROVEN(storage && loan->writable == writable && loan->generation == storage->generation &&
        start >= loan->start && start - loan->start <= loan->count && count <= loan->count - (start - loan->start),
        "a loan window stays inside its live loan");
    XRT_PROVEN(buffer_access_claimed(storage, writable), "a live loan holds its access claim");
    if (data) *data = buffer_storage_data(storage);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_buffer_loan_span(const XrtMutableWindow *window, unsigned char **bytes) {
    XRT_PROVEN(window, "a loan span names its window");
    unsigned char *data = NULL;
    XrtManagedStatus status = buffer_loan_bounds(window->owner, true, window->start, window->count,
        bytes ? &data : NULL);
    if (status == XRT_MANAGED_OK && bytes) *bytes = data ? data + window->start : NULL;
    return status;
}

XR_FUNC XrtManagedStatus xrt_buffer_readonly_loan_bytes(const XrtReadonlyWindow *window,
    const unsigned char **bytes) {
    XRT_PROVEN(window && bytes, "a loan read names its window and output");
    unsigned char *data = NULL;
    XrtManagedStatus status = buffer_loan_bounds(window->owner, false, window->start, window->count, &data);
    if (status == XRT_MANAGED_OK) *bytes = data ? data + window->start : NULL;
    return status;
}
