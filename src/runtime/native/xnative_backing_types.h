/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_backing_types.h - Stable private descriptors for fixed value storage
 *
 * KEY CONCEPT:
 *   A receiving setup owns immutable descriptors; objects keep their own
 *   descriptor leases after the move-only setup has been dropped.
 */
#ifndef XNATIVE_BACKING_TYPES_H
#define XNATIVE_BACKING_TYPES_H
#include "xnative_managed_root.h"

#include "xray_native_array.h"

static inline size_t xrt_backing_array_stride(XrtBackingArrayKind kind) {
    static const size_t strides[XRT_BACKING_ARRAY_COUNT] = {
        sizeof(int64_t), sizeof(XrtManagedHeader *), sizeof(uint8_t), sizeof(uint64_t),
        sizeof(double), sizeof(uint8_t), sizeof(uint32_t), sizeof(uint32_t),
        sizeof(int8_t), sizeof(int16_t), sizeof(uint16_t), sizeof(int32_t), sizeof(float)};
    return (unsigned)kind < XRT_BACKING_ARRAY_COUNT ? strides[kind] : 0;
}
/* A 64-bit lane holds a narrow integer as its mathematical value and a
 * floating-point number as its bits. */
static inline uint64_t xrt_array_item_lane(const XrtArrayItem *item) {
    uint32_t word;
    switch (item->kind) {
    case XRT_BACKING_ARRAY_U8: case XRT_BACKING_ARRAY_BOOL: return item->value.u8;
    case XRT_BACKING_ARRAY_U32: return item->value.u32;
    case XRT_BACKING_ARRAY_RUNE: return item->value.rune;
    case XRT_BACKING_ARRAY_I8: return (uint64_t)(int64_t)item->value.i8;
    case XRT_BACKING_ARRAY_I16: return (uint64_t)(int64_t)item->value.i16;
    case XRT_BACKING_ARRAY_U16: return item->value.u16;
    case XRT_BACKING_ARRAY_I32: return (uint64_t)(int64_t)item->value.i32;
    case XRT_BACKING_ARRAY_F32: memcpy(&word, &item->value.f32, sizeof(word)); return word;
    default: return item->value.u64;
    }
}
/* A lane that the family cannot hold reads back as another one. */
static inline void xrt_array_item_set_lane(XrtArrayItem *item, uint64_t lane) {
    uint32_t word = (uint32_t)lane;
    switch (item->kind) {
    case XRT_BACKING_ARRAY_U8: item->value.u8 = (uint8_t)lane; break;
    case XRT_BACKING_ARRAY_BOOL: item->value.u8 = lane <= 1 ? (uint8_t)lane : 0; break;
    case XRT_BACKING_ARRAY_U32: item->value.u32 = word; break;
    case XRT_BACKING_ARRAY_RUNE: item->value.rune = word; break;
    case XRT_BACKING_ARRAY_I8: item->value.i8 = (int8_t)(uint8_t)lane; break;
    case XRT_BACKING_ARRAY_I16: item->value.i16 = (int16_t)(uint16_t)lane; break;
    case XRT_BACKING_ARRAY_U16: item->value.u16 = (uint16_t)lane; break;
    case XRT_BACKING_ARRAY_I32: item->value.i32 = (int32_t)word; break;
    case XRT_BACKING_ARRAY_F32: memcpy(&item->value.f32, &word, sizeof(word)); break;
    default: item->value.u64 = lane; break;
    }
}

/* Zero initialization is empty. Only init/drop write these owned handles;
 * copying a live setup would duplicate owners without retaining them. */
typedef struct XrtBackingTypes {
    XrtManagedOps *string;
    XrtManagedOps *arrays[XRT_BACKING_ARRAY_COUNT];
    XrtManagedOps *map;
} XrtBackingTypes;

/* Cold setup only. Failure leaves the empty output unchanged and refunds every
 * candidate Plan/Ops. Factories borrow this setup and never bind descriptors. */
XR_FUNC XrtManagedStatus xrt_backing_types_init(XrtBillingOwner *, XrtBackingTypes *empty);
XR_FUNC void xrt_backing_types_drop(XrtBackingTypes *);
/* Scalar carriers with equal strides still have distinct producer identities. */
XR_FUNC bool xrt_backing_string_matches(const XrtManagedHeader *);
XR_FUNC bool xrt_backing_array_matches(const XrtManagedHeader *, XrtBackingArrayKind);
/* The family of an Array without inline rows, or the family count. */
XR_FUNC XrtBackingArrayKind xrt_backing_array_family(const XrtManagedHeader *);
/* The storage of Map<string, i64>. */
XR_FUNC bool xrt_map_backing_matches(const XrtManagedHeader *);

#endif // XNATIVE_BACKING_TYPES_H
