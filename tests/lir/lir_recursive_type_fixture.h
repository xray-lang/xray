/*
 * lir_recursive_type_fixture.h - Named structs and enums with Arrays of themselves
 *
 * KEY CONCEPT:
 *   An Array field without an element is an Array of the type itself. The
 *   builder declares the type, names it in those fields and defines it.
 */
#ifndef LIR_RECURSIVE_TYPE_FIXTURE_H
#define LIR_RECURSIVE_TYPE_FIXTURE_H

#include "lir/xlir_internal.h"

static XrLirStatus recursive_array_type(XrLirModule *module, const XrLirRecordIdentity *identity,
    XrLirRecordField *fields, uint32_t field_count, const XrLirSumVariant *variants, uint32_t variant_count,
    XrLirType *output) {
    XrLirStatus status = xr_lir_internal_declare_recursive_type(module, identity, fields, field_count,
        variants, variant_count, output);
    if (status == XR_LIR_OK) status = xr_lir_require_inline_array_element(module, *output);
    if (status != XR_LIR_OK) return status;
    for (uint32_t f = 0; f < field_count; ++f)
        if (fields[f].type == XR_LIR_ARRAY && !fields[f].array_element) fields[f].array_element = *output;
    return xr_lir_internal_define_recursive_type(module, *output, fields);
}

#endif /* LIR_RECURSIVE_TYPE_FIXTURE_H */
