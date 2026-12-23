/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_release.inc.c - Where the temporaries of a full expression end
 *
 * KEY CONCEPT:
 *   A temporary that reaches an identity lives until its full expression ends,
 *   on every way out. Nobody can tell when plain storage goes, so it goes right
 *   after its last use and a write that follows finds one owner less.
 */
#include "xxir_owner_type.h"

#define SOURCE_RELEASE_NONE UINT32_MAX

typedef struct SourceTemporary {
    uint32_t recipe, block; /* Its definition. */
    uint32_t statement; /* The full expression that holds it, or zero when its last use ends it. */
    uint32_t since;     /* The read of the place that owns the same object, or its own definition. */
    uint32_t bit;       /* Its place in the block sets, or none while one block sees all of it. */
    uint32_t last;      /* One plus its last use in the block under work. */
    bool taken;         /* That use takes it over. */
    bool shared;        /* A place owned the same object when this one was read. */
    bool untracked;     /* Something this pass does not follow borrows from it. */
} SourceTemporary;

typedef struct SourceReleaseRow { uint32_t next, recipe; } SourceReleaseRow;

/* The rows released in front of each recipe. */
typedef struct SourceReleasePlan {
    uint32_t *first; /* By recipe: its first row, or none. */
    SourceReleaseRow *rows;
    uint32_t count;
} SourceReleasePlan;

typedef struct SourceReleases {
    SourceContext *ctx;
    SourceFunction *body;
    uint32_t parameters;
    XrXirType result;
    SourceTemporary *values;
    uint32_t value_count;
    uint32_t *owner; /* One plus the temporary that a use of this recipe's value keeps. */
    uint32_t *write; /* One plus the last recipe of the block up to here that can change a place. */
    uint32_t *run;   /* The first later recipe of another full expression, or the end of the block. */
    uint32_t *parents; /* By full expression: the one around it. The copies follow the written ones. */
    uint32_t statement_base, statement_count, parent_count;
    uint32_t *rows_at; /* The first row to release in front of a recipe. */
    uint32_t *bits;  /* The temporary of each bit. */
    uint32_t bit_count, words;
    uint64_t *live;  /* What each block and the ones behind it still use. */
    uint64_t *held;  /* What every way into each block still holds. */
    uint64_t *need, *joined, *out; /* Behind the block under work: used, merged into a PHI, held. */
    bool *reached;
    SourceReleaseRow *rows;
    uint32_t row_count, row_capacity;
} SourceReleases;

static XrXirOwnerKind source_owner_kind(SourceContext *ctx, XrXirType type) {
    if (!xr_xir_type_node(&ctx->types, type)) return xr_xir_type_owner_kind(&ctx->types, type, NULL);
    uint32_t index = (uint32_t) type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (ctx->owner_kind_count < ctx->types.count) {
        uint32_t count = ctx->types.count + ctx->types.count / 2;
        uint8_t *kinds = source_alloc(ctx, count, sizeof(*kinds));
        uint32_t *work = source_alloc(ctx, count, 3 * sizeof(*work));
        if (!kinds || !work || !source_copy_bytes(ctx, NULL, kinds, ctx->owner_kinds, ctx->owner_kind_count))
            return XR_XIR_OWNER_NONE;
        source_retire_array(ctx, ctx->owner_kinds);
        source_retire_array(ctx, ctx->owner_work);
        ctx->owner_kinds = kinds;
        ctx->owner_work = work;
        ctx->owner_kind_count = count;
    }
    if (!ctx->owner_kinds[index])
        ctx->owner_kinds[index] = (uint8_t) (1 + xr_xir_type_owner_kind(&ctx->types, type, ctx->owner_work));
    return (XrXirOwnerKind) (ctx->owner_kinds[index] - 1);
}

