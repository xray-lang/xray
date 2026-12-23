/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_test_failure.h - The prelude error accepted by test entry points
 *
 * KEY CONCEPT:
 *   Only the complete exported declaration grants the test error role.
 *   A reconstructed module must establish the same fact as a source module.
 */
#ifndef XXIR_TEST_FAILURE_H
#define XXIR_TEST_FAILURE_H

#include "../types/xty_nominal.h"
#include "xxir_prelude_identity.h"
#include "../types/xty_pool.h"
#include <string.h>

#define XIR_TEST_FAILURE_NAME "TestFailure"
enum { XIR_TEST_FAILURE_FIELDS = 3 };

static inline bool xir_test_failure_literal(XrXirLiteral value, const char *expected) {
    return value.bytes && value.length == strlen(expected) && !memcmp(value.bytes, expected, value.length);
}

static inline bool xir_test_failure_declaration(const XrXirNominalDeclaration *d) {
    if (!d || d->kind != XR_XIR_NOMINAL_ENUM || d->exported != 1 || d->parameter_count ||
        d->flags || d->parent || d->native.native_id || d->variant_count != 1 || !d->variants ||
        d->field_count != XIR_TEST_FAILURE_FIELDS || !d->fields ||
        !xir_test_failure_literal(d->module, XIR_PRELUDE_CANONICAL) ||
        !xir_test_failure_literal(d->name, XIR_TEST_FAILURE_NAME)) return false;
    const XrXirNominalVariant *variant = d->variants;
    if (variant->field_begin || variant->field_count != d->field_count ||
        !xir_test_failure_literal(variant->name, "Failed")) return false;
    static const char *const names[XIR_TEST_FAILURE_FIELDS] = {"message", "line", "column"};
    for (uint32_t i = 0; i < XIR_TEST_FAILURE_FIELDS; ++i) {
        const XrXirNominalField *field = &d->fields[i];
        if (field->flags || field->type != (i ? XR_XIR_I64 : XR_XIR_STRING) ||
            !xir_test_failure_literal(field->name, names[i])) return false;
    }
    return true;
}

static inline bool xir_test_failure_type(const XrXirTypes *types, XrXirType error) {
    const XrXirTypeNode *node = xr_xir_type_node(types, error);
    const XrXirNominalTable *table = types ? types->nominals : NULL;
    return node && node->kind == XR_XIR_TYPE_NOMINAL && !node->nominal.argument_count &&
        table && table->declarations && node->nominal.declaration < table->count &&
        xir_test_failure_declaration(&table->declarations[node->nominal.declaration]);
}

#endif /* XXIR_TEST_FAILURE_H */
