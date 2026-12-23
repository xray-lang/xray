/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_declaration.h - Source-backed immutable native declaration facts
 *
 * KEY CONCEPT:
 *   A governed declaration selects language identity before any lowering.
 */
#ifndef XNATIVE_DECLARATION_H
#define XNATIVE_DECLARATION_H
#include "../base/xdefs.h"
#include "../base/xstable_id.h"
#include "xr_target_query_values_gen.h"
#include <stdbool.h>
#include <stddef.h>

typedef enum XrNativeDeclarationKind {
    XR_NATIVE_DECLARATION_UNSPECIFIED, XR_NATIVE_DECLARATION_VALUE,
    /* An opaque storage class carries no fields: the host owns the body and the
     * source layer only names the type. */
    XR_NATIVE_DECLARATION_STORAGE
} XrNativeDeclarationKind;
typedef enum XrNativeDeclarationId { XR_NATIVE_DECLARATION_ARRAY = 1, XR_NATIVE_DECLARATION_STRING = 2,
    XR_NATIVE_DECLARATION_ATOMIC = 3, XR_NATIVE_DECLARATION_ORDERING = 4,
    XR_NATIVE_DECLARATION_TASK = 5, XR_NATIVE_DECLARATION_CHANNEL = 6,
    XR_NATIVE_DECLARATION_RECV = 7, XR_NATIVE_DECLARATION_SEND_RESULT = 8,
    XR_NATIVE_DECLARATION_ITERATOR = 9,
    XR_NATIVE_DECLARATION_MAP = 10, XR_NATIVE_DECLARATION_SET = 11,
    XR_NATIVE_DECLARATION_INTEGER = 12, XR_NATIVE_DECLARATION_FLOAT = 13,
    XR_NATIVE_DECLARATION_BOOLEAN = 14, XR_NATIVE_DECLARATION_RUNE = 15,
    /* Retired identities are never assigned to another declaration. */
    XR_NATIVE_DECLARATION_RETIRED_16 = 16,
    XR_NATIVE_DECLARATION_UTF8_ERROR = 17,
    XR_NATIVE_DECLARATION_CANCELLED = 18,
    XR_NATIVE_DECLARATION_TASK_RESULT = 19,
    XR_NATIVE_DECLARATION_NET_CONN_STORAGE = 21,
    XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE = 22,
    XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE = 23,
    XR_NATIVE_DECLARATION_FILE_STORAGE = 24,
    XR_NATIVE_DECLARATION_SENDER = 25, XR_NATIVE_DECLARATION_RECEIVER = 26,
    XR_NATIVE_DECLARATION_THREAD = 27,
    /* Physical identity of the private built-in byte storage. */
    XR_NATIVE_DECLARATION_BUFFER_STORAGE = 28,
    XR_NATIVE_DECLARATION_BUFFER_MUT_PTR = 29,
    XR_NATIVE_DECLARATION_BUFFER_PTR = 30,
    XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE = 31 } XrNativeDeclarationId;
