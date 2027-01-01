/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * rbc_support.h - Modules that tests write by hand, and a look into compiled ones
 */
#ifndef XR_TEST_RBC_SUPPORT_H
#define XR_TEST_RBC_SUPPORT_H

#include "vm/register/xrbc_code_owner.h"
#include "vm/register/xrbc_internal.h"
#include "vm/register/xrbc_value_homes.h"

/* A module that no compiler made is admitted before each execution. */
static inline XrRbcStatus rbc_module_prepare(const XrRbcModule *module, uint32_t entry,
    const uint64_t *arguments, size_t argument_count, XrtLocationOwner *locations, XrRbcExecution **output) {
    if (!output || *output || !locations || !module || !module->functions ||
        entry >= module->function_count || (argument_count && !arguments)) return XR_RBC_INVALID;
    XrRbcStatus status = xr_rbc_module_admit(module, locations);
    return status == XR_RBC_OK ?
        xr_rbc_module_prepare_admitted(module, entry, arguments, argument_count, locations, output) : status;
}

/* NULL for a function that has registers alone. */
static inline const XrLirValueHomes *rbc_module_value_homes(const XrRbcModule *module, uint32_t function) {
    const XrRbcValueCode *code = module ? xr_rbc_module_value_code(module, function) : NULL;
    return code ? code->homes : NULL;
}

static inline XrtManagedStatus rbc_homes_enter(const XrLirValueHomes *homes, XrtManagedRoot *root,
    XrtManagedFrame **output) {
    if (!homes || (!homes->frame.slot_count && !homes->frame.payload_size)) return XRT_MANAGED_OK;
    return xrt_managed_frame_enter_layout(root, &homes->frame, output);
}

/* An element without a width gives a type that admission refuses. */
static inline XrPodType rbc_fixed_type(uint32_t count, uint32_t element) {
    XrPodLayout scalar;
    uint32_t width = element < XR_POD_SCALAR_COUNT &&
        xr_pod_scalar_layout((XrPodScalar)element, &scalar) ? scalar.size : 0;
    return (XrPodType){XR_POD_FIXED_INT, count, element, {count * width, width ? width : 1, count}};
}

/* 0 when a word runs on its base handler, 1..XR_RBC_REPLICAS on a copy. */
static inline uint32_t rbc_word_replica(uint32_t word) {
    uint32_t op = word & 255u;
    return op >= XR_RBC_OP_COUNT && op < XR_RBC_WORD_OP_COUNT ?
        (op - XR_RBC_OP_COUNT) % XR_RBC_REPLICAS + 1u : 0;
}

#endif /* XR_TEST_RBC_SUPPORT_H */
