/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_drain.h - Loops that only end when a channel is closed
 *
 * KEY CONCEPT:
 *   `for (x in rx)` ends when a sender of the channel was closed or the last
 *   one is gone. A task that starts it with a sender of its own waits for
 *   itself. Two proofs are accepted, both in the function with the sender: it
 *   gave every sender away or released it, or it closed one on every way to
 *   the loop. What an object, a module variable or another function keeps is
 *   not seen here; such a program reports the deadlock when it runs.
 */
#ifndef XXIR_DRAIN_H
#define XXIR_DRAIN_H
#include "xxir.h"
#include "../types/xcompile_memory.h"

/* The parameters of each function whose channel has to be closed before a call
 * of the function can return. Both are NULL if there is none in the module. */
typedef struct XirDrains {
    uint32_t *first; /* For each function, its first row of PARAMETERS. */
    uint8_t *parameters;
} XirDrains;

XR_FUNC XrXirStatus xir_compile_drains_find(const XrXirCompileContext *context, const XrXirModule *module,
    XrCompileRequestControl *control, XirDrains *output);
XR_FUNC void xir_compile_drains_free(XirDrains *drains);
static inline bool xir_drains_parameter(const XirDrains *drains, uint32_t function, uint32_t parameter) {
    return drains->first && drains->parameters[drains->first[function] + parameter];
}
/* Names the first such loop, or call of such a function, that starts while the
 * function still has a sender of the channel. The related instruction made the
 * value that has it. */
XR_FUNC XrXirStatus xir_compile_drains_check(const XrXirCompileContext *context, const XrXirModule *module,
    XrCompileRequestControl *control, XrXirDiagnostic *diagnostic);

#endif // XXIR_DRAIN_H