#define XR_NATIVE_PROTECTED_SLOT_MODULE "stdlib-module-v1:module=4:sync:path=12:sync/sync.xr"
#define XR_NATIVE_PROTECTED_SLOT_NAME "__ProtectedSlotStorage"
/* A type as a declaration writes it. */
typedef enum XrNativeShapeKind {
    XR_NATIVE_SHAPE_NONE,
    XR_NATIVE_SHAPE_UNIT, XR_NATIVE_SHAPE_NEVER, XR_NATIVE_SHAPE_BOOL, XR_NATIVE_SHAPE_I64, XR_NATIVE_SHAPE_U8,
    XR_NATIVE_SHAPE_U32, XR_NATIVE_SHAPE_F64, XR_NATIVE_SHAPE_RUNE, XR_NATIVE_SHAPE_STRING,
    XR_NATIVE_SHAPE_SELF,      /* the type of the receiver */
    XR_NATIVE_SHAPE_PARAMETER, /* a type parameter of the receiver, by its position */
    XR_NATIVE_SHAPE_OWN,       /* a type parameter of the member, by its position; a callback decides it */
    XR_NATIVE_SHAPE_NAMED,     /* a type the prelude declares, with its arguments */
    XR_NATIVE_SHAPE_NULLABLE, XR_NATIVE_SHAPE_TUPLE, XR_NATIVE_SHAPE_UNION,
    XR_NATIVE_SHAPE_FUNCTION,  /* the parameters, then the result */
    XR_NATIVE_SHAPE_ARRAY, XR_NATIVE_SHAPE_SET, XR_NATIVE_SHAPE_SLICE, XR_NATIVE_SHAPE_PTR, XR_NATIVE_SHAPE_MUT_PTR,
    XR_NATIVE_SHAPE_ITERATOR,  /* the element, then the error */
    XR_NATIVE_SHAPE_TASK       /* the result, then the error */
} XrNativeShapeKind;
enum { XR_NATIVE_SHAPE_PARTS = 3 };
/* Equal types are one row, so two numbers are equal exactly when the types are. */
typedef struct XrNativeShape {
    uint8_t kind;   /* XrNativeShapeKind */
    uint8_t detail; /* PARAMETER, OWN: the position; FUNCTION: one bit for each argument that it takes over */
    uint8_t count;
    uint8_t parts[XR_NATIVE_SHAPE_PARTS];
    const char *name; /* NAMED */
} XrNativeShape;
/* The row of a number; the row of 0 has the kind NONE. */
XR_FUNC const XrNativeShape *xr_native_shape(uint32_t type);
static inline bool xr_native_shape_is(uint32_t type, XrNativeShapeKind kind) {
    return xr_native_shape(type)->kind == kind;
}
/* Whether it is an array, a set or another type of one part that is the
 * receiver's type parameter at this position. */
