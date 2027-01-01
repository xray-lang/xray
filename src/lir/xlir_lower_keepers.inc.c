/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_keepers.inc.c - What the script gives up at its end, and who keeps it longer
 *
 * KEY CONCEPT:
 *   A binding of the script that a function uses stays in its slot, and every
 *   function reads it there. The script gives the slot up at its end. A task, an
 *   Iterator and a function value that leaves its creator can run later. Each of
 *   them gets a keeper: an object that holds the slots that its function uses,
 *   itself or through a function that it names. A helper takes the keeper in
 *   front of the other arguments, so neither the function nor a call of it
 *   knows about that.
 *   Some slots stay until the program ends, and nobody has to keep them: a
 *   constant made of values alone, whose objects have no count, an Atomic, which
 *   owns a number alone, what a test uses, and what a function for C uses, which
 *   has no place for a keeper.
 */
typedef struct LowerKeepers {
    bool *released;       /* By slot. */
    XrXirSlotNeeds needs; /* The released slots that each function uses. */
    uint32_t *rows;       /* By function: one plus its keeper. */
} LowerKeepers;

static void lower_keepers_free(LowerKeepers *keepers) {
    if (!keepers) return;
    xr_free(keepers->released);
    xr_xir_slot_needs_free(&keepers->needs);
    xr_free(keepers->rows);
    xr_free(keepers);
}
static bool lower_slot_released(const Lower *c, uint32_t slot) {
    return c->keepers && c->keepers->released[slot];
}

/* The slots that the script gives up, apart from what C functions use. */
static bool lower_released_slots(Lower *c, bool *any) {
    const XrXirDeclarations *d = c->source->declarations;
    const XrXirTypes *types = c->source->types;
    uint32_t *work = lower_alloc(c, types ? (size_t)types->count * 3 : 0, sizeof(*work));
    if (types && types->count && !work) return false;
    for (uint32_t s = 0; s < d->slot_count; ++s) {
        const XrXirSlot *slot = &d->slots[s];
        if (!slot->scoped || !c->active_modules[slot->module] || (!slot->mutable && xr_xir_type_is_atomic(types, slot->type)))
            continue;
        const XrXirOwnerKind kind = xr_xir_type_owner_kind(types, slot->type, work);
        c->keepers->released[s] = kind == XR_XIR_OWNER_IDENTITY || (slot->mutable && kind == XR_XIR_OWNER_STORAGE);
        *any |= c->keepers->released[s];
    }
    xr_free(work);
    return true;
}

/* What a function for C needs is not released. */
static void lower_needs_c(Lower *c) {
    const LowerKeepers *keepers = c->keepers;
    const uint32_t slots = c->source->declarations->slot_count, count = c->source->function_count;
    for (uint32_t f = 0; f < count; ++f) {
        const XrXirFunction *body = &c->source->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if ((op->op != XR_XIR_FUNCTION_REF && op->op != XR_XIR_FUNCTION_WEAKEN && op->op != XR_XIR_COPY) ||
                !xr_xir_type_is_c_callable(c->source->types, op->type)) continue;
            const uint32_t target = lower_named_callable(body, op);
            for (uint32_t s = 0; target != UINT32_MAX && s < slots; ++s)
                if (xr_xir_slot_needed(&keepers->needs, target, s)) keepers->released[s] = false;
        }
    }
    for (uint32_t s = 0; s < slots; ++s)
        for (uint32_t f = 0; !keepers->released[s] && f < count; ++f)
            xr_xir_slot_needs_of(&keepers->needs, f)[s / 32] &= ~(UINT32_C(1) << (s % 32));
}

/* Before the layout of the State: which slots the script gives up. */
static bool lower_keepers_find(Lower *c, const XrXirCompileContext *context) {
    const XrXirDeclarations *d = c->source->declarations;
    bool any = false;
    for (uint32_t s = 0; s < d->slot_count; ++s) any |= d->slots[s].scoped != 0;
    if (!any) return true;
    LowerKeepers *keepers = c->keepers = lower_alloc(c, 1, sizeof(*keepers));
    if (!keepers) return false;
    any = false;
    keepers->released = lower_alloc(c, d->slot_count, sizeof(*keepers->released));
    if (!keepers->released || !lower_released_slots(c, &any)) return false;
    if (any) {
        keepers->rows = lower_alloc(c, c->source->function_count, sizeof(*keepers->rows));
        if (!keepers->rows) return false;
        if (xr_xir_compile_slot_needs(context, c->source, keepers->released, &keepers->needs) != XR_XIR_OK)
            return lower_error(c, XR_LIR_OUT_OF_MEMORY, "cannot find what the functions of the script use"), false;
        lower_needs_c(c);
        return true;
    }
    lower_keepers_free(keepers);
    c->keepers = NULL;
    return true;
}

