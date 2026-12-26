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
#define XR_XIR_CONSTRAINT_MASK (XR_XIR_CONSTRAINT_SENDABLE | XR_XIR_CONSTRAINT_ERROR | XR_XIR_CONSTRAINT_EQUAL | \
    XR_XIR_CONSTRAINT_ATOMIC_VALUE | XR_XIR_CONSTRAINT_ATOMIC_NUMBER | XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN | XR_XIR_CONSTRAINT_HASHABLE | \
    XR_XIR_CONSTRAINT_JSON_ENCODABLE | XR_XIR_CONSTRAINT_JSON_DECODABLE | XR_XIR_CONSTRAINT_COPYABLE | \
    XR_XIR_CONSTRAINT_INTEGER)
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

#define XR_XIR_CALLABLE_NO_SUSPEND 1u
#define XR_XIR_CALLABLE_REST 16u
#define XR_XIR_CALLABLE_C_ABI 32u
/* A value guarantee on the bound environment, independent of its execution effects. */
#define XR_XIR_CALLABLE_SENDABLE 128u
#define XR_XIR_CALLABLE_ROOT_NONE 2u
#define XR_XIR_CALLABLE_ROOT_REQUIRED 4u
#define XR_XIR_CALLABLE_ROOT_UNRESOLVED 8u
/* Needs a thread of its own: a pinned task, the root or a main task. The
 * root execution implies it, so REQUIRED never carries it as well. */
#define XR_XIR_CALLABLE_ROOT_PINNED 64u
#define XR_XIR_CALLABLE_ROOT_MASK 78u
/* The facts a body publishes, without the explicit NONE marker. */
#define XR_XIR_CALLABLE_ROOT_FACTS 76u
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
