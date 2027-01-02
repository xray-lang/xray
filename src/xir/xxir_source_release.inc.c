/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_release.inc.c - Where temporaries and local bindings end
 *
 * KEY CONCEPT:
 *   A value that reaches an identity lives until its full expression ends, or
 *   until its scope does when it has a name, on every way out. Nobody can tell
 *   when plain storage goes, so it goes right after its last use and a write
 *   that follows finds one owner less. Every exit runs the cleanups of a scope
 *   as code of that scope, so the first recipe outside of it comes after them.
 *   A cancelled wait runs them in its unwind tree. Several waits share a tree,
 *   so it releases what any of them holds. A closure can still use a variable
 *   that it captures when nothing else does, so its scope keeps that one. Its
 *   storage is an owner of its own: a move takes what it holds, and it ends
 *   with the scope all the same.
 */
#include "xxir_owner_type.h"

#define SOURCE_RELEASE_NONE UINT32_MAX

typedef enum SourceExtent {
    SOURCE_EXTENT_USE,       /* The last use ends it. */
    SOURCE_EXTENT_STATEMENT, /* The end of a full expression does. */
    SOURCE_EXTENT_SCOPE      /* The end of a scope does. */
} SourceExtent;

typedef struct SourceOwner {
    uint32_t id, block; /* The value, and the block that defines it. A formal belongs to the entry. */
    uint32_t end;       /* The full expression or the scope that holds it. */
    uint32_t since;     /* The read of the place that owns the same object, or its own definition. */
    uint32_t bit;       /* Its place in the block sets, or none while one block sees all of it. */
    uint32_t last;      /* One plus its last use in the block under work. */
    SourceExtent extent;
    bool named;         /* A binding of the program. */
    bool cell;          /* A Cell, which a whole write fills again. */
    bool captured;      /* A Cell that a closure names. */
    bool empty;         /* A field of an object under construction, which its first write fills. */
    bool taken;         /* The last use takes it over. */
    bool given;         /* A slot of the script whose value some `move` gives away. */
    bool shared;        /* A place owned the same object when this one was read. */
    bool reader;        /* It keeps storage that another value owns, and lends nothing. */
} SourceOwner;

typedef enum SourceAddress {
    SOURCE_ADDRESS_NONE,
    SOURCE_ADDRESS_WINDOW, /* A view of a fixed array. */
    SOURCE_ADDRESS_CLOSURE
} SourceAddress;

/* A view reads what another value owns, so each use of the view uses the owner. */
typedef struct SourceLoan {
    uint32_t next, owner; /* One plus the row of each, or none. */
} SourceLoan;

typedef enum SourceRowKind {
    SOURCE_ROW_RELEASE,
    SOURCE_ROW_COPY, /* The new binding behind it takes a copy of the value. */
    SOURCE_ROW_PREFIX, /* A place leading to a field read after a choice. */
    SOURCE_ROW_LEND, /* The value is read behind it, out of a place that must stay as it is. */
    SOURCE_ROW_OWNER, /* A direct value must still be there after a read. */
    SOURCE_ROW_USED  /* An operation that needs that has run. */
} SourceRowKind;
typedef struct SourceReleaseRow {
    uint32_t next, value;
    SourceRowKind kind;
    uint32_t size; /* How many instructions it becomes. */
    bool choice;  /* The place is read through a PHI. */
    bool perhaps;  /* Some way to here handed the value over. */
} SourceReleaseRow;

/* The full expression around each one. The rows of the copies follow the
 * written ones. Zero is the parent of an outermost one. */
typedef struct SourceReleaseTree {
    uint32_t *parents, base, count, total;
} SourceReleaseTree;

/* What goes in front of each recipe. */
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
    bool timed;      /* A deadline can end the function where a block does. */
    SourceOwner *values;
    uint32_t value_count;
    uint32_t *owner; /* By value: one plus the owner that a use of it keeps. */
    uint32_t *scope; /* By value: the scope of the binding that names it, or none. */
    uint32_t *write; /* One plus the last recipe of the block up to here that can change a place. */
    uint32_t *run;   /* The first later recipe of another full expression, or the end of the block. */
    uint32_t *leave; /* The first later recipe outside of the scope, or the end of the block. */
    uint32_t *wait;  /* The first recipe from here on that a cancellation can end, or the end of the block. */
    uint32_t *addressed; /* A SourceAddress: what needs this binding's own storage. */
    uint32_t *lent;  /* By value: one plus its first loan, or none. */
    SourceLoan *loans;
    uint32_t loan_count, loan_capacity;
    bool lends;      /* A pass over the function added a loan. */
    SourceReleaseTree statements;
    uint32_t entry;  /* The block that the function starts with. */
    uint32_t *rows_at; /* The first row to release in front of a recipe. */
    uint32_t *bits;  /* The owner of each bit. */
    uint32_t bit_count, words;
    uint64_t *live;  /* What each block and the ones behind it still use. */
    uint64_t *held;  /* What every way into each block still holds. */
    uint64_t *some;  /* What some way into each block still holds. */
    uint64_t *fills; /* The Cells that each block writes as a whole. */
    uint64_t *fresh; /* Those whose old content it never uses. */
    uint64_t *early; /* Those of them that it writes behind a wait. */
    uint64_t *need, *joined, *out; /* Behind the block under work: used, merged into a PHI, held. */
    uint64_t *left; /* Perhaps held at its end. */
    uint64_t *stay; /* Held at one of its waits. */
    bool *reached;
    SourceReleaseRow *rows;
    uint32_t row_count, row_capacity;
    uint32_t planned; /* The rows that still count. */
    uint8_t *operands; /* What the function does with each value that it reads, or NULL. */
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

/* The type of a parameter or of a recipe of the current body. */
static XrXirType source_recipe_type(const SourceContext *ctx, uint32_t value) {
    const XrXirFunction *function = &ctx->functions[ctx->function];
    return value < function->parameter_count ? function->parameters[value] :
        ctx->bodies[ctx->function].recipes[value - function->parameter_count].instruction.type;
}