static inline bool xr_native_shape_of(uint32_t type, XrNativeShapeKind kind, uint32_t position) {
    const XrNativeShape *row = xr_native_shape(type), *part = xr_native_shape(row->parts[0]);
    return row->kind == kind && row->count == 1 && part->kind == XR_NATIVE_SHAPE_PARAMETER && part->detail == position;
}
typedef enum XrNativeReceiverMode {
    XR_NATIVE_RECEIVER_READ, XR_NATIVE_RECEIVER_REF, XR_NATIVE_RECEIVER_MOVE
} XrNativeReceiverMode;
typedef enum XrNativeOperation {
    XR_NATIVE_OPERATION_NONE, XR_NATIVE_OPERATION_ARRAY_GET,
    XR_NATIVE_OPERATION_ARRAY_SET, XR_NATIVE_OPERATION_ARRAY_PUSH,
    XR_NATIVE_OPERATION_STRING_CONTAINS, XR_NATIVE_OPERATION_STRING_STARTS_WITH,
    XR_NATIVE_OPERATION_STRING_ENDS_WITH, XR_NATIVE_OPERATION_STRING_INDEX_OF,
    XR_NATIVE_OPERATION_STRING_LAST_INDEX_OF,
    XR_NATIVE_OPERATION_ARRAY_MAP, XR_NATIVE_OPERATION_ARRAY_FILTER,
    XR_NATIVE_OPERATION_ARRAY_REDUCE, XR_NATIVE_OPERATION_ARRAY_FOR_EACH,
    XR_NATIVE_OPERATION_ARRAY_FIND, XR_NATIVE_OPERATION_ARRAY_FIND_INDEX,
    XR_NATIVE_OPERATION_ARRAY_EVERY, XR_NATIVE_OPERATION_ARRAY_SOME,
    XR_NATIVE_OPERATION_ARRAY_CONTAINS, XR_NATIVE_OPERATION_ARRAY_INDEX_OF,
    XR_NATIVE_OPERATION_ARRAY_JOIN, XR_NATIVE_OPERATION_ARRAY_CLEAR,
    XR_NATIVE_OPERATION_ARRAY_REVERSE, XR_NATIVE_OPERATION_ARRAY_UNSHIFT,
    XR_NATIVE_OPERATION_ATOMIC_LOAD,
    XR_NATIVE_OPERATION_ATOMIC_STORE,
    XR_NATIVE_OPERATION_ATOMIC_ADD,
    XR_NATIVE_OPERATION_ATOMIC_SUB,
    XR_NATIVE_OPERATION_ATOMIC_FETCH_ADD,
    XR_NATIVE_OPERATION_ATOMIC_FETCH_SUB,
    XR_NATIVE_OPERATION_ATOMIC_SWAP,
    XR_NATIVE_OPERATION_ATOMIC_COMPARE_EXCHANGE,
    XR_NATIVE_OPERATION_ATOMIC_TOGGLE,
    XR_NATIVE_OPERATION_ATOMIC_TO_STRING,
    XR_NATIVE_OPERATION_ARRAY_POP, XR_NATIVE_OPERATION_ARRAY_SHIFT,
    XR_NATIVE_OPERATION_ARRAY_RESIZE,
    XR_NATIVE_OPERATION_ARRAY_ENTRIES,
    XR_NATIVE_OPERATION_ARRAY_FILL,
    XR_NATIVE_OPERATION_ARRAY_CONCAT,
    XR_NATIVE_OPERATION_ARRAY_CAPACITY,
    XR_NATIVE_OPERATION_ARRAY_WITH_CAPACITY,
    XR_NATIVE_OPERATION_ARRAY_RESERVE,
    XR_NATIVE_OPERATION_CHANNEL_CAPACITY,
    XR_NATIVE_OPERATION_CHANNEL_IS_CLOSED,
    XR_NATIVE_OPERATION_CHANNEL_CLOSE,
    XR_NATIVE_OPERATION_CHANNEL_TRY_SEND,
    XR_NATIVE_OPERATION_CHANNEL_TRY_RECV,
    XR_NATIVE_OPERATION_CHANNEL_SEND,
    XR_NATIVE_OPERATION_CHANNEL_RECV,
    XR_NATIVE_OPERATION_CHANNEL_RECV_OR,
    XR_NATIVE_OPERATION_CHANNEL_SEND_TIMEOUT,
    XR_NATIVE_OPERATION_CHANNEL_RECV_TIMEOUT,
    XR_NATIVE_OPERATION_ITERATOR_HAS_NEXT, XR_NATIVE_OPERATION_ITERATOR_NEXT, XR_NATIVE_OPERATION_ITERATOR_NTH,
    XR_NATIVE_OPERATION_INTEGER_ABS,
    XR_NATIVE_OPERATION_INTEGER_WRAPPING_ADD,
    XR_NATIVE_OPERATION_INTEGER_WRAPPING_SUB,
    XR_NATIVE_OPERATION_INTEGER_WRAPPING_MUL,
    XR_NATIVE_OPERATION_INTEGER_TO_STRING,
    XR_NATIVE_OPERATION_INTEGER_MIN,
    XR_NATIVE_OPERATION_INTEGER_MAX,
    XR_NATIVE_OPERATION_INTEGER_CHECKED_ADD,
    XR_NATIVE_OPERATION_INTEGER_CHECKED_SUB,
    XR_NATIVE_OPERATION_INTEGER_CHECKED_MUL,
    XR_NATIVE_OPERATION_INTEGER_SATURATING_ADD,
    XR_NATIVE_OPERATION_INTEGER_SATURATING_SUB,
    XR_NATIVE_OPERATION_INTEGER_SATURATING_MUL,
    XR_NATIVE_OPERATION_INTEGER_ADD_OVERFLOWS,
    XR_NATIVE_OPERATION_INTEGER_SUB_OVERFLOWS,
    XR_NATIVE_OPERATION_INTEGER_MUL_OVERFLOWS,
    XR_NATIVE_OPERATION_INTEGER_TO_HEX,
    XR_NATIVE_OPERATION_FLOAT_TO_STRING,
    XR_NATIVE_OPERATION_BOOL_TO_STRING,
    XR_NATIVE_OPERATION_RUNE_TO_U32,
    XR_NATIVE_OPERATION_RUNE_TO_STRING,
    XR_NATIVE_OPERATION_INTEGER_POPCOUNT,
    XR_NATIVE_OPERATION_INTEGER_LEADING_ZEROS,
    XR_NATIVE_OPERATION_INTEGER_TRAILING_ZEROS,
    XR_NATIVE_OPERATION_INTEGER_BYTESWAP,
    XR_NATIVE_OPERATION_INTEGER_ROTATE_LEFT,
    XR_NATIVE_OPERATION_INTEGER_ROTATE_RIGHT,
    XR_NATIVE_OPERATION_STRING_TO_STRING,
    XR_NATIVE_OPERATION_STRING_REPEAT,
    XR_NATIVE_OPERATION_MAP_GET, XR_NATIVE_OPERATION_MAP_SET,
    XR_NATIVE_OPERATION_HASH_CONTAINS, XR_NATIVE_OPERATION_SET_ADD,
    XR_NATIVE_OPERATION_HASH_DELETE, XR_NATIVE_OPERATION_HASH_CLEAR,
    XR_NATIVE_OPERATION_HASH_KEYS, XR_NATIVE_OPERATION_HASH_VALUES, XR_NATIVE_OPERATION_MAP_ENTRIES,
    XR_NATIVE_OPERATION_SET_UNION, XR_NATIVE_OPERATION_SET_INTERSECTION, XR_NATIVE_OPERATION_SET_DIFFERENCE, XR_NATIVE_OPERATION_SET_SYMMETRIC_DIFFERENCE, XR_NATIVE_OPERATION_SET_IS_SUBSET, XR_NATIVE_OPERATION_SET_IS_SUPERSET,
    XR_NATIVE_OPERATION_MAP_CONTAINS_VALUE,
    XR_NATIVE_OPERATION_HASH_FOR_EACH,
    XR_NATIVE_OPERATION_STRING_COPY_BYTES,
    XR_NATIVE_OPERATION_STRING_REPLACE,
    XR_NATIVE_OPERATION_STRING_REPLACE_ALL,
    /* The three retired operation slots remain unassigned. */
    XR_NATIVE_OPERATION_F64_TRY_PARSE = 115,
    XR_NATIVE_OPERATION_STRING_SLICE,
    XR_NATIVE_OPERATION_STRING_FROM_UTF8,
    XR_NATIVE_OPERATION_TASK_CANCEL,
    XR_NATIVE_OPERATION_TASK_POLL,
    XR_NATIVE_OPERATION_TASK_AWAIT_RESULT,
    XR_NATIVE_OPERATION_RUNE_IS_WHITESPACE,
    XR_NATIVE_OPERATION_STRING_RUNES,
    XR_NATIVE_OPERATION_ARRAY_SORT,
    XR_NATIVE_OPERATION_STRING_SPLIT,
    XR_NATIVE_OPERATION_TASK_ALL,
    XR_NATIVE_OPERATION_TASK_FIRST,
    XR_NATIVE_OPERATION_TASK_TIMEOUT,
    XR_NATIVE_OPERATION_ARRAY_BYTE_APPEND,
    XR_NATIVE_OPERATION_ARRAY_BYTE_REPEAT,
    XR_NATIVE_OPERATION_I64_TRY_PARSE,
    XR_NATIVE_OPERATION_BOOL_TRY_PARSE,
    XR_NATIVE_OPERATION_TASK_CHECKPOINT,
    XR_NATIVE_OPERATION_TASK_IS_CANCELLED,
    XR_NATIVE_OPERATION_TASK_IS_MAIN,
    XR_NATIVE_OPERATION_THREAD_DONE,
    XR_NATIVE_OPERATION_THREAD_JOIN,
    XR_NATIVE_OPERATION_TASK_YIELD,
    XR_NATIVE_OPERATION_ARRAY_TO_STRING,
    XR_NATIVE_OPERATION_RUNE_IS_LETTER,
    XR_NATIVE_OPERATION_STRING_FROM_RUNE,
    XR_NATIVE_OPERATION_STRING_JOIN,
    XR_NATIVE_OPERATION_RUNE_IS_NUMBER,
    XR_NATIVE_OPERATION_RUNE_IS_ALPHANUMERIC,
    XR_NATIVE_OPERATION_I64_PARSE,
    XR_NATIVE_OPERATION_F64_PARSE,
    XR_NATIVE_OPERATION_BOOL_PARSE,
    XR_NATIVE_OPERATION_INTEGER_OVERFLOWING_ADD,
    XR_NATIVE_OPERATION_INTEGER_OVERFLOWING_SUB,
    XR_NATIVE_OPERATION_INTEGER_OVERFLOWING_MUL,
    XR_NATIVE_OPERATION_STRING_FROM_UTF8_LOSSY,
    XR_NATIVE_OPERATION_STRING_BYTES,
    XR_NATIVE_OPERATION_TASK_ALL_BEGIN,
    XR_NATIVE_OPERATION_TASK_FIRST_BEGIN,
    XR_NATIVE_OPERATION_COUNT
} XrNativeOperation;
typedef struct XrNativeParameter {
    const char *name;
    uint32_t type;
    bool optional, variadic;
} XrNativeParameter;
typedef struct XrNativeMemberDeclaration {
    uint32_t id;
    const char *name, *signature;
    uint32_t line, column;
    XrNativeReceiverMode receiver;
    bool is_static, is_method, is_public;
    XrNativeOperation operation; /* NONE for a member that no back end has */
    const XrNativeParameter *parameters;
    uint32_t parameter_count;
    uint32_t result;
    uint32_t error; /* zero for a member that does not throw */
} XrNativeMemberDeclaration;
/* Internal storage classes are named only by the standard module that owns
 * them. A buffer carrier names the distinguished buffer type; a nominal carrier
 * names an opaque host-owned class. */
