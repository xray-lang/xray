/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_operand_loans.inc.c - Containers that an expression reads and does not keep
 *
 * KEY CONCEPT:
 *   An operand that a variable or an object holds is lent to the operation
 *   that reads it. What runs until then, the other operands and the operation
 *   itself, must leave it alone. The loan says so to the checker, which treats
 *   it like the loan of a name that was given `ref`. A read that nothing can
 *   disturb gets none. A value that a name, a loop or a match keeps is a
 *   version of its own, so it needs none either.
 */

/* How a value was read: from the place BASE, or from the value BASE that was
 * read itself. PLACES counts the places on the way from there to the value. */
typedef struct SourceOperandStep {
    uint32_t base, places;
    bool nested;
} SourceOperandStep;

enum {
    SOURCE_OPERAND_LENT = 1, /* A container that an expression reads. */
    SOURCE_OPERAND_KEPT = 2, /* A name, a loop or a match goes on with it. */
    SOURCE_OPERAND_EXPOSED = 4 /* Something could change it before its last use is over. */
};

typedef enum SourceOperandRoot {
    SOURCE_ROOT_SETTLED, /* Nothing can change it. */
    SOURCE_ROOT_LOCAL,   /* Only this function can, by its name. */
    SOURCE_ROOT_SHARED   /* Other code can as well. */
} SourceOperandRoot;

static const XrXirInstruction *source_operand_recipe(const SourceReleases *r, uint32_t value) {
    return value < r->parameters || value - r->parameters >= r->body->count ? NULL :
        &r->body->recipes[value - r->parameters].instruction;
}

static bool source_operand_step(const SourceReleases *r, uint32_t value, SourceOperandStep *step) {
    const XrXirInstruction *op = source_operand_recipe(r, value);
    if (!op) return false;
    *step = (SourceOperandStep) {.base = op->args[0], .places = 1,
        .nested = source_recipe_place_kind(r->ctx, op->args[0]) == XR_XIR_PLACE_NONE};
    switch (op->op) {
    case XR_XIR_PLACE_READ: step->places = 0; step->nested = false; return true;
    case XR_XIR_CLASS_GET: step->places = 2; step->nested = false; return true;
    case XR_XIR_STRUCT_GET:
    case XR_XIR_ARRAY_GET: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_MAP_INDEX: case XR_XIR_NULLABLE_UNWRAP: return true;
    /* What these find has no place of its own, so the whole container is lent. */
    case XR_XIR_TUPLE_FIELD: case XR_XIR_MAP_GET: case XR_XIR_ENUM_GET: case XR_XIR_DATA_UNION_GET: step->places = 0; return true;
    default: return false;
    }
}

/* Whether a field of a class or a binding keeps its value for good. */
static bool source_operand_fixed_field(const SourceReleases *r, XrXirType container, int64_t field) {
    const XrXirTypes *types = &r->ctx->types;
    const XrXirTypeNode *node = xr_xir_type_node(types, container);
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || !xr_xir_type_is_class(types, container) || !types->nominals ||
        node->nominal.declaration >= types->nominals->count) return false;
    const XrXirNominalDeclaration *d = &types->nominals->declarations[node->nominal.declaration];
    return field >= 0 && field < d->field_count && !(d->fields[field].flags & XR_XIR_FIELD_MUTABLE);
}