/* How many of the inline operands of an operation are values. */
static uint32_t source_recipe_value_count(SourceContext *ctx, const XrXirInstruction *op, XrXirType result) {
    /* The end of a generator returns nothing, whatever its Iterator yields. */
    if (op->op == XR_XIR_RETURN)
        return result != XR_XIR_UNIT && !(ctx->identities[ctx->function].promises & XR_XIR_FUNCTION_GENERATOR);
    if (op->op == XR_XIR_GENERATOR_YIELD) return xr_xir_iterator_element(&ctx->types, result) != XR_XIR_UNIT;
    if (op->op == XR_XIR_NULLABLE_SOME && xr_xir_nullable_is_unit(&ctx->types, op->type)) return 0;
    if (op->op == XR_XIR_LOCAL_NEW) return xr_xir_contents_operands(op->type, op->op);
    if (op->op == XR_XIR_PLACE_WRITE || op->op == XR_XIR_PLACE_INIT) {
        const SourceFunction *body = &ctx->bodies[ctx->function];
        const XrXirFunction *function = &ctx->functions[ctx->function];
        uint32_t root = op->args[0], recipe = root - function->parameter_count;
        if (root < function->parameter_count || recipe < body->count) {
            XrXirType type = source_recipe_type(ctx, root);
            return xr_xir_contents_operands(xr_xir_type_is_cell(&ctx->types, type) ||
                xr_xir_place_is_binding(source_recipe_place_kind(ctx, root)) ?
                xr_xir_contents(&ctx->types, type) : XR_XIR_NEVER, op->op);
        }
    }
    return xr_xir_op_shapes[op->op].operands;
}

/* The operation reads a value out of a place that keeps it. */
static bool source_release_reads_place(XrXirOp op) {
    switch (op) {
    case XR_XIR_PLACE_READ:
    case XR_XIR_ARRAY_GET: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_MAP_GET: case XR_XIR_MAP_INDEX:
    case XR_XIR_STRUCT_GET: case XR_XIR_CLASS_GET: case XR_XIR_TUPLE_FIELD: case XR_XIR_ENUM_GET:
    case XR_XIR_DATA_UNION_GET: case XR_XIR_NULLABLE_UNWRAP: case XR_XIR_COPY: return true;
    default: return false;
    }
}

/* Neither writes a place nor runs code that could. */
static bool source_release_writes_nothing(XrXirOp op) {
    if (source_release_reads_place(op) || (xr_xir_place_op_kind(op) != XR_XIR_PLACE_NONE && op != XR_XIR_LOCAL_NEW)) return true;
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

static bool source_release_moved(const SourceReleases *r, uint32_t value) {
    const XrXirFunction *function = &r->ctx->functions[r->ctx->function];
    return value < r->parameters && xr_xir_declared_parameter_mode(&r->ctx->types, function->parameters[value],
        function->consume_parameters, function->consume_parameter_count, value) == XR_PARAM_MOVE;
}

static bool source_release_takes(const SourceReleases *r, const XrXirInstruction *op, uint32_t argument) {
    SourceContext *ctx = r->ctx;
    switch (op->op) {
    case XR_XIR_RETURN: case XR_XIR_THROW: case XR_XIR_GENERATOR_YIELD: case XR_XIR_VALUE_TAKE: case XR_XIR_PLACE_TAKE:
        return !argument;
    /* The binding of a move parameter takes it. Any other one can copy its value first. */
    case XR_XIR_LOCAL_NEW: return source_release_moved(r, op->args[0]);
    default: break;
    }
    if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
        uint32_t callee = (uint32_t) op->immediate;
        const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types, source_recipe_type(ctx, callee));
        return signature && argument < signature->parameter_count && signature->parameters[argument].mode == XR_PARAM_MOVE;
    }
    if (xr_xir_op_is_requirement(op->op)) {
        const XrXirTypeNode *signature = argument ? xr_xir_callable_signature(&ctx->types,
            ctx->types.interfaces->declarations[xr_xir_required_interface(op)].methods[xr_xir_required_member(op)].signature) : NULL;
        return signature && signature->parameters[argument - 1].mode == XR_PARAM_MOVE;
    }
    if (!xr_xir_op_passes_arguments(op->op)) return false;
    uint32_t prefix = xr_xir_op_is_scoped_spawn(op->op) ? 1u : 0u;
    const XrXirFunction *callee = &ctx->functions[op->immediate];
    return argument >= prefix && argument - prefix < callee->parameter_count &&
        xr_xir_declared_parameter_mode(&ctx->types, callee->parameters[argument - prefix], callee->consume_parameters,
            callee->consume_parameter_count, argument - prefix) == XR_PARAM_MOVE;
}

/* The operands of one operation. A PHI reads its operands on the edges, and the
 * end of a loan retires views without reading them. */
static uint32_t source_release_operands(const SourceReleases *r, const XrXirInstruction *op, const uint32_t **ids) {
    if (op->op == XR_XIR_PHI || op->op == XR_XIR_BORROW_END) return 0;
    if (!xr_xir_op_uses_operand_table(op->op)) {
        *ids = op->args;
        return source_recipe_value_count(r->ctx, op, r->result);
    }
    if (op->args[1]) *ids = r->body->operands + op->args[0];
    return op->args[1];
}

static SourceOwner *source_release_owner(const SourceReleases *r, uint32_t value) {
    uint32_t owner = r->owner[value];
    return owner ? &r->values[owner - 1] : NULL;
}

static bool source_release_live_block(const SourceReleases *r, uint32_t block) {
    return r->body->blocks[block].runtime != UINT32_MAX;
}

static uint32_t *source_release_parent(const SourceReleaseTree *tree, uint32_t name) {
    uint32_t copy = name & ~SOURCE_NAME_COPY;
    if (name & SOURCE_NAME_COPY) return copy < tree->total - tree->count ? &tree->parents[tree->count + copy] : NULL;
    return name - tree->base < tree->count ? &tree->parents[name - tree->base] : NULL;
}

/* Note what each full expression stands in. */
static bool source_release_tree(SourceReleases *r) {
    SourceReleaseTree *tree = &r->statements;
    uint32_t first = UINT32_MAX, last = 0;
    for (const SourceNesting *nesting = r->body->nestings; nesting; nesting = nesting->next) {
        uint32_t name = nesting->name;
        if (nesting->kind != SOURCE_NESTING_EXPRESSION || name & SOURCE_NAME_COPY) continue;
        if (name < first) first = name;
        if (name > last) last = name;
    }
    *tree = (SourceReleaseTree) {.base = first, .count = first <= last ? last - first + 1 : 0};
    tree->total = tree->count + r->body->statement_copies;
    if (!tree->total) return true;
    tree->parents = source_scratch(r->ctx, tree->total, sizeof(*tree->parents), true);
    if (!tree->parents) return false;
    for (const SourceNesting *nesting = r->body->nestings; nesting; nesting = nesting->next) {
        uint32_t *parent = nesting->kind == SOURCE_NESTING_EXPRESSION ? source_release_parent(tree, nesting->name) : NULL;
        if (parent) *parent = nesting->within;
    }
    return true;
}