/* How many of the inline operands of an operation are values. */
static uint32_t source_recipe_value_count(SourceContext *ctx, const XrXirInstruction *op, XrXirType result) {
    if (op->op == XR_XIR_RETURN) return result != XR_XIR_UNIT;
    if (op->op == XR_XIR_GENERATOR_YIELD) return xr_xir_iterator_element(&ctx->types, result) != XR_XIR_UNIT;
    if (op->op == XR_XIR_NULLABLE_SOME && xr_xir_nullable_is_unit(&ctx->types, op->type)) return 0;
    if (op->op == XR_XIR_SLOT_INIT || op->op == XR_XIR_SLOT_STORE)
        return xr_xir_slot_payload_operands(ctx->slots, ctx->slot_count, op);
    if (xr_xir_op_makes_cell(op->op)) return xr_xir_cell_payload_operands(&ctx->types, op->type, op->op);
    if (op->op == XR_XIR_CELL_WRITE || op->op == XR_XIR_CELL_LOCAL_WRITE) {
        const SourceFunction *body = &ctx->bodies[ctx->function];
        const XrXirFunction *function = &ctx->functions[ctx->function];
        uint32_t cell = op->args[0], recipe = cell - function->parameter_count;
        if (cell < function->parameter_count)
            return xr_xir_cell_payload_operands(&ctx->types, function->parameters[cell], op->op);
        if (recipe < body->count)
            return xr_xir_cell_payload_operands(&ctx->types, body->recipes[recipe].instruction.type, op->op);
    }
    return source_recipe_roles[op->op].values;
}

/* The operation reads a value out of a place that keeps it. */
static bool source_release_reads_place(XrXirOp op) {
    switch (op) {
    case XR_XIR_CELL_READ: case XR_XIR_LOCAL_READ: case XR_XIR_PLACE_READ: case XR_XIR_SLOT_LOAD:
    case XR_XIR_ARRAY_GET: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_MAP_GET: case XR_XIR_MAP_INDEX:
    case XR_XIR_STRUCT_GET: case XR_XIR_CLASS_GET: case XR_XIR_TUPLE_FIELD: case XR_XIR_ENUM_GET:
    case XR_XIR_DATA_UNION_GET: case XR_XIR_NULLABLE_UNWRAP: case XR_XIR_COPY: return true;
    default: return false;
    }
}

/* Neither writes a place nor runs code that could. */
static bool source_release_writes_nothing(XrXirOp op) {
    if (source_release_reads_place(op) || xr_xir_place_op_kind(op) != XR_XIR_PLACE_NONE) return true;
    if ((op >= XR_XIR_ADD_INT && op <= XR_XIR_LT_INT) || (op >= XR_XIR_SUB_INT && op <= XR_XIR_SHR_INT) ||
        (op >= XR_XIR_CONVERT_NUMBER && op <= XR_XIR_GE_FLOAT) || (op >= XR_XIR_ADD_FLOAT && op <= XR_XIR_DIV_FLOAT))
        return true;
    switch (op) {
    case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT: case XR_XIR_CONST_FLOAT: case XR_XIR_CONST_RUNE: case XR_XIR_CONST_STRING:
    case XR_XIR_ARRAY_LEN: case XR_XIR_ARRAY_CAPACITY: case XR_XIR_HASH_LEN: case XR_XIR_HASH_CONTAINS:
    case XR_XIR_STRING_LEN: case XR_XIR_EQ_STRING: case XR_XIR_NE_STRING: case XR_XIR_ENUM_TAG:
    case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME: case XR_XIR_NULLABLE_IS_SOME: case XR_XIR_DATA_UNION_IS:
    case XR_XIR_RANGE_CHECK: case XR_XIR_INDEX_CHECK: case XR_XIR_FIXED_ARRAY_LEN: return true;
    default: return false;
    }
}

static bool source_release_takes(const SourceReleases *r, const XrXirInstruction *op, uint32_t argument) {
    SourceContext *ctx = r->ctx;
    switch (op->op) {
    case XR_XIR_RETURN: case XR_XIR_THROW: case XR_XIR_GENERATOR_YIELD: case XR_XIR_VALUE_TAKE: case XR_XIR_CELL_NEW_TAKE:
        return !argument;
    /* The error keeps its owner when only its static type changes. */
    case XR_XIR_ERROR_ERASE: case XR_XIR_ERROR_NARROW: return true;
    case XR_XIR_CELL_WRITE_TAKE: return argument == 1;
    default: break;
    }
    const XrXirFunction *function = &ctx->functions[ctx->function];
    if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
        uint32_t callee = (uint32_t) op->immediate;
        const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types, callee < r->parameters ?
            function->parameters[callee] : r->body->recipes[callee - r->parameters].instruction.type);
        return signature && argument < signature->parameter_count && signature->parameters[argument].mode == XR_PARAM_MOVE;
    }
    if (op->op != XR_XIR_CALL && op->op != XR_XIR_INVOKE && !xr_xir_op_is_spawn(op->op)) return false;
    uint32_t prefix = xr_xir_op_is_scoped_spawn(op->op) ? 1u : 0u;
    const XrXirFunction *callee = &ctx->functions[op->immediate];
    return argument >= prefix && argument - prefix < callee->parameter_count &&
        xr_xir_declared_parameter_mode(&ctx->types, callee->parameters[argument - prefix], callee->consume_parameters,
            callee->consume_parameter_count, argument - prefix) == XR_PARAM_MOVE;
}

