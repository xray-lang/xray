/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_nominal.h - Owned nominal declaration metadata
 *
 * KEY CONCEPT:
 *   Declaration scope and identity do not depend on runtime class objects.
 */
#ifndef XTY_NOMINAL_H
#define XTY_NOMINAL_H
#include "xcompile_context.h"
#include "xcompile_status.h"
#include "xty_node.h"
#include "../base/xcompile_request.h"
#include "base/xmax_align.h"
#define XR_XIR_FIELD_PRIVATE 1u
#define XR_XIR_FIELD_PROTECTED 2u
#define XR_XIR_FIELD_MUTABLE 4u
typedef struct XrXirNominalField {
    XrXirLiteral name;
    XrXirType type;
    uint32_t flags;
} XrXirNominalField;
/* OPEN permits other modules to declare children of this class. A parent
 * edge belongs to the same complete owned declaration table as its child. */
#define XR_XIR_NOMINAL_OPEN 1u
/* Opt-in metadata grants neither constructor nor field access. */
#define XR_XIR_NOMINAL_DERIVE_JSON (1u << 8)
/* The constructor of the class takes each of its fields by name, so a JSON
 * document can make an object of it. */
#define XR_XIR_NOMINAL_JSON_DECODABLE (1u << 9)
/* The declaration says `move struct` or `move enum`: there is never a second
 * value for the same thing, so none of its values can be copied. */
#define XR_XIR_NOMINAL_MOVE_ONLY (1u << 10)
/* An explicit struct initializer limits field literals to its declaring module.
 * Calls retain their own constructor permissions; this flag grants none. */
#define XR_XIR_NOMINAL_MODULE_LITERAL 2u

/* An explicit class promise: every field proves Sendable in its declaration
 * environment and is immutable after construction, except for a guarded one.
 * Ordinary classes infer none. */
#define XR_XIR_NOMINAL_SENDABLE 2u
/* A private field of a Sendable class that changes while tasks share the
 * object. A library class declares it `unsafe` and keeps its uses apart. */
static inline bool xr_xir_field_guarded(uint32_t class_flags, uint32_t field_flags) {
    return (class_flags & XR_XIR_NOMINAL_SENDABLE) && (field_flags & XR_XIR_FIELD_MUTABLE) &&
        (field_flags & XR_XIR_FIELD_PRIVATE);
}
/* Equal flag bits are interpreted only within the declared nominal kind. */

/* An explicit struct alignment is a declaration fact, so it rides in the same
 * flag word as the other declaration facts: one plus the base-2 exponent of N
 * occupies the bits above the kind-specific ones. Zero therefore states "no
 * clause", while align(1) stays a distinct spellable promise. One encoded
 * shape keeps the Checked wire form and its golden files unchanged. */
#define XR_XIR_NOMINAL_ALIGN_SHIFT 2u
#define XR_XIR_NOMINAL_ALIGN_BITS 6u
#define XR_XIR_NOMINAL_ALIGN_MASK (((1u << XR_XIR_NOMINAL_ALIGN_BITS) - 1u) << XR_XIR_NOMINAL_ALIGN_SHIFT)
static inline uint32_t xr_xir_nominal_alignment(uint32_t flags) {
    uint32_t encoded = (flags & XR_XIR_NOMINAL_ALIGN_MASK) >> XR_XIR_NOMINAL_ALIGN_SHIFT;
    return xr_decode_alignment(encoded);
}
static inline uint32_t xr_xir_nominal_alignment_flags(uint32_t alignment) {
    uint32_t exponent = 0;
    if (!alignment || (alignment & (alignment - 1))) return 0;
    while ((1u << exponent) < alignment) ++exponent;
    return (exponent + 1u) << XR_XIR_NOMINAL_ALIGN_SHIFT;
}

typedef enum XrXirNominalKind { XR_XIR_NOMINAL_STRUCT, XR_XIR_NOMINAL_ENUM, XR_XIR_NOMINAL_CLASS } XrXirNominalKind;
typedef struct XrXirNominalVariant {
    XrXirLiteral name;
    uint32_t field_begin, field_count;
} XrXirNominalVariant;