static bool source_release_in_statement(const SourceReleases *r, uint32_t name, uint32_t in) {
    while (name && name != in) {
        const uint32_t *parent = source_release_parent(&r->statements, name);
        name = parent ? *parent : 0;
    }
    return name == in;
}

/* Every scope follows the one it stands in, and so does every copy. */
static bool source_release_in_scope(const SourceReleases *r, uint32_t name, uint32_t in) {
    while (name != UINT32_MAX && name != in) {
        XrXirTypedBodyScope parent = {0};
        XrXirTypedBodyOrigin origin;
        if (name & SOURCE_NAME_COPY) {
            name = r->body->scope_copies[name & ~SOURCE_NAME_COPY].parent;
        } else {
            name = xr_xir_typed_body_scope_origin(r->ctx->typed_body, name, &parent, &origin) && parent.owner ?
                parent.index : UINT32_MAX;
        }
    }
    return name == in;
}

/* Whether a recipe belongs to the full expression or the scope of a value, or
 * to one nested in it. */
static bool source_release_within(const SourceReleases *r, uint32_t recipe, const SourceOwner *value) {
    const SourceInstructionRecipe *here = &r->body->recipes[recipe];
    if (value->extent == SOURCE_EXTENT_SCOPE) return source_release_in_scope(r, here->lexical_scope, value->end);
    return here->lexical_statement == value->end ||
        source_release_in_statement(r, here->lexical_parent_statement, value->end);
}

static XrXirOwnerKind source_release_kind(const SourceReleases *r, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(&r->ctx->types, type);
    if (type == XR_XIR_UNIT || (node && node->kind == XR_XIR_TYPE_CELL)) return XR_XIR_OWNER_NONE;
    /* A pointer reads a buffer and keeps the storage that it points into. */
    if (node && (node->kind == XR_XIR_TYPE_PTR || node->kind == XR_XIR_TYPE_MUT_PTR)) return XR_XIR_OWNER_STORAGE;
    XrXirOwnerKind kind = source_owner_kind(r->ctx, type);
    return kind == XR_XIR_OWNER_STORAGE || kind == XR_XIR_OWNER_IDENTITY ? kind : XR_XIR_OWNER_NONE;
}

/* A binding of the script that functions use, at the place through which the
 * next recipe gives it its first value. */
static bool source_release_scoped(const SourceReleases *r, uint32_t recipe) {
    const XrXirInstruction *op = &r->body->recipes[recipe].instruction;
    if (op->op != XR_XIR_SLOT_PLACE || !r->ctx->slots[op->immediate].scoped || recipe + 1 == r->body->count) return false;
    const XrXirInstruction *start = &r->body->recipes[recipe + 1].instruction;
    return start->op == XR_XIR_PLACE_INIT && start->args[0] == r->parameters + recipe;
}

/* A literal is part of the program, and its join ends a task group. */
static bool source_release_defines(const SourceReleases *r, uint32_t recipe) {
    XrXirOp op = r->body->recipes[recipe].instruction.op;
    /* The value of a checked call arrives with the marker of its normal edge. */
    return !xr_xir_op_shapes[op].edges && (xr_xir_place_op_kind(op) == XR_XIR_PLACE_NONE || xr_xir_op_is_binding(op)) &&
        op != XR_XIR_CONST_STRING && op != XR_XIR_SCOPE_BEGIN;
}

/* A view can stay in a binding, and a closure can capture it. */
static bool source_release_views(const SourceReleases *r, XrXirType type) {
    XrXirType held = xr_xir_type_is_cell(&r->ctx->types, type) ? xr_xir_cell_element(&r->ctx->types, type) : type;
    return held != XR_XIR_UNIT && source_owner_kind(r->ctx, held) == XR_XIR_OWNER_BORROWED;
}

static void source_release_add(SourceReleases *r, SourceOwner value, XrXirOwnerKind kind) {
    uint32_t scope = r->scope[value.id];
    value.bit = SOURCE_RELEASE_NONE;
    value.named = scope != SOURCE_RELEASE_NONE;
    if (kind == XR_XIR_OWNER_IDENTITY && (value.named || value.end)) {
        value.extent = value.named ? SOURCE_EXTENT_SCOPE : SOURCE_EXTENT_STATEMENT;
        if (value.named) value.end = scope;
    }
    r->values[r->value_count++] = value;
    r->owner[value.id] = r->value_count;
}

/* Two names of one value keep it until the outer one ends. */
static void source_release_name(SourceReleases *r, uint32_t value, uint32_t within) {
    uint32_t *scope = &r->scope[value];
    if (*scope == SOURCE_RELEASE_NONE || source_release_in_scope(r, *scope, within)) *scope = within;
}

static void source_release_bindings(SourceReleases *r) {
    for (const SourceNesting *nesting = r->body->nestings; nesting; nesting = nesting->next)
        if (nesting->kind == SOURCE_NESTING_BINDING) source_release_name(r, nesting->name, nesting->within);
}

static void source_release_addresses(SourceReleases *r) {
    for (uint32_t i = 0; i < r->body->count; ++i) {
        const XrXirInstruction *op = &r->body->recipes[i].instruction;
        for (uint32_t a = 0; op->op == XR_XIR_FUNCTION_REF && a < op->args[1]; ++a)
            r->addressed[source_recipe_borrowed(r->ctx, r->body->operands[op->args[0] + a])] = SOURCE_ADDRESS_CLOSURE;
        /* Even a fixed array of bytes has a storage lifetime when a view
         * reads its address. The loan keeps it until the last user ends. */
        if (op->op == XR_XIR_RANGE_BORROW && op->args[1] == 3) {
            uint32_t root = r->body->operands[op->args[0]];
            if (!r->addressed[root] && xr_xir_type_is_fixed_array(&r->ctx->types, source_recipe_type(r->ctx, root)))
                r->addressed[root] = SOURCE_ADDRESS_WINDOW;
        }
    }
}

/* The slots that the script takes a value out of, as an array by slot, or NULL
 * in every other function. */
