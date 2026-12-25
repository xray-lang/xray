/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_inline_bytes.c - What a copy of a value costs, by the rules of the language
 *
 * KEY CONCEPT:
 *   The bytes of the value itself are counted. What it refers to stays where it
 *   is when the value is copied, however long it is.
 */
#include "xty_inline_bytes.h"
#include "xty_nominal.h"
#include "xty_pool.h"

#define INLINE_REFERENCE_BYTES 8u
#define INLINE_TAG_BYTES 1u
/* Structs that hold each other twice reach their parts along many paths. */
#define INLINE_VISITS 65536u

static uint32_t inline_sum(uint32_t left, uint32_t right) {
    return left > UINT32_MAX - right ? UINT32_MAX : left + right;
}

static uint32_t inline_scalar(XrXirType type) {
    switch (type) {
    case XR_XIR_UNIT: case XR_XIR_NEVER:
        return 0;
    case XR_XIR_BOOL: case XR_XIR_I8: case XR_XIR_U8:
        return 1;
    case XR_XIR_I16: case XR_XIR_U16:
        return 2;
    case XR_XIR_I32: case XR_XIR_U32: case XR_XIR_F32: case XR_XIR_RUNE:
        return 4;
    default:
        return xr_xir_type_is_parameter(type) ? 0 : INLINE_REFERENCE_BYTES;
    }
}

static uint32_t inline_bytes(const XrXirTypes *types, XrXirType type, uint32_t *visits);

static uint32_t inline_fields(const XrXirTypes *types, const XrXirType *fields, uint32_t count, uint32_t *visits) {
    uint32_t bytes = 0;
    for (uint32_t f = 0; f < count && bytes != UINT32_MAX; ++f)
        bytes = inline_sum(bytes, inline_bytes(types, fields[f], visits));
    return bytes;
}

static uint32_t inline_nominal(const XrXirTypes *types, const XrXirNominalType *value, uint32_t *visits) {
    /* A pool has the declarations until it is sealed, and then what they say. */
    const XrXirNominalTable *table = types->nominals;
    const XrXirNominalDeclaration *open = table && table->declarations ? &table->declarations[value->declaration] : NULL;
    const XrXirNominalIdentity *sealed = table && table->identities ? &table->identities[value->declaration] : NULL;
    if (!open && !sealed)
        return INLINE_REFERENCE_BYTES;
    const uint32_t kind = open ? open->kind : sealed->kind;
    if (kind == XR_XIR_NOMINAL_CLASS)
        return INLINE_REFERENCE_BYTES;
    /* A type that applies itself to an ever longer argument never gets its fields. */
    if (value->field_count != (open ? open->field_count : sealed->field_count))
        return UINT32_MAX;
    if (kind == XR_XIR_NOMINAL_ENUM) {
        const XrXirNominalVariant *variants = open ? open->variants : sealed->variants;
        const uint32_t count = open ? open->variant_count : sealed->variant_count;
        uint32_t largest = 0;
        for (uint32_t v = 0; v < count; ++v) {
            const XrXirNominalVariant *variant = &variants[v];
            const uint32_t bytes = variant->field_count ?
                inline_fields(types, value->fields + variant->field_begin, variant->field_count, visits) : 0;
            largest = bytes > largest ? bytes : largest;
        }
        return inline_sum(largest, INLINE_TAG_BYTES);
    }
    const uint32_t bytes = inline_fields(types, value->fields, value->field_count, visits);
    const uint32_t alignment = xr_xir_nominal_alignment(open ? open->flags : sealed->flags);
    const uint32_t over = alignment ? bytes % alignment : 0;
    return over ? inline_sum(bytes, alignment - over) : bytes;
}

static uint32_t inline_bytes(const XrXirTypes *types, XrXirType type, uint32_t *visits) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node)
        return inline_scalar(type);
    if (!*visits)
        return UINT32_MAX;
    --*visits;
    uint32_t bytes = 0;
    switch (node->kind) {
    case XR_XIR_TYPE_FIXED_ARRAY:
        bytes = inline_bytes(types, node->element, visits);
        return bytes && node->parameter_count > UINT32_MAX / bytes ? UINT32_MAX : bytes * node->parameter_count;
    case XR_XIR_TYPE_NULLABLE:
        return inline_sum(inline_bytes(types, node->element, visits), INLINE_TAG_BYTES);
    case XR_XIR_TYPE_TUPLE:
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            bytes = inline_sum(bytes, inline_bytes(types, node->parameters[p].type, visits));
        return bytes;
    case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t p = 0; p < node->parameter_count; ++p) {
            const uint32_t member = inline_bytes(types, node->parameters[p].type, visits);
            bytes = member > bytes ? member : bytes;
        }
        return inline_sum(bytes, INLINE_TAG_BYTES);
    case XR_XIR_TYPE_NOMINAL:
        return inline_nominal(types, &node->nominal, visits);
    default:
        return INLINE_REFERENCE_BYTES;
    }
}

XR_FUNC uint32_t xr_xir_type_inline_bytes(const XrXirTypes *types, XrXirType type) {
    uint32_t visits = INLINE_VISITS;
    return inline_bytes(types, type, &visits);
}
