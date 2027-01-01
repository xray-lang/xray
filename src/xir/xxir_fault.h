/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_fault.h - Allocation-free runtime fault detail
 *
 * KEY CONCEPT:
 *   A fault retains observed operands independently of every runtime owner.
 *   Every panic-channel fault names its runtime error code; other faults
 *   (resource limits, cancellation, invalid state) carry an all-zero detail.
 */
#ifndef XXIR_FAULT_H
#define XXIR_FAULT_H
#include <stdbool.h>
#include <stdint.h>

typedef struct XrXirFaultDetail {
    uint32_t code, reserved;
    int64_t index, length;
} XrXirFaultDetail;

#define XR_XIR_PANIC_DIVIDE 420u
#define XR_XIR_PANIC_REMAINDER 421u
#define XR_XIR_PANIC_RANGE 422u
#define XR_XIR_PANIC_NULL_UNWRAP 413u
#define XR_XIR_PANIC_BOUNDS 430u
#define XR_XIR_PANIC_ITERATOR_EXHAUSTED 432u
#define XR_XIR_PANIC_STRING_SLICE_RANGE 433u
#define XR_XIR_PANIC_KEY_NOT_FOUND 431u
#define XR_XIR_PANIC_MATCH 442u
#define XR_XIR_PANIC_DEFER_ASYNC 444u
#define XR_XIR_PANIC_ASSERTION 445u
#define XR_XIR_PANIC_TRY_ASSERT 446u

static inline bool xr_xir_fault_bounds_valid(XrXirFaultDetail fault) {
    return fault.code == XR_XIR_PANIC_BOUNDS && !fault.reserved && fault.length >= 0 &&
        (fault.index < 0 || fault.index >= fault.length);
}
#endif // XXIR_FAULT_H