static bool source_release_given(SourceReleases *r, bool **given) {
    *given = NULL;
    if (!r->ctx->slot_count || !source_script_body(r->ctx)) return true;
    if (!(*given = source_scratch(r->ctx, r->ctx->slot_count, sizeof(**given), true))) return false;
    for (uint32_t i = 0; i < r->body->count; ++i) {
        const XrXirInstruction *op = &r->body->recipes[i].instruction;
        if (op->op != XR_XIR_PLACE_TAKE || source_recipe_place_kind(r->ctx, op->args[0]) != XR_XIR_PLACE_SLOT) continue;
        (*given)[r->body->recipes[op->args[0] - r->parameters].instruction.immediate] = true;
    }
    return true;
}

static bool source_release_inventory(SourceReleases *r) {
    SourceFunction *body = r->body;
    const XrXirFunction *function = &r->ctx->functions[r->ctx->function];
    bool *given = NULL;
    if (!source_release_given(r, &given)) return false;
    uint32_t root = body->typed_scope.owner ? body->typed_scope.index : SOURCE_RELEASE_NONE;
    source_release_bindings(r);
    source_release_addresses(r);
    for (uint32_t p = 0; p < r->parameters; ++p) {
        XrXirType type = function->parameters[p];
        XrXirOwnerKind kind = source_release_moved(r, p) ? source_release_kind(r, type) : XR_XIR_OWNER_NONE;
        if (kind == XR_XIR_OWNER_NONE) continue;
        if (r->scope[p] == SOURCE_RELEASE_NONE) r->scope[p] = root;
        source_release_add(r, (SourceOwner) {.id = p, .block = r->entry}, kind);
    }
    for (uint32_t b = 0; b < body->block_count; ++b) {
        if (!source_release_live_block(r, b)) continue;
        const XrXirBlock *block = &body->blocks[b].block;
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &body->recipes[i].instruction;
            bool cell = op->op == XR_XIR_LOCAL_NEW, empty = op->op == XR_XIR_LOCAL_UNINIT;
            uint32_t id = r->parameters + i;
            if (source_release_scoped(r, i)) {
                /* Any call can use it, so only the end of the script ends it. */
                r->scope[id] = root;
                if (r->ctx->slots[op->immediate].mutable || source_release_kind(r, op->type) != XR_XIR_OWNER_NONE)
                    source_release_add(r, (SourceOwner) {.id = id, .block = b, .since = i, .cell = true, .captured = true,
                        .given = given && given[op->immediate]}, XR_XIR_OWNER_IDENTITY);
                continue;
            }
            if (!source_release_defines(r, i)) continue;
            XrXirOwnerKind kind = cell && r->addressed[id] ? XR_XIR_OWNER_IDENTITY :
                source_release_kind(r, op->type);
            if (kind == XR_XIR_OWNER_NONE) continue;
            /* A handler gives the error up as soon as it is done with it. */
            bool caught = (op->type == XR_XIR_ERROR && !cell) || op->op == XR_XIR_ERROR_NARROW;
            source_release_add(r, (SourceOwner) {.id = id, .block = b, .since = i, .cell = cell || empty,
                .captured = cell && r->addressed[id] == SOURCE_ADDRESS_CLOSURE, .empty = empty,
                .end = empty || caught ? 0 : body->recipes[i].lexical_statement, .shared = source_release_reads_place(op->op),
                .reader = source_release_views(r, op->type)}, kind);
        }
    }
    xr_compile_resources_free(given);
    return r->ctx->diagnostic.status == XR_XIR_OK;
}

static bool source_release_loan(SourceReleases *r, uint32_t value, uint32_t owner) {
    for (uint32_t n = r->lent[value]; n; n = r->loans[n - 1].next) if (r->loans[n - 1].owner == owner) return true;
    if (r->loan_count == r->loan_capacity) {
        uint32_t capacity = r->loan_capacity ? r->loan_capacity * 2 : 16;
        SourceLoan *loans = source_scratch(r->ctx, capacity, sizeof(*loans), false);
        if (!loans) return false;
        if (r->loan_count) memcpy(loans, r->loans, r->loan_count * sizeof(*loans));
        xr_compile_resources_free(r->loans);
        r->loans = loans;
        r->loan_capacity = capacity;
    }
    r->loans[r->loan_count++] = (SourceLoan) {r->lent[value], owner};
    r->lent[value] = r->loan_count;
    return r->lends = true;
}

static bool source_release_reserve(SourceReleases *);
static uint32_t source_release_entry(const SourceReleases *, uint32_t);

/* TO reads what FROM owns or reads itself. */
static bool source_release_lend(SourceReleases *r, uint32_t from, uint32_t to) {
    const SourceOwner *owner = source_release_owner(r, from);
    if (owner && !owner->reader && r->owner[from] != r->owner[to] && !source_release_loan(r, to, r->owner[from])) return false;
    for (uint32_t n = r->lent[from]; n; n = r->loans[n - 1].next)
        if (!source_release_loan(r, to, r->loans[n - 1].owner)) return false;
    return true;
}

#include "xxir_source_operand_loans.inc.c"

/* Note what one recipe borrows, or stores of a borrow. */
static bool source_release_lends(SourceReleases *r, uint32_t recipe) {
    const XrXirInstruction *op = &r->body->recipes[recipe].instruction;
    const uint32_t *ids = NULL;
    uint32_t count = source_release_operands(r, op, &ids), result = r->parameters + recipe;
    if (op->op == XR_XIR_PHI) {
        for (uint32_t a = 1; source_release_views(r, op->type) && a < op->args[1]; a += 2)
            if (!source_release_lend(r, r->body->operands[op->args[0] + a], result)) return false;
        return true;
    }
    if (count == 2 && op->op == XR_XIR_PLACE_WRITE && source_recipe_is_binding(r->ctx, ids[0]))
        return !r->lent[ids[1]] || source_release_lend(r, ids[1], ids[0]);
    if (r->operands && (r->operands[result] & SOURCE_OPERAND_EXPOSED) && !source_operand_way(r, result)) return false;
    /* A place in an element reads the key that leads to it. */
    bool views = source_release_views(r, op->type) || xr_xir_op_is_projection(op->op) || op->op == XR_XIR_PLACE_BORROW;
    for (uint32_t a = 0; a < count; ++a)
        if ((views || (op->op == XR_XIR_FUNCTION_REF && r->lent[ids[a]])) && !source_release_lend(r, ids[a], result)) return false;
    return true;
}

