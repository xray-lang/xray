/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_fail_prune.c - Failure edges of calls that cannot fail, removed
 *
 * KEY CONCEPT:
 *   Lowering ends a block after every direct call that might fail, because a
 *   callee's failure fact is only known once the module is finished. A call
 *   whose callee then cannot fail has an edge no execution takes. Joining its
 *   block with the normal successor restores the single block the call was
 *   lowered from, so block-local passes such as owner elision see the copies
 *   and drops that the split separated. The status read that opens the
 *   handler of an INVOKE whose callee cannot fail always reads a business
 *   error, so that handler joins its continuation the same way.
 */
#include "xlir_fail_prune.h"
#include "xlir_rebuild_internal.h"
#include "xlir_internal.h"
#include "base/xmalloc.h"
#include <string.h>

typedef struct {
    uint8_t *fuse;  // one-based blocks whose FAIL_BR is replaced by its normal successor
    uint8_t *drop;  // one-based blocks no longer emitted on their own
} Prune;

static void prune_end(void *context) {
    Prune *c = context;
    xr_free(c->fuse); xr_free(c->drop);
    *c = (Prune){0};
}
static XrLirInstructionView prune_view(const XrLirModule *m, XrLirBlock block, uint32_t ordinal) {
    XrLirInstructionView view;
    xr_lir_instruction_view(m, block, ordinal, &view);
    return view;
}
/* Marks the fused blocks and the blocks they absorb or drop; returns how many
 * blocks fuse. */
static XrLirStatus prune_scan(Prune *c, const XrLirModule *input, XrLirFunction function, uint32_t *fused) {
    XrLirFunctionView view;
    xr_lir_function_view(input, function, &view);
    size_t count = (size_t)view.block_count + 1;
    c->fuse = xr_calloc(count, sizeof(*c->fuse));
    c->drop = xr_calloc(count, sizeof(*c->drop));
    /* entries[count], invoked[count]: the direct callee whose error edge enters a block */
    uint32_t *entries = xr_calloc(count * 2, sizeof(*entries));
    if (!c->fuse || !c->drop || !entries) { xr_free(entries); return XR_LIR_OUT_OF_MEMORY; }
    uint32_t *invoked = entries + count;
    for (uint32_t b = 1; b <= view.block_count; ++b) {
        XrLirBlock block = {input, function.id, b};
        XrLirBlockView body;
        xr_lir_block_view(input, block, &body);
        XrLirInstructionView term = prune_view(input, block, body.instruction_count - 1);
        for (uint32_t e = 0; e < term.edge_count; ++e) ++entries[term.edges[e].target];
        if (term.op == XR_LIR_INVOKE && term.edge_count == 2) invoked[term.edges[1].target] = term.callee;
    }
    ++entries[view.entry];
    for (uint32_t b = 1; b <= view.block_count; ++b) {
        XrLirBlock block = {input, function.id, b};
        XrLirBlockView body;
        xr_lir_block_view(input, block, &body);
        if (body.instruction_count < 2) continue;
        XrLirInstructionView term = prune_view(input, block, body.instruction_count - 1);
        XrLirInstructionView status = prune_view(input, block, body.instruction_count - 2);
        if (term.op != XR_LIR_FAIL_BR || term.edge_count != 2 || status.op != XR_LIR_FAIL_STATUS) continue;
        uint32_t target = 0;
        if (body.instruction_count == 2) target = entries[b] == 1 ? invoked[b] : 0;
        else {
            XrLirInstructionView point = prune_view(input, block, body.instruction_count - 3);
            if (point.op == XR_LIR_CALL) target = point.callee;
        }
        XrLirFunctionView callee;
        if (!target || xr_lir_function_view(input, (XrLirFunction){input, target}, &callee) != XR_LIR_OK ||
            callee.kind != XR_LIR_FUNCTION_DEFINITION || callee.may_suspend) continue;
        uint32_t next = term.edges[0].target, landing = term.edges[1].target;
        if (next == landing || next == b || entries[next] != 1 || entries[landing] != 1) continue;
        c->fuse[b] = c->drop[next] = c->drop[landing] = 1;
        ++*fused;
    }
    /* A landing can lead to blocks nothing else reaches; they go with it. A
     * fused block continues with its normal successor's code. */
    if (*fused) {
        uint8_t *reached = (uint8_t *)entries;
        memset(reached, 0, count);
        uint32_t *stack = entries + count, depth = 0;
        stack[depth++] = view.entry;
        reached[view.entry] = 1;
        while (depth) {
            uint32_t b = stack[--depth];
            XrLirBlock block = {input, function.id, b};
            XrLirBlockView body;
            xr_lir_block_view(input, block, &body);
            XrLirInstructionView term = prune_view(input, block, body.instruction_count - 1);
            uint32_t edges = c->fuse[b] ? 1u : term.edge_count;
            for (uint32_t e = 0; e < edges; ++e) {
                uint32_t target = term.edges[e].target;
                if (reached[target]) continue;
                reached[target] = 1;
                stack[depth++] = target;
            }
        }
        for (uint32_t b = 1; b <= view.block_count; ++b)
            if (!reached[b]) c->drop[b] = 1;
    }
    xr_free(entries);
    return XR_LIR_OK;
}
static XrLirStatus prune_begin(void *context, const XrLirModule *input, XrLirFunction function) {
    uint32_t fused = 0;
    return prune_scan(context, input, function, &fused);
}
static bool prune_keep(void *context, uint32_t block) {
    return !((Prune *)context)->drop[block];
}
static void prune_project(void *context, uint32_t block, uint32_t ordinal, XrLirInstructionView *v) {
    (void)ordinal;
    if (v->op == XR_LIR_FAIL_STATUS && ((Prune *)context)->fuse[block]) v->op = XR_LIR_OP_INVALID;
}
static bool prune_fuse(void *context, uint32_t block) {
    return ((Prune *)context)->fuse[block] != 0;
}

XR_FUNC XrLirStatus xr_lir_fail_prune(const XrLirModule *input, XrLirModule **output) {
    if (!output || *output || !xr_lir_module_is_readable(input)) return XR_LIR_INVALID_ARGUMENT;
    Prune c = {0};
    uint32_t fused = 0;
    for (uint32_t f = 0; f < xr_lir_function_count(input) && !fused; ++f) {
        XrLirFunction function;
        xr_lir_function_at(input, f, &function);
        const XrLirFunctionData *data = &input->functions[f];
        if (data->kind != XR_LIR_FUNCTION_DEFINITION || data->has_cleanups || data->cleanup_owner ||
            data->strict_utf8 || data->test_error_boundary) continue;
        XrLirStatus status = prune_scan(&c, input, function, &fused);
        prune_end(&c);
        if (status != XR_LIR_OK) return status;
    }
    if (!fused) return XR_LIR_OK;
    const XrLirCopyPlan plan = {&c, prune_begin, prune_keep, prune_project, prune_end, NULL, NULL, prune_fuse, NULL, NULL};
    return xr_lir_internal_copy(input, output, &plan);
}
