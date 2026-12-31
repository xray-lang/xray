/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_fixed_fields.c - Reading what an object holds for its whole life
 *
 * KEY CONCEPT:
 *   Lowering takes a reference of its own whenever it reads a counted field
 *   or copies a counted argument, and releases it after the last use. A field
 *   that nothing can write again keeps its value until its object ends, and a
 *   lent argument stays until its call returns, so neither needs the count
 *   while the object or the argument is there. A block reads such a field
 *   again where it first uses it, and what takes a reference over still gets
 *   one. The references that one read hands from block to block change
 *   together or not at all: one that outlives its object keeps every count,
 *   and so does one that a loop carries, because its body would read the field
 *   again each time.
 */
#include "xlir_part.h"
#include "xlir_cfg.h"
#include "xlir_internal.h"
#include "xlir_rebuild_internal.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include <string.h>

/* Where a value comes from. The value V has place V when nothing more is
 * known; a field of a place has a place of its own. */
typedef struct {
    uint32_t base;           // the place of the object, zero for a value itself
    uint32_t field;
    uint32_t child, next;    // the fields of this place that have one, as a list
    XrLirType type;          // of the field
    XrLirOp copy;            // what takes a reference to an argument
} FixedPlace;
/* What stands for a field in the stretch that read it. */
typedef struct { XrLirValue value; uint32_t stretch; } FixedRead;
enum { FIXED_PLACE_LIMIT = 1 << 24 };
enum { FIXED_REJECTED = 1, FIXED_RELEASED = 2, FIXED_LOOPED = 4 };
typedef struct {
    const XrLirModule *input;
    const XrLirFunctionData *f;
    uint32_t function;
    XrLirCfg graph;
    FixedPlace *places;
    uint32_t place_count, place_capacity;
    uint32_t *origin;    // value -> place, zero while unknown
    uint32_t *group;     // value -> the references that change with it, as a union-find tree, zero for any other value
    uint8_t *traits;     // root of a group -> FIXED_*
    /* The walk of one block. */
    uint32_t *holder;    // place -> the owner that has it here
    uint32_t *held, held_count;
    FixedRead *read;     // place -> its value while nothing waited and no owner went
    uint32_t stretch;
    bool settled;        // the groups are final
} Fixed;

static void *fixed_storage(size_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc(count, size) : NULL;
}
static void fixed_end(void *context) {
    Fixed *c = context;
    xr_lir_cfg_free(&c->graph);
    xr_free(c->places); xr_free(c->origin); xr_free(c->group); xr_free(c->traits);
    xr_free(c->holder); xr_free(c->held); xr_free(c->read);
    *c = (Fixed){0};
}
static bool fixed_release(XrLirOp op) {
    return op == XR_LIR_STRING_DROP || op == XR_LIR_ARRAY_DROP || op == XR_LIR_MAP_DROP || op == XR_LIR_VALUE_DROP;
}
/* What a variable is given. The release behind it hands the reference over, so
 * reading the field in place would only move the count. */
static bool fixed_stores(const XrLirInstructionView *v, uint32_t a) {
    return a + 1 == v->operand_count && (v->op == XR_LIR_CELL_NEW || v->op == XR_LIR_CELL_WRITE ||
        v->op == XR_LIR_ARRAY_REF_WRITE || v->op == XR_LIR_MAP_REF_WRITE);
}
static const XrLirInstructionView *fixed_at(const Fixed *c, uint32_t block, uint32_t ordinal) {
    return &c->f->blocks[block - 1].instructions[ordinal].view;
}
/* An argument that the caller lends for the whole call. */
static bool fixed_lent(const XrLirFunctionData *f, uint32_t value) {
    return xr_lir_internal_formal_value(f, value) && !xr_lir_internal_consumes(f, f->values[value - 1].instruction);
}
/* Whether V takes a reference that its object or its caller keeps anyway. */
static bool fixed_reads(const XrLirModule *m, const XrLirFunctionData *f, const XrLirInstructionView *v) {
    if (!v->result || !xr_lir_fixed_type(m, v->type) || f->values[v->result - 1].held) return false;
    switch (v->op) {
    case XR_LIR_CLASS_FIELD: return xr_lir_fixed_field(m, f->values[v->operands[0] - 1].type, v->bits);
    case XR_LIR_STRING_RETAIN: case XR_LIR_ARRAY_RETAIN: case XR_LIR_MAP_RETAIN: case XR_LIR_VALUE_RETAIN:
        return !v->bits && !xr_lir_internal_unowned_value(f, v->operands[0]);
    default: return false;
    }
}
static bool fixed_wanted(const XrLirModule *m, const XrLirFunctionData *f) {
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i)
            if (fixed_reads(m, f, &f->blocks[b].instructions[i].view)) return true;
    return false;
}