/* Who can change what the place VALUE names, and the binding that it starts at. */
static SourceOperandRoot source_operand_place_root(const SourceReleases *r, uint32_t value, uint32_t *binding) {
    const SourceContext *ctx = r->ctx;
    for (uint32_t steps = 0; steps <= r->body->count; ++steps) {
        const XrXirInstruction *op = source_operand_recipe(r, value);
        *binding = value;
        if (!op) return value < ctx->identities[ctx->function].capture_count ? SOURCE_ROOT_SHARED : SOURCE_ROOT_LOCAL;
        switch (op->op) {
        case XR_XIR_FIELD_PLACE: {
            const XrXirInstruction *object = source_operand_recipe(r, op->args[0]);
            if (object && object->op == XR_XIR_OBJECT_PLACE)
                return source_operand_fixed_field(r, object->type, op->immediate) ? SOURCE_ROOT_SETTLED : SOURCE_ROOT_SHARED;
            value = op->args[0];
            break;
        }
        case XR_XIR_INDEX_PLACE: case XR_XIR_UNWRAP_PLACE: case XR_XIR_LOAN_PLACE: case XR_XIR_PLACE_BORROW:
            value = op->args[0];
            break;
        case XR_XIR_SLOT_PLACE: return ctx->slots[op->immediate].mutable ? SOURCE_ROOT_SHARED : SOURCE_ROOT_SETTLED;
        case XR_XIR_LOCAL_NEW: case XR_XIR_LOCAL_UNINIT: return r->addressed[value] ? SOURCE_ROOT_SHARED : SOURCE_ROOT_LOCAL;
        default: return SOURCE_ROOT_SHARED;
        }
    }
    return SOURCE_ROOT_SHARED;
}

/* The same for what VALUE was read from. A value that was made here belongs to
 * nobody else. */
static SourceOperandRoot source_operand_root(const SourceReleases *r, const uint8_t *flags, uint32_t value,
    uint32_t *binding) {
    SourceOperandStep step;
    for (uint32_t steps = 0; steps <= r->body->count && !(flags[value] & SOURCE_OPERAND_KEPT) &&
        source_operand_step(r, value, &step); ++steps) {
        const XrXirInstruction *op = source_operand_recipe(r, value);
        if (op->op == XR_XIR_CLASS_GET) {
            *binding = UINT32_MAX;
            return source_operand_fixed_field(r, source_recipe_type(r->ctx, op->args[0]), op->immediate) ?
                SOURCE_ROOT_SETTLED : SOURCE_ROOT_SHARED;
        }
        if (!step.nested) return source_operand_place_root(r, step.base, binding);
        value = step.base;
    }
    return SOURCE_ROOT_SETTLED;
}

static bool source_operand_calls(XrXirOp op) {
    return xr_xir_op_passes_arguments(op) || op == XR_XIR_CALL_INDIRECT || op == XR_XIR_INVOKE_INDIRECT ||
        xr_xir_op_is_requirement(op);
}

/* Whether something between the read of VALUE and its use USE, or that use
 * itself, could disturb it. The recipes of one expression stand in the order
 * in which they run, also where a part of it has blocks of its own. */
static bool source_operand_exposed(const SourceReleases *r, const uint8_t *flags, uint32_t value, uint32_t use) {
    uint32_t binding, other;
    const bool shared = source_operand_root(r, flags, value, &binding) == SOURCE_ROOT_SHARED;
    for (uint32_t i = value - r->parameters + 1; i <= use; ++i) {
        const XrXirInstruction *op = &r->body->recipes[i].instruction;
        const uint32_t *ids = NULL;
        const bool reads = source_release_writes_nothing(op->op);
        if (shared && (source_operand_calls(op->op) || (i < use && !reads))) return true;
        if (reads && op->op != XR_XIR_PLACE_BORROW) continue;
        for (uint32_t a = 0, count = source_release_operands(r, op, &ids); a < count; ++a) {
            const XrXirInstruction *from = source_operand_recipe(r, ids[a]);
            if (!from || (from->op != XR_XIR_PLACE_BORROW && source_recipe_place_kind(r->ctx, ids[a]) == XR_XIR_PLACE_NONE)) continue;
            if (source_operand_place_root(r, ids[a], &other) == SOURCE_ROOT_LOCAL && other == binding) return true;
        }
    }
    return false;
}

/* A container, or a value with one in it. Everything else that an expression
 * reads is a value that no write reaches. */
