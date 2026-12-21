/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_lir_registers.inc.c - Interference-safe block argument coalescing.
 *
 * KEY CONCEPT:
 *   Edge actuals are predecessor uses, while block parameters are simultaneous
 *   definitions. A merged group must respect every member's interference.
 */
typedef struct { uint64_t words[4]; } RbcLirSet;
typedef struct {
    RbcLirSet conflicts[256], members[256];
    uint32_t parent[256], fixed[256];
    RbcLirSet *live;
} RbcLirRegisters;

static void rbc_lir_set_add(RbcLirSet *set, uint32_t value) {
    if (value) set->words[value / 64] |= UINT64_C(1) << (value % 64);
}

static void rbc_lir_set_remove(RbcLirSet *set, uint32_t value) {
    if (value) set->words[value / 64] &= ~(UINT64_C(1) << (value % 64));
}

static bool rbc_lir_set_has(const RbcLirSet *set, uint32_t value) {
    return (set->words[value / 64] & (UINT64_C(1) << (value % 64))) != 0;
}

static void rbc_lir_set_union(RbcLirSet *set, const RbcLirSet *other) {
    for (size_t w = 0; w < 4; ++w) set->words[w] |= other->words[w];
}

static void rbc_lir_live_out(RbcLirCompiler *c, RbcLirRegisters *r,
    XrLirBlock block, const XrLirBlockView *view, RbcLirSet *live) {
    XR_DCHECK(view->instruction_count, "a verified block has a terminator");
    *live = (RbcLirSet) {0};
    XrLirInstructionView end;
    xr_lir_instruction_view(c->input, block, view->instruction_count - 1, &end);
    for (uint32_t e = 0; e < end.edge_count; ++e)
        rbc_lir_set_union(live, &r->live[end.edges[e].target]);
}

static void rbc_lir_live_instruction(RbcLirSet *live, const XrLirInstructionView *i) {
    rbc_lir_set_remove(live, i->result);
    for (uint32_t a = 0; a < i->operand_count; ++a)
        rbc_lir_set_add(live, i->operands[a]);
    for (uint32_t e = 0; e < i->edge_count; ++e)
        for (uint32_t a = 0; a < i->edges[e].argument_count; ++a)
            rbc_lir_set_add(live, i->edges[e].arguments[a]);
}

static void rbc_lir_liveness(RbcLirCompiler *c, RbcLirRegisters *r) {
    bool changed;
    do {
        changed = false;
        for (uint32_t b = c->view.block_count; b > 0; --b) {
            XrLirBlock block;
            XrLirBlockView view;
            xr_lir_block_at(c->input, c->function, b - 1, &block);
            xr_lir_block_view(c->input, block, &view);
            RbcLirSet live;
            rbc_lir_live_out(c, r, block, &view, &live);
            for (uint32_t n = view.instruction_count; n > 0; --n) {
                XrLirInstructionView i;
                xr_lir_instruction_view(c->input, block, n - 1, &i);
                rbc_lir_live_instruction(&live, &i);
            }
            for (uint32_t p = 0; p < view.parameter_count; ++p)
                rbc_lir_set_remove(&live, view.parameters[p]);
            if (memcmp(&live, &r->live[block.id], sizeof(live))) {
                r->live[block.id] = live;
                changed = true;
            }
        }
    } while (changed);
}

static void rbc_lir_conflict(RbcLirRegisters *r, uint32_t a, uint32_t b) {
    if (a == b) return;
    rbc_lir_set_add(&r->conflicts[a], b);
    rbc_lir_set_add(&r->conflicts[b], a);
}

static void rbc_lir_conflict_live(RbcLirCompiler *c, RbcLirRegisters *r,
    uint32_t definition, const RbcLirSet *live) {
    if (!definition) return;
    for (uint32_t v = 1; v <= c->view.value_count; ++v)
        if (rbc_lir_set_has(live, v)) rbc_lir_conflict(r, definition, v);
}