typedef enum XrInternalStorageCarrier {
    XR_INTERNAL_STORAGE_BUFFER, XR_INTERNAL_STORAGE_NOMINAL
} XrInternalStorageCarrier;
typedef struct XrInternalStorageType {
    const char *module, *name;
    uint32_t native_id;
    XrInternalStorageCarrier carrier;
} XrInternalStorageType;
XR_FUNC const XrInternalStorageType *xr_internal_storage_table(uint32_t *count);

typedef struct XrNativeTypeDeclaration {
    uint32_t id;
    XrNativeDeclarationKind kind;
    const char *name;
    const char *const *parameter_names;
    uint32_t parameter_count;
    const char *source_path, *identity;
    XrFingerprint source_fingerprint;
    uint32_t line, column;
    const XrNativeMemberDeclaration *members;
    uint32_t member_count;
} XrNativeTypeDeclaration;

typedef enum XrNativeCallableId {
    XR_NATIVE_CALLABLE_STRING_FROM_UTF8 = 1,
    XR_NATIVE_CALLABLE_TASK_ALL_BEGIN = 25,
    XR_NATIVE_CALLABLE_TASK_FIRST_BEGIN = 26,
    XR_NATIVE_CALLABLE_STRING_FROM_UTF8_LOSSY = 125,
} XrNativeCallableId;