/* With the places of the slots known: one keeper for each set of them that
 * some function needs. */
static bool lower_keepers_layout(Lower *c) {
    LowerKeepers *keepers = c->keepers;
    if (!keepers) return true;
    const uint32_t count = c->source->function_count, slots = c->source->declarations->slot_count;
    uint32_t *owners = lower_alloc(c, count, sizeof(*owners)), rows = 0;
    uint64_t kept = 0;
    bool good = owners != NULL;
    for (uint32_t f = 0; good && f < count; ++f) {
        uint32_t size = 0;
        for (uint32_t s = 0; s < slots; ++s) size += xr_xir_slot_needed(&keepers->needs, f, s);
        if (!size) continue;
        uint32_t row = 0;
        while (row < rows && !xr_xir_slot_needs_same(&keepers->needs, f, owners[row])) ++row;
        keepers->rows[f] = row + 1;
        if (row < rows) continue;
        owners[rows++] = f;
        kept += size;
    }
    XrLirStateKeeper *table = NULL;
    uint32_t *list = NULL, at = 0;
    if (good && rows) {
        good = kept <= UINT32_MAX || (lower_error(c, XR_LIR_OUT_OF_MEMORY, "keeper size overflow"), false);
        table = good ? lower_alloc(c, rows, sizeof(*table)) : NULL;
        list = good ? lower_alloc(c, (size_t)kept, sizeof(*list)) : NULL;
        good = table && list;
    }
    for (uint32_t row = 0; good && row < rows; ++row) {
        table[row].first_slot = at;
        for (uint32_t s = 0; s < slots; ++s)
            if (xr_xir_slot_needed(&keepers->needs, owners[row], s)) list[at++] = c->state_slots[s];
        table[row].slot_count = at - table[row].first_slot;
    }
    xr_free(owners);
    c->state_layout.keepers = table;
    c->state_layout.keeper_count = good ? rows : 0;
    c->state_layout.kept_slots = list;
    c->state_layout.kept_slot_count = at;
    return good;
}

/* Whether a holder that runs TARGET after the script needs a keeper. */
static bool lower_needs_keeper(const Lower *c, uint32_t target) {
    return c->keepers && c->keepers->rows[target];
}
/* Whether OP starts a task or makes an Iterator that gets a keeper. */
static bool lower_keeps(const Lower *c, const XrXirInstruction *op) {
    return ((xr_xir_op_is_spawn(op->op) && !xr_xir_op_is_scoped_spawn(op->op)) || op->op == XR_XIR_GENERATOR_NEW) &&
        lower_needs_keeper(c, (uint32_t)op->immediate);
}
static bool lower_keeper_new(LowerFunction *f, uint32_t b, uint32_t target, XrLirValue *keeper) {
    Lower *c = f->owner;
    XR_DCHECK(f->state.id && lower_needs_keeper(c, target), "who starts a function that uses slots has the State");
    const XrLirInstruction make = {.op=XR_LIR_STATE_KEEP,.type=XR_LIR_KEEPER,.operands=&f->state,.operand_count=1,
        .bits=c->keepers->rows[target] - 1,.source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &make, keeper));
}
/* The script gives up the slot, or only the value that it has GIVEN away. */
static bool lower_slot_release(LowerFunction *f, uint32_t b, uint32_t slot, bool given) {
    Lower *c = f->owner;
    if (!lower_slot_released(c, slot)) return true;
    const XrLirInstruction release = {.op=XR_LIR_STATE_RELEASE,.type=XR_LIR_UNIT,.operands=&f->state,.operand_count=1,
        .bits=c->state_slots[slot] | (given ? XR_LIR_STATE_GIVEN : 0),.source=lower_source(c)};
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &release));
}
