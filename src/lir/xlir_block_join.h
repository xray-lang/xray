/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_block_join.h - Blocks that only one edge enters, joined to their predecessor
 */
#ifndef XLIR_BLOCK_JOIN_H
#define XLIR_BLOCK_JOIN_H
#include "xlir.h"

/* Rebuild a finished module with two kinds of edges removed: a jump to a
 * block that nothing else enters, and the failure edge that follows a direct
 * call to a definition whose verified fact says it cannot fail. The successor
 * continues in the predecessor's block with its parameters bound to the edge
 * arguments. For a call, the status read disappears and the failure landing,
 * which that edge alone must enter, is dropped as well.
 * When no edge qualifies, nothing is built: output stays empty and the call
 * succeeds. Function ordinals and the registry are preserved; block and value
 * IDs may change. The output is verified before publication. Output must be
 * empty; failure publishes nothing and preserves input. */
XR_FUNC XrLirStatus xr_lir_block_join(const XrLirModule *input, XrLirModule **output);
#endif // XLIR_BLOCK_JOIN_H