/* A binding of a loop can keep a view that a later recipe makes. */
static bool source_release_loans(SourceReleases *r) {
    do {
        r->lends = false;
        for (uint32_t b = 0; b < r->body->block_count; ++b) {
            const XrXirBlock *block = &r->body->blocks[b].block;
            if (!source_release_live_block(r, b)) continue;
            for (uint32_t i = block->first; i < block->first + block->count; ++i)
                if (!source_release_lends(r, i)) return false;
        }
    } while (r->lends);
    return true;
}

/* A place and the method of a call keep the owner they name. */
static void source_release_names(SourceReleases *r, uint32_t recipe) {
    const XrXirInstruction *op = &r->body->recipes[recipe].instruction;
    const uint32_t *ids = NULL;
    uint32_t count = source_release_operands(r, op, &ids);
    if (!count) return;
    SourceOwner *source = source_release_owner(r, ids[0]);
    if ((xr_xir_place_op_kind(op->op) != XR_XIR_PLACE_NONE && !xr_xir_op_is_binding(op->op)) ||
        op->op == XR_XIR_PLACE_BORROW ||
        xir_class_method_called(op, &r->body->recipes[recipe + 1].instruction, r->parameters + recipe)) {
        if (source) r->owner[r->parameters + recipe] = r->owner[ids[0]];
        return;
    }
    SourceOwner *value = source_release_owner(r, r->parameters + recipe);
    if (value && value->shared && source && !source->named) {
        value->since = source->shared ? source->since : value->since;
        /* A copy can be all that is left of what it copies. */
        value->shared = source->shared || (op->op != XR_XIR_COPY && source->end == value->end);
    }
}

static bool source_release_has(const uint64_t *set, uint32_t bit) { return set[bit / 64] >> (bit % 64) & 1; }
static void source_release_put(uint64_t *set, uint32_t bit) { set[bit / 64] |= UINT64_C(1) << (bit % 64); }

/* The bit of a value that needs the flow, or none. */
static uint32_t source_release_bit(const SourceReleases *r, const SourceOwner *value) {
    return value && r->words ? value->bit : SOURCE_RELEASE_NONE;
}

static bool source_release_fills(const SourceOwner *value, const XrXirInstruction *op) {
    return value && value->cell && op->op == XR_XIR_PLACE_WRITE && op->args[0] == value->id;
}

/* Whether block B can stop at a wait while it holds VALUE from recipe FROM on
 * and up to recipe TO. */
static bool source_release_waits(const SourceReleases *r, uint32_t b, uint32_t from, uint32_t to) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t end = block->first + block->count;
    return block->unwind && from < end && r->wait[from] < (to < end ? to : end);
}

static void source_release_touch(const SourceReleases *r, uint32_t b, SourceOwner *owner, uint32_t recipe, bool taken) {
    uint32_t bit = source_release_bit(r, owner);
    size_t row = (size_t) b * r->words;
    bool first = owner->last <= r->body->blocks[b].block.first || owner->last > recipe + 1;
    bool fills = source_release_fills(owner, &r->body->recipes[recipe].instruction);
    owner->taken = taken || (owner->taken && owner->last == recipe + 1);
    owner->last = recipe + 1;
    if (bit == SOURCE_RELEASE_NONE || (owner->block == b && !owner->empty)) return;
    if (fills) source_release_put(&r->fills[row], bit);
    if (fills && first) {
        source_release_put(&r->fresh[row], bit);
        if (source_release_waits(r, b, r->body->blocks[b].block.first, recipe)) source_release_put(&r->early[row], bit);
    } else if (!source_release_has(&r->fresh[row], bit)) source_release_put(&r->live[row], bit);
}

static void source_release_use(const SourceReleases *r, uint32_t b, uint32_t value, uint32_t recipe, bool taken) {
    SourceOwner *owner = source_release_owner(r, value);
    if (owner) source_release_touch(r, b, owner, recipe, taken);
    for (uint32_t n = r->lent[value]; n; n = r->loans[n - 1].next) {
        SourceOwner *lender = &r->values[r->loans[n - 1].owner - 1];
        /* The check of the view refuses a use behind the move of its owner,
         * so nothing is left here to release. */
        bool moved = lender->taken && lender->last > r->body->blocks[b].block.first && lender->last <= recipe;
        if (!moved) source_release_touch(r, b, lender, recipe, false);
    }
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
    SourceOwner *owner = source_release_owner(r, value);
    if (owner && owner->block != block) owner->bit = 0;
    for (uint32_t n = r->lent[value]; n; n = r->loans[n - 1].next)
        if ((owner = &r->values[r->loans[n - 1].owner - 1])->block != block) owner->bit = 0;
}

/* A value that another block uses, or that leaves on an edge, needs the flow. */
static void source_release_locality(SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &r->body->recipes[i].instruction;
        const uint32_t *ids = NULL;
        for (uint32_t a = 0, count = source_release_operands(r, op, &ids); a < count; ++a)
            source_release_spread(r, ids[a], b);
        if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT)
            source_release_spread(r, (uint32_t) op->immediate, b);
        for (uint32_t a = 0; op->op == XR_XIR_PHI && a < op->args[1]; a += 2) {
            uint32_t from = r->body->operands[op->args[0] + a], value = r->body->operands[op->args[0] + a + 1];
            SourceOwner *owner = source_release_owner(r, value);
            if (owner) owner->bit = 0;
            source_release_spread(r, value, from);
        }
    }
}

/* The scope of the binding goes on in the block TARGET. */
static bool source_release_kept(const SourceReleases *, uint32_t, const SourceOwner *);

static uint32_t source_release_entry(const SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t i = block->first;
    while (i < block->first + block->count && r->body->recipes[i].instruction.op == XR_XIR_PHI) ++i;
    XrXirOp op = i < block->first + block->count ? r->body->recipes[i].instruction.op : XR_XIR_INVALID;
    return i + (op == XR_XIR_INVOKE_RESULT || op == XR_XIR_INVOKE_ERROR || op == XR_XIR_INVOKE_DISCARD ||
        op == XR_XIR_ERROR_NARROW);
}

/* The recipe of block B that a value held from recipe FROM on is released in
 * front of, or none while it is needed longer, leaves on an edge or ends with
 * the program. */
