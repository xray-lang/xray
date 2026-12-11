/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_fail_prune.h - Failure edges of calls that cannot fail, removed
 */
#ifndef XLIR_FAIL_PRUNE_H
#define XLIR_FAIL_PRUNE_H
#include "xlir.h"

/* Rebuild a finished module without the failure edges that follow direct
 * calls to definitions whose verified fact says they cannot fail. The status
 * read disappears, the normal successor continues in the call's block with
 * its parameters bound to the edge arguments, and the failure landing is
 * dropped. Only successors and landings that the edge alone enters qualify.
 * When no edge qualifies, nothing is built: output stays empty and the call
 * succeeds. Function ordinals and the registry are preserved; block and value
 * IDs may change. The output is verified before publication. Output must be
 * empty; failure publishes nothing and preserves input. */
XR_FUNC XrLirStatus xr_lir_fail_prune(const XrLirModule *input, XrLirModule **output);
#endif // XLIR_FAIL_PRUNE_H