/* Native facts are owned values, never borrowed registry pointers. */
typedef struct XrXirNominalNativeRecord {
    uint32_t native_id;
    uint8_t source_fingerprint[32];
} XrXirNominalNativeRecord;

typedef struct XrXirNominalDeclaration {
    XrXirLiteral module, name;
    uint32_t exported;
    const XrXirConstraint *constraints;
    uint32_t parameter_count;
    const XrXirNominalField *fields;
    uint32_t field_count;
    uint32_t kind;
    const XrXirNominalVariant *variants;
    uint32_t variant_count;
    uint32_t flags;
    XrXirNominalNativeRecord native;
    /* Zero is a root; otherwise one plus the actual parent declaration. */
    uint32_t parent;
} XrXirNominalDeclaration;
typedef struct XrXirNominalFieldIdentity {
    XrXirLiteral name;
    uint32_t flags;
} XrXirNominalFieldIdentity;
typedef struct XrXirNominalIdentity {
    XrXirLiteral module, name;
    uint32_t exported, arity;
    const XrXirNominalFieldIdentity *fields;
    uint32_t field_count;
    uint32_t kind;
    const XrXirNominalVariant *variants;
    uint32_t variant_count;
    uint32_t flags;
    XrXirNominalNativeRecord native;
    uint32_t parent;
} XrXirNominalIdentity;
typedef struct XrXirNominalTable {
    const XrXirNominalDeclaration *declarations;
    uint32_t count;
    const XrXirNominalIdentity *identities;
} XrXirNominalTable;
/* The admitted pools share a declaration index space. Confirm the canonical
 * owner before interpreting a nominal ordinal in another pool. */
XR_FUNC XrXirStatus xir_nominal_identity_match(const XrXirTypes *source,
    const XrXirTypes *actual, uint32_t declaration, uint64_t *work,
    XrCompileRequestControl *control);
/* A borrowed record is a pool fact, not construction or access authority. */
XR_FUNC const XrXirNominalNativeRecord *xr_xir_nominal_native_record(const XrXirTypes *types, XrXirType type);
/* A verified pool record must match the actual governed value declaration. */
XR_FUNC bool xr_xir_nominal_native_ordering(const XrXirTypes *types, XrXirType type);
XR_FUNC bool xr_xir_nominal_native_utf8_error(const XrXirNominalIdentity *identity);
/* Whether a type is the answer DECLARATION, one of XrNativeDeclarationId, to a
 * channel operation on messages of ELEMENT. Verified owned pools still require
 * the exact instantiated payload projection. */
XR_FUNC bool xr_xir_nominal_channel_result(const XrXirTypes *types, XrXirType type, uint32_t declaration,
    XrXirType element);
/* An answer of a channel whose messages are the unit value. */
XR_FUNC bool xr_xir_nominal_channel_unit(const XrXirTypes *types, XrXirType type);
/* Metadata helpers grant no executable type or source admission.
 * Outputs publish only after complete successful validation. */
XR_FUNC XrXirStatus xr_xir_compile_nominal_structure_verify(const XrXirCompileContext *compile_context, const XrXirNominalTable *table, const XrXirTypes *types);
XR_FUNC XrXirStatus xr_xir_compile_nominal_clone(const XrXirCompileContext *compile_context, const XrXirNominalTable *table, const XrXirTypes *types, XrXirNominalTable **output);
/* Projection requires a verified declaration table and owns only identities.
 * Its optional control is borrowed synchronously and never enters the result. */
XR_FUNC XrXirStatus xr_xir_compile_nominal_project(const XrXirCompileContext *compile_context, const XrXirNominalTable *table, XrCompileRequestControl *control, XrXirNominalTable **output);
XR_FUNC void xr_xir_compile_nominal_free(XrXirNominalTable *table);
#endif // XTY_NOMINAL_H