static uint32_t source_release_point(const SourceReleases *r, uint32_t b, const SourceOwner *value, uint32_t from) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t end = block->first + block->count;
    bool kept = false;
    if (value->last > from && value->last <= end) {
        /* The value lives on in the copy or in the binding made of it. */
        XrXirOp use = r->body->recipes[value->last - 1].instruction.op;
        kept = use == XR_XIR_COPY || xr_xir_op_starts_binding(use);
        from = value->last;
    }
    if (value->extent == SOURCE_EXTENT_SCOPE) {
        while (from < end && source_release_within(r, from, value)) from = r->leave[from];
    } else if (value->extent == SOURCE_EXTENT_STATEMENT && !kept) {
        while (from < end && source_release_within(r, from, value)) from = r->run[from];
    }
    XrXirOp last = r->body->recipes[end - 1].instruction.op;
    bool ends = from + 1 == end && (last == XR_XIR_PANIC_ERROR || last == XR_XIR_MATCH_FAIL);
    return from < end && !ends ? from : SOURCE_RELEASE_NONE;
}

/* The rows at one recipe run from the newest value to the oldest. */
static bool source_release_reserve(SourceReleases *r) {
    if (r->row_count < r->row_capacity) return true;
    uint32_t capacity = r->row_capacity ? r->row_capacity * 2 : r->value_count + 8;
    SourceReleaseRow *rows = source_scratch(r->ctx, capacity, sizeof(*rows), false);
    if (!rows) return false;
    if (r->row_count) memcpy(rows, r->rows, r->row_count * sizeof(*rows));
    xr_compile_resources_free(r->rows);
    r->rows = rows;
    r->row_capacity = capacity;
    return true;
}
static bool source_release_row(SourceReleases *r, uint32_t at, const SourceOwner *value, bool perhaps) {
    if (!source_release_reserve(r)) return false;
    uint32_t *link = &r->rows_at[at];
    while (*link != SOURCE_RELEASE_NONE && r->rows[*link].value > value->id) link = &r->rows[*link].next;
    r->rows[r->row_count] = (SourceReleaseRow) {.next = *link, .value = value->id, .size = 1,
        .perhaps = perhaps || value->given};
    *link = r->row_count++;
    return true;
}

/* Where the full expression and the scope of each recipe of a block end. */
static void source_release_runs(SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t written = 0, end = block->first + block->count;
    for (uint32_t i = block->first; i < end; ++i) {
        if (!source_release_writes_nothing(r->body->recipes[i].instruction.op)) written = i + 1;
        r->write[i] = written;
    }
    for (uint32_t i = end; i-- > block->first;) {
        const SourceInstructionRecipe *here = &r->body->recipes[i], *next = here + 1;
        bool more = i + 1 < end && here->lexical_statement == next->lexical_statement &&
            here->lexical_parent_statement == next->lexical_parent_statement;
        r->run[i] = more ? r->run[i + 1] : i + 1;
        uint32_t leave = i + 1;
        while (leave < end && source_release_in_scope(r, r->body->recipes[leave].lexical_scope, here->lexical_scope))
            leave = r->leave[leave];
        r->leave[i] = leave;
        const XrXirInstruction *op = &here->instruction;
        bool waits = xr_xir_instruction_may_cancel(op) || (r->timed && i + 1 == end);
        r->wait[i] = waits || i + 1 == end ? i + !waits : r->wait[i + 1];
    }
}

/* One value that its own block defines, uses and gives up. */
static bool source_release_own(SourceReleases *r, uint32_t b, SourceOwner *value) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t from = value->id < r->parameters ? block->first : value->id - r->parameters + 1;
    if (value->bit != SOURCE_RELEASE_NONE) return true;
    bool used = value->last > from;
    if (value->empty && !used) return true;
    const bool taken = used && value->taken;
    if (taken && !value->captured) {
        /* The unwind tree of a wait in front of that use needs it too. */
        if (source_release_waits(r, b, from, value->last - 1) &&
            source_release_kept(r, r->body->blocks[b].block.unwind - 1, value)) value->bit = 0;
        return true;
    }
    /* The place still holds the object, so nobody sees this owner go. */
    if (value->shared && value->extent == SOURCE_EXTENT_STATEMENT &&
        (!used || r->write[value->last - 1] <= value->since))
        value->extent = SOURCE_EXTENT_USE;
    uint32_t at = source_release_point(r, b, value, from);
    if (at != SOURCE_RELEASE_NONE) return source_release_row(r, at, value, taken);
    value->bit = 0;
    return true;
}

static bool source_release_local(SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    source_release_runs(r, b);
    source_release_scan(r, b);
    for (uint32_t p = 0; b == r->entry && p < r->parameters; ++p)
        if (r->owner[p] && !source_release_own(r, b, &r->values[r->owner[p] - 1])) return false;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        SourceOwner *value = source_release_owner(r, r->parameters + i);
        if (value && value->id == r->parameters + i && !source_release_own(r, b, value)) return false;
    }
    return true;
}

/* What the blocks behind B use, and what its edges merge into a PHI. */
static void source_release_behind(const SourceReleases *r, uint32_t b) {
    const SourceBlockRecipe *block = &r->body->blocks[b];
    const XrXirInstruction *last = &r->body->recipes[block->block.first + block->block.count - 1].instruction;
    uint32_t edges = xr_xir_op_shapes[last->op].edges;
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

/* Whether the cleanups of a cancelled wait of block B read what the Cell held
 * in front of its first write there. */
static bool source_release_unwinds(const SourceReleases *r, uint32_t b, uint32_t bit) {
    uint32_t unwind = r->body->blocks[b].block.unwind;
    return unwind && source_release_has(&r->early[(size_t) b * r->words], bit) &&
        source_release_has(&r->live[(size_t) (unwind - 1) * r->words], bit);
}

static void source_release_liveness(SourceReleases *r) {
    for (uint32_t v = 0; v < r->value_count; ++v) r->values[v].last = 0;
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
                    if (r->values[r->bits[bit]].block == b || (!source_release_unwinds(r, b, bit) &&
                        source_release_has(&r->fresh[(size_t) b * r->words], bit))) continue;
                    source_release_put(live, bit);
                    changed = true;
                }
        }
    }
}

/* Follow one value through a block that holds it, or PERHAPS does. It leaves
 * with the block when nothing in there takes it over and its time has not
 * come. */
