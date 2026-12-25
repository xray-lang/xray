/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_task_failures.h - The prelude error that an isolated scope throws
 *
 * KEY CONCEPT:
 *   Only the two complete declarations of the prelude have this role. The
 *   scope fills in a value of them, so their fields are part of its contract.
 */
#ifndef XXIR_TASK_FAILURES_H
#define XXIR_TASK_FAILURES_H

#include "../types/xty_nominal.h"
#include "../types/xty_pool.h"
#include "xxir_prelude_identity.h"
#include <string.h>

#define XIR_TASK_FAILURE_NAME "TaskFailure"
#define XIR_TASK_FAILURES_NAME "TaskFailures"

static inline bool xir_task_failures_text(XrXirLiteral value, const char *expected) {
    return value.bytes && value.length == strlen(expected) && !memcmp(value.bytes, expected, value.length);
}

/* A type of the prelude with one parameter, which is an error. */
static inline bool xir_task_failures_head(const XrXirNominalDeclaration *d, uint32_t kind, const char *name) {
    return d->kind == kind && d->exported == 1 && !d->flags && !d->parent && !d->native.native_id &&
        d->parameter_count == 1 && d->constraints && d->constraints[0].markers == XR_XIR_CONSTRAINT_ERROR &&
        !d->constraints[0].interface_count && d->fields && xir_task_failures_text(d->module, XIR_PRELUDE_CANONICAL) &&
        xir_task_failures_text(d->name, name);
}

static inline bool xir_task_failures_field(const XrXirNominalField *field, const char *name, XrXirType type,
    uint32_t flags) {
    return field->flags == flags && field->type == type && xir_task_failures_text(field->name, name);
}

/* `struct TaskFailure<E: Error> { name: string  position: i64  error: E }` */
static inline bool xir_task_failure_declaration(const XrXirNominalDeclaration *d) {
    return xir_task_failures_head(d, XR_XIR_NOMINAL_STRUCT, XIR_TASK_FAILURE_NAME) && !d->variant_count &&
        d->field_count == 3 && xir_task_failures_field(&d->fields[0], "name", XR_XIR_STRING, XR_XIR_FIELD_MUTABLE) &&
        xir_task_failures_field(&d->fields[1], "position", XR_XIR_I64, XR_XIR_FIELD_MUTABLE) &&
        xir_task_failures_field(&d->fields[2], "error", (XrXirType)XR_XIR_TYPE_PARAMETER_BASE,
            XR_XIR_FIELD_MUTABLE);
}

/* `enum TaskFailures<E: Error> { Failed { errors: Array<TaskFailure<E>> } }` */
static inline bool xir_task_failures_declaration(const XrXirTypes *types, const XrXirNominalDeclaration *d) {
    if (!xir_task_failures_head(d, XR_XIR_NOMINAL_ENUM, XIR_TASK_FAILURES_NAME) || d->field_count != 1 ||
        d->variant_count != 1 || !d->variants || d->variants[0].field_begin || d->variants[0].field_count != 1 ||
        !xir_task_failures_text(d->variants[0].name, "Failed") ||
        !xir_task_failures_field(&d->fields[0], "errors", d->fields[0].type, 0)) return false;
    const XrXirNominalTable *table = types->nominals;
    const XrXirTypeNode *row = xr_xir_type_node(types, xr_xir_array_element(types, d->fields[0].type));
    return row && row->kind == XR_XIR_TYPE_NOMINAL && row->nominal.declaration < table->count &&
        row->nominal.argument_count == 1 && row->nominal.arguments[0] == (XrXirType)XR_XIR_TYPE_PARAMETER_BASE &&
        xir_task_failure_declaration(&table->declarations[row->nominal.declaration]);
}

/* E of `TaskFailures<E>`, and UNIT for every other type. */
static inline XrXirType xir_task_failures_error(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    const XrXirNominalTable *table = types ? types->nominals : NULL;
    return node && node->kind == XR_XIR_TYPE_NOMINAL && node->nominal.argument_count == 1 && table &&
        table->declarations && node->nominal.declaration < table->count &&
        xir_task_failures_declaration(types, &table->declarations[node->nominal.declaration]) ?
        node->nominal.arguments[0] : XR_XIR_UNIT;
}

#endif /* XXIR_TASK_FAILURES_H */