/* Callable IDs authenticate ordinary function bodies, independently of inline intrinsics. */
typedef struct XrNativeCallableDeclaration {
    uint32_t id;
    const XrNativeTypeDeclaration *owner;
    const XrNativeMemberDeclaration *member;
    const XrNativeTypeDeclaration *error_e_type;
    bool ctfe;
} XrNativeCallableDeclaration;
XR_FUNC const XrNativeCallableDeclaration *xr_native_callable_by_id(uint32_t id);
typedef enum XrNativeIntrinsicImplementation {
    XR_NATIVE_INTRINSIC_IMPLEMENTATION_NONE,
    XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_CONTAINS,
    XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_STARTS_WITH,
    XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_ENDS_WITH,
    XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_SLICE
} XrNativeIntrinsicImplementation;
typedef enum XrNativeIntrinsicEffects {
    XR_NATIVE_INTRINSIC_READ = 1u << 0
} XrNativeIntrinsicEffects;
// IDs belong to the generated intrinsic namespace, never operation ordinals.
// Signatures and ownership borrow the canonical declaration rather than copies.
typedef struct XrNativeIntrinsicDeclaration {
    uint32_t id, effects;
    const XrNativeTypeDeclaration *owner;
    const XrNativeMemberDeclaration *member;
    bool ctfe;
    XrNativeIntrinsicImplementation implementation;
    const char *c_symbol;
} XrNativeIntrinsicDeclaration;
XR_FUNC const XrNativeIntrinsicDeclaration *xr_native_intrinsic_by_id(uint32_t id);
XR_FUNC const XrNativeIntrinsicDeclaration *xr_native_intrinsic_for_member(
    const XrNativeTypeDeclaration *owner, const XrNativeMemberDeclaration *member);
XR_FUNC const XrNativeTypeDeclaration *xr_native_declaration_by_id(uint32_t id);
XR_FUNC const XrNativeTypeDeclaration *xr_native_declaration_by_name(const char *name);
XR_FUNC const XrNativeMemberDeclaration *xr_native_declaration_member(
    const XrNativeTypeDeclaration *declaration, const char *name);
/* Whether it is a row of the table. */
XR_FUNC bool xr_native_declaration_validate(const XrNativeTypeDeclaration *declaration);
#endif // XNATIVE_DECLARATION_H
