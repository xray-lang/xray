/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_homes.h - Raw indexed homes for stable activation payloads
 *
 * KEY CONCEPT:
 *   Code owns only ordinals, offsets and verified event positions. A prepared
 *   execution owns plans and frames; movable register banks only borrow them.
 */
#ifndef XRBC_VALUE_HOMES_H
#define XRBC_VALUE_HOMES_H
#include "runtime/native/xnative_place.h"
#include "lir/xlir_value_homes.h"
#include "xrbc.h"

typedef struct XrRbcHomeLocation {
    const XrLirValueHomes *homes;
    XrtManagedFrame *frame;
    uint32_t value;
} XrRbcHomeLocation;

/* Only the receiving compiler creates and destroys these immutable code assets.
 * No runtime plan, Ops, Layout, module pointer or actual owner is retained here. */
/* The physical function index is zero-based. The immutable module snapshot must
 * carry the compiler's live code lease or explicit validated owner-free raw
 * descriptions for the entire borrow. Scalar-only functions may have no
 * descriptor. Cold homes stay outside the hot
 * function table so adding physical metadata cannot change interpreter stride. */
XR_FUNC const XrLirValueHomes *xr_rbc_module_value_homes(const XrRbcModule *, uint32_t function);
/* A scalar-only or entirely borrowed activation creates no frame and performs
 * no payload initialization. Formal parameters borrow their caller's normalized
 * stable places; they never acquire references merely to enter a function. */
XR_FUNC XrtManagedStatus xr_rbc_value_homes_enter(const XrLirValueHomes *,
    XrtManagedRoot *, XrtManagedFrame **empty);
/* These resolve an activation's own home, never a borrowed formal. The address
 * is stable until its real frame retires. Neither operation grants mutation or
 * guest borrowing authority; typed NULL policy remains explicit at each use.
 * Execution reads the place derived for each value instead; Debug checks that
 * place against the live Frame through these. */
XR_FUNC XrtManagedStatus xr_rbc_value_home_address(XrRbcHomeLocation, void **empty);
XR_FUNC XrtManagedStatus xr_rbc_value_home_place(XrRbcHomeLocation, size_t leaf,
    XrtPlaceNull, XrtPlace *);
/* The one-based Frame slot of a local integer Map binding, zero for every other
 * binding: the integer Map edit word reads an i64 register, and other Map
 * families use the general typed binding operation. */
static inline uint32_t rbc_local_map_binding_slot(const XrtValueImage *image,
    const XrLirValueHomes *homes, uint32_t value) {
    if (!image || !image->types || !homes || !homes->bindings || !value || value > homes->value_count)
        return 0;
    const XrLirHomeBinding *binding = &homes->bindings[value];
    size_t slot = binding->first_owner;
    if (!binding->type || binding->type > image->type_count ||
        image->types[binding->type - 1].kind != XRT_VALUE_MAP_STRING_I64 ||
        binding->kind != XR_LIR_HOME_BINDING_LOCAL || slot >= UINT32_MAX ||
        slot >= homes->frame.slot_count || !homes->frame.owned_offsets ||
        homes->frame.owned_offsets[slot] != binding->offset) return 0;
    return (uint32_t)slot + 1;
}
#endif // XRBC_VALUE_HOMES_H
