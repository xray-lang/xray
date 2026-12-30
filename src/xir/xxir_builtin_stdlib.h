/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * xxir_builtin_stdlib.h - Private module interface generated from Checked XIR
 */
#ifndef XXIR_BUILTIN_STDLIB_H
#define XXIR_BUILTIN_STDLIB_H

#include "xxir_effects.h"
#include "xxir_source_query.h"
#include "../base/xstable_id.h"
#include "../shared/xr_param_mode.h"
#include <string.h>

/* The first module uses scalar types and Array<F64>. An array carries its
 * element type, so a producer's constructed type ordinal never crosses builds. */
typedef struct XrXirBuiltinType {
    XrXirType scalar;
    bool array;
} XrXirBuiltinType;

typedef struct XrXirBuiltinParameter {
    XrXirLiteral name;
    XrXirBuiltinType type;
    XrParamMode mode;
} XrXirBuiltinParameter;

typedef struct XrXirBuiltinFunction {
    XrXirLiteral name;
    const XrXirBuiltinParameter *parameters;
    uint32_t parameter_count;
    XrXirBuiltinType result;
    XrXirType error;
    uint32_t promises;
    bool suspends;
} XrXirBuiltinFunction;

/* This signature family has no callback parameters. Keep the suspension
 * bit, and reject a contract that would require parameter terms. */
static inline bool xr_xir_builtin_suspension(const XrXirArtifact *checked, uint32_t function, bool *suspends) {
    const XrXirEffectFacts facts = xr_xir_checked_effects_read(checked, function);
    if (facts.status != XR_XIR_OK || facts.control.suspend_conditional) return false;
    *suspends = facts.control.suspend != XR_XIR_EFFECT_NONE;
    return true;
}

typedef struct XrXirBuiltinSlot {
    XrXirLiteral name;
    XrXirType type;
    XrXirConstantKey constant_key;
} XrXirBuiltinSlot;

typedef enum XrXirBuiltinScalarAbi {
    XR_XIR_BUILTIN_F64_UNARY = 1,
    XR_XIR_BUILTIN_F64_TERNARY = 3
} XrXirBuiltinScalarAbi;

/* The producer and importer must agree on which declaration owns each
 * symbol. Two exports can share the same scalar calling convention. */
typedef struct XrXirBuiltinScalarExport {
    const char *name, *symbol;
    XrXirBuiltinScalarAbi abi;
} XrXirBuiltinScalarExport;

enum { XR_XIR_BUILTIN_MATH_EXPORT_COUNT = 2 };
static const XrXirBuiltinScalarExport xr_xir_builtin_math_exports[XR_XIR_BUILTIN_MATH_EXPORT_COUNT] = {
    {"lerp", "xray_stdlib_math_lerp", XR_XIR_BUILTIN_F64_TERNARY},
    {"abs", "xray_stdlib_math_abs", XR_XIR_BUILTIN_F64_UNARY}
};

typedef struct XrXirBuiltinScalarBinding {
    uint32_t function_row;
    XrXirBuiltinScalarAbi abi;
    const char *symbol; /* The C name of the entry, for generated code. */
    union {
        double (*unary)(double);
        double (*ternary)(double, double, double);
    } entry;
} XrXirBuiltinScalarBinding;

static inline bool xr_xir_builtin_math_export_matches(const XrXirBuiltinScalarBinding *binding,
    XrXirLiteral name) {
    if (!name.bytes || !binding->symbol) return false;
    for (uint32_t i = 0; i < XR_XIR_BUILTIN_MATH_EXPORT_COUNT; ++i) {
        const XrXirBuiltinScalarExport *spec = &xr_xir_builtin_math_exports[i];
        if (spec->abi == binding->abi && name.length == strlen(spec->name) &&
            !memcmp(name.bytes, spec->name, name.length) && !strcmp(binding->symbol, spec->symbol))
            return true;
    }
    return false;
}

/* The initializer's slot indexes and the bindings' function indexes belong
 * to this table. A consumer must prove the same module, target and ABI before
 * using a binding. The Source fingerprint covers the bytes of this module
 * alone, so both sides require xr_xir_builtin_dependencies_compiled. */
typedef struct XrXirBuiltinStdlibModule {
    XrXirLiteral canonical, logical_path;
    XrXirTarget producer_target;
    XrFingerprint source_fingerprint;
    const XrXirBuiltinFunction *functions;
    uint32_t function_count;
    const XrXirBuiltinSlot *slots;
    uint32_t slot_count;
    const XrXirInstruction *initializer;
    uint32_t initializer_count;
    XrXirType initializer_error;
    const XrXirBuiltinScalarBinding *bindings;
    uint32_t binding_count;
} XrXirBuiltinStdlibModule;

extern const XrXirBuiltinStdlibModule xray_stdlib_math_interface;

/* A module compiled into the compiler, such as the prelude that declares
 * assert, has no path in the Source snapshot. It changes only together with
 * the archive, so one module fingerprint still identifies the whole source. */
static inline bool xr_xir_builtin_dependencies_compiled(const XrXirDeclarations *declarations,
    uint32_t module, const XrXirSourceView *source) {
    const XrXirSourceModule *owner = &declarations->modules[module];
    for (uint32_t d = 0; d < owner->dependency_count; ++d) {
        if (owner->dependencies[d] >= declarations->module_count) return false;
        const XrXirSourceModule *dependency = &declarations->modules[owner->dependencies[d]];
        for (uint32_t i = 0; i < source->module_count; ++i) {
            const XrXirSourceQueryModule *unit = &source->modules[i];
            if (unit->path && unit->identity && strlen(unit->identity) == dependency->name_length &&
                !memcmp(unit->identity, dependency->name, dependency->name_length)) return false;
        }
    }
    return true;
}

#endif