/* The operands of one operation. A PHI reads its operands on the edges. */
static uint32_t source_release_operands(const SourceReleases *r, const XrXirInstruction *op, const uint32_t **ids) {
    if (op->op == XR_XIR_PHI) return 0;
    if (!xr_xir_op_uses_operand_table(op->op)) {
        *ids = op->args;
        return source_recipe_value_count(r->ctx, op, r->result);
    }
    if (op->args[1]) *ids = r->body->operands + op->args[0];
    return op->args[1];
}

static SourceTemporary *source_release_owner(const SourceReleases *r, uint32_t value) {
    uint32_t owner = value < r->parameters ? 0 : r->owner[value - r->parameters];
    return owner && owner != SOURCE_RELEASE_NONE ? &r->values[owner - 1] : NULL;
}

static bool source_release_live_block(const SourceReleases *r, uint32_t block) {
    return r->body->blocks[block].runtime != UINT32_MAX;
}

/* The values that belong to their full expression alone. A named one lives
 * as long as its scope, and a literal is part of the program. */
static bool source_release_candidate(const SourceReleases *r, uint32_t recipe, XrXirOwnerKind *kind) {
    const XrXirInstruction *op = &r->body->recipes[recipe].instruction;
    const XrXirTypes *types = &r->ctx->types;
    /* The value of a checked call arrives with the marker of its normal edge. */
    if (op->type == XR_XIR_UNIT || r->owner[recipe] || source_recipe_roles[op->op].edges ||
        xr_xir_place_op_kind(op->op) != XR_XIR_PLACE_NONE) return false;
    *kind = source_owner_kind(r->ctx, op->type);
    if (*kind != XR_XIR_OWNER_STORAGE && *kind != XR_XIR_OWNER_IDENTITY) return false;
    const XrXirTypeNode *node = xr_xir_type_node(types, op->type);
    if (op->type == XR_XIR_BUFFER_STORAGE || op->type == XR_XIR_ERROR ||
        (node && (node->kind == XR_XIR_TYPE_CELL || node->kind == XR_XIR_TYPE_TASK || node->kind == XR_XIR_TYPE_CALLABLE ||
            node->kind == XR_XIR_TYPE_ITERATOR || node->kind == XR_XIR_TYPE_UNION))) return false;
    return op->op != XR_XIR_CONST_STRING && op->op != XR_XIR_INVOKE_ERROR && op->op != XR_XIR_ERROR_NARROW &&
        op->op != XR_XIR_ERROR_ERASE;
}

static bool source_release_inventory(SourceReleases *r) {
    SourceFunction *body = r->body;
    for (const SourceLexicalEvent *event = body->lexical_events; event; event = event->next)
        if (event->event.kind == XIR_LEXICAL_BIND && event->event.value != UINT32_MAX && event->event.value >= r->parameters)
            r->owner[event->event.value - r->parameters] = SOURCE_RELEASE_NONE;
    for (uint32_t b = 0; b < body->block_count; ++b) {
        if (!source_release_live_block(r, b)) continue;
        const XrXirBlock *block = &body->blocks[b].block;
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &body->recipes[i].instruction;
            XrXirOwnerKind kind;
            if (!source_release_candidate(r, i, &kind)) continue;
            SourceTemporary *value = &r->values[r->value_count++];
            *value = (SourceTemporary){.recipe = i, .block = b, .bit = SOURCE_RELEASE_NONE, .since = i,
                .statement = kind == XR_XIR_OWNER_IDENTITY ? body->recipes[i].lexical_statement : 0,
                .shared = source_release_reads_place(op->op)};
            r->owner[i] = r->value_count;
        }
    }
    return r->ctx->diagnostic.status == XR_XIR_OK;
}

