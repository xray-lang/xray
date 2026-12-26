/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_view_keepers.inc.c - Which ends of a view meet a keeper that holds an array
 *
 * KEY CONCEPT:
 *   A scope ends its views on every path, so most ends run where the view was
 *   never made or where an earlier end already emptied its keeper. Only the
 *   first end on a path from the view's definition has anything to release.
 */
typedef struct LirViewWalk {
    uint32_t *pending, *reached; /* reached[B] is the last value whose walk entered block B. */
    uint32_t count;
} LirViewWalk;

/* A formal's owner stays with the caller, so its end has no keeper. */
static bool lir_view_keeper_end(const XrLirFunctionData *f, const XrLirInstructionView *op) {
    return op->op == XR_LIR_SLICE_CLEANUP && !xr_lir_internal_formal_value(f, (uint32_t)op->bits);
}
static void lir_view_ends_free(LirViewEnds *ends) {
    xr_free(ends->rows);
    xr_free(ends->first);
    *ends = (LirViewEnds){0};
}
/* Follows VALUE from one instruction of a block to the end that empties its
 * keeper there, or on to every successor. */
static void lir_view_walk_block(const XrLirFunctionData *f, LirViewEnds *ends, LirViewWalk *walk,
    uint32_t value, uint32_t block, uint32_t from) {
    for (uint32_t row = ends->first[block]; row < ends->first[block + 1]; ++row)
        if (ends->rows[row].value == value && ends->rows[row].instruction >= from) {
            ends->rows[row].holds = true;
            return;
        }
    const XrLirBlockData *data = &f->blocks[block];
    const XrLirInstructionView *term = &data->instructions[data->instruction_count - 1].view;
    for (uint32_t e = 0; e < term->edge_count; ++e) {
        uint32_t target = term->edges[e].target - 1;
        if (walk->reached[target] == value) continue;
        walk->reached[target] = value;
        walk->pending[walk->count++] = target;
    }
}
/* An instruction fills the keeper of its result, and an edge that of a block
 * parameter. A repeated definition releases what its keeper still holds. */
static void lir_view_walk(const XrLirFunctionData *f, LirViewEnds *ends, LirViewWalk *walk, uint32_t value) {
    const XrLirValueData *definition = &f->values[value - 1];
    lir_view_walk_block(f, ends, walk, value, definition->block - 1,
        definition->parameter ? 0 : definition->instruction + 1);
    while (walk->count) lir_view_walk_block(f, ends, walk, value, walk->pending[--walk->count], 0);
}
static bool lir_view_ends_create(const XrLirFunctionData *f, LirViewEnds *ends) {
    uint32_t count = 0;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i)
            count += lir_view_keeper_end(f, &f->blocks[b].instructions[i].view);
    if (!count) return true;
    LirViewWalk walk = {.pending=lir_plan_allocate(f->block_count, sizeof(*walk.pending)),
        .reached=lir_plan_allocate(f->block_count, sizeof(*walk.reached))};
    uint8_t *walked = lir_plan_allocate(f->value_count, 1);
    *ends = (LirViewEnds){.rows=lir_plan_allocate(count, sizeof(*ends->rows)),
        .first=lir_plan_allocate((size_t)f->block_count + 1, sizeof(*ends->first)), .count=count};
    bool ready = walk.pending && walk.reached && walked && ends->rows && ends->first;
    if (ready) {
        uint32_t row = 0;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            ends->first[b] = row;
            for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
                const XrLirInstructionView *op = &f->blocks[b].instructions[i].view;
                if (lir_view_keeper_end(f, op))
                    ends->rows[row++] = (LirViewEnd){.block=b, .instruction=i, .value=(uint32_t)op->bits};
            }
        }
        ends->first[f->block_count] = row;
        for (row = 0; row < count; ++row) {
            uint32_t value = ends->rows[row].value;
            if (walked[value - 1]) continue;
            walked[value - 1] = 1;
            lir_view_walk(f, ends, &walk, value);
        }
    } else lir_view_ends_free(ends);
    xr_free(walked);
    xr_free(walk.reached);
    xr_free(walk.pending);
    return ready;
}
/* Reads the ends one after the other, in instruction order. */
static bool lir_view_end_holds(LirViewEnds *ends, uint32_t block, uint32_t instruction) {
    XR_CHECK(ends->next < ends->count, "every end of a view has its row");
    const LirViewEnd *row = &ends->rows[ends->next++];
    XR_CHECK(row->block == block && row->instruction == instruction, "the ends are read in instruction order");
    return row->holds;
}
