/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_part.h - Reads of a part of a value where the part lies
 *
 * KEY CONCEPT:
 *   PART stands for a field, an element, the payload of an optional or what a
 *   reference names, without a copy of it. The part owns nothing. It serves
 *   the reads of its own block while the value it lies in is alive there and
 *   nothing runs that could change or replace it. A counted field that nothing
 *   can write again is a fixed part: any operation may use it as a value of
 *   its own until the next wait or the end of its object.
 */
#ifndef XLIR_PART_H
#define XLIR_PART_H
#include "xlir.h"

/* Whether a value of this type is stored inline and can be read in place. */
XR_FUNC bool xr_lir_part_type(const XrLirModule *, XrLirType);
/* The operations that take a part apart. Each reads operand zero. */
static inline bool xr_lir_part_reader(XrLirOp op) {
    return op == XR_LIR_PART || op == XR_LIR_RECORD_FIELD || op == XR_LIR_FIXED_ARRAY_GET ||
        op == XR_LIR_NULLABLE_IS_SOME || op == XR_LIR_NULLABLE_UNWRAP ||
        op == XR_LIR_SUM_TAG || op == XR_LIR_SUM_GET;
}

/* Whether a value of this type is counted, so that reading it takes a count. */
XR_FUNC bool xr_lir_fixed_type(const XrLirModule *, XrLirType);
/* Whether FIELD of an object of type HOST is such a value and never changes. */
XR_FUNC bool xr_lir_fixed_field(const XrLirModule *, XrLirType host, uint64_t field);

/* Rebuild a finished module so that a value which its block only takes apart
 * is read where it lies. The copy and its release disappear. OUTPUT stays
 * NULL when there is no such value. */
XR_FUNC XrLirStatus xr_lir_part_reads(const XrLirModule *input, XrLirModule **output);
/* The same for the fixed fields of objects and for copies of lent arguments,
 * which every operation can use where they lie. */
XR_FUNC XrLirStatus xr_lir_fixed_fields(const XrLirModule *input, XrLirModule **output);
#endif // XLIR_PART_H
