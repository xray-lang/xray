/* Copyright (c) 2027 Xray contributors. MIT License.
 * The declaration authorized to receive a literal nanosecond count. */
#ifndef XXIR_DURATION_LITERAL_H
#define XXIR_DURATION_LITERAL_H

#include "xxir_path_prelude.h"
#include "../types/xty_description.h"

static inline bool xir_duration_declaration(const XrXirTypeDescription *type) {
    if (type->kind != XR_XIR_TYPE_NOMINAL || type->nominal_kind != XR_XIR_NOMINAL_STRUCT ||
        type->field_count != 1 || type->instance->argument_count ||
        !xir_path_prelude_literal(type->name, "Duration")) return false;
    char logical[64], canonical[160];
    if (!xir_library_coordinates(xir_prelude_declaration_module("Duration"), logical, canonical) ||
        !xir_path_prelude_literal(type->module, canonical)) return false;
    if (type->definition) {
        const XrXirNominalDeclaration *d = type->definition;
        return d->exported && !d->parameter_count && !d->native.native_id &&
            (d->flags & XR_XIR_NOMINAL_MODULE_LITERAL) && d->fields &&
            !d->fields[0].flags && d->fields[0].type == XR_XIR_I64 &&
            xir_path_prelude_literal(d->fields[0].name, "nanos");
    }
    const XrXirNominalIdentity *d = type->identity;
    return d && d->exported && !d->arity && !d->native.native_id &&
        (d->flags & XR_XIR_NOMINAL_MODULE_LITERAL) && d->fields && !d->fields[0].flags &&
        xir_path_prelude_literal(d->fields[0].name, "nanos");
}
#endif