static bool source_operand_container(SourceContext *ctx, XrXirType type, uint32_t depth) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types, type);
    if (!node) return false;
    if (depth > 16) return true; /* A loan too many only asks for a name. */
    switch (node->kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET: return true;
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_FIXED_ARRAY: return source_operand_container(ctx, node->element, depth + 1);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (source_operand_container(ctx, node->parameters[p].type, depth + 1)) return true;
        return false;
    case XR_XIR_TYPE_NOMINAL:
        if (xr_xir_type_is_class(&ctx->types, type)) return false;
        for (uint32_t f = 0; f < node->nominal.field_count && node->nominal.fields; ++f)
            if (source_operand_container(ctx, node->nominal.fields[f], depth + 1)) return true;
        return false;
    default: return false;
    }
}

/* Whether operand A of the operation becomes part of a value of its own, or passes to another owner. */
static bool source_operand_stored(const SourceReleases *r, const XrXirInstruction *op, uint32_t a) {
    switch (op->op) {
    case XR_XIR_COPY: case XR_XIR_LOCAL_NEW: case XR_XIR_PLACE_INIT: case XR_XIR_PLACE_WRITE: case XR_XIR_FUNCTION_REF:
    case XR_XIR_ARRAY_NEW: case XR_XIR_ARRAY_REPEAT: case XR_XIR_FIXED_ARRAY_NEW: case XR_XIR_FIXED_ARRAY_UPDATE:
    case XR_XIR_MAP_NEW: case XR_XIR_MAP_LITERAL: case XR_XIR_SET_NEW: case XR_XIR_STRUCT_NEW: case XR_XIR_CLASS_NEW:
    case XR_XIR_TUPLE_NEW: case XR_XIR_ENUM_NEW: case XR_XIR_JSON_VALUE_INJECT: case XR_XIR_TASK_LOCAL_PUSH:
    case XR_XIR_GENERATOR_NEW: case XR_XIR_CHANNEL_PRODUCE: case XR_XIR_CHANNEL_SEND: case XR_XIR_CHANNEL_TRY_SEND:
    case XR_XIR_CHANNEL_SEND_TIMEOUT: case XR_XIR_CHANNEL_SELECT: case XR_XIR_CHANNEL_RECV_OR: return true;
    case XR_XIR_ARRAY_PUSH: case XR_XIR_ARRAY_SET: case XR_XIR_STRUCT_SET: case XR_XIR_CLASS_SET: case XR_XIR_MAP_SET:
    case XR_XIR_SET_ADD: return a > 0;
    default: return xr_xir_op_is_spawn(op->op) || source_release_takes(r, op, a);
    }
}

static bool source_operand_wraps(XrXirOp op) {
    return op == XR_XIR_NULLABLE_SOME || op == XR_XIR_DATA_UNION_INJECT;
}

/* The read that VALUE stands for. A container that becomes a nullable one or
 * a case of a union on the way to its use is still the same container. */
static uint32_t source_operand_read(const SourceReleases *r, const uint8_t *flags, uint32_t value) {
    const XrXirInstruction *op;
    while (!(flags[value] & SOURCE_OPERAND_KEPT) && (op = source_operand_recipe(r, value)) && source_operand_wraps(op->op))
        value = op->args[0];
    return value;
}

/* The instructions that make the loan of VALUE: every place on the way to it, and the loan. */
static uint32_t source_operand_size(const SourceReleases *r, uint32_t value) {
    SourceOperandStep step;
    uint32_t size = 1;
    while (source_operand_step(r, value, &step)) {
        size += step.places;
        if (!step.nested) break;
        value = step.base;
    }
    return size;
}

static bool source_operand_row(SourceReleases *r, uint32_t at, uint32_t value, SourceRowKind kind, uint32_t size) {
    if (!source_release_reserve(r)) return false;
    uint32_t *link = &r->rows_at[at];
    /* A use counts before anything is released, and a loan starts right in front of its read. */
    while (kind == SOURCE_ROW_LEND && *link != SOURCE_RELEASE_NONE) link = &r->rows[*link].next;
    r->rows[r->row_count] = (SourceReleaseRow) {.next = *link, .value = value, .kind = kind, .size = size};
    *link = r->row_count++;
    r->planned += size;
    return true;
}

