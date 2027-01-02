/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Licensed under the MIT License
 *
 * xhir_outline.h - Declarations imported from a checked module
 */
#ifndef XHIR_OUTLINE_H
#define XHIR_OUTLINE_H

#include "../types/xty_declarations.h"

/* ---- A module without source ----
 * Only what it declares is known. Its rows name types and declarations by the
 * numbers of `types`, which several modules can share. A type parameter has the
 * number it has where it is declared, those of its owner first. */
typedef struct XrHirOutlineParameter {
    XrXirLiteral name; /* empty when a call cannot name it */
    XrXirType type;    /* the array of a rest parameter, the value of a ref one */
    uint8_t mode;      /* XrParamMode */
    bool optional, escaping;
} XrHirOutlineParameter;

typedef struct XrHirOutlineFunction {
    XrXirLiteral name;
    uint32_t nominal_owner, interface_owner; /* one-based; both zero for a function */
    uint32_t flags;           /* XR_HIR_DEF_* */
    bool constructor;
    bool receives;            /* runs on an object */
    bool rest;                /* the last parameter takes what is left */
    uint8_t receiver;         /* XrParamMode of the object */
    uint8_t operator_code;    /* one plus XrHirOperator for a declared operator */
    uint32_t outline_function; /* one-based operator function when there is no syntax */
    uint32_t type_parameters; /* its own */
    const XrXirConstraint *constraints; /* of these; optional */
    const XrXirConstraint *conditions; /* what it asks of the type parameters of its owner; optional */
    const XrHirOutlineParameter *parameters;
    uint32_t parameter_count;
    XrXirType result, error;
} XrHirOutlineFunction;

typedef struct XrHirOutlineValue {
    XrXirLiteral name;
    XrXirType type;
} XrHirOutlineValue;

typedef struct XrHirOutline {
    const XrXirTypes *types;
    XrXirLiteral module; /* the name its declarations carry in `types` */
    const XrXirImplementationTable *implementations;
    const XrHirOutlineFunction *functions; uint32_t function_count;
    const XrHirOutlineValue *values; uint32_t value_count; /* exported constants */
    const uint32_t *const *defaults; /* of each nominal type, whether its fields have one; both may be NULL */
} XrHirOutline;

#endif