static void rbc_lir_interference(RbcLirCompiler *c, RbcLirRegisters *r) {
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, b, &block);
        xr_lir_block_view(c->input, block, &view);
        RbcLirSet live;
        rbc_lir_live_out(c, r, block, &view, &live);
        for (uint32_t n = view.instruction_count; n > 0; --n) {
            XrLirInstructionView i;
            xr_lir_instruction_view(c->input, block, n - 1, &i);
            rbc_lir_conflict_live(c, r, i.result, &live);
            // Boolean materialization writes its default before reading operands.
            if (i.op == XR_LIR_ICMP)
                for (uint32_t a = 0; a < i.operand_count; ++a)
                    rbc_lir_conflict(r, i.result, i.operands[a]);
            rbc_lir_live_instruction(&live, &i);
        }
        for (uint32_t p = 0; p < view.parameter_count; ++p) {
            rbc_lir_conflict_live(c, r, view.parameters[p], &live);
            for (uint32_t q = p + 1; q < view.parameter_count; ++q)
                rbc_lir_conflict(r, view.parameters[p], view.parameters[q]);
        }
    }
    for (uint32_t p = 0; p < c->view.parameter_count; ++p)
        for (uint32_t q = p + 1; q < c->view.parameter_count; ++q)
            rbc_lir_conflict(r, c->view.parameters[p], c->view.parameters[q]);
}

static uint32_t rbc_lir_group(RbcLirRegisters *r, uint32_t value) {
    while (r->parent[value] != value) value = r->parent[value];
    return value;
}

static void rbc_lir_join(RbcLirRegisters *r, uint32_t parameter, uint32_t actual) {
    uint32_t a = rbc_lir_group(r, parameter), b = rbc_lir_group(r, actual);
    if (a == b || (r->fixed[a] != UINT32_MAX && r->fixed[b] != UINT32_MAX)) return;
    for (size_t w = 0; w < 4; ++w)
        if (r->members[a].words[w] & r->conflicts[b].words[w]) return;
    r->parent[b] = a;
    rbc_lir_set_union(&r->members[a], &r->members[b]);
    rbc_lir_set_union(&r->conflicts[a], &r->conflicts[b]);
    if (r->fixed[b] != UINT32_MAX) r->fixed[a] = r->fixed[b];
}

static void rbc_lir_coalesce(RbcLirCompiler *c, RbcLirRegisters *r) {
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, b, &block);
        xr_lir_block_view(c->input, block, &view);
        XrLirInstructionView end;
        xr_lir_instruction_view(c->input, block, view.instruction_count - 1, &end);
        for (uint32_t e = 0; e < end.edge_count; ++e) {
            XrLirEdgeView edge = end.edges[e];
            XrLirBlockView target;
            xr_lir_block_view(c->input,
                (XrLirBlock) {c->input, c->function.id, edge.target}, &target);
            uint32_t offset = xr_lir_edge_parameter_offset(&end, e);
            for (uint32_t p = 0; p < edge.argument_count; ++p)
                if (!c->aggregate_home || c->aggregate_home[edge.arguments[p]] == UINT32_MAX)
                    rbc_lir_join(r, target.parameters[p + offset], edge.arguments[p]);
        }
    }
    for (uint32_t v = 0; v <= c->view.value_count; ++v)
        c->slots[v] = UINT32_MAX;
    c->slot_count = c->scalar_parameter_count;
    uint32_t physical = 0;
    for (uint32_t p = 0; p < c->view.parameter_count; ++p)
        if (!c->aggregate_home || c->aggregate_home[c->view.parameters[p]] == UINT32_MAX)
            c->slots[rbc_lir_group(r, c->view.parameters[p])] = physical++;
    for (uint32_t v = 1; v <= c->view.value_count; ++v) {
        if (c->aggregate_home && c->aggregate_home[v] != UINT32_MAX) continue;
        if (c->scope_home && c->scope_home[v] != UINT32_MAX) continue;
        uint32_t group = rbc_lir_group(r, v);
        if (c->slots[group] == UINT32_MAX) c->slots[group] = c->slot_count++;
    }
    for (uint32_t v = 1; v <= c->view.value_count; ++v)
        c->slots[v] = c->slots[rbc_lir_group(r, v)];
}