/* The recipe that runs next when recipe USE of block B is done. */
static uint32_t source_operand_behind(const SourceReleases *r, uint32_t b, uint32_t use) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    const XrXirInstruction *op = &r->body->recipes[use].instruction;
    if (use + 1 < block->first + block->count) return use + 1;
    return source_recipe_roles[op->op].edges ? source_release_entry(r, op->targets[0]) : SOURCE_RELEASE_NONE;
}

/* Note which reads the expressions of the function hand to their operations, and
 * which ones something else goes on with. */
static bool source_operand_inventory(SourceReleases *r, uint8_t *flags) {
    SourceContext *ctx = r->ctx;
    SourceFunction *body = r->body;
    bool any = false;
    for (const SourceNesting *nesting = body->nestings; nesting; nesting = nesting->next)
        if (nesting->kind == SOURCE_NESTING_BINDING) flags[nesting->name] |= SOURCE_OPERAND_KEPT;
    for (uint32_t i = 0; i < body->count; ++i)
        if (body->recipes[i].held) flags[r->parameters + i] |= SOURCE_OPERAND_KEPT;
    for (uint32_t b = 0; b < body->block_count; ++b) {
        const XrXirBlock *block = &body->blocks[b].block;
        if (!source_release_live_block(r, b)) continue;
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const uint32_t value = r->parameters + i;
            uint32_t binding;
            SourceOperandStep step;
            if (flags[value] || !source_operand_step(r, value, &step) ||
                !source_operand_container(ctx, source_recipe_type(ctx, value), 0) ||
                source_operand_root(r, flags, value, &binding) == SOURCE_ROOT_SETTLED) continue;
            flags[value] = SOURCE_OPERAND_LENT;
            any = true;
        }
    }
    return any;
}

/* Visit every use of a lent operand: find out which ones are exposed, or, when
 * ROWS says so, note behind each use that it has run. */
static bool source_operand_uses(SourceReleases *r, uint8_t *flags, bool rows) {
    SourceFunction *body = r->body;
    for (uint32_t b = 0; b < body->block_count; ++b) {
        const XrXirBlock *block = &body->blocks[b].block;
        if (!source_release_live_block(r, b)) continue;
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &body->recipes[i].instruction;
            const uint32_t *ids = NULL;
            if (source_operand_wraps(op->op)) continue; /* What reads the wrapped value uses it. */
            for (uint32_t a = 0, count = source_release_operands(r, op, &ids); a < count; ++a) {
                const uint32_t value = source_operand_read(r, flags, ids[a]);
                if (!(flags[value] & SOURCE_OPERAND_LENT) || source_operand_stored(r, op, a)) continue;
                if (!rows) {
                    if (source_operand_exposed(r, flags, value, i)) flags[value] |= SOURCE_OPERAND_EXPOSED;
                } else if (flags[value] & SOURCE_OPERAND_EXPOSED) {
                    const uint32_t at = source_operand_behind(r, b, i);
                    if (at != SOURCE_RELEASE_NONE && !source_operand_row(r, at, value, SOURCE_ROW_USED, 1)) return false;
                }
            }
        }
    }
    return true;
}

/* Find what the expressions of the function read, do not keep, and could lose. */
static bool source_operand_find(SourceReleases *r) {
    r->operands = source_scratch(r->ctx, (size_t) r->parameters + r->body->count, sizeof(*r->operands), true);
    if (!r->operands) return false;
    if (source_operand_inventory(r, r->operands)) return source_operand_uses(r, r->operands, false);
    xr_compile_resources_free(r->operands);
    r->operands = NULL;
    return true;
}