static bool source_release_through(SourceReleases *r, uint32_t b, uint32_t bit, uint32_t from, bool perhaps,
    bool record) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    const SourceOwner *value = &r->values[r->bits[bit]];
    bool used = value->last > from && value->last <= block->first + block->count;
    bool taken = used && value->taken && !value->captured;
    uint32_t at = SOURCE_RELEASE_NONE;
    perhaps |= used && value->taken;
    if (!taken && !source_release_has(r->need, bit) && !source_release_has(r->joined, bit))
        at = source_release_point(r, b, value, from);
    if (source_release_waits(r, b, from, taken ? value->last - 1 : at)) source_release_put(r->stay, bit);
    if (taken) return true;
    if (at == SOURCE_RELEASE_NONE) source_release_put(perhaps ? r->left : r->out, bit);
    else if (record) return source_release_row(r, at, value, perhaps);
    return true;
}

static bool source_release_kept(const SourceReleases *r, uint32_t target, const SourceOwner *value) {
    return value->extent == SOURCE_EXTENT_SCOPE && source_release_within(r, source_release_entry(r, target), value);
}

/* A function exit releases the rest. So does the end of an arm, for what the
 * other ways into the block behind it do not hold and no scope keeps. */
static bool source_release_leave(SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    uint32_t end = block->first + block->count - 1;
    const XrXirInstruction *last = &r->body->recipes[end].instruction;
    bool jump = last->op == XR_XIR_JUMP;
    if (!jump && last->op != XR_XIR_RETURN && last->op != XR_XIR_THROW && last->op != XR_XIR_UNWIND) return true;
    for (uint32_t w = 0; w < r->words; ++w) {
        uint64_t rest = r->out[w] | r->left[w];
        if (jump) rest &= ~(r->held[(size_t) last->targets[0] * r->words + w] | r->need[w] | r->joined[w]);
        for (; rest; rest &= rest - 1) {
            uint32_t bit = w * 64 + (uint32_t) __builtin_ctzll(rest);
            const SourceOwner *value = &r->values[r->bits[bit]];
            if (jump && source_release_kept(r, last->targets[0], value)) continue;
            if (!source_release_row(r, end, value, source_release_has(r->left, bit))) return false;
        }
    }
    return true;
}

static bool source_release_block(SourceReleases *r, uint32_t b, bool record) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    size_t row = (size_t) b * r->words;
    const uint64_t *held = &r->held[row], *some = &r->some[row], *fills = &r->fills[row];
    const uint64_t *live = &r->live[row], *fresh = &r->fresh[row];
    uint32_t entry = source_release_entry(r, b);
    source_release_scan(r, b);
    source_release_behind(r, b);
    memset(r->out, 0, r->words * sizeof(*r->out));
    memset(r->left, 0, r->words * sizeof(*r->left));
    memset(r->stay, 0, r->words * sizeof(*r->stay));
    for (uint32_t w = 0; w < r->words; ++w)
        for (uint64_t sure = held[w] | fills[w], rest = sure | some[w]; rest; rest &= rest - 1) {
            uint32_t bit = (uint32_t) __builtin_ctzll(rest);
            const SourceOwner *value = &r->values[r->bits[w * 64 + bit]];
            /* Nothing reads the old content on this way to the write. */
            if (record && value->extent == SOURCE_EXTENT_USE && ((held[w] | some[w]) & fresh[w] & ~live[w]) >> bit & 1 &&
                !source_release_row(r, entry, value, !(held[w] >> bit & 1))) return false;
            if (!source_release_through(r, b, w * 64 + bit, entry, !(sure >> bit & 1), record)) return false;
        }
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const SourceOwner *value = source_release_owner(r, r->parameters + i);
        uint32_t bit = source_release_bit(r, value);
        if (bit == SOURCE_RELEASE_NONE || value->id != r->parameters + i || value->empty) continue;
        if (!source_release_through(r, b, bit, i < entry ? entry : i + 1, false, record)) return false;
    }
    return !record || source_release_leave(r, b);
}

/* Meet what one block holds at its end into every block behind it. A value
 * that a PHI takes over on the way does not arrive, unless its scope goes on:
 * then the PHI made a copy. */
static bool source_release_meet(SourceReleases *r, uint32_t b) {
    const SourceBlockRecipe *block = &r->body->blocks[b];
    const XrXirInstruction *last = &r->body->recipes[block->block.first + block->block.count - 1].instruction;
    uint32_t edges = xr_xir_op_shapes[last->op].edges;
    bool changed = false;
    for (uint32_t e = 0; e < edges + (block->block.unwind != 0); ++e) {
        uint32_t target = e < edges ? last->targets[e] : block->block.unwind - 1;
        uint64_t *held = &r->held[(size_t) target * r->words], *some = &r->some[(size_t) target * r->words];
        const uint64_t *live = &r->live[(size_t) target * r->words];
        changed |= !r->reached[target];
        r->reached[target] = true;
        /* A cancelled wait gives up its temporaries and the bindings of the
         * scopes that it leaves at once before it unwinds. */
        for (uint32_t w = 0; w < r->words; ++w) {
            uint64_t arrives = e < edges ? r->out[w] & (live[w] | ~r->joined[w]) : 0;
            for (uint64_t merged = e < edges ? r->out[w] & ~arrives : 0; merged; merged &= merged - 1) {
                uint32_t bit = w * 64 + (uint32_t) __builtin_ctzll(merged);
                if (source_release_kept(r, target, &r->values[r->bits[bit]])) arrives |= UINT64_C(1) << (bit % 64);
            }
            changed |= (held[w] & ~arrives) != 0;
            held[w] &= arrives;
            /* What the other ways gave up can still be held on this one. */
            uint64_t rest = (e < edges ? arrives | r->left[w] : r->stay[w]) & ~(held[w] | some[w]);
            for (; rest; rest &= rest - 1) {
                uint32_t bit = w * 64 + (uint32_t) __builtin_ctzll(rest);
                if ((e == edges || last->op == XR_XIR_JUMP) && !(live[w] >> (bit % 64) & 1) &&
                    !source_release_kept(r, target, &r->values[r->bits[bit]])) continue;
                source_release_put(some, bit);
                changed = true;
            }
        }
    }
    return changed;
}