static XrLirType rbc_lir_value_type(RbcLirCompiler *c, uint32_t value) {
    XrLirType type=XR_LIR_TYPE_INVALID;
    xr_lir_value_type(c->input,(XrLirValue){c->input,c->function.id,value},&type);
    return type;
}
static bool rbc_lir_common_value(RbcLirCompiler *c, uint32_t value) {
    return c->typed_values && c->homes && !rbc_lir_borrowed_field(c, value) &&
        (c->homes->values[value].owner_count ||
         rbc_lir_callable_type(c->input, rbc_lir_value_type(c, value)) ||
         rbc_lir_captured_cell(c->input, rbc_lir_value_type(c, value)) ||
         rbc_lir_slice_type(c->input, rbc_lir_value_type(c, value)) ||
         rbc_lir_inline_type(c->input, rbc_lir_value_type(c, value)) ||
         (c->homes->bindings && c->homes->bindings[value].type &&
          !(c->homes->bindings[value].kind==XR_LIR_HOME_BINDING_STATE_BORROW &&
            c->homes->bindings[value].source==value)));
}
/* A held Array keeps its owner in its common home and its borrowed view in
 * an ordinary bits register, so it needs both. A held String has no view: it
 * stays an ordinary String owner whose appends prove only the absence of
 * aliases. */
static bool rbc_lir_held(RbcLirCompiler *c, uint32_t value) {
    XrLirValue handle = {c->input, c->function.id, value};
    XrLirType type = XR_LIR_TYPE_INVALID;
    return c->typed_values && xr_lir_value_held(c->input, handle) &&
        xr_lir_value_type(c->input, handle, &type) == XR_LIR_OK && type == XR_LIR_ARRAY;
}
/* Borrowed fields and module Arrays carry addresses even when their
 * source type is managed. Spill the same representation as the register. */
static bool rbc_lir_reference_spill(RbcLirCompiler *c, uint32_t value, XrLirType type) {
    if (type != XR_LIR_STRING && type != XR_LIR_ARRAY && type != XR_LIR_MAP_STRING_I64 && type != XR_LIR_SET_I64)
        return false;
    return rbc_lir_register_kind(c, value, type) != XR_RBC_BITS;
}
#include "xrbc_lir_spill_edges.inc.c"
static bool rbc_lir_pin_value(RbcLirCompiler *c, uint32_t value, uint32_t budget) {
    if (rbc_lir_common_value(c, value)) return true;
    if (c->aggregate_home && c->aggregate_home[value] != UINT32_MAX) return true;
    if (c->scope_home && c->scope_home[value] != UINT32_MAX) return true;
    if (c->slots[value] != UINT32_MAX) return true;
    if (c->slot_count == budget)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"resident control values and cell handles exceed register capacity");
    c->slots[value] = c->slot_count++;
    return true;
}

typedef struct {
    uint64_t first, last;
    uint32_t value;
} RbcHeldRange;

typedef struct {
    RbcHeldRange *ranges;
    const uint32_t *ordinals;
    uint64_t *live_in, *live;
    size_t words;
    uint32_t count;
} RbcHeldLiveness;

static void rbc_lir_held_live_set(RbcHeldLiveness *held, uint32_t value, bool live) {
    uint32_t ordinal = held->ordinals[value];
    if (!ordinal) return;
    uint64_t mask = UINT64_C(1) << (ordinal % 64);
    uint64_t *word = &held->live[ordinal / 64];
    if (live) *word |= mask;
    else *word &= ~mask;
}

static bool rbc_lir_held_live_pass(RbcLirCompiler *c, RbcHeldLiveness *held) {
    bool changed = false;
    size_t bytes = held->words * sizeof(*held->live);
    for (uint32_t n = c->view.block_count; n > 0; --n) {
        XrLirBlock block;
        XrLirBlockView view;
        XrLirInstructionView end;
        xr_lir_block_at(c->input, c->function, n - 1, &block);
        xr_lir_block_view(c->input, block, &view);
        xr_lir_instruction_view(c->input, block, view.instruction_count - 1, &end);
        memset(held->live, 0, bytes);
        for (uint32_t e = 0; e < end.edge_count; ++e) {
            const uint64_t *next = held->live_in + (size_t)end.edges[e].target * held->words;
            for (size_t word = 0; word < held->words; ++word) held->live[word] |= next[word];
            for (uint32_t a = 0; a < end.edges[e].argument_count; ++a)
                rbc_lir_held_live_set(held, end.edges[e].arguments[a], true);
        }
        for (uint32_t k = view.instruction_count; k > 0; --k) {
            XrLirInstructionView i;
            xr_lir_instruction_view(c->input, block, k - 1, &i);
            rbc_lir_held_live_set(held, i.result, false);
            for (uint32_t a = 0; a < i.operand_count; ++a)
                rbc_lir_held_live_set(held, i.operands[a], true);
        }
        for (uint32_t p = 0; p < view.parameter_count; ++p)
            rbc_lir_held_live_set(held, view.parameters[p], false);
        uint64_t *old = held->live_in + (size_t)block.id * held->words;
        if (memcmp(old, held->live, bytes)) {
            memcpy(old, held->live, bytes);
            changed = true;
        }
    }
    return changed;
}