/* The place of FIELD of the object at BASE, or zero without memory. */
static uint32_t fixed_place(Fixed *c, uint32_t base, uint32_t field, XrLirType type) {
    for (uint32_t at = c->places[base].child; at; at = c->places[at].next)
        if (c->places[at].field == field) return at;
    if (c->place_count == c->place_capacity) {
        const size_t capacity = (size_t)c->place_capacity * 2;
        FixedPlace *grown = capacity <= FIXED_PLACE_LIMIT ? xr_realloc(c->places, capacity * sizeof(*grown)) : NULL;
        if (!grown) return 0;
        c->places = grown;
        c->place_capacity = (uint32_t)capacity;
    }
    const uint32_t made = c->place_count++;
    c->places[made] = (FixedPlace){.base = base, .field = field, .next = c->places[base].child, .type = type};
    c->places[base].child = made;
    return made;
}
static bool fixed_known(const Fixed *c, uint32_t place) {
    return c->places[place].base || (place <= c->f->value_count && fixed_lent(c->f, place));
}
/* What the result of V names, zero while its operand is unknown. */
static bool fixed_result(Fixed *c, const XrLirInstructionView *v, uint32_t *place) {
    *place = v->result;
    if (!fixed_reads(c->input, c->f, v)) return true;
    const uint32_t from = c->origin[v->operands[0]];
    if (v->op == XR_LIR_CLASS_FIELD) {
        *place = from ? fixed_place(c, from, (uint32_t)v->bits, v->type) : 0;
        return *place || !from;
    }
    if (!from || fixed_known(c, from)) *place = from;
    if (from && !c->places[from].base) c->places[from].copy = v->op;
    return true;
}
static bool fixed_note(uint32_t *slot, uint32_t place) {
    if (*slot == place) return false;
    *slot = place;
    return true;
}
/* A parameter has the place that every edge gives it. Once two differ it is a
 * value of its own, so each one changes a bounded number of times. */
static XrLirStatus fixed_origins(Fixed *c) {
    const XrLirFunctionData *f = c->f;
    for (uint32_t p = 0; p < f->parameter_count; ++p) c->origin[f->parameters[p]] = f->parameters[p];
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t n = 0; n < c->graph.reachable; ++n) {
            const XrLirBlockData *block = &f->blocks[c->graph.rpo[n] - 1];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                uint32_t place;
                if (v->result) {
                    if (!fixed_result(c, v, &place)) return XR_LIR_OUT_OF_MEMORY;
                    changed |= fixed_note(&c->origin[v->result], place);
                }
                for (uint32_t e = 0; e < v->edge_count; ++e) {
                    const XrLirBlockData *target = &f->blocks[v->edges[e].target - 1];
                    const uint32_t offset = xr_lir_edge_parameter_offset(v, e);
                    for (uint32_t p = 0; p < offset; ++p)
                        changed |= fixed_note(&c->origin[target->parameters[p]], target->parameters[p]);
                    for (uint32_t a = 0; a < v->edges[e].argument_count; ++a) {
                        const uint32_t parameter = target->parameters[offset + a];
                        uint32_t *known = &c->origin[parameter];
                        place = c->origin[v->edges[e].arguments[a]];
                        if (!place || *known == parameter) continue;
                        changed |= fixed_note(known, *known && *known != place ? parameter : place);
                    }
                }
            }
        }
    }
    return XR_LIR_OK;
}

static uint32_t fixed_root(Fixed *c, uint32_t value) {
    while (c->group[value] != value) value = c->group[value] = c->group[c->group[value]];
    return value;
}
static void fixed_mark(Fixed *c, uint32_t value, uint8_t trait) {
    c->traits[fixed_root(c, value)] |= trait;
}
/* References that change together: one that an edge hands to a parameter, and
 * that parameter. */
