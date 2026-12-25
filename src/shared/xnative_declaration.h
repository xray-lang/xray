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
#include "xnative_operations_gen.h"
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
    XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE = 31,
    XR_NATIVE_DECLARATION_TRY_SEND_RESULT = 32 } XrNativeDeclarationId;
/* The answer to a channel operation has one type parameter, the message type.
 * Each of its variants carries one message or nothing. */
typedef struct XrNativeChannelResult {
    uint32_t variants, fields;
    uint32_t carriers; /* one bit for each variant that carries a message */
} XrNativeChannelResult;
/* No variants for a declaration that is not such an answer. */
static inline XrNativeChannelResult xr_native_channel_result(uint32_t id) {
    switch (id) {
    case XR_NATIVE_DECLARATION_RECV: return (XrNativeChannelResult){4, 1, 1u << 0};
    case XR_NATIVE_DECLARATION_SEND_RESULT: return (XrNativeChannelResult){2, 1, 1u << 1};
    case XR_NATIVE_DECLARATION_TRY_SEND_RESULT: return (XrNativeChannelResult){3, 2, 1u << 1 | 1u << 2};
    default: return (XrNativeChannelResult){0};
    }
}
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
typedef struct XrNativeParameter {
    const char *name;
    uint32_t type;
    bool optional, variadic;
    bool taken; /* The call takes the argument over: the declaration writes `move`. */
} XrNativeParameter;
/* A function that a member runs when its arguments have other types. It takes as
 * many as the member does, with the same names. */
typedef struct XrNativeForm {
    const char *function, *library;
    const XrNativeParameter *parameters;
} XrNativeForm;
typedef struct XrNativeMemberDeclaration {
    uint32_t id;
    const char *name, *signature;
    uint32_t line, column;
    XrNativeReceiverMode receiver;
    bool is_static, is_method, is_public;
    XrNativeOperation operation; /* NONE for a member that no back end has or a function runs */
    const XrNativeParameter *parameters;
    uint32_t parameter_count;
    uint32_t result;
    uint32_t error; /* zero for a member that does not throw */
    /* The function that the member runs, with the receiver as its first
     * argument, the one for a callback that leaves out its last parameter, and
     * the logical path of the file with both. NULL where there is none. */
    const char *function, *brief, *library;
    const XrNativeForm *forms;
    uint32_t form_count;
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

XR_FUNC const XrNativeTypeDeclaration *xr_native_declaration_by_id(uint32_t id);
XR_FUNC const XrNativeTypeDeclaration *xr_native_declaration_by_name(const char *name);
XR_FUNC const XrNativeMemberDeclaration *xr_native_declaration_member(
    const XrNativeTypeDeclaration *declaration, const char *name);
/* The member that has this operation, or NULL. */
XR_FUNC const XrNativeMemberDeclaration *xr_native_declaration_operation(
    const XrNativeTypeDeclaration *declaration, XrNativeOperation operation);
/* Whether it is a row of the table. */
XR_FUNC bool xr_native_declaration_validate(const XrNativeTypeDeclaration *declaration);
#endif // XNATIVE_DECLARATION_H