static void rbc_lir_held_touch(RbcHeldLiveness *held, uint32_t ordinal, uint64_t point) {
    if (!ordinal) return;
    RbcHeldRange *range = &held->ranges[ordinal - 1];
    if (!range->first) range->first = point;
    range->last = point;
}

static void rbc_lir_held_touch_live(RbcHeldLiveness *held, uint32_t block, uint64_t point) {
    const uint64_t *live = held->live_in + (size_t)block * held->words;
    for (uint32_t v = 1; v <= held->count; ++v)
        if (live[v / 64] & (UINT64_C(1) << (v % 64))) rbc_lir_held_touch(held, v, point);
}

/* Positions follow block order. Cover live-in and live-out at both ends so
 * a value used after a back edge cannot share a register with its latch. */
static void rbc_lir_held_ranges(RbcLirCompiler *c, RbcHeldLiveness *held) {
    uint64_t point = 1;
    for (uint32_t n = 0; n < c->view.block_count; ++n) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, n, &block);
        xr_lir_block_view(c->input, block, &view);
        rbc_lir_held_touch_live(held, block.id, point);
        for (uint32_t p = 0; p < view.parameter_count; ++p)
            rbc_lir_held_touch(held, held->ordinals[view.parameters[p]], point);
        for (uint32_t k = 0; k < view.instruction_count; ++k) {
            XrLirInstructionView i;
            xr_lir_instruction_view(c->input, block, k, &i);
            ++point;
            rbc_lir_held_touch(held, held->ordinals[i.result], point);
            for (uint32_t a = 0; a < i.operand_count; ++a)
                rbc_lir_held_touch(held, held->ordinals[i.operands[a]], point);
            for (uint32_t e = 0; e < i.edge_count; ++e) {
                rbc_lir_held_touch_live(held, i.edges[e].target, point);
                for (uint32_t a = 0; a < i.edges[e].argument_count; ++a)
                    rbc_lir_held_touch(held, held->ordinals[i.edges[e].arguments[a]], point);
            }
        }
        ++point;
    }
}

static int rbc_lir_held_range_order(const void *a, const void *b) {
    const RbcHeldRange *left = a, *right = b;
    if (left->first != right->first) return left->first < right->first ? -1 : 1;
    return (left->value > right->value) - (left->value < right->value);
}

static bool rbc_lir_place_held_ranges(RbcLirCompiler *c, RbcHeldRange *ranges, uint32_t count, uint32_t budget) {
    uint64_t ends[XR_RBC_REGISTER_COUNT_MAX] = {0};
    uint32_t first = c->slot_count;
    qsort(ranges, count, sizeof(*ranges), rbc_lir_held_range_order);
    for (uint32_t i = 0; i < count; ++i) {
        const RbcHeldRange *range = &ranges[i];
        uint32_t slot = first;
        while (slot < c->slot_count && ends[slot] >= range->first) ++slot;
        if (slot == budget)
            return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "borrowed value addresses exceed register capacity");
        if (slot == c->slot_count) ++c->slot_count;
        c->slots[range->value] = slot;
        ends[slot] = range->last;
    }
    return true;
}

/* These addresses borrow stable storage and bytecode reads them from bits registers. */
static bool rbc_lir_resident_borrow(RbcLirCompiler *c, uint32_t value) {
    return rbc_lir_held(c, value) || rbc_lir_borrowed_field(c, value);
}