/* A place and a method of a receiver keep the owner they name. Whatever else
 * borrows, or stores a borrow, takes its owner out of this pass. */
static void source_release_borrows(SourceReleases *r, uint32_t recipe) {
    const XrXirInstruction *op = &r->body->recipes[recipe].instruction;
    const uint32_t *ids = NULL;
    uint32_t count = source_release_operands(r, op, &ids);
    if (!count) return;
    SourceTemporary *source = source_release_owner(r, ids[0]);
    if (xr_xir_place_op_kind(op->op) != XR_XIR_PLACE_NONE || op->op == XR_XIR_CELL_PROJECT || op->op == XR_XIR_CLASS_METHOD_REF) {
        if (source) r->owner[recipe] = r->owner[ids[0] - r->parameters];
        return;
    }
    SourceTemporary *value = source_release_owner(r, r->parameters + recipe);
    if (value && value->shared && source) {
        value->since = source->shared ? source->since : value->since;
        /* A copy can be all that is left of what it copies. */
        value->shared = source->shared || (op->op != XR_XIR_COPY && source->statement == value->statement);
    }
    if (op->op != XR_XIR_FUNCTION_REF && (op->type == XR_XIR_UNIT ||
        source_owner_kind(r->ctx, op->type) != XR_XIR_OWNER_BORROWED)) return;
    for (uint32_t a = 0; a < count; ++a)
        if ((source = source_release_owner(r, ids[a]))) source->untracked = true;
}

static bool source_release_has(const uint64_t *set, uint32_t bit) { return set[bit / 64] >> (bit % 64) & 1; }
static void source_release_put(uint64_t *set, uint32_t bit) { set[bit / 64] |= UINT64_C(1) << (bit % 64); }

/* The bit of a value that needs the flow, or none. */
static uint32_t source_release_bit(const SourceReleases *r, const SourceTemporary *value) {
    return value && !value->untracked && r->words ? value->bit : SOURCE_RELEASE_NONE;
}

static void source_release_use(const SourceReleases *r, uint32_t b, uint32_t value, uint32_t recipe, bool taken) {
    SourceTemporary *owner = source_release_owner(r, value);
    if (!owner) return;
    owner->taken = taken || (owner->taken && owner->last == recipe + 1);
    owner->last = recipe + 1;
    if (source_release_bit(r, owner) != SOURCE_RELEASE_NONE && owner->block != b)
        source_release_put(&r->live[(size_t) b * r->words], owner->bit);
}

/* Note every use in one block, in order. */
static void source_release_scan(const SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &r->body->recipes[i].instruction;
        const uint32_t *ids = NULL;
        uint32_t count = source_release_operands(r, op, &ids);
        for (uint32_t a = 0; a < count; ++a) source_release_use(r, b, ids[a], i, source_release_takes(r, op, a));
        if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT)
            source_release_use(r, b, (uint32_t) op->immediate, i, false);
    }
}

static void source_release_spread(SourceReleases *r, uint32_t value, uint32_t block) {
    SourceTemporary *owner = source_release_owner(r, value);
    if (!owner || owner->block == block) return;
    owner->bit = 0;
    /* A cleanup that names a value of the code around it runs on exits that
     * this value never reached. */
    owner->untracked |= r->body->blocks[owner->block].copy != r->body->blocks[block].copy;
}

/* A value that another block uses, or that leaves on an edge, needs the flow. */
static void source_release_locality(SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &r->body->recipes[i].instruction;
        const uint32_t *ids = NULL;
        source_release_borrows(r, i);
        for (uint32_t a = 0, count = source_release_operands(r, op, &ids); a < count; ++a)
            source_release_spread(r, ids[a], b);
        if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT)
            source_release_spread(r, (uint32_t) op->immediate, b);
        for (uint32_t a = 0; op->op == XR_XIR_PHI && a < op->args[1]; a += 2) {
            uint32_t from = r->body->operands[op->args[0] + a], value = r->body->operands[op->args[0] + a + 1];
            SourceTemporary *owner = source_release_owner(r, value);
            if (owner) owner->bit = 0;
            source_release_spread(r, value, from);
        }
    }
}

