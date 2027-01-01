/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_declarations_fixture.h - Check declarations whose functions are empty
 */
#ifndef XIR_DECLARATIONS_FIXTURE_H
#define XIR_DECLARATIONS_FIXTURE_H
#include "xir/xxir_internal.h"
#include <stdlib.h>

static inline XrXirStatus xir_fixture_declarations_verify(const XrXirCompileContext *context,
    const XrXirDeclarations *declarations, const XrXirTypes *types, uint32_t count,
    XrXirLinkageKind kind, XrCompileRequestControl *control) {
    XrXirFunction *bodies = calloc(count ? count : 1, sizeof(*bodies));
    if (!bodies) return XR_XIR_OUT_OF_MEMORY;
    const XrXirModule module = {.stage = XR_XIR_BUILT, .functions = bodies, .function_count = count,
        .declarations = declarations, .types = types, .linkage_kind = kind};
    const XrXirStatus status = xir_module_declarations_verify(context, &module, control);
    free(bodies);
    return status;
}
#endif // XIR_DECLARATIONS_FIXTURE_H