static void fixed_groups(Fixed *c) {
    const XrLirFunctionData *f = c->f;
    for (uint32_t v = 1; v <= f->value_count; ++v) {
        const XrLirValueData *value = &f->values[v - 1];
        if (!c->origin[v] || c->origin[v] == v || !fixed_known(c, c->origin[v]) || value->held ||
            !xr_lir_fixed_type(c->input, value->type)) continue;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, v);
        if (definition ? fixed_reads(c->input, f, definition) : value->block != 0) c->group[v] = v;
    }
    for (uint32_t n = 0; n < c->graph.reachable; ++n) {
        const uint32_t from = c->graph.rpo[n];
        const XrLirBlockData *block = &f->blocks[from - 1];
        const XrLirInstructionView *v = &block->instructions[block->instruction_count - 1].view;
        for (uint32_t e = 0; e < v->edge_count; ++e) {
            const XrLirBlockData *target = &f->blocks[v->edges[e].target - 1];
            const uint32_t offset = xr_lir_edge_parameter_offset(v, e);
            const bool back = c->graph.order[v->edges[e].target] <= c->graph.order[from];
            for (uint32_t a = 0; a < v->edges[e].argument_count; ++a) {
                const uint32_t parameter = target->parameters[offset + a], argument = v->edges[e].arguments[a];
                if (!c->group[parameter]) continue;
                XR_DCHECK(c->group[argument], "a parameter names a place because each of its arguments does");
                const uint32_t to = fixed_root(c, parameter), root = fixed_root(c, argument);
                c->group[root] = to;
                c->traits[to] |= c->traits[root];
                if (back && c->places[c->origin[parameter]].base) c->traits[to] |= FIXED_LOOPED;
            }
        }
    }
}
/* Whether the reference disappears. */
static bool fixed_gone(Fixed *c, uint32_t value) {
    return c->group && c->group[value] && (c->traits[fixed_root(c, value)] &
        (FIXED_REJECTED | FIXED_RELEASED | FIXED_LOOPED)) == FIXED_RELEASED;
}

static void fixed_hold(Fixed *c, uint32_t value) {
    const uint32_t place = c->origin[value];
    if (!place || c->holder[place] || !xr_lir_block_owner_type(c->input, c->f->values[value - 1].type) ||
        (c->settled ? fixed_gone(c, value) : c->group[value] != 0)) return;
    c->holder[place] = value;
    c->held[c->held_count++] = place;
}
static void fixed_enter(Fixed *c, uint32_t block) {
    while (c->held_count) c->holder[c->held[--c->held_count]] = 0;
    ++c->stretch;
    const XrLirBlockData *body = &c->f->blocks[block - 1];
    for (uint32_t p = 0; p < body->parameter_count; ++p) fixed_hold(c, body->parameters[p]);
}
/* What V takes over, lets change and makes. */
static void fixed_leave(Fixed *c, const XrLirInstructionView *v) {
    bool ends = xr_lir_internal_waits(c->input, v);
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        const uint32_t value = v->operands[a], place = c->origin[value];
        if (!place || c->holder[place] != value || !xr_lir_internal_operand_retires(c->input, c->f, v, a)) continue;
        /* The entry of the list stays: at most one is added for a value. */
        c->holder[place] = 0;
        ends = true;
    }
    if (ends) ++c->stretch;
    if (v->result && !xr_lir_internal_lends(c->input, v) && !xr_lir_internal_unowned_value(c->f, v->result))
        fixed_hold(c, v->result);
}
/* Whether PLACE can be read here: an argument always, a field while what it
 * lies in is there. */