static uint32_t *source_release_parent(const SourceReleases *r, uint32_t statement) {
    uint32_t at = statement & SOURCE_LEXICAL_COPY ? r->statement_count + (statement & ~SOURCE_LEXICAL_COPY) :
        statement - r->statement_base;
    return at < r->parent_count ? &r->parents[at] : NULL;
}

/* Note which full expression each one stands in. */
static bool source_release_statements(SourceReleases *r) {
    uint32_t first = UINT32_MAX, last = 0;
    for (const SourceLexicalEvent *event = r->body->lexical_events; event; event = event->next) {
        uint32_t statement = event->event.statement;
        if (event->event.kind != XIR_LEXICAL_TEMP_BEGIN || statement & SOURCE_LEXICAL_COPY) continue;
        if (statement < first) first = statement;
        if (statement > last) last = statement;
    }
    r->statement_base = first;
    r->statement_count = first <= last ? last - first + 1 : 0;
    r->parent_count = r->statement_count + r->body->statement_copies;
    if (!r->parent_count) return true;
    r->parents = source_scratch(r->ctx, r->parent_count, sizeof(*r->parents), true);
    if (!r->parents) return false;
    for (const SourceLexicalEvent *event = r->body->lexical_events; event; event = event->next) {
        uint32_t *parent = event->event.kind == XIR_LEXICAL_TEMP_BEGIN ?
            source_release_parent(r, event->event.statement) : NULL;
        if (parent) *parent = event->event.parent_statement;
    }
    return true;
}

/* Whether a recipe belongs to a full expression, or to one nested in it. */
static bool source_release_within(const SourceReleases *r, uint32_t recipe, uint32_t statement) {
    const SourceInstructionRecipe *here = &r->body->recipes[recipe];
    if (here->lexical_statement == statement) return true;
    uint32_t at = here->lexical_parent_statement;
    while (at && at != statement) {
        const uint32_t *parent = source_release_parent(r, at);
        at = parent ? *parent : 0;
    }
    return at == statement;
}

static uint32_t source_release_entry(const SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t i = block->first;
    while (i < block->first + block->count && r->body->recipes[i].instruction.op == XR_XIR_PHI) ++i;
    XrXirOp op = i < block->first + block->count ? r->body->recipes[i].instruction.op : XR_XIR_INVALID;
    return i + (op == XR_XIR_INVOKE_RESULT || op == XR_XIR_INVOKE_ERROR || op == XR_XIR_INVOKE_DISCARD);
}

/* The recipe of block B that a value held from recipe FROM on is released in
 * front of, or none while it is needed longer, leaves on an edge or ends with
 * the program. */
static uint32_t source_release_point(const SourceReleases *r, uint32_t b, const SourceTemporary *value, uint32_t from) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t end = block->first + block->count;
    bool kept = false;
    if (value->last > from && value->last <= end) {
        /* The value lives on in the copy or in the binding made of it. */
        XrXirOp use = r->body->recipes[value->last - 1].instruction.op;
        kept = use == XR_XIR_COPY || use == XR_XIR_CELL_NEW;
        from = value->last;
    }
    while (!kept && value->statement && from < end && source_release_within(r, from, value->statement)) from = r->run[from];
    XrXirOp last = r->body->recipes[end - 1].instruction.op;
    bool ends = from + 1 == end && (last == XR_XIR_PANIC_ERROR || last == XR_XIR_MATCH_FAIL);
    return from < end && !ends ? from : SOURCE_RELEASE_NONE;
}

/* The rows at one recipe run from the newest temporary to the oldest. */
static bool source_release_row(SourceReleases *r, uint32_t at, const SourceTemporary *value) {
    if (r->row_count == r->row_capacity) {
        uint32_t capacity = r->row_capacity ? r->row_capacity * 2 : r->value_count + 8;
        SourceReleaseRow *rows = source_scratch(r->ctx, capacity, sizeof(*rows), false);
        if (!rows) return false;
        if (r->row_count) memcpy(rows, r->rows, r->row_count * sizeof(*rows));
        xr_compile_resources_free(r->rows);
        r->rows = rows;
        r->row_capacity = capacity;
    }
    uint32_t *link = &r->rows_at[at];
    while (*link != SOURCE_RELEASE_NONE && r->rows[*link].recipe > value->recipe) link = &r->rows[*link].next;
    r->rows[r->row_count] = (SourceReleaseRow) {*link, value->recipe};
    *link = r->row_count++;
    return true;
}

