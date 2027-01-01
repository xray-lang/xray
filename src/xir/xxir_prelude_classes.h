/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_prelude_classes.h - The prelude classes that the compiler acts on
 *
 * KEY CONCEPT:
 *   Each is a final Sendable class with one private field. Its complete
 *   declaration in the canonical prelude identifies it, never its name alone.
 */
#ifndef XXIR_PRELUDE_CLASSES_H
#define XXIR_PRELUDE_CLASSES_H
#include "../types/xty_pool.h"
#include "../types/xty_nominal.h"
#include <string.h>
#include "xxir_prelude_identity.h"
/* MARKERS bound the one type parameter of the class, whose field has that type.
 * Without markers the class has no parameter, and its field is an i64. */
typedef struct XirPreludeClass {
    const char *name;
    uint32_t markers;
} XirPreludeClass;
static const XirPreludeClass xir_context_key_class = {"ContextKey", XR_XIR_CONSTRAINT_SENDABLE | XR_XIR_CONSTRAINT_COPYABLE};
static const XirPreludeClass xir_context_class = {"Context", 0};
static const XirPreludeClass xir_weak_class = {"Weak", XR_XIR_CONSTRAINT_CLASS};

static inline bool xir_prelude_class_named(const XirPreludeClass *expected, uint32_t kind, uint32_t flags,
    bool exported, XrXirLiteral module, XrXirLiteral name) {
    return kind == XR_XIR_NOMINAL_CLASS && flags == XR_XIR_NOMINAL_SENDABLE && exported && module.bytes && name.bytes &&
        module.length == sizeof(XIR_PRELUDE_CANONICAL) - 1 && !memcmp(module.bytes, XIR_PRELUDE_CANONICAL, module.length) &&
        name.length == strlen(expected->name) && !memcmp(name.bytes, expected->name, name.length);
}
static inline bool xir_prelude_class_declared(const XrXirNominalDeclaration *d, const XirPreludeClass *expected) {
    const uint32_t arity = expected->markers ? 1 : 0;
    return xir_prelude_class_named(expected, d->kind, d->flags, d->exported, d->module, d->name) &&
        d->parameter_count == arity && d->field_count == 1 && d->fields && d->fields[0].flags == XR_XIR_FIELD_PRIVATE &&
        d->fields[0].type == (arity ? (XrXirType)XR_XIR_TYPE_PARAMETER_BASE : XR_XIR_I64) &&
        (!arity || (d->constraints && d->constraints[0].markers == expected->markers && !d->constraints[0].interface_count));
}
static inline bool xir_prelude_class_type(const XrXirTypes *types, XrXirType input, const XirPreludeClass *expected) {
    const XrXirTypeNode *node = xr_xir_type_node(types, input);
    const XrXirNominalTable *table = types ? types->nominals : NULL;
    const uint32_t arity = expected->markers ? 1 : 0;
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || node->nominal.argument_count != arity ||
        (arity && !node->nominal.arguments) || !table || node->nominal.declaration >= table->count) return false;
    if (node->nominal.field_count && (node->nominal.field_count != 1 || !node->nominal.fields ||
        node->nominal.fields[0] != (arity ? node->nominal.arguments[0] : XR_XIR_I64))) return false;
    if (table->declarations) return xir_prelude_class_declared(&table->declarations[node->nominal.declaration], expected);
    const XrXirNominalIdentity *id = table->identities ? &table->identities[node->nominal.declaration] : NULL;
    return id && xir_prelude_class_named(expected, id->kind, id->flags, id->exported, id->module, id->name) &&
        id->arity == arity && id->field_count == 1 && id->fields && id->fields[0].flags == XR_XIR_FIELD_PRIVATE;
}
/* Selects one task-local binding; its field is the value without one. */
static inline bool xir_task_local_key_type(const XrXirTypes *types, XrXirType input) {
    return xir_prelude_class_type(types, input, &xir_context_key_class);
}
/* Owns a snapshot of the bindings of a task. */
static inline bool xir_context_type(const XrXirTypes *types, XrXirType input) {
    return xir_prelude_class_type(types, input, &xir_context_class);
}
/* Names an object without keeping it alive. Only the prelude reads its field,
 * and it is Sendable exactly when the class of the object is. */
static inline bool xir_weak_type(const XrXirTypes *types, XrXirType input) {
    return xir_prelude_class_type(types, input, &xir_weak_class);
}
#endif // XXIR_PRELUDE_CLASSES_H