static bool rbc_lir_share_held_slots(RbcLirCompiler *c, uint32_t count, uint32_t budget) {
    size_t words = (size_t)count / 64 + 1;
    size_t blocks = (size_t)c->view.block_count;
    if (blocks > SIZE_MAX / sizeof(uint64_t) / words - 2)
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "borrowed value register workspace exceeds address space");
    uint64_t *live = xr_calloc((blocks + 2) * words, sizeof(*live));
    RbcHeldRange *ranges = xr_calloc(count, sizeof(*ranges));
    uint32_t *ordinals = xr_calloc((size_t)c->view.value_count + 1, sizeof(*ordinals));
    bool ok = live && ranges && ordinals;
    if (ok) {
        uint32_t n = 0;
        for (uint32_t v = 1; v <= c->view.value_count; ++v) {
            if (c->slots[v] != UINT32_MAX || !rbc_lir_resident_borrow(c, v)) continue;
            ranges[n].value = v;
            ordinals[v] = ++n;
        }
        RbcHeldLiveness held = {ranges, ordinals, live, live + (blocks + 1) * words, words, count};
        while (rbc_lir_held_live_pass(c, &held)) {}
        rbc_lir_held_ranges(c, &held);
        ok = rbc_lir_place_held_ranges(c, ranges, count, budget);
    } else rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate borrowed value register workspace");
    xr_free(ordinals);
    xr_free(ranges);
    xr_free(live);
    return ok;
}

static bool rbc_lir_held_slots(RbcLirCompiler *c, uint32_t *budget) {
    uint32_t count = 0;
    for (uint32_t v = 1; v <= c->view.value_count; ++v)
        if (c->slots[v] == UINT32_MAX && rbc_lir_resident_borrow(c, v)) ++count;
    if (!count) return true;
    /* The owner remains in its common home. Reuse only the view registers,
     * outside instruction scratch and the call window. */
    if (count > *budget - c->slot_count) {
        if (!c->temporary_bits && !c->control_scratch && *budget > c->slot_count) {
            /* Reused views may form a cycle in a parallel edge copy. */
            c->temporary_bits = 1;
            --*budget;
        }
        return rbc_lir_share_held_slots(c, count, *budget);
    }
    for (uint32_t v = 1; v <= c->view.value_count; ++v)
        if (c->slots[v] == UINT32_MAX && rbc_lir_resident_borrow(c, v)) c->slots[v] = c->slot_count++;
    return true;
}