/* The values that one block defines, uses and gives up. */
static bool source_release_local(SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t written = 0;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        if (!source_release_writes_nothing(r->body->recipes[i].instruction.op)) written = i + 1;
        r->write[i] = written;
    }
    for (uint32_t i = block->first + block->count; i-- > block->first;) {
        const SourceInstructionRecipe *here = &r->body->recipes[i], *next = here + 1;
        bool more = i + 1 < block->first + block->count && here->lexical_statement == next->lexical_statement &&
            here->lexical_parent_statement == next->lexical_parent_statement;
        r->run[i] = more ? r->run[i + 1] : i + 1;
    }
    source_release_scan(r, b);
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        SourceTemporary *value = source_release_owner(r, r->parameters + i);
        if (!value || value->recipe != i || value->untracked || value->bit != SOURCE_RELEASE_NONE) continue;
        bool used = value->last > i;
        if (used && value->taken) continue;
        /* The place still holds the object, so nobody sees this owner go. */
        if (value->shared && (!used || r->write[value->last - 1] <= value->since)) value->statement = 0;
        uint32_t at = source_release_point(r, b, value, i + 1);
        if (at == SOURCE_RELEASE_NONE) value->bit = 0;
        else if (!source_release_row(r, at, value)) return false;
    }
    return true;
}

/* What the blocks behind B use, and what its edges merge into a PHI. */
static void source_release_behind(const SourceReleases *r, uint32_t b) {
    const SourceBlockRecipe *block = &r->body->blocks[b];
    const XrXirInstruction *last = &r->body->recipes[block->block.first + block->block.count - 1].instruction;
    uint32_t edges = source_recipe_roles[last->op].edges;
    memset(r->need, 0, r->words * sizeof(*r->need));
    memset(r->joined, 0, r->words * sizeof(*r->joined));
    for (uint32_t e = 0; e < edges + (block->block.unwind != 0); ++e) {
        uint32_t target = e < edges ? last->targets[e] : block->block.unwind - 1;
        for (uint32_t w = 0; w < r->words; ++w) r->need[w] |= r->live[(size_t) target * r->words + w];
        const XrXirBlock *next = &r->body->blocks[target].block;
        for (uint32_t i = next->first; i < next->first + next->count; ++i) {
            const XrXirInstruction *phi = &r->body->recipes[i].instruction;
            if (phi->op != XR_XIR_PHI) break;
            for (uint32_t a = 0; a < phi->args[1]; a += 2) {
                const uint32_t *input = r->body->operands + phi->args[0] + a;
                uint32_t bit = source_release_bit(r, source_release_owner(r, input[1]));
                if (input[0] == b && bit != SOURCE_RELEASE_NONE) source_release_put(r->joined, bit);
            }
        }
    }
}

static void source_release_liveness(SourceReleases *r) {
    for (uint32_t b = 0; b < r->body->block_count; ++b)
        if (source_release_live_block(r, b)) source_release_scan(r, b);
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = r->body->block_count; b--;) {
            if (!source_release_live_block(r, b)) continue;
            uint64_t *live = &r->live[(size_t) b * r->words];
            source_release_behind(r, b);
            for (uint32_t w = 0; w < r->words; ++w)
                for (uint64_t more = (r->need[w] | r->joined[w]) & ~live[w]; more; more &= more - 1) {
                    uint32_t bit = w * 64 + (uint32_t) __builtin_ctzll(more);
                    if (r->values[r->bits[bit]].block == b) continue;
                    source_release_put(live, bit);
                    changed = true;
                }
        }
    }
}

/* Follow one held value through a block. It leaves with the block when
 * nothing in there takes it over and its time has not come. */
