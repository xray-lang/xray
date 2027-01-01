/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_lifetime.h - How long the contents of a root are kept
 *
 * KEY CONCEPT:
 *   The class of a root follows from its operation and from the signature of
 *   its function, so nothing stores it. It says how long the contents live and
 *   who can reach them. The lowering decides where they are.
 */
#ifndef XXIR_LIFETIME_H
#define XXIR_LIFETIME_H
#include "xxir_operand_roles.h"

typedef enum XrXirLifetime {
    XR_XIR_LIFETIME_ACTIVATION, /* This call. */
    XR_XIR_LIFETIME_TASK,       /* A caller or a closure of the same task, which lends them to this call. */
    XR_XIR_LIFETIME_LONG,       /* Until the last holder is gone. */
    XR_XIR_LIFETIME_STATIC,     /* Longer than any call: a module, or the script and who keeps its bindings. */
    XR_XIR_LIFETIME_UNRESOLVED  /* Not known yet. No root has this class. */
} XrXirLifetime;

/* The class of a root that an operation declares. A value is a root of its own. */
static inline XrXirLifetime xr_xir_place_lifetime(XrXirPlaceKind kind) {
    return kind == XR_XIR_PLACE_SLOT ? XR_XIR_LIFETIME_STATIC :
        kind == XR_XIR_PLACE_OBJECT ? XR_XIR_LIFETIME_LONG : XR_XIR_LIFETIME_ACTIVATION;
}
/* A binding that a closure captures is reached through a Cell, and a closure
 * that holds a Cell stays with its task. A `ref` parameter is a Cell too. */
static inline XrXirLifetime xr_xir_root_lifetime(const XrXirTypes *types, const XrXirFunction *function, uint32_t root) {
    return xr_xir_is_cell_root(types, function, root) ? XR_XIR_LIFETIME_TASK :
        xr_xir_place_lifetime(xr_xir_place_kind(function, root));
}
/* The root of the path that PLACE names. */
static inline uint32_t xr_xir_path_root(const XrXirFunction *function, uint32_t place) {
    for (uint32_t steps = 0; steps < function->instruction_count; ++steps) {
        XrXirPlaceKind kind = xr_xir_place_kind(function, place);
        if (!xr_xir_place_is_projection(kind)) break;
        place = function->instructions[place - function->parameter_count].args[0];
    }
    return place;
}
#endif // XXIR_LIFETIME_H