static bool fixed_there(const Fixed *c, uint32_t place) {
    while (c->places[place].base) {
        place = c->places[place].base;
        if (c->holder[place]) return true;
    }
    return fixed_lent(c->f, place);
}
/* Finds the references that something needs after their object has ended. */
static void fixed_check(Fixed *c, uint32_t block) {
    const XrLirBlockData *body = &c->f->blocks[block - 1];
    fixed_enter(c, block);
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrLirInstructionView *v = &body->instructions[i].view;
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            const uint32_t value = v->operands[a];
            if (!c->group[value]) continue;
            /* A release counts too: behind the end of the object it would be
             * the last one, and what it ends would end earlier. */
            if (!fixed_there(c, c->origin[value])) fixed_mark(c, value, FIXED_REJECTED);
            /* What lies in a variant is read once, so it must not meet a wait. */
            if (fixed_stores(v, a) ||
                (v->op == XR_LIR_SUM_GET && c->f->may_suspend && xr_lir_internal_lends(c->input, v)))
                fixed_mark(c, value, FIXED_REJECTED);
            if (!xr_lir_internal_operand_retires(c->input, c->f, v, a)) continue;
            if (fixed_release(v->op)) fixed_mark(c, value, v->bits ? FIXED_REJECTED : FIXED_RELEASED);
        }
        for (uint32_t e = 0; e < v->edge_count; ++e) {
            const XrLirBlockData *target = &c->f->blocks[v->edges[e].target - 1];
            const uint32_t offset = xr_lir_edge_parameter_offset(v, e);
            for (uint32_t a = 0; a < v->edges[e].argument_count; ++a) {
                const uint32_t value = v->edges[e].arguments[a];
                if (!c->group[value] || c->group[target->parameters[offset + a]]) continue;
                /* One edge takes the reference over, so no other may drop it. */
                if (v->edge_count > 1 || !fixed_there(c, c->origin[value])) fixed_mark(c, value, FIXED_REJECTED);
            }
        }
        fixed_leave(c, v);
        /* An operation that takes the object over cannot use its field too. */
        for (uint32_t a = 0; a < v->operand_count && v->operand_count > 1; ++a)
            if (c->group[v->operands[a]] && !fixed_there(c, c->origin[v->operands[a]]))
                fixed_mark(c, v->operands[a], FIXED_REJECTED);
    }
}

static XrLirStatus fixed_begin(void *context, const XrLirModule *input, XrLirFunction function) {
    Fixed *c = context;
    const XrLirFunctionData *f = &input->functions[function.id - 1];
    *c = (Fixed){.input = input, .f = f, .function = function.id};
    if (!fixed_wanted(input, f)) return XR_LIR_OK;
    XrLirStatus status = xr_lir_cfg_build(input, function, &c->graph);
    if (status != XR_LIR_OK) return status;
    const size_t values = (size_t)f->value_count + 1;
    if (values > FIXED_PLACE_LIMIT / 2) return XR_LIR_OUT_OF_MEMORY;
    c->place_count = (uint32_t)values;
    c->place_capacity = (uint32_t)values * 2;
    c->places = fixed_storage(c->place_capacity, sizeof(*c->places));
    c->origin = fixed_storage(values, sizeof(*c->origin));
    if (!c->places || !c->origin) return XR_LIR_OUT_OF_MEMORY;
    status = fixed_origins(c);
    if (status != XR_LIR_OK) return status;
    c->group = fixed_storage(values, sizeof(*c->group));
    c->traits = fixed_storage(values, sizeof(*c->traits));
    c->holder = fixed_storage(c->place_count, sizeof(*c->holder));
    c->held = fixed_storage(values, sizeof(*c->held));
    c->read = fixed_storage(c->place_count, sizeof(*c->read));
    if (!c->group || !c->traits || !c->holder || !c->held || !c->read) return XR_LIR_OUT_OF_MEMORY;
    fixed_groups(c);
    for (uint32_t n = 0; n < c->graph.reachable; ++n) fixed_check(c, c->graph.rpo[n]);
    c->settled = true;
    return XR_LIR_OK;
}
static bool fixed_keep(void *context, uint32_t block) {
    (void)context; (void)block;
    return true;
}