static bool source_release_through(SourceReleases *r, uint32_t b, uint32_t bit, uint32_t from, bool record) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    const SourceTemporary *value = &r->values[r->bits[bit]];
    bool used = value->last > from && value->last <= block->first + block->count;
    uint32_t at = SOURCE_RELEASE_NONE;
    if (used && value->taken) return true;
    if (!source_release_has(r->need, bit) && !source_release_has(r->joined, bit)) at = source_release_point(r, b, value, from);
    if (at == SOURCE_RELEASE_NONE) source_release_put(r->out, bit);
    else if (record) return source_release_row(r, at, value);
    return true;
}

/* A function exit releases the rest. So does the end of an arm, for what the
 * other ways into the block behind it do not hold. */
static bool source_release_leave(SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t end = block->first + block->count - 1;
    const XrXirInstruction *last = &r->body->recipes[end].instruction;
    bool jump = last->op == XR_XIR_JUMP;
    if (!jump && last->op != XR_XIR_RETURN && last->op != XR_XIR_THROW && last->op != XR_XIR_UNWIND) return true;
    for (uint32_t w = 0; w < r->words; ++w) {
        uint64_t rest = r->out[w];
        if (jump) rest &= ~(r->held[(size_t) last->targets[0] * r->words + w] | r->need[w] | r->joined[w]);
        for (; rest; rest &= rest - 1)
            if (!source_release_row(r, end, &r->values[r->bits[w * 64 + (uint32_t) __builtin_ctzll(rest)]])) return false;
    }
    return true;
}

static bool source_release_block(SourceReleases *r, uint32_t b, bool record) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    const uint64_t *held = &r->held[(size_t) b * r->words];
    uint32_t entry = source_release_entry(r, b);
    source_release_scan(r, b);
    source_release_behind(r, b);
    memset(r->out, 0, r->words * sizeof(*r->out));
    for (uint32_t w = 0; w < r->words; ++w)
        for (uint64_t rest = held[w]; rest; rest &= rest - 1)
            if (!source_release_through(r, b, w * 64 + (uint32_t) __builtin_ctzll(rest), entry, record))
                return false;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const SourceTemporary *value = source_release_owner(r, r->parameters + i);
        uint32_t bit = source_release_bit(r, value);
        if (bit != SOURCE_RELEASE_NONE && value->recipe == i &&
            !source_release_through(r, b, bit, i < entry ? entry : i + 1, record)) return false;
    }
    return !record || source_release_leave(r, b);
}

/* Meet what one block holds at its end into every block behind it. A value
 * that a PHI takes over on the way does not arrive. */
static bool source_release_meet(SourceReleases *r, uint32_t b) {
    const SourceBlockRecipe *block = &r->body->blocks[b];
    const XrXirInstruction *last = &r->body->recipes[block->block.first + block->block.count - 1].instruction;
    uint32_t edges = source_recipe_roles[last->op].edges;
    bool changed = false;
    for (uint32_t e = 0; e < edges + (block->block.unwind != 0); ++e) {
        uint32_t target = e < edges ? last->targets[e] : block->block.unwind - 1;
        uint64_t *held = &r->held[(size_t) target * r->words];
        const uint64_t *live = &r->live[(size_t) target * r->words];
        changed |= !r->reached[target];
        r->reached[target] = true;
        /* A cancelled wait gives up its temporaries before it unwinds. */
        for (uint32_t w = 0; w < r->words; ++w) {
            uint64_t arrives = e < edges ? r->out[w] & (live[w] | ~r->joined[w]) : 0;
            changed |= (held[w] & ~arrives) != 0;
            held[w] &= arrives;
        }
    }
    return changed;
}

