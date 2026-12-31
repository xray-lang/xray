/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_input_internal.h - Complete synchronous effect input
 *
 * KEY CONCEPT:
 *   Physical source and immutable construction facts use the same original
 *   coordinates. A request control is borrowed only for the receiving call.
 */
#ifndef XXIR_EFFECT_INPUT_INTERNAL_H
#define XXIR_EFFECT_INPUT_INTERNAL_H
#include "xxir_construction.h"

typedef struct XirEffectInput {
    const XrXirModule *module;
    const XrXirConstruction *construction;
    XrCompileRequestControl *control;
} XirEffectInput;

/* Follows a place, Cell or view back through projections to the mutable module
 * binding whose storage it denotes. A class field step ends the walk: an object
 * is reached by identity, never by the binding's name. */
XR_FUNC bool xir_module_slot_root(const XrXirModule *module, const XrXirFunction *body, uint32_t value,
    uint32_t *slot);

/* The binding or the parameter that the place or the view VALUE is a part of,
 * and UINT32_MAX when it is a part of an object or of a value. */
XR_FUNC uint32_t xir_storage_root(const XrXirTypes *types, const XrXirFunction *body, uint32_t value);

/* Packed identities of class fields stay below ANY; ANY stands for every field
 * and NONE for no field at all. */
#define XIR_CLASS_FIELD_ANY (UINT32_MAX - 1u)
#define XIR_CLASS_FIELD_BITS 12u
#define XIR_CLASS_FIELD_NONE UINT32_MAX
/* One field has one identity, whichever class of its hierarchy reaches it. */
XR_FUNC uint32_t xir_class_field_identity(const XrXirTypes *types, XrXirType container, uint32_t ordinal);
/* The class field an instruction reads, writes or projects, if any. */
XR_FUNC bool xir_class_field_access(const XrXirTypes *types, const XrXirFunction *body,
    const XrXirInstruction *op, uint32_t *field);
/* The class field whose storage a place or a view denotes, if any. */
XR_FUNC bool xir_class_field_root(const XrXirTypes *types, const XrXirFunction *body, uint32_t value,
    uint32_t *field);

#endif // XXIR_EFFECT_INPUT_INTERNAL_H