static bool source_release_flow(SourceReleases *r) {
    SourceContext *ctx = r->ctx;
    uint32_t blocks = r->body->block_count;
    for (uint32_t v = 0; v < r->value_count; ++v)
        if (r->values[v].bit != SOURCE_RELEASE_NONE) {
            r->values[v].bit = r->bit_count;
            r->bits[r->bit_count++] = v;
        }
    if (!r->bit_count) return true;
    r->words = (r->bit_count + 63) / 64;
    size_t cells = (size_t) blocks * r->words;
    if (cells > SIZE_MAX / 6 - 5 * (size_t) r->words)
        return source_fail(ctx, NULL, XR_XIR_BUDGET, "owner release flow exhausted");
    uint64_t *sets = source_scratch(ctx, 6 * cells + 5 * (size_t) r->words, sizeof(*sets), true);
    r->reached = source_scratch(ctx, blocks, sizeof(*r->reached), true);
    bool ok = sets && r->reached;
    if (ok) {
        r->live = sets;
        r->held = sets + cells;
        r->fills = r->held + cells;
        r->fresh = r->fills + cells;
        r->early = r->fresh + cells;
        r->some = r->early + cells;
        r->need = r->some + cells;
        r->joined = r->need + r->words;
        r->out = r->joined + r->words;
        r->left = r->out + r->words;
        r->stay = r->left + r->words;
        source_release_liveness(r);
        memset(r->held, 0xff, cells * sizeof(*r->held));
        memset(&r->held[(size_t) r->entry * r->words], 0, r->words * sizeof(*r->held));
        for (uint32_t p = 0; p < r->parameters; ++p) {
            uint32_t bit = source_release_bit(r, source_release_owner(r, p));
            if (bit == SOURCE_RELEASE_NONE) continue;
            source_release_put(&r->held[(size_t) r->entry * r->words], bit);
        }
        r->reached[r->entry] = true;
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

/* A new binding takes over the value that ends with its initializer. It takes
 * a copy of one that somebody else still owns. */
static bool source_release_hand_over(SourceReleases *r, uint32_t b) {
    const XrXirBlock *block = &r->body->blocks[b].block;
    for (uint32_t i = block->first; i + 1 < block->first + block->count; ++i) {
        const XrXirInstruction *op = &r->body->recipes[i].instruction;
        if (!xr_xir_op_starts_binding(op->op)) continue;
        uint32_t values = source_recipe_value_count(r->ctx, op, XR_XIR_UNIT);
        uint32_t value = values ? op->args[values - 1] : 0;
        /* The last operand is the value, unless the binding is a Unit one. */
        if (values != (op->op == XR_XIR_LOCAL_NEW ? 1u : 2u) || source_release_moved(r, value)) continue;
        XrXirOwnerKind kind = source_owner_kind(r->ctx, source_recipe_type(r->ctx, value));
        if (kind != XR_XIR_OWNER_STORAGE && kind != XR_XIR_OWNER_IDENTITY) continue;
        uint32_t *link = &r->rows_at[i + 1];
        while (*link != SOURCE_RELEASE_NONE && (r->rows[*link].kind != SOURCE_ROW_RELEASE || r->rows[*link].value != value)) link = &r->rows[*link].next;
        if (*link != SOURCE_RELEASE_NONE) {
            *link = r->rows[*link].next;
            --r->planned;
            continue;
        }
        if (!source_release_reserve(r)) return false;
        for (link = &r->rows_at[i]; *link != SOURCE_RELEASE_NONE;) link = &r->rows[*link].next;
        r->rows[r->row_count] = (SourceReleaseRow) {.next = SOURCE_RELEASE_NONE, .value = value, .kind = SOURCE_ROW_COPY, .size = 1};
        *link = r->row_count++;
        ++r->planned;
    }
    return true;
}

/* Decide which values the function releases in front of each recipe, and which
 * ones a new binding copies. A snapshot has no ends yet and copies them all. */
static bool source_release_plan(SourceContext *ctx, bool seal, SourceReleasePlan *plan) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->count) return true;
    SourceReleases r = {.ctx = ctx, .body = body, .parameters = ctx->functions[ctx->function].parameter_count,
        .result = ctx->functions[ctx->function].result,
        .timed = ctx->identities[ctx->function].test_timeout_milliseconds != 0};
    size_t values = (size_t) r.parameters + body->count;
    uint32_t *rows = source_scratch(ctx, values * 10, sizeof(*rows), true);
    r.values = source_scratch(ctx, values, sizeof(*r.values), false);
    bool ok = rows && r.values;
    if (ok) {
        r.rows_at = rows;
        r.owner = rows + values;
        r.scope = r.owner + values;
        r.bits = r.scope + values;
        r.write = r.bits + values;
        r.run = r.write + values;
        r.leave = r.run + values;
        r.wait = r.leave + values;
        r.addressed = r.wait + values;
        r.lent = r.addressed + values;
        memset(r.rows_at, 0xff, body->count * sizeof(*r.rows_at));
        memset(r.scope, 0xff, values * sizeof(*r.scope));
        while (seal && (!source_release_live_block(&r, r.entry) || body->blocks[r.entry].runtime)) ++r.entry;
        ok = !seal || (source_release_tree(&r) && source_release_inventory(&r) && source_operand_find(&r));
    }
    for (uint32_t b = 0; ok && r.value_count && b < body->block_count; ++b)
        for (uint32_t i = 0; source_release_live_block(&r, b) && i < body->blocks[b].block.count; ++i)
            source_release_names(&r, body->blocks[b].block.first + i);
    ok = ok && (!r.value_count || source_release_loans(&r));
    for (uint32_t b = 0; ok && r.value_count && b < body->block_count; ++b)
        if (source_release_live_block(&r, b)) source_release_locality(&r, b);
    for (uint32_t b = 0; ok && r.value_count && b < body->block_count; ++b)
        if (source_release_live_block(&r, b)) ok = source_release_local(&r, b);
    ok = ok && source_release_flow(&r);
    r.planned = r.row_count;
    for (uint32_t b = 0; ok && b < body->block_count; ++b)
        if (source_release_live_block(&r, b)) ok = source_release_hand_over(&r, b);
    if (ok && r.operands) ok = source_operand_rows(&r);
    if (ok && r.planned > ctx->remaining_instructions)
        ok = source_fail(ctx, body->node, XR_XIR_BUDGET, "instruction budget exhausted");
    xr_compile_resources_free(r.values);
    xr_compile_resources_free(r.loans);
    xr_compile_resources_free(r.statements.parents);
    xr_compile_resources_free(r.operands);
    *plan = (SourceReleasePlan) {rows, r.rows, r.planned};
    if (ok) ctx->remaining_instructions -= r.planned;
    return ok;
}

static void source_release_plan_free(SourceReleasePlan *plan) {
    xr_compile_resources_free(plan->first);
    xr_compile_resources_free(plan->rows);
}
