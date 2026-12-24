/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_array.h - Closed element shapes owned by the receiving SSA module
 *
 * KEY CONCEPT:
 *   An Array is an owned logical value. Its exact element shape survives calls,
 *   cells and selected edges without borrowing a source type-pool pointer.
 */
#ifndef XLIR_ARRAY_H
#define XLIR_ARRAY_H
#include "xlir_builder.h"

typedef struct XrLirArrayShape {
    XrLirType element;
} XrLirArrayShape;

typedef enum XrLirArrayOperation {
    XR_LIR_ARRAY_OP_INVALID,
    XR_LIR_ARRAY_OP_NEW, XR_LIR_ARRAY_OP_LEN, XR_LIR_ARRAY_OP_GET,
    XR_LIR_ARRAY_OP_SET, XR_LIR_ARRAY_OP_PUSH, XR_LIR_ARRAY_OP_REPEAT,
    XR_LIR_ARRAY_OP_DISPLAY, XR_LIR_ARRAY_OP_CAPACITY, XR_LIR_ARRAY_OP_RESERVE,
    XR_LIR_ARRAY_OP_COPY_STRING_BYTES, XR_LIR_ARRAY_OP_WITH_CAPACITY,
    XR_LIR_ARRAY_OP_TASK_FIRST, XR_LIR_ARRAY_OP_TASK_ALL_I64,
    XR_LIR_ARRAY_OP_APPEND_BYTES, XR_LIR_ARRAY_OP_REPEAT_BYTES,
    XR_LIR_ARRAY_OP_VACATE, /* Leaves an empty owner in one element. */
    XR_LIR_ARRAY_OP_CUT, /* What ARRAY_CUT does. No intrinsic does it. */
    XR_LIR_ARRAY_OP_FILL /* What PARALLEL_FILL does. No intrinsic does it. */
} XrLirArrayOperation;

/* Compact elements keep their exact type through scalar accesses. */
static inline bool xr_lir_compact_array_element(XrLirType element) {
    return element == XR_LIR_I1 || element == XR_LIR_RUNE || element == XR_LIR_I8 || element == XR_LIR_I16 ||
        element == XR_LIR_U16 || element == XR_LIR_I32 || element == XR_LIR_F32;
}
static inline bool xr_lir_compact_array_operation(XrLirType element, XrLirArrayOperation operation) {
    if (!xr_lir_compact_array_element(element)) return false;
    if (operation == XR_LIR_ARRAY_OP_DISPLAY) return element != XR_LIR_RUNE;
    return operation == XR_LIR_ARRAY_OP_NEW || operation == XR_LIR_ARRAY_OP_LEN ||
        operation == XR_LIR_ARRAY_OP_GET || operation == XR_LIR_ARRAY_OP_SET ||
        operation == XR_LIR_ARRAY_OP_PUSH || operation == XR_LIR_ARRAY_OP_REPEAT ||
        operation == XR_LIR_ARRAY_OP_CAPACITY || operation == XR_LIR_ARRAY_OP_RESERVE ||
        operation == XR_LIR_ARRAY_OP_WITH_CAPACITY || operation == XR_LIR_ARRAY_OP_CUT;
}

/* An inline element has rows for these operations only where the source uses them. */
static inline bool xr_lir_inline_array_requested(XrLirArrayOperation operation) {
    return operation == XR_LIR_ARRAY_OP_REPEAT || operation == XR_LIR_ARRAY_OP_CAPACITY ||
        operation == XR_LIR_ARRAY_OP_RESERVE || operation == XR_LIR_ARRAY_OP_WITH_CAPACITY;
}

static inline bool xr_lir_array_binding_update(XrLirArrayOperation operation) {
    return operation == XR_LIR_ARRAY_OP_SET || operation == XR_LIR_ARRAY_OP_PUSH ||
        operation == XR_LIR_ARRAY_OP_APPEND_BYTES || operation == XR_LIR_ARRAY_OP_REPEAT_BYTES ||
        operation == XR_LIR_ARRAY_OP_VACATE || operation == XR_LIR_ARRAY_OP_CUT;
}

typedef struct XrLirArrayIntrinsic {
    uint32_t id;
    const XrLirType *parameter_elements;
    uint32_t parameter_count;
    XrLirType result_element;
    /* NEW takes a typed variadic list, including zero operands. REPEAT takes
     * exactly length:I64 and a borrowed fill of the result's element type. */
    bool variadic;
    XrLirArrayOperation operation;
} XrLirArrayIntrinsic;