/* The way to a lent operand stays: the object that has the field, and the key of an element. */
static bool source_operand_way(SourceReleases *r, uint32_t value) {
    SourceOperandStep step;
    for (uint32_t read = value; source_operand_step(r, read, &step); read = step.base) {
        const XrXirInstruction *op = source_operand_recipe(r, read);
        if (op->op == XR_XIR_ARRAY_GET || op->op == XR_XIR_FIXED_ARRAY_GET || op->op == XR_XIR_MAP_INDEX) {
            if (!source_release_lend(r, op->args[1], value)) return false;
        }
        if (!step.nested) return source_release_lend(r, step.base, value);
    }
    return true;
}

/* Write down where each loan of an operand starts, and every use that it lasts for. */
static bool source_operand_rows(SourceReleases *r) {
    if (!source_operand_uses(r, r->operands, true)) return false;
    for (uint32_t i = 0; i < r->body->count; ++i) {
        const uint32_t value = r->parameters + i;
        if ((r->operands[value] & SOURCE_OPERAND_EXPOSED) &&
            !source_operand_row(r, i, value, SOURCE_ROW_LEND, source_operand_size(r, value))) return false;
    }
    return true;
}

/* Write the places on the way to VALUE and return the last one. */
static bool source_operand_place(SourceContext *ctx, const SourceReleases *r, const uint32_t *map, uint32_t value,
    XrXirInstruction *instructions, uint32_t *emitted, uint32_t *place) {
    SourceOperandStep step;
    const XrXirInstruction *op = source_operand_recipe(r, value);
    if (!source_operand_step(r, value, &step)) return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "operand loan has no place");
    if (step.nested) {
        if (!source_operand_place(ctx, r, map, step.base, instructions, emitted, place)) return false;
    } else *place = map[step.base];
    if (!step.places) return true;
    XrXirInstruction next = {.op = XR_XIR_FIELD_PLACE, .type = op->type, .args = {*place}, .immediate = op->immediate};
    switch (op->op) {
    case XR_XIR_CLASS_GET:
        instructions[*emitted] = (XrXirInstruction) {.op = XR_XIR_OBJECT_PLACE,
            .type = source_recipe_type(ctx, step.base), .args = {*place}};
        next.args[0] = r->parameters + (*emitted)++;
        break;
    case XR_XIR_ARRAY_GET: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_MAP_INDEX:
        next.op = XR_XIR_INDEX_PLACE;
        next.args[1] = map[op->args[1]];
        next.immediate = 0;
        break;
    case XR_XIR_NULLABLE_UNWRAP:
        next.op = XR_XIR_UNWRAP_PLACE;
        next.immediate = 0;
        break;
    default: break;
    }
    instructions[*emitted] = next;
    *place = r->parameters + (*emitted)++;
    return true;
}

/* Write the loan of VALUE in front of its read and note it in LENT. */
static bool source_operand_lend(SourceContext *ctx, const uint32_t *map, uint32_t value,
    XrXirInstruction *instructions, uint32_t *emitted, uint32_t *lent) {
    const SourceReleases r = {.ctx = ctx, .body = &ctx->bodies[ctx->function],
        .parameters = ctx->functions[ctx->function].parameter_count};
    uint32_t place = 0;
    XrXirType type;
    if (!source_operand_place(ctx, &r, map, value, instructions, emitted, &place)) return false;
    /* A place on the way holds the type that is read out of it, unless the whole container is lent. */
    const XrXirType held = place < r.parameters ? ctx->functions[ctx->function].parameters[place] : instructions[place - r.parameters].type;
    if (!source_intern_type(ctx, (XrXirTypeNode) {.kind = XR_XIR_TYPE_SLICE,
        .element = xr_xir_type_is_cell(&ctx->types, held) ? xr_xir_cell_element(&ctx->types, held) : held}, &type)) return false;
    instructions[*emitted] = (XrXirInstruction) {.op = XR_XIR_PLACE_LOAN, .type = type, .args = {place}};
    lent[value] = r.parameters + (*emitted)++;
    return true;
}