static bool source_release_flow(SourceReleases *r) {
    SourceContext *ctx = r->ctx;
    uint32_t blocks = r->body->block_count, entry = 0;
    for (uint32_t v = 0; v < r->value_count; ++v)
        if (r->values[v].bit != SOURCE_RELEASE_NONE && !r->values[v].untracked) {
            r->values[v].bit = r->bit_count;
            r->bits[r->bit_count++] = v;
        }
    if (!r->bit_count) return true;
    r->words = (r->bit_count + 63) / 64;
    size_t cells = (size_t) blocks * r->words;
    if (cells > SIZE_MAX / 2 - 3 * (size_t) r->words)
        return source_fail(ctx, NULL, XR_XIR_BUDGET, "temporary release flow exhausted");
    uint64_t *sets = source_scratch(ctx, 2 * cells + 3 * (size_t) r->words, sizeof(*sets), true);
    r->reached = source_scratch(ctx, blocks, sizeof(*r->reached), true);
    bool ok = sets && r->reached;
    if (ok) {
        r->live = sets;
        r->held = sets + cells;
        r->need = r->held + cells;
        r->joined = r->need + r->words;
        r->out = r->joined + r->words;
        source_release_liveness(r);
        memset(r->held, 0xff, cells * sizeof(*r->held));
        while (!source_release_live_block(r, entry) || r->body->blocks[entry].runtime) ++entry;
        memset(&r->held[(size_t) entry * r->words], 0, r->words * sizeof(*r->held));
        r->reached[entry] = true;
    }
    for (bool changed = true; ok && changed;) {
        changed = false;
        if (!source_request_poll(ctx, NULL)) ok = false;
        for (uint32_t b = 0; ok && b < blocks; ++b)
            if (r->reached[b]) ok = source_release_block(r, b, false) && ((changed |= source_release_meet(r, b)), true);
    }
    for (uint32_t b = 0; ok && b < blocks; ++b)
        if (r->reached[b]) ok = source_release_block(r, b, true);
    xr_compile_resources_free(sets);
    xr_compile_resources_free(r->reached);
    return ok;
}

/* A new binding takes over the value that ends with its initializer. */
static void source_release_hand_over(SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    for (uint32_t i = block->first; i + 1 < block->first + block->count; ++i) {
        XrXirInstruction *op = &r->body->recipes[i].instruction;
        if (op->op != XR_XIR_CELL_NEW) continue;
        for (uint32_t *link = &r->rows_at[i + 1]; *link != SOURCE_RELEASE_NONE; link = &r->rows[*link].next)
            if (r->parameters + r->rows[*link].recipe == op->args[0]) {
                *link = r->rows[*link].next;
                op->op = XR_XIR_CELL_NEW_TAKE;
                --r->row_count;
                break;
            }
    }
}

/* Decide which values the function releases in front of each recipe. */
static bool source_release_plan(SourceContext *ctx, SourceReleasePlan *plan) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    /* The snapshots of a constructor count its recipes. */
    if (!body->count || body->initialization_regions) return true;
    SourceReleases r = {.ctx = ctx, .body = body, .parameters = ctx->functions[ctx->function].parameter_count,
        .result = ctx->functions[ctx->function].result};
    uint32_t *rows = source_scratch(ctx, (size_t) body->count * 5, sizeof(*rows), true);
    r.values = source_scratch(ctx, body->count, sizeof(*r.values), false);
    bool ok = rows && r.values;
    if (ok) {
        r.rows_at = rows;
        r.owner = rows + body->count;
        r.write = r.owner + body->count;
        r.run = r.write + body->count;
        r.bits = r.run + body->count;
        memset(r.rows_at, 0xff, body->count * sizeof(*r.rows_at));
        ok = source_release_inventory(&r) && (!r.value_count || source_release_statements(&r));
    }
    for (uint32_t b = 0; ok && r.value_count && b < body->block_count; ++b)
        if (source_release_live_block(&r, b)) source_release_locality(&r, b);
    for (uint32_t b = 0; ok && r.value_count && b < body->block_count; ++b)
        if (source_release_live_block(&r, b)) ok = source_release_local(&r, b);
    ok = ok && source_release_flow(&r);
    for (uint32_t b = 0; ok && r.row_count && b < body->block_count; ++b)
        if (source_release_live_block(&r, b)) source_release_hand_over(&r, b);
    if (ok && r.row_count > ctx->remaining_instructions)
        ok = source_fail(ctx, body->node, XR_XIR_BUDGET, "instruction budget exhausted");
    xr_compile_resources_free(r.values);
    xr_compile_resources_free(r.parents);
    *plan = (SourceReleasePlan) {rows, r.rows, r.row_count};
    if (ok) ctx->remaining_instructions -= r.row_count;
    return ok;
}

static void source_release_plan_free(SourceReleasePlan *plan) {
    xr_compile_resources_free(plan->first);
    xr_compile_resources_free(plan->rows);
}