static void fixed_project(void *context, uint32_t block, uint32_t ordinal, XrLirInstructionView *v) {
    Fixed *c = context;
    (void)block; (void)ordinal;
    if (!c->group || (v->result ? !fixed_gone(c, v->result) : !fixed_release(v->op) || !fixed_gone(c, v->operands[0]))) return;
    v->op = XR_LIR_OP_INVALID;
    v->operand_count = 0;
}
static bool fixed_omit(void *context, uint32_t parameter) {
    return fixed_gone(context, parameter);
}
/* The value at PLACE, read again unless this stretch has done so. */
static XrLirStatus fixed_value(Fixed *c, XrLirCopyEmitter *emitter, uint32_t place, XrLirValue *output) {
    const uint32_t holder = c->holder[place];
    if (holder || !c->places[place].base) {
        XR_DCHECK(holder || fixed_lent(c->f, place), "the object of a field that is read is there");
        *output = xr_lir_copy_value(emitter, holder ? holder : place);
        return XR_LIR_OK;
    }
    if (c->read[place].stretch != c->stretch) {
        XrLirValue object = {0};
        XrLirStatus status = fixed_value(c, emitter, c->places[place].base, &object);
        if (status == XR_LIR_OK) status = xr_lir_copy_make(emitter, XR_LIR_PART, c->places[place].type,
            (uint64_t)c->places[place].field + 1, object, &c->read[place].value);
        if (status != XR_LIR_OK) return status;
        c->read[place].stretch = c->stretch;
    }
    *output = c->read[place].value;
    return XR_LIR_OK;
}
/* A reference of its own for what takes VALUE over. */
static XrLirStatus fixed_take(Fixed *c, XrLirCopyEmitter *emitter, uint32_t value) {
    const FixedPlace place = c->places[c->origin[value]];
    XrLirValue from = {0}, made = {0};
    XrLirStatus status = fixed_value(c, emitter, place.base ? place.base : c->origin[value], &from);
    if (status == XR_LIR_OK) status = xr_lir_copy_make(emitter, place.base ? XR_LIR_CLASS_FIELD : place.copy,
        c->f->values[value - 1].type, place.base ? place.field : 0, from, &made);
    if (status == XR_LIR_OK) xr_lir_copy_bind(emitter, value, made);
    return status;
}
static XrLirStatus fixed_uses(Fixed *c, XrLirCopyEmitter *emitter, const XrLirInstructionView *v) {
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t a = 0; a < v->operand_count && status == XR_LIR_OK; ++a) {
        const uint32_t value = v->operands[a];
        if (!fixed_gone(c, value) || fixed_release(v->op)) continue;
        if (xr_lir_internal_operand_retires(c->input, c->f, v, a)) {
            status = fixed_take(c, emitter, value);
            continue;
        }
        XrLirValue read = {0};
        status = fixed_value(c, emitter, c->origin[value], &read);
        if (status == XR_LIR_OK) xr_lir_copy_bind(emitter, value, read);
    }
    for (uint32_t e = 0; e < v->edge_count; ++e) {
        const XrLirBlockData *target = &c->f->blocks[v->edges[e].target - 1];
        const uint32_t offset = xr_lir_edge_parameter_offset(v, e);
        for (uint32_t a = 0; a < v->edges[e].argument_count && status == XR_LIR_OK; ++a)
            if (fixed_gone(c, v->edges[e].arguments[a]) && !fixed_gone(c, target->parameters[offset + a]))
                status = fixed_take(c, emitter, v->edges[e].arguments[a]);
    }
    return status;
}
static XrLirStatus fixed_around(void *context, XrLirCopyEmitter *emitter, uint32_t block, uint32_t ordinal, bool after) {
    Fixed *c = context;
    if (!c->group) return XR_LIR_OK;
    const XrLirInstructionView *v = fixed_at(c, block, ordinal);
    if (after) {
        fixed_leave(c, v);
        return XR_LIR_OK;
    }
    if (!ordinal) fixed_enter(c, block);
    return fixed_uses(c, emitter, v);
}
XR_FUNC XrLirStatus xr_lir_fixed_fields(const XrLirModule *input, XrLirModule **output) {
    if (!output || *output || !xr_lir_module_is_readable(input)) return XR_LIR_INVALID_ARGUMENT;
    bool wanted = false;
    for (uint32_t f = 0; f < input->function_count && !wanted; ++f)
        wanted = fixed_wanted(input, &input->functions[f]);
    if (!wanted) return XR_LIR_OK;
    Fixed c = {0};
    const XrLirCopyPlan plan = {.context = &c, .begin = fixed_begin, .keep_block = fixed_keep, .instruction = fixed_project,
        .end = fixed_end, .around = fixed_around, .omit_parameter = fixed_omit};
    return xr_lir_internal_copy(input, output, &plan);
}
