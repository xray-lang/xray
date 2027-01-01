/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_node.h - Type descriptors and the tables one pool owns
 *
 * KEY CONCEPT:
 *   A descriptor only refers to earlier descriptors of the same pool.
 */
#ifndef XTY_NODE_H
#define XTY_NODE_H
#include "xty_id.h"

typedef struct XrXirLiteral {
    const char *bytes;
    uint32_t length;
} XrXirLiteral;

#define XR_XIR_CONSTRAINT_SENDABLE 1u
#define XR_XIR_CONSTRAINT_ERROR 2u
#define XR_XIR_CONSTRAINT_EQUAL 4u
#define XR_XIR_CONSTRAINT_ATOMIC_VALUE 8u
#define XR_XIR_CONSTRAINT_ATOMIC_NUMBER 16u
#define XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN 32u
#define XR_XIR_CONSTRAINT_HASHABLE 64u
#define XR_XIR_CONSTRAINT_JSON_ENCODABLE 128u
#define XR_XIR_CONSTRAINT_JSON_DECODABLE 256u
#define XR_XIR_CONSTRAINT_COPYABLE 512u
#define XR_XIR_CONSTRAINT_INTEGER 1024u
#define XR_XIR_CONSTRAINT_COMPARABLE 2048u
#define XR_XIR_CONSTRAINT_CLASS 4096u
#define XR_XIR_CONSTRAINT_MASK (XR_XIR_CONSTRAINT_SENDABLE | XR_XIR_CONSTRAINT_ERROR | XR_XIR_CONSTRAINT_EQUAL | \
    XR_XIR_CONSTRAINT_ATOMIC_VALUE | XR_XIR_CONSTRAINT_ATOMIC_NUMBER | XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN | XR_XIR_CONSTRAINT_HASHABLE | \
    XR_XIR_CONSTRAINT_JSON_ENCODABLE | XR_XIR_CONSTRAINT_JSON_DECODABLE | XR_XIR_CONSTRAINT_COPYABLE | \
    XR_XIR_CONSTRAINT_INTEGER | XR_XIR_CONSTRAINT_COMPARABLE | XR_XIR_CONSTRAINT_CLASS)
/* The marker behind the identity of each XR_BUILTIN_PREDICATE. */
#define XR_XIR_PREDICATE_VALUE_EQUAL XR_XIR_CONSTRAINT_EQUAL
#define XR_XIR_PREDICATE_COMPARABLE XR_XIR_CONSTRAINT_COMPARABLE
#define XR_XIR_PREDICATE_ATOMIC_VALUE XR_XIR_CONSTRAINT_ATOMIC_VALUE
#define XR_XIR_PREDICATE_ATOMIC_NUMBER XR_XIR_CONSTRAINT_ATOMIC_NUMBER
#define XR_XIR_PREDICATE_ATOMIC_BOOLEAN XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN
#define XR_XIR_PREDICATE_COPYABLE XR_XIR_CONSTRAINT_COPYABLE
#define XR_XIR_PREDICATE_INTEGER XR_XIR_CONSTRAINT_INTEGER
#define XR_XIR_PREDICATE_CLASS XR_XIR_CONSTRAINT_CLASS
typedef struct XrXirInterfaceApplication XrXirInterfaceApplication;
typedef struct XrXirConstraint {
    uint32_t markers;
    const XrXirInterfaceApplication *interfaces;
    uint32_t interface_count;
} XrXirConstraint;

typedef enum XrXirTypeBinderKind {
    XR_XIR_BINDER_TYPE = 0,
    XR_XIR_BINDER_RESULT_VARIABLE = 1
} XrXirTypeBinderKind;
typedef struct XrXirGeneric {
    const XrXirConstraint *constraints;
    uint32_t parameter_count;
    const XrXirType *arguments;
    uint32_t argument_count;
    const uint32_t *parameter_kinds;
} XrXirGeneric;
static inline uint32_t xr_xir_binder_kind(const XrXirGeneric *record, uint32_t parameter) {
    return record && record->parameter_kinds && parameter < record->parameter_count ?
        record->parameter_kinds[parameter] : XR_XIR_BINDER_TYPE;
}

typedef struct XrXirCallableParameter {
    XrXirType type;
    uint32_t mode;
    uint32_t escaping;
} XrXirCallableParameter;

/* What a function type promises, and which thread it asks for. A function that
 * asks for none runs wherever its caller does. */