static bool rbc_lir_spill_slots(RbcLirCompiler *c, uint32_t window) {
    for(uint32_t v=1;v<=c->view.value_count;++v) {
        c->state_scratch |= rbc_lir_value_type(c,v)==XR_LIR_STATE;
        c->binding_scratch |= rbc_lir_value_type(c,v)==XR_LIR_I64_CELL;
    }
    uint64_t reserved=(uint64_t)c->temporary_strings+rbc_lir_array_temporaries(c,XR_RBC_ARRAY_FAMILY_COUNT)+c->temporary_maps+c->temporary_refs+c->temporary_bits+window+
        (c->control_scratch?1u:0u)+(c->state_scratch?1u:0u)+c->binding_scratch;
    if(reserved>XR_RBC_REGISTER_COUNT_MAX)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"instruction temporaries and call window exceed register capacity");
    uint32_t budget=XR_RBC_REGISTER_COUNT_MAX-(uint32_t)reserved;
    if(c->scalar_parameter_count>budget)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"parameters and temporaries exceed register capacity");
    for(uint32_t v=0;v<=c->view.value_count;++v)c->slots[v]=c->spill_home[v]=UINT32_MAX;
    c->slot_count=c->scalar_parameter_count;
    uint32_t physical=0;
    for(uint32_t p=0;p<c->view.parameter_count;++p)
        if((!c->aggregate_home || c->aggregate_home[c->view.parameters[p]]==UINT32_MAX) &&
            physical<c->scalar_parameter_count)
            c->slots[c->view.parameters[p]]=physical++;
    /* Edge owners stay resident until selected-edge TAKE. Scalar conditions
     * reload by copy into instruction temporaries. */
    for (uint32_t b=0; b<c->view.block_count; ++b) {
        XrLirBlock block;XrLirBlockView view;
        xr_lir_block_at(c->input,c->function,b,&block);xr_lir_block_view(c->input,block,&view);
        for (uint32_t p=0; p<view.parameter_count; ++p)
            if (!rbc_lir_spill_edge_type(c, view.parameters[p]) &&
                !rbc_lir_pin_value(c,view.parameters[p],budget)) return false;
        for (uint32_t n=0; n<view.instruction_count; ++n) {
            XrLirInstructionView i;xr_lir_instruction_view(c->input,block,n,&i);
            for (uint32_t e=0; e<i.edge_count; ++e) {
                for (uint32_t a=0; a<i.edges[e].argument_count; ++a)
                    if (!rbc_lir_spill_edge_type(c, i.edges[e].arguments[a]) &&
                        !rbc_lir_pin_value(c,i.edges[e].arguments[a],budget)) return false;
            }
            if ((i.op == XR_LIR_MAP_BORROW || i.op == XR_LIR_SET_BORROW || i.op == XR_LIR_ARRAY_BORROW ||
                i.op == XR_LIR_CLASS_REF_STATE ||
                xr_lir_string_role(c->input, &i) == XR_LIR_STRING_OP_BORROW_STATE ||
                xr_lir_string_role(c->input, &i) == XR_LIR_STRING_OP_APPEND_STATE) &&
                !rbc_lir_pin_value(c, i.operands[0], budget)) return false;
        }
    }
    if (!rbc_lir_held_slots(c, &budget)) return false;
    for(uint32_t v=1;v<=c->view.value_count;++v) {
        XrLirType type=rbc_lir_value_type(c,v);
        if(c->slots[v]!=UINT32_MAX ||
            (!xr_lir_task_handle(type) && type!=XR_LIR_TASK_GROUP && !xr_lir_map_local_cell(c->input, type) && type!=XR_LIR_MAP_STRING_I64_REF && type!=XR_LIR_SET_I64_CELL && type!=XR_LIR_SET_I64_REF && type!=XR_LIR_STRING_CELL && type!=XR_LIR_ARRAY_CELL && type!=XR_LIR_ARRAY_REF && type!=XR_LIR_STRING_REF &&
             type!=XR_LIR_I64_CELL && type!=XR_LIR_STATE && type!=XR_LIR_VIEW_FRAME &&
             type!=XR_LIR_VIEW_CELL && type!=XR_LIR_SLICE_I64 && !rbc_lir_callable_type(c->input, type) &&
             !rbc_lir_captured_cell(c->input, type)))continue;
        if (!rbc_lir_pin_value(c,v,budget)) return false;
    }
    for(unsigned pool=0;pool<2;++pool) {
        if (pool == 1 && c->spill_parameter_count) {
            /* Spill parameters open the scalar suffix, where CALL places the
             * caller's outgoing spill arguments. A typed task entry also
             * initializes this prefix from its captured argument span. */
            XR_DCHECK(c->spill_count == c->reference_spill_count, "the reference prefix precedes scalar spills");
            for (uint32_t p = c->scalar_parameter_count; p < c->view.parameter_count; ++p) {
                uint32_t value = c->view.parameters[p];
                if (c->slots[value] != UINT32_MAX)
                    return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"spill parameter was given a register home");
                c->spill_home[value] = c->spill_count++;
            }
        }
        for(uint32_t v=1;v<=c->view.value_count;++v) {
            if(c->slots[v]!=UINT32_MAX || c->spill_home[v]!=UINT32_MAX)continue;
            /* Common homes already own these values. Creating another bank
             * slot would emit a second, unused owner declaration at pressure. */
            if (rbc_lir_common_value(c, v)) continue;
            XrLirType type=rbc_lir_value_type(c,v);
            if (type >= XR_LIR_TYPE_COUNT || type == XR_LIR_FUNCTION_SCOPE) continue;
            if (rbc_lir_reference_spill(c, v, type) != (pool == 0)) continue;
            if(c->slot_count<budget)c->slots[v]=c->slot_count++;
            else {
                if(c->spill_count==XR_RBC_SPILL_COUNT_MAX)
                    return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"spill slots exceed sixteen-bit slot capacity");
                c->spill_home[v]=c->spill_count++;
                if(!pool)++c->reference_spill_count;
            }
        }
        if (!rbc_lir_edge_spill_homes(c, pool == 0)) return false;
    }
    c->typed_spills=true;
    c->scratch_count=c->temporary_strings+(uint32_t)rbc_lir_array_temporaries(c,XR_RBC_ARRAY_FAMILY_COUNT)+c->temporary_maps+c->temporary_refs+c->temporary_bits+
        (c->control_scratch?1u:0u)+(c->state_scratch?1u:0u)+c->binding_scratch;
    c->register_count=c->slot_count+c->scratch_count+window;
    if(!c->register_count)c->register_count=1;
    return true;
}
static bool rbc_lir_assign_slots(RbcLirCompiler *c) {
    size_t blocks = c->view.block_count;
    if (blocks == SIZE_MAX || blocks + 1 >
            (SIZE_MAX - sizeof(RbcLirRegisters)) / sizeof(RbcLirSet))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "register workspace exceeds address space");
    size_t bytes = sizeof(RbcLirRegisters) + (blocks + 1) * sizeof(RbcLirSet);
    RbcLirRegisters *r = xr_malloc(bytes);
    if (!r)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate register workspace");
    memset(r, 0, bytes);
    // Fixed set members align the adjacent per-block storage as well.
    r->live = (RbcLirSet *) (r + 1);
    for (uint32_t v = 1; v <= c->view.value_count; ++v) {
        r->parent[v] = v;
        r->fixed[v] = UINT32_MAX;
        rbc_lir_set_add(&r->members[v], v);
    }
    uint32_t physical = 0;
    for (uint32_t p = 0; p < c->view.parameter_count; ++p)
        if (!c->aggregate_home || c->aggregate_home[c->view.parameters[p]] == UINT32_MAX)
            r->fixed[c->view.parameters[p]] = physical++;
    rbc_lir_liveness(c, r);
    rbc_lir_interference(c, r);
    rbc_lir_coalesce(c, r);
    xr_free(r);
    return true;
}

