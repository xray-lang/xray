/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_block_join.c - Blocks that only one edge enters, joined to their predecessor
 *
 * KEY CONCEPT:
 *   Every exit of a scope with a cleanup copies that cleanup as blocks of its
 *   own, and an inlined body starts and ends blocks as well. A block entered
 *   by one jump alone is a continuation of its predecessor: joined, its
 *   values stop travelling through block parameters, which would move every
 *   owner from one home to the next.
 *
 *   Lowering also ends a block after every direct call that might fail, because a
 *   callee's failure fact is only known once the module is finished. A call
 *   whose callee then cannot fail has an edge no execution takes. Joining its
 *   block with the normal successor restores the single block the call was
 *   lowered from, so block-local passes such as owner elision see the copies
 *   and drops that the split separated. The status read that opens the
 *   handler of an INVOKE whose callee cannot fail always reads a business
 *   error, so that handler joins its continuation the same way.
 */
#include "xlir_block_join.h"
#include "xlir_rebuild_internal.h"
#include "xlir_internal.h"
#include "base/xmalloc.h"
#include <string.h>

typedef struct {
    uint8_t *fuse;  // one-based blocks that continue with their first successor
    uint8_t *drop;  // one-based blocks no longer emitted on their own
} Join;

static void join_end(void *context) {
    Join *c = context;
    xr_free(c->fuse); xr_free(c->drop);
    *c = (Join){0};
}
static XrLirInstructionView join_view(const XrLirModule *m, XrLirBlock block, uint32_t ordinal) {
    XrLirInstructionView view;
    xr_lir_instruction_view(m, block, ordinal, &view);
    return view;
}
/* A block that reports an error as fatal takes that error as its first
 * parameter; verification follows it back to the operation that delivered it. */
static bool join_reports_error(const XrLirModule *m, XrLirFunction function, uint32_t id) {
    XrLirBlock block = {m, function.id, id};
    XrLirBlockView body;
    xr_lir_block_view(m, block, &body);
    const XrLirInstructionView end = join_view(m, block, body.instruction_count - 1);
    return end.operand_count && (end.op == XR_LIR_PANIC_ERROR || end.op == XR_LIR_UNCAUGHT_ERROR);
}
/* Marks the fused blocks and the blocks they absorb or drop; returns how many
 * blocks fuse. */
static XrLirStatus join_scan(Join *c, const XrLirModule *input, XrLirFunction function, uint32_t *fused) {
    XrLirFunctionView view;
    xr_lir_function_view(input, function, &view);
    size_t count = (size_t)view.block_count + 1;
    c->fuse = xr_calloc(count, sizeof(*c->fuse));
    c->drop = xr_calloc(count, sizeof(*c->drop));
    /* entries[count], invoked[count]: the direct callee whose error edge enters a block */
    uint32_t *entries = xr_calloc(count * 2, sizeof(*entries));
    if (!c->fuse || !c->drop || !entries) { xr_free(entries); return XR_LIR_OUT_OF_MEMORY; }
    uint32_t *invoked = entries + count;
    /* The program entry has a fixed shape of one invocation per block. */
    bool startup = function.id == input->startup_entry;
    for (uint32_t b = 1; b <= view.block_count; ++b) {
        XrLirBlock block = {input, function.id, b};
        XrLirBlockView body;
        xr_lir_block_view(input, block, &body);
        XrLirInstructionView term = join_view(input, block, body.instruction_count - 1);
        for (uint32_t e = 0; e < term.edge_count; ++e) ++entries[term.edges[e].target];
        if (term.op == XR_LIR_INVOKE && term.edge_count == 2) invoked[term.edges[1].target] = term.callee;
    }
    ++entries[view.entry];
    for (uint32_t b = 1; b <= view.block_count; ++b) {
        XrLirBlock block = {input, function.id, b};
        XrLirBlockView body;
        xr_lir_block_view(input, block, &body);
        XrLirInstructionView term = join_view(input, block, body.instruction_count - 1);
        if (term.op == XR_LIR_BR) {
            uint32_t next = term.edges[0].target;
            if (startup || next == b || entries[next] != 1 || join_reports_error(input, function, next)) continue;
            c->fuse[b] = c->drop[next] = 1;
            ++*fused;
            continue;
        }
        if (body.instruction_count < 2) continue;
        XrLirInstructionView status = join_view(input, block, body.instruction_count - 2);
        if (term.op != XR_LIR_FAIL_BR || term.edge_count != 2 || status.op != XR_LIR_FAIL_STATUS) continue;
        uint32_t target = 0;
        if (body.instruction_count == 2) target = entries[b] == 1 ? invoked[b] : 0;
        else {
            XrLirInstructionView point = join_view(input, block, body.instruction_count - 3);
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
            XrLirInstructionView term = join_view(input, block, body.instruction_count - 1);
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
static XrLirStatus join_begin(void *context, const XrLirModule *input, XrLirFunction function) {
    uint32_t fused = 0;
    return join_scan(context, input, function, &fused);
}
static bool join_keep(void *context, uint32_t block) {
    return !((Join *)context)->drop[block];
}
static void join_project(void *context, uint32_t block, uint32_t ordinal, XrLirInstructionView *v) {
    (void)ordinal;
    if (v->op == XR_LIR_FAIL_STATUS && ((Join *)context)->fuse[block]) v->op = XR_LIR_OP_INVALID;
}
static bool join_fuse(void *context, uint32_t block) {
    return ((Join *)context)->fuse[block] != 0;
}

XR_FUNC XrLirStatus xr_lir_block_join(const XrLirModule *input, XrLirModule **output) {
    if (!output || *output || !xr_lir_module_is_readable(input)) return XR_LIR_INVALID_ARGUMENT;
    Join c = {0};
    uint32_t fused = 0;
    for (uint32_t f = 0; f < xr_lir_function_count(input) && !fused; ++f) {
        XrLirFunction function;
        xr_lir_function_at(input, f, &function);
        const XrLirFunctionData *data = &input->functions[f];
        if (data->kind != XR_LIR_FUNCTION_DEFINITION || data->test_error_boundary) continue;
        XrLirStatus status = join_scan(&c, input, function, &fused);
        join_end(&c);
        if (status != XR_LIR_OK) return status;
    }
    if (!fused) return XR_LIR_OK;
    const XrLirCopyPlan plan = {&c, join_begin, join_keep, join_project, join_end, NULL, NULL, join_fuse, NULL, NULL};
    return xr_lir_internal_copy(input, output, &plan);
}