static inline XrLirType xr_lir_array_intrinsic_element(const XrLirArrayIntrinsic *shape) {
    return shape->result_element && shape->operation != XR_LIR_ARRAY_OP_GET ?
        shape->result_element : shape->parameter_elements[0];
}

/* Creation owns the closed element catalog and copies any extra registry.
 * Operation IDs are module-local. Query them before emitting calls instead of
 * assigning numeric meanings in a lowering or backend. Output must be empty. */
XR_FUNC XrLirStatus xr_lir_array_module_create(const XrLirRegistry *, XrLirModule **);
/* Install the same closed catalog in an existing receiving owner before
 * function declarations. The module must have no intrinsic registry yet. */
XR_FUNC XrLirStatus xr_lir_array_catalog_install(XrLirModule *);
/* A nonzero index names a required exact inline element in this module. */
XR_FUNC uint32_t xr_lir_inline_array_ordinal(const XrLirModule *, XrLirType element);
XR_FUNC bool xr_lir_inline_array_push_element(const XrLirModule *, XrLirType element);
XR_FUNC bool xr_lir_inline_array_row_append(const XrLirModule *, XrLirType element);
XR_FUNC bool xr_lir_inline_array_row_set(const XrLirModule *, XrLirType element);
XR_FUNC bool xr_lir_inline_array_mutation_element(const XrLirModule *, XrLirType, XrLirArrayOperation);
XR_FUNC bool xr_lir_array_vacated_element(const XrLirModule *, XrLirType);
XR_FUNC XrLirStatus xr_lir_array_operation(const XrLirModule *, XrLirType element,
    XrLirArrayOperation, uint32_t *id);
/* SET and PUSH have exact ARRAY_CELL and ARRAY_REF receiver signatures.
 * The operation query above selects ARRAY_CELL. This query selects either
 * mutable binding representation without reading or copying its current value. */
XR_FUNC XrLirStatus xr_lir_array_mutator(const XrLirModule *, XrLirType element,
    XrLirType receiver, XrLirArrayOperation, uint32_t *id);

/* Explicit shapes belong only to function and block parameters. Instruction
 * results derive their shape from the actual producer, callee or intrinsic.
 * ARRAY_REF function parameters carry the same exact element shape. BORROW
 * derives it from a live ARRAY_CELL or a mutable Array STATE_REF in this owner.
 * READ creates an owned Array snapshot. WRITE replaces the referenced binding.
 * Borrowing reads no payload or readiness flags, and neither owns nor releases
 * the underlying Cell or state. References cannot cross edges or escape calls.
 * The closed scalar families are I64, owned String, U8 and U64. An admitted
 * inline aggregate element keeps its exact canonical LIR identity. */
XR_FUNC XrLirStatus xr_lir_set_array_shape(XrLirModule *, XrLirValue,
    const XrLirArrayShape *);
XR_FUNC XrLirStatus xr_lir_set_array_result(XrLirModule *, XrLirFunction,
    const XrLirArrayShape *);
/* The module copies this complete parameter vector. Non-Array parameters and
 * results use INVALID. No descriptor can reinterpret an unrelated scalar. */
XR_FUNC XrLirStatus xr_lir_set_array_intrinsic(XrLirModule *, const XrLirArrayIntrinsic *);
XR_FUNC XrLirStatus xr_lir_array_shape_view(const XrLirModule *, XrLirValue,
    XrLirArrayShape *);
/* Fixed scalar elements whose held Arrays release no element on cleanup. */
static inline bool xr_lir_array_holdable(XrLirType element) {
    return element == XR_LIR_I64 || element == XR_LIR_U8 || element == XR_LIR_U64 || element == XR_LIR_F64;
}
/* What one item of a parallel batch may leave in an Array. */
static inline bool xr_lir_parallel_row(XrLirType element) {
    return element == XR_LIR_STRING || xr_lir_array_holdable(element);
}
/* Marks an Array or String block parameter as held: every incoming edge must
 * pass a held value. Hold results are held by construction. */
XR_FUNC XrLirStatus xr_lir_set_held(XrLirModule *, XrLirValue parameter);
/* Whether a finished Array or String value lies on a held chain. */
XR_FUNC bool xr_lir_value_held(const XrLirModule *, XrLirValue);
XR_FUNC XrLirStatus xr_lir_array_result_view(const XrLirModule *, XrLirFunction,
    XrLirArrayShape *);
XR_FUNC XrLirStatus xr_lir_array_intrinsic_view(const XrLirModule *, uint32_t,
    XrLirArrayIntrinsic *);

#endif // XLIR_ARRAY_H