/* A stationary owner only changes its SSA name. An edge that otherwise
 * carries physical scalars can use ordinary parallel register/spill copies. */
static bool rbc_lir_scalar_edge(RbcLirCompiler *c, XrLirEdgeView edge, const XrLirBlockView *target) {
    for (uint32_t p = 0; p < edge.argument_count; ++p) {
        uint32_t actual = edge.arguments[p], formal = target->parameters[p];
        if (xr_lir_home_stationary_edge(c->homes, actual, formal)) continue;
        if (!rbc_lir_scalar(rbc_lir_value_type(c, actual))) return false;
    }
    return true;
}
/* A mixed edge moves its typed owners in one value operation. Its plain
 * register scalars can travel as ordinary parallel copies instead, because
 * owners live in Frame homes and scalars in registers, so the two groups never
 * alias. A String append window reads and rewrites its scalar pairs, so it
 * keeps the combined operation. Spilled
 * edges keep their snapshot protocol. Before the typed tables exist only the
 * structural part is known; the caller then plans scratch conservatively. */
static bool rbc_lir_split_edge(RbcLirCompiler *c, XrLirEdgeView edge, const XrLirBlockView *target,
    uint32_t ordinal, bool planned) {
    if (!c->homes || (c->typed_spills && rbc_lir_spilled_edge(c, edge, target))) return false;
    bool owners = false, scalars = false;
    for (uint32_t p = 0; p < edge.argument_count; ++p) {
        uint32_t actual = edge.arguments[p], formal = target->parameters[p];
        if (xr_lir_home_stationary_edge(c->homes, actual, formal)) continue;
        if (c->homes->values[formal].type) { owners = true; continue; }
        if (c->homes->values[actual].type || !rbc_lir_scalar(rbc_lir_value_type(c, actual)) ||
            (c->aggregate_home && c->aggregate_home[actual] != UINT32_MAX)) return false;
        scalars = true;
    }
    if (!owners || !scalars) return false;
    if (!planned) return true;
    if (!c->value_edges) return false;
    uint32_t index = c->value_edges[((size_t)c->diagnostic->block - 1) * 2 + ordinal - 1];
    return index != UINT32_MAX && index < c->homes->edge_count;
}
static bool rbc_lir_copies(RbcLirCompiler *c, XrLirEdgeView edge, uint32_t ordinal, uint32_t offset, bool emit,
    bool *scratch) {
    XrLirBlockView target;
    xr_lir_block_view(c->input,
        (XrLirBlock) {c->input, c->function.id, edge.target}, &target);
    if (offset) {
        target.parameters += offset;
        target.parameter_count -= offset;
    }
    /* The typed edge moves owners, including held ones between distinct
     * homes. A held view register is never part of it: views always travel
     * as ordinary parallel register copies, even beside a whole typed edge. */
    bool split = false, typed = false;
    if (c->typed_values && !rbc_lir_scalar_edge(c, edge, &target)) {
        split = rbc_lir_split_edge(c, edge, &target, ordinal, emit);
        typed = !split;
        if (emit && !rbc_lir_value_edge(c, edge, ordinal, offset, split)) return false;
    }
    if (!c->typed_values && emit && !rbc_lir_aggregate_edge(c, edge, &target)) return false;
    bool spilled = !split && !typed && c->typed_spills && rbc_lir_spilled_edge(c, edge, &target);
    if (spilled && emit && !rbc_lir_edge_spill_copy(c, edge, &target, false)) return false;
    uint32_t destinations[XR_RBC_REGISTER_COUNT_MAX], sources[XR_RBC_REGISTER_COUNT_MAX], count = 0;
    XrRbcRegisterKind kinds[XR_RBC_REGISTER_COUNT_MAX];
    for (uint32_t p = 0; p < edge.argument_count; ++p) {
        if (!rbc_lir_held(c, target.parameters[p])) {
            if (typed) continue;
            if (c->typed_values && xr_lir_home_stationary_edge(c->homes, edge.arguments[p], target.parameters[p]))
                continue;
            if (split && c->homes->values[target.parameters[p]].type) continue;
            if (c->aggregate_home && c->aggregate_home[edge.arguments[p]] != UINT32_MAX) continue;
            if (spilled && rbc_lir_spill_edge_type(c, edge.arguments[p])) continue;
        }
        uint32_t destination = c->slots[target.parameters[p]], source = c->slots[edge.arguments[p]];
        if (destination != source) {
            if (count == XR_RBC_REGISTER_COUNT_MAX)
                return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "parallel copies exceed the register file");
            destinations[count] = destination;
            XrLirType type = XR_LIR_TYPE_INVALID;
            xr_lir_value_type(c->input, (XrLirValue){c->input,c->function.id,edge.arguments[p]}, &type);
            kinds[count] = rbc_lir_register_kind(c, edge.arguments[p], type);
            sources[count++] = source;
        }
    }
    uint32_t remaining = count;
    while (remaining) {
        uint32_t first = UINT32_MAX;
        bool progress = false;
        for (uint32_t p = 0; p < count; ++p) {
            if (destinations[p] == UINT32_MAX) continue;
            if (first == UINT32_MAX) first = p;
            bool used = false;
            for (uint32_t q = 0; q < count; ++q)
                if (destinations[q] != UINT32_MAX && sources[q] == destinations[p]) used = true;
            if (used) continue;
            if (emit && !rbc_lir_array_move(c, kinds[p], destinations[p], sources[p]))
                return false;
            destinations[p] = UINT32_MAX;
            --remaining;
            progress = true;
        }
        if (progress) continue;
        XR_DCHECK(first != UINT32_MAX, "a pending parallel copy has an old source");
        uint32_t source = sources[first];
        uint32_t temporary = rbc_lir_copy_temporary(c, kinds[first]);
        if (temporary == UINT32_MAX) return false;
        if (kinds[first] == XR_RBC_STRING) c->string_scratch = true;
        if (kinds[first] == XR_RBC_STATE) c->state_scratch = true;
        if (kinds[first] == XR_RBC_STATE_REF) c->state_ref_scratch = true;
        if (kinds[first] == XR_RBC_I64_BINDING) c->binding_scratch = true;
        uint32_t family = xr_rbc_array_family(kinds[first]);
        if (family < XR_RBC_ARRAY_FAMILY_COUNT) c->array_scratch[family] = true;
        if (kinds[first] == XR_RBC_MAP_STRING_I64) c->map_scratch = true;
        if (emit && !rbc_lir_array_move(c, kinds[first], temporary, source)) return false;
        *scratch = true;
        for (uint32_t p = 0; p < count; ++p)
            if (destinations[p] != UINT32_MAX && sources[p] == source) sources[p] = temporary;
    }
    return !spilled || !emit || rbc_lir_edge_spill_copy(c, edge, &target, true);
}