#define XR_XIR_CALLABLE_NO_SUSPEND 1u
/* A call of it can wait. A written type says one of the two: `suspend fn`, or
 * a plain `fn` for one that never waits. With neither, the functions behind
 * the value decide: it is a callback parameter that ends with the call, or a
 * local without a written type. Such a type stands inside another one only as
 * a parameter of a function or in the cell of a variable. */
#define XR_XIR_CALLABLE_SUSPENDS 64u
#define XR_XIR_CALLABLE_WAIT (XR_XIR_CALLABLE_NO_SUSPEND | XR_XIR_CALLABLE_SUSPENDS)
/* It holds only Sendable values, so any worker may run it. */
#define XR_XIR_CALLABLE_SENDABLE 2u
#define XR_XIR_CALLABLE_MAIN 4u
/* It has to stay on one thread: that of a pinned task or the main one. */
#define XR_XIR_CALLABLE_PINNED 8u
#define XR_XIR_CALLABLE_THREAD 12u
#define XR_XIR_CALLABLE_REST 16u
#define XR_XIR_CALLABLE_C_ABI 32u
/* The view that a call of it gives borrows from the object whose method it is.
 * No written type says so. Only the reference that a dispatching call makes for
 * itself has it, and it is never kept. */
#define XR_XIR_CALLABLE_LENDS_RECEIVER 128u
/* A Task node with this flag is Thread<T>, the handle of an OS thread: the
 * same runtime record as a task, observed with join, done and detach instead
 * of the Task members. Its error type is always Never. */
#define XR_XIR_TASK_THREAD 1u
typedef enum XrXirTypeKind {
    XR_XIR_TYPE_CALLABLE = 1,
    XR_XIR_TYPE_ARRAY = 2,
    XR_XIR_TYPE_CELL = 3,
    XR_XIR_TYPE_NOMINAL = 4,
    XR_XIR_TYPE_NULLABLE = 5,
    XR_XIR_TYPE_TUPLE = 6,
    XR_XIR_TYPE_ATOMIC = 7,
    XR_XIR_TYPE_TASK = 8,
    XR_XIR_TYPE_MAP = 9,
    XR_XIR_TYPE_SET = 10,
    XR_XIR_TYPE_SLICE = 11,
    XR_XIR_TYPE_MUT_SLICE = 12,
    XR_XIR_TYPE_ITERATOR = 13,
    /* Reserved legacy single-handle encoding. Checked input rejects it. */
    XR_XIR_TYPE_CHANNEL = 14,
    XR_XIR_TYPE_UNION = 15,
    XR_XIR_TYPE_PTR = 16,
    XR_XIR_TYPE_MUT_PTR = 17,
    XR_XIR_TYPE_FIXED_ARRAY = 18,
    /* Finite ordinary values; XR_XIR_TYPE_UNION remains Error metadata only. */
    XR_XIR_TYPE_DATA_UNION = 19,
    XR_XIR_TYPE_SENDER = 20,
    XR_XIR_TYPE_RECEIVER = 21
} XrXirTypeKind;

static inline bool xr_xir_type_kind_is_channel_endpoint(uint32_t kind) {
    return kind == XR_XIR_TYPE_SENDER || kind == XR_XIR_TYPE_RECEIVER;
}

typedef struct XrXirNominalType {
    uint32_t declaration;
    const XrXirType *arguments;
    uint32_t argument_count;
    const XrXirType *fields;
    uint32_t field_count;
} XrXirNominalType;
typedef struct XrXirTypeNode {
    uint32_t kind;
    XrXirType element;
    const XrXirCallableParameter *parameters;
    /* FIXED_ARRAY owns a scalar length here and has no parameters vector. */
    uint32_t parameter_count;
    /* Callable return, Map value, or required Task/Iterator error type. */
    XrXirType result;
    uint32_t flags;
    uint32_t parameter_span;
    XrXirNominalType nominal;
} XrXirTypeNode;
typedef struct XrXirNominalTable XrXirNominalTable;
typedef struct XrXirInterfaceTable XrXirInterfaceTable;

typedef struct XrXirTypes {
    const XrXirTypeNode *nodes;
    uint32_t count;
    const XrXirNominalTable *nominals;
    const XrXirInterfaceTable *interfaces;
} XrXirTypes;
#endif // XTY_NODE_H
