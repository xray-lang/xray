/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Every exit of a function runs the cleanups it leaves as blocks of that function.
 *
 * KEY CONCEPT:
 *   A registration owns one contiguous template. An exit replaces its edge by a
 *   chain of copies, innermost cleanup first. The template itself never runs.
 *   A cancelled wait is an exit without an edge. It enters one more copy, and
 *   these copies form a tree: each continues at the cleanup registered before
 *   it, and every wait behind a registration shares its path to the root.
 */
#include "xxir_instruction_flow.h"
typedef struct SourceCleanupCopy {
    struct SourceCleanupCopy *next;
    const SourceCleanup *cleanup;
    uint32_t follow, entry;
    uint32_t mask; /* The value that entered it, or UINT32_MAX when nothing did. */
    uint32_t abandon; /* Where such a wait continues, once known. */
} SourceCleanupCopy;
/* What an exit does behind a copy, and which error it carries there. */
typedef struct SourceCleanupExit {
    uint32_t follow, error;
    bool unwinding;
} SourceCleanupExit;

typedef struct SourceCleanupExpansion {
    SourceContext *ctx;
    SourceFunction *body;
    uint32_t parameters;
    bool share, facts;
    bool timed; /* The deadline of a test can stop this function in any block. */
    SourceCleanupCopy *copies;
    uint32_t root; /* The end of a cancelled function, once it is needed. */
} SourceCleanupExpansion;

/* One copy shifts every identity its template defines by a fixed distance. */
typedef struct SourceCleanupShift {
    const SourceCleanup *cleanup;
    uint32_t parameters, instruction, block;
    struct SourceCleanupName *names;
} SourceCleanupShift;

/* The copy of one scope, full expression or debugger environment. */
typedef enum SourceCleanupNameKind {
    SOURCE_CLEANUP_SCOPE,
    SOURCE_CLEANUP_STATEMENT,
    SOURCE_CLEANUP_ENVIRONMENT
} SourceCleanupNameKind;
typedef struct SourceCleanupName {
    struct SourceCleanupName *next;
    uint32_t original, copy;
    SourceCleanupNameKind kind;
} SourceCleanupName;
static uint32_t source_cleanup_name(const SourceCleanupShift *shift, uint32_t original,
    SourceCleanupNameKind kind) {
    for (const SourceCleanupName *name = shift->names; name; name = name->next)
        if (name->kind == kind && name->original == original) return name->copy;
    return original;
}

static uint32_t source_cleanup_instruction(const SourceCleanupShift *shift, uint32_t index) {
    const SourceCleanup *from = shift->cleanup;
    return index >= from->first && index - from->first < from->count ?
        shift->instruction + (index - from->first) : index;
}
static uint32_t source_cleanup_value(const SourceCleanupShift *shift, uint32_t value) {
    if (value == UINT32_MAX || value < shift->parameters) return value;
    return shift->parameters + source_cleanup_instruction(shift, value - shift->parameters);
}
static uint32_t source_cleanup_block(const SourceCleanupShift *shift, uint32_t block) {
    const SourceCleanup *from = shift->cleanup;
    return block >= from->first_block && block - from->first_block < from->block_count ?
        shift->block + (block - from->first_block) : block;
}
/* A frontier names the instruction after its registration. */
static uint32_t source_cleanup_frontier(const SourceCleanupShift *shift, uint32_t frontier) {
    return frontier ? source_cleanup_instruction(shift, frontier - 1) + 1 : 0;
}
static SourceCleanup *source_cleanup_at(const SourceFunction *body, uint32_t frontier) {
    for (SourceCleanup *cleanup = body->cleanups; cleanup; cleanup = cleanup->next)
        if (cleanup->marker + 1 == frontier) return cleanup;
    return NULL;
}
/* A template is only read. Its blocks and exits are never expanded in place. */
static bool source_cleanup_in_template(const SourceFunction *body, uint32_t block) {
    for (const SourceCleanup *cleanup = body->cleanups; cleanup; cleanup = cleanup->next)
        if (block >= cleanup->first_block && block - cleanup->first_block < cleanup->block_count) return true;
    return false;
}

/* Records made while a cleanup was built name its template. They describe the
 * first copy, which can itself be the template of a nested cleanup. */
static uint32_t source_cleanup_live_recipe(const SourceFunction *body, uint32_t index) {
    for (;;) {
        bool inside = false;
        const SourceCleanup *copied = NULL;
        for (const SourceCleanup *cleanup = body->cleanups; cleanup; cleanup = cleanup->next) {
            if (index < cleanup->first || index - cleanup->first >= cleanup->count) continue;
            inside = true;
            if (cleanup->copy_first != UINT32_MAX) copied = cleanup;
        }
        if (!inside) return index;
        if (!copied) return UINT32_MAX;
        index = copied->copy_first + (index - copied->first);
    }
}
static uint32_t source_cleanup_live_block(const SourceFunction *body, uint32_t block) {
    for (;;) {
        bool inside = false;
        const SourceCleanup *copied = NULL;
        for (const SourceCleanup *cleanup = body->cleanups; cleanup; cleanup = cleanup->next) {
            if (block < cleanup->first_block || block - cleanup->first_block >= cleanup->block_count) continue;
            inside = true;
            if (cleanup->copy_block != UINT32_MAX) copied = cleanup;
        }
        if (!inside) return block;
        if (!copied) return UINT32_MAX;
        block = copied->copy_block + (block - copied->first_block);
    }
}
static bool source_cleanup_recipe_in_template(const SourceFunction *body, uint32_t index) {
    for (const SourceCleanup *cleanup = body->cleanups; cleanup; cleanup = cleanup->next)
        if (index >= cleanup->first && index - cleanup->first < cleanup->count) return true;
    return false;
}

/* A debugger reads the values that this copy computed, not those of another. */
static bool source_cleanup_environment(SourceContext *ctx, SourceCleanupShift *shift, uint32_t *environment) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t original = *environment;
    if (!original) return true;
    uint32_t known = source_cleanup_name(shift, original, SOURCE_CLEANUP_ENVIRONMENT);
    if (known != original) { *environment = known; return true; }
    /* Entries name earlier entries, so walk up to the outermost changed one. */
    uint32_t outermost = 0;
    for (uint32_t at = original; at; at = body->debug_bindings[at - 1].parent)
        if (source_cleanup_value(shift, body->debug_bindings[at - 1].value) != body->debug_bindings[at - 1].value)
            outermost = at;
    if (!outermost) return true;
    /* Copy the entries up to it, or up to one that is already copied. */
    uint32_t count = 0, tail = original, parent = 0, last;
    for (;; tail = body->debug_bindings[tail - 1].parent) {
        uint32_t copied = source_cleanup_name(shift, tail, SOURCE_CLEANUP_ENVIRONMENT);
        if (copied != tail) { parent = copied; break; }
        ++count;
        if (tail == outermost) { parent = body->debug_bindings[tail - 1].parent; break; }
    }
    for (uint32_t n = 0; n < count; ++n) {
        XrXirSourceDebugBinding *bindings = source_query_append(ctx, body->debug_bindings,
            &body->debug_binding_count, &body->debug_binding_capacity, sizeof(*bindings));
        if (!bindings) return false;
        body->debug_bindings = bindings;
    }
    last = body->debug_binding_count;
    for (uint32_t n = 0, at = original; n < count; ++n) {
        XrXirSourceDebugBinding binding = body->debug_bindings[at - 1];
        SourceCleanupName *name = source_alloc(ctx, 1, sizeof(*name));
        if (!name) return false;
        *name = (SourceCleanupName){shift->names, at, last - n, SOURCE_CLEANUP_ENVIRONMENT};
        shift->names = name;
        at = binding.parent;
        binding.value = source_cleanup_value(shift, binding.value);
        binding.parent = n + 1 == count ? parent : last - n - 1;
        body->debug_bindings[last - n - 1] = binding;
    }
    *environment = last;
    return true;
}

/* Scopes, bindings and full expressions of the function that this code opens.
 * Each copy of them is a declaration of its own, like any other code. */
static bool source_cleanup_names(SourceContext *ctx, SourceCleanupShift *shift) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    const SourceCleanup *from = shift->cleanup;
    uint32_t opened = body->scope_copy_count;
    for (const SourceLexicalEvent *event = body->lexical_events; event; event = event->next) {
        bool scope = event->event.kind == XIR_LEXICAL_ENTER;
        if (event->event.block < from->first_block ||
            event->event.block - from->first_block >= from->block_count ||
            (!scope && event->event.kind != XIR_LEXICAL_TEMP_BEGIN)) continue;
        SourceCleanupName *name = source_alloc(ctx, 1, sizeof(*name));
        if (!name) return false;
        uint32_t index = body->statement_copies;
        if (scope) {
            SourceScopeCopy *copies = source_query_append(ctx, body->scope_copies,
                &body->scope_copy_count, &body->scope_copy_capacity, sizeof(*copies));
            if (!copies) return false;
            body->scope_copies = copies;
            index = body->scope_copy_count - 1;
        } else {
            ++body->statement_copies;
        }
        if (index >= SOURCE_LEXICAL_COPY - 1)
            return source_fail(ctx, body->node, XR_XIR_BUDGET, "cleanup copy identity exhausted");
        *name = (SourceCleanupName){shift->names, scope ? event->event.scope : event->event.statement,
            SOURCE_LEXICAL_COPY | index, scope ? SOURCE_CLEANUP_SCOPE : SOURCE_CLEANUP_STATEMENT};
        shift->names = name;
    }
    /* The events came newest first. A scope follows its parent in the table. */
    for (SourceCleanupName *name = shift->names; name; name = name->next)
        if (name->kind == SOURCE_CLEANUP_SCOPE) name->copy = SOURCE_LEXICAL_COPY | opened++;
    XR_DCHECK(opened == body->scope_copy_count, "every copied scope has one row");
    for (const SourceLexicalEvent *event = body->lexical_events; event; event = event->next) {
        if (event->event.kind != XIR_LEXICAL_ENTER || event->event.block < from->first_block ||
            event->event.block - from->first_block >= from->block_count) continue;
        uint32_t copy = source_cleanup_name(shift, event->event.scope, SOURCE_CLEANUP_SCOPE);
        body->scope_copies[copy & ~SOURCE_LEXICAL_COPY] = (SourceScopeCopy){event->event.scope,
            source_cleanup_name(shift, event->event.target, SOURCE_CLEANUP_SCOPE)};
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}

static bool source_operand_reserve(SourceContext *ctx, uint32_t count) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (count > UINT32_MAX - body->operand_count)
        return source_fail(ctx, NULL, XR_XIR_BUDGET, "operand capacity overflow");
    uint32_t needed = body->operand_count + count;
    if (needed <= body->operand_capacity) return true;
    uint32_t capacity = needed <= UINT32_MAX / 2 ? needed * 2 : needed;
    uint32_t *operands = source_alloc(ctx, capacity, sizeof(*operands));
    if (!operands || !source_copy_bytes(ctx, NULL, operands, body->operands,
            body->operand_count * sizeof(*operands))) return false;
    source_retire_array(ctx, body->operands);
    body->operands = operands;
    body->operand_capacity = capacity;
    return true;
}

/* Append one finished recipe to the current block. It keeps the source
 * position, scope and statement of the recipe it was copied from. */
static bool source_recipe_place(SourceContext *ctx, SourceInstructionRecipe recipe) {
    if (!source_recipe_append(ctx, (XrXirInstruction){.op = XR_XIR_JUMP, .type = XR_XIR_UNIT}, NULL)) return false;
    SourceInstructionRecipe *placed = &ctx->bodies[ctx->function].recipes[ctx->bodies[ctx->function].count - 1];
    recipe.owner = placed->owner;
    recipe.value = placed->value;
    *placed = recipe;
    return true;
}

static SourceErrorEdge *source_cleanup_edge(SourceContext *ctx, const SourceCleanupShift *shift,
    const SourceErrorEdge *edge) {
    SourceErrorEdge *copy = source_alloc(ctx, 1, sizeof(*copy));
    if (!copy) return NULL;
    *copy = *edge;
    copy->next = NULL;
    copy->block = source_cleanup_block(shift, edge->block);
    copy->jump = source_cleanup_instruction(shift, edge->jump);
    copy->producer = source_cleanup_instruction(shift, edge->producer);
    copy->source = source_cleanup_value(shift, edge->source);
    copy->value.id = source_cleanup_value(shift, edge->value.id);
    return copy;
}

/* A handler of a cleanup body lies wholly inside its template, and so do its
 * parents: an error cannot leave a cleanup. */
static bool source_handler_recipes_copy(SourceContext *ctx, const SourceCleanupShift *shift) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    const SourceCleanup *from = shift->cleanup;
    uint32_t parameters = shift->parameters, known = body->handler_count, copied = 0;
    if (!known) return true;
    SourceHandlerRecipe **map = source_alloc(ctx, (size_t) known + 1, sizeof(*map));
    if (!map) return false;
    for (SourceHandlerRecipe *handler = body->handler_recipes; handler; handler = handler->next)
        if (handler->error >= parameters && handler->error - parameters >= from->first &&
            handler->error - parameters - from->first < from->count) map[handler->identity] = handler;
    for (uint32_t h = 1; h <= known; ++h) {
        const SourceHandlerRecipe *handler = map[h];
        if (!handler) continue;
        SourceHandlerRecipe *copy = source_alloc(ctx, 1, sizeof(*copy));
        XrXirSourceDebugSelector *selectors = source_alloc(ctx, handler->selector_count, sizeof(*selectors));
        if (!copy || !selectors) return false;
        *copy = *handler;
        for (uint32_t s = 0; s < handler->selector_count; ++s) selectors[s] = (XrXirSourceDebugSelector){
            source_cleanup_instruction(shift, handler->selectors[s].first),
            source_cleanup_instruction(shift, handler->selectors[s].accepted),
            handler->selectors[s].rejected == UINT32_MAX ? UINT32_MAX :
                source_cleanup_instruction(shift, handler->selectors[s].rejected)};
        copy->selectors = selectors;
        copy->error = source_cleanup_value(shift, handler->error);
        if (handler->propagation != UINT32_MAX)
            copy->propagation = source_cleanup_instruction(shift, handler->propagation);
        if (handler->propagation_edge &&
            !(copy->propagation_edge = source_cleanup_edge(ctx, shift, handler->propagation_edge))) return false;
        /* Copies keep the order of their originals, so a parent stays later. */
        copy->identity = known + ++copied;
        copy->next = body->handler_recipes;
        body->handler_recipes = copy;
        map[h] = copy;
    }
    body->handler_count = known + copied;
    for (SourceHandlerRecipe *copy = body->handler_recipes; copy && copy->identity > known; copy = copy->next)
        if (copy->parent) {
            if (copy->parent->identity > known || !map[copy->parent->identity])
                return source_fail(ctx, body->node, XR_XIR_BAD_STRUCTURE, "cleanup handler has a foreign parent");
            copy->parent = map[copy->parent->identity];
        }
    for (const SourceRouteRecipe *route = body->route_recipes, *next; route; route = next) {
        next = route->next;
        if (route->instruction < from->first || route->instruction - from->first >= from->count) continue;
        SourceRouteRecipe *copy = source_alloc(ctx, 1, sizeof(*copy));
        if (!copy || !route->handler || route->handler->identity > known || !map[route->handler->identity])
            return copy && source_fail(ctx, body->node, XR_XIR_BAD_STRUCTURE, "cleanup route has a foreign handler");
        *copy = (SourceRouteRecipe){body->route_recipes, map[route->handler->identity],
            source_cleanup_instruction(shift, route->instruction), source_cleanup_instruction(shift, route->edge),
            source_cleanup_value(shift, route->error), source_cleanup_edge(ctx, shift, route->flow)};
        if (!copy->flow) return false;
        body->route_recipes = copy;
        ++body->route_count;
    }
    return true;
}

/* The list runs from the newest event to the oldest. The copies go in front of
 * it as one group in the same order. */
static bool source_lexical_events_copy(SourceContext *ctx, const SourceCleanupShift *shift) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    const SourceCleanup *from = shift->cleanup;
    SourceLexicalEvent *first = NULL, **tail = &first;
    uint32_t declared = body->binding_copy_count;
    for (const SourceLexicalEvent *event = body->lexical_events; event; event = event->next) {
        if (event->event.block < from->first_block ||
            event->event.block - from->first_block >= from->block_count) continue;
        SourceLexicalEvent *copy = source_alloc(ctx, 1, sizeof(*copy));
        if (!copy) return false;
        *copy = *event;
        copy->next = NULL;
        copy->event.block = source_cleanup_block(shift, event->event.block);
        copy->event.value = source_cleanup_value(shift, event->event.value);
        copy->event.scope = source_cleanup_name(shift, event->event.scope, SOURCE_CLEANUP_SCOPE);
        copy->event.target = source_cleanup_name(shift, event->event.target, SOURCE_CLEANUP_SCOPE);
        copy->event.statement = source_cleanup_name(shift, event->event.statement, SOURCE_CLEANUP_STATEMENT);
        copy->event.parent_statement = source_cleanup_name(shift, event->event.parent_statement, SOURCE_CLEANUP_STATEMENT);
        *tail = copy;
        tail = &copy->next;
        if (event->event.kind != XIR_LEXICAL_BIND) continue;
        SourceBindingCopy *bindings = source_query_append(ctx, body->binding_copies,
            &body->binding_copy_count, &body->binding_copy_capacity, sizeof(*bindings));
        if (!bindings) return false;
        body->binding_copies = bindings;
        bindings[body->binding_copy_count - 1] =
            (SourceBindingCopy){event->event.binding, copy->event.target, copy->event.value};
        if (body->binding_copy_count >= SOURCE_LEXICAL_COPY)
            return source_fail(ctx, body->node, XR_XIR_BUDGET, "cleanup copy identity exhausted");
    }
    if (!first) return true;
    /* A later change of a binding that this code declared changes its copy. */
    for (SourceLexicalEvent *event = first; event; event = event->next)
        if (event->event.binding != UINT32_MAX)
            for (uint32_t b = declared; b < body->binding_copy_count; ++b)
                if (body->binding_copies[b].original == event->event.binding) {
                    event->event.binding = SOURCE_LEXICAL_COPY | b;
                    break;
                }
    *tail = body->lexical_events;
    body->lexical_events = first;
    body->lexical_spare = 0;
    return true;
}

static bool source_cleanup_copy_instruction(SourceCleanupExpansion *x,
    SourceCleanupShift *shift, uint32_t index) {
    SourceContext *ctx = x->ctx;
    SourceFunction *body = x->body;
    SourceInstructionRecipe recipe = body->recipes[index];
    XrXirInstruction *op = &recipe.instruction;
    SourceRecipeRole role = source_recipe_roles[op->op];
    if (xr_xir_op_uses_operand_table(op->op)) {
        uint32_t first = op->args[0], count = op->args[1];
        if (!source_operand_reserve(ctx, count)) return false;
        op->args[0] = count ? body->operand_count : 0;
        for (uint32_t a = 0; a < count; ++a) {
            uint32_t id = body->operands[first + a];
            bool block = op->op == XR_XIR_PHI && !(a % 2);
            body->operands[body->operand_count++] = block ?
                source_cleanup_block(shift, id) : source_cleanup_value(shift, id);
        }
    } else {
        for (uint32_t a = 0; a < role.values; ++a) op->args[a] = source_cleanup_value(shift, op->args[a]);
    }
    for (uint32_t e = 0; e < role.edges; ++e) op->targets[e] = source_cleanup_block(shift, op->targets[e]);
    if (op->op == XR_XIR_INVOKE_RESULT || op->op == XR_XIR_INVOKE_ERROR || op->op == XR_XIR_INVOKE_DISCARD)
        op->immediate = source_cleanup_instruction(shift, (uint32_t) op->immediate);
    if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT)
        op->immediate = source_cleanup_value(shift, (uint32_t) op->immediate);
    if (recipe.leave) recipe.leave = source_cleanup_frontier(shift, recipe.leave - 1) + 1;
    if (recipe.error) recipe.error = source_cleanup_value(shift, recipe.error - 1) + 1;
    recipe.lexical_scope = source_cleanup_name(shift, recipe.lexical_scope, SOURCE_CLEANUP_SCOPE);
    recipe.lexical_statement = source_cleanup_name(shift, recipe.lexical_statement, SOURCE_CLEANUP_STATEMENT);
    recipe.lexical_parent_statement = source_cleanup_name(shift, recipe.lexical_parent_statement, SOURCE_CLEANUP_STATEMENT);
    recipe.root.peer = source_cleanup_value(shift, recipe.root.peer);
    if (x->facts && !source_cleanup_environment(ctx, shift, &recipe.debug.environment)) return false;
    return source_recipe_place(ctx, recipe);
}

/* The copied code keeps its own throw sites, handlers and scope events, so a
 * debugger and the checker see the same facts in every copy. */
static bool source_cleanup_copy_facts(SourceCleanupExpansion *x, const SourceCleanupShift *shift) {
    SourceContext *ctx = x->ctx;
    SourceFunction *body = x->body;
    const SourceCleanup *from = shift->cleanup;
    uint32_t end = from->first + from->count;
    for (const SourceThrowRecipe *site = body->throw_recipes, *next; site; site = next) {
        next = site->next;
        if (site->instruction < from->first || site->instruction >= end) continue;
        SourceThrowRecipe *copy = source_alloc(ctx, 1, sizeof(*copy));
        if (!copy || body->throw_count == UINT32_MAX) return false;
        *copy = (SourceThrowRecipe){body->throw_recipes,
            source_cleanup_instruction(shift, site->instruction), source_cleanup_value(shift, site->operand)};
        body->throw_recipes = copy;
        ++body->throw_count;
    }
    if (!source_handler_recipes_copy(ctx, shift)) return false;
    return source_lexical_events_copy(ctx, shift);
}

/* Whether a copy of this cleanup is marked on every exit. A cancellation can end
 * one that waits in the middle, and a generator may do neither of these. */
static bool source_cleanup_waits_or_spawns(const SourceFunction *body, const SourceCleanup *cleanup) {
    for (uint32_t i = 0; i < cleanup->count; ++i) {
        const XrXirInstruction *op = &body->recipes[cleanup->first + i].instruction;
        if (op->op == XR_XIR_SCOPE_BEGIN || xr_xir_instruction_may_cancel(op) || xr_xir_op_creates_task(op->op)) return true;
    }
    return false;
}
static bool source_cleanup_open(SourceCleanupExpansion *x, SourceCleanupCopy *copy, uint32_t frontier,
    bool unwinding) {
    x->body->frontier = frontier;
    if (!begin_block(x->ctx)) return false;
    x->body->blocks[x->body->block_count - 1].copy = copy;
    x->body->blocks[x->body->block_count - 1].unwinding = unwinding;
    return true;
}
/* Append an operation that no source text wrote. It belongs to the statement
 * and the scope that registered the cleanup. */
static bool source_cleanup_place(SourceCleanupExpansion *x, const SourceCleanup *cleanup, XrXirInstruction op) {
    SourceInstructionRecipe recipe = x->body->recipes[cleanup->marker];
    recipe.instruction = op;
    recipe.root = (SourceRootValue){0, op.type, UINT32_MAX};
    recipe.debug.flags = 0;
    recipe.lexical_scope = cleanup->scope;
    recipe.lexical_statement = recipe.lexical_parent_statement = 0;
    recipe.leave = recipe.error = 0;
    recipe.crosses = op.op == XR_XIR_JUMP;
    return source_recipe_place(x->ctx, recipe);
}

static bool source_cleanup_copy(SourceCleanupExpansion *x, SourceCleanup *cleanup,
    SourceCleanupExit exit, uint32_t *entry) {
    SourceContext *ctx = x->ctx;
    SourceFunction *body = x->body;
    /* Every exit that carries an error has a target of its own, so it finds no
     * copy here. The value of the error is a fact of one exit. */
    for (const SourceCleanupCopy *copy = x->share ? x->copies : NULL; copy; copy = copy->next)
        if (copy->cleanup == cleanup && copy->follow == exit.follow) {
            *entry = copy->entry;
            return true;
        }
    SourceCleanupCopy *copy = source_alloc(ctx, 1, sizeof(*copy));
    if (!copy) return false;
    *copy = (SourceCleanupCopy){x->copies, cleanup, exit.follow, body->block_count, UINT32_MAX, UINT32_MAX};
    x->copies = copy;
    *entry = copy->entry;
    /* A cleanup finishes although its task is cancelled. A wait in it can still
     * report the cancellation of another task, which ends this copy early. A
     * panic in it names the cancellation or the error that it interrupts, so
     * those copies are entered even when they never wait. */
    if (exit.unwinding || exit.error != UINT32_MAX || x->timed || source_cleanup_waits_or_spawns(body, cleanup)) {
        copy->mask = x->parameters + body->count;
        XrXirInstruction enter = {.op = XR_XIR_CLEANUP_ENTER, .type = XR_XIR_BOOL, .immediate = exit.unwinding};
        if (exit.error != UINT32_MAX)
            enter = (XrXirInstruction){.op = XR_XIR_CLEANUP_ENTER_ERROR, .type = XR_XIR_BOOL, .args = {exit.error}};
        if (!source_cleanup_open(x, cleanup->within, cleanup->parent, exit.unwinding) ||
            !source_cleanup_place(x, cleanup, enter) ||
            !source_cleanup_place(x, cleanup, (XrXirInstruction){.op = XR_XIR_JUMP, .type = XR_XIR_UNIT,
                .targets = {body->block_count}})) return false;
        body->recipes[body->count - 1].crosses = false;
    }
    SourceCleanupShift shift = {cleanup, x->parameters, body->count, body->block_count, NULL};
    const SourceCleanup *registered = body->cleanups;
    if (x->facts && !source_cleanup_names(ctx, &shift)) return false;
    for (uint32_t b = 0; b < cleanup->block_count; ++b) {
        SourceBlockRecipe block = body->blocks[cleanup->first_block + b];
        if (!source_cleanup_open(x, copy, source_cleanup_frontier(&shift, block.frontier), block.unwinding)) return false;
        for (uint32_t i = block.block.first; i < block.block.first + block.block.count; ++i) {
            if (i == cleanup->exit && copy->mask != UINT32_MAX) {
                SourceInstructionRecipe leave = body->recipes[i];
                leave.instruction = (XrXirInstruction){.op = XR_XIR_CLEANUP_EXIT, .type = XR_XIR_UNIT, .args = {copy->mask}};
                if (!source_recipe_place(ctx, leave)) return false;
            }
            if (!source_cleanup_copy_instruction(x, &shift, i)) return false;
        }
    }
    /* The jump that ends the template is its last recipe. */
    if (cleanup->exit != UINT32_MAX) {
        uint32_t last = body->count - 1;
        body->recipes[last].instruction.targets[0] = exit.follow;
        body->recipes[last].crosses = true;
        /* This jump can close a loop. A timed test then stops at it, behind the
         * cleanup, so it has a block of its own there. */
        if (x->timed && !exit.unwinding) {
            body->recipes[last].instruction.targets[0] = body->block_count;
            body->recipes[last].crosses = false;
            if (!source_cleanup_open(x, cleanup->within, cleanup->parent, false) ||
                !source_cleanup_place(x, cleanup, (XrXirInstruction){.op = XR_XIR_JUMP, .type = XR_XIR_UNIT,
                    .targets = {exit.follow}})) return false;
        }
    }
    if (x->facts && !source_cleanup_copy_facts(x, &shift)) return false;
    /* A cleanup registered inside this one becomes a registration of the copy. */
    for (const SourceCleanup *inner = registered; inner; inner = inner->next) {
        if (inner == cleanup || inner->marker < cleanup->first ||
            inner->marker >= cleanup->first + cleanup->count) continue;
        SourceCleanup *nested = source_alloc(ctx, 1, sizeof(*nested));
        if (!nested) return false;
        *nested = (SourceCleanup){.next = body->cleanups,
            .marker = source_cleanup_instruction(&shift, inner->marker),
            .parent = source_cleanup_frontier(&shift, inner->parent),
            .first_block = source_cleanup_block(&shift, inner->first_block), .block_count = inner->block_count,
            .first = source_cleanup_instruction(&shift, inner->first), .count = inner->count,
            .exit = source_cleanup_instruction(&shift, inner->exit),
            .scope = source_cleanup_name(&shift, inner->scope, SOURCE_CLEANUP_SCOPE),
            .copy_block = UINT32_MAX, .copy_first = UINT32_MAX, .unit_return = UINT32_MAX, .within = copy,
            .unwind_join = UINT32_MAX, .unwind_jump = UINT32_MAX, .unwind = UINT32_MAX};
        body->cleanups = nested;
    }
    if (cleanup->copy_block == UINT32_MAX) {
        cleanup->copy_block = shift.block;
        cleanup->copy_first = shift.instruction;
    }
    return true;
}

/* Where a cancelled wait continues when FRONTIER is registered around it and
 * WITHIN is the copied cleanup that it is part of. */
static bool source_cleanup_unwind(SourceCleanupExpansion *x, SourceCleanupCopy *within, uint32_t frontier,
    const SourceCleanup *from, uint32_t depth, uint32_t *target) {
    SourceContext *ctx = x->ctx;
    SourceFunction *body = x->body;
    if (depth == 1024) return source_fail(ctx, body->node, XR_XIR_BUDGET, "cleanup nesting exhausted");
    if (within && frontier == within->cleanup->parent) {
        if (within->abandon == UINT32_MAX) {
            const SourceCleanup *left = within->cleanup;
            uint32_t follow;
            if (within->mask == UINT32_MAX)
                return source_fail(ctx, body->node, XR_XIR_BAD_STRUCTURE, "cleanup copy with a wait was not entered");
            if (!source_cleanup_unwind(x, left->within, left->parent, left, depth + 1, &follow)) return false;
            within->abandon = body->block_count;
            if (!source_cleanup_open(x, left->within, left->parent, true) ||
                !source_cleanup_place(x, left, (XrXirInstruction){.op = XR_XIR_CLEANUP_ABANDON, .type = XR_XIR_UNIT,
                    .args = {within->mask}}) ||
                !source_cleanup_place(x, left, (XrXirInstruction){.op = XR_XIR_JUMP, .type = XR_XIR_UNIT,
                    .targets = {follow}})) return false;
        }
        *target = within->abandon;
        return true;
    }
    if (!frontier) {
        if (x->root == UINT32_MAX) {
            x->root = body->block_count;
            if (!source_cleanup_open(x, NULL, 0, true) ||
                !source_cleanup_place(x, from, (XrXirInstruction){.op = XR_XIR_UNWIND, .type = XR_XIR_UNIT})) return false;
            /* Every tree ends here, whichever scope its cleanups are part of,
             * so the block belongs to the scope of the whole body. */
            SourceInstructionRecipe *end = &body->recipes[body->count - 1];
            XrHirBodyScope parent = {0};
            XrHirBodyOrigin origin;
            uint32_t scope = from->scope;
            while (scope & SOURCE_LEXICAL_COPY) scope = body->scope_copies[scope & ~SOURCE_LEXICAL_COPY].original;
            while (xr_hir_body_lexical_scope(ctx->typed_body, scope, &parent, &origin) && parent.owner)
                scope = parent.index;
            end->lexical_scope = scope;
            end->debug.environment = 0;
        }
        *target = x->root;
        return true;
    }
    SourceCleanup *cleanup = source_cleanup_at(body, frontier);
    if (!cleanup || cleanup->parent >= frontier)
        return source_fail(ctx, body->node, XR_XIR_BAD_STRUCTURE, "cleanup exit order is invalid");
    if (cleanup->unwind == UINT32_MAX) {
        SourceCleanupExit exit = {.error = UINT32_MAX, .unwinding = true};
        XR_DCHECK(cleanup->unwind_join != UINT32_MAX ||
            body->recipes[cleanup->first].instruction.op != XR_XIR_SCOPE_JOIN, "a wait in a task scope has a join");
        if (!source_cleanup_unwind(x, cleanup->within, cleanup->parent, cleanup, depth + 1, &exit.follow)) return false;
        if (cleanup->unwind_join != UINT32_MAX) {
            body->recipes[cleanup->unwind_jump].instruction.targets[0] = exit.follow;
            body->recipes[cleanup->unwind_jump].crosses = true;
            cleanup->unwind = cleanup->unwind_join;
        } else if (!source_cleanup_copy(x, cleanup, exit, &cleanup->unwind)) {
            return false;
        }
    }
    *target = cleanup->unwind;
    return true;
}
/* Name the unwind tree of every block that a cancelled wait or the deadline of
 * a test can end. */
static bool source_cleanup_cover(SourceCleanupExpansion *x, uint32_t b) {
    SourceFunction *body = x->body;
    SourceBlockRecipe block = body->blocks[b];
    if (!block.frontier && !block.copy) return true;
    bool waits = x->timed && !block.unwinding;
    for (uint32_t i = 0; i < block.block.count && !waits; ++i)
        waits = xr_xir_instruction_may_cancel(&body->recipes[block.block.first + i].instruction);
    if (!waits) return true;
    uint32_t target;
    if (!source_cleanup_unwind(x, block.copy, block.frontier, NULL, 0, &target)) return false;
    body->blocks[b].block.unwind = target + 1;
    return true;
}

/* Outermost first, so that each copy already knows where it continues. */
static bool source_cleanup_chain(SourceCleanupExpansion *x, uint32_t from, uint32_t to,
    uint32_t depth, SourceCleanupExit *exit) {
    if (from == to) return true;
    SourceCleanup *cleanup = source_cleanup_at(x->body, from);
    if (!cleanup || cleanup->parent >= from || depth == 1024)
        return source_fail(x->ctx, x->body->node, XR_XIR_BAD_STRUCTURE, "cleanup exit order is invalid");
    return source_cleanup_chain(x, cleanup->parent, to, depth + 1, exit) &&
        source_cleanup_copy(x, cleanup, *exit, &exit->follow);
}

/* A return or throw moves behind its cleanups. Its operand was computed before
 * them, so a cleanup cannot change the result. */
static bool source_cleanup_leave_function(SourceCleanupExpansion *x, uint32_t b, uint32_t last,
    uint32_t *follow) {
    SourceContext *ctx = x->ctx;
    SourceFunction *body = x->body;
    SourceInstructionRecipe recipe = body->recipes[last];
    SourceCleanup *outer = source_cleanup_at(body, body->blocks[b].frontier);
    while (outer && outer->parent) outer = source_cleanup_at(body, outer->parent);
    if (!outer) return source_fail(ctx, body->node, XR_XIR_BAD_STRUCTURE, "cleanup exit order is invalid");
    bool leaves = recipe.instruction.op == XR_XIR_RETURN;
    bool unit = leaves && ctx->functions[ctx->function].result == XR_XIR_UNIT;
    bool shared = unit && x->share && outer->unit_return != UINT32_MAX;
    *follow = shared ? outer->unit_return : body->block_count;
    if (!shared) {
        body->frontier = 0;
        recipe.lexical_scope = outer->scope;
        recipe.lexical_statement = recipe.lexical_parent_statement = 0;
        if (!begin_block(ctx) || !source_recipe_place(ctx, recipe)) return false;
        if (unit) outer->unit_return = *follow;
    }
    /* The typed facts of the exit describe the instruction that moved. */
    uint32_t value = x->parameters + last, moved = x->parameters + body->blocks[*follow].block.first;
    for (SourceHirProjection *use = x->facts ? body->typed_projections : NULL; use; use = use->next)
        if (use->instruction && use->recipe == value) {
            use->recipe = moved;
            if (use->block == b) use->block = *follow;
        }
    /* A throw site and a handler that passes the error on keep naming the
     * instruction in front of the cleanups, where the error was decided. */
    if (x->facts && leaves) {
        for (SourceLexicalEvent **at = &body->lexical_events; *at; at = &(*at)->next) {
            SourceLexicalEvent *event = *at;
            if (event->event.kind != XIR_LEXICAL_RETURN || event->event.block != b) continue;
            if (shared) {
                *at = event->next;
                body->lexical_spare = 0;
            } else {
                event->event.block = *follow;
                event->event.scope = outer->scope;
                event->event.statement = event->event.parent_statement = 0;
                event->offset = 0;
            }
            break;
        }
    }
    return true;
}

static bool source_cleanup_exit(SourceCleanupExpansion *x, uint32_t b) {
    SourceFunction *body = x->body;
    SourceBlockRecipe block = body->blocks[b];
    if (!block.block.count || !block.frontier) return true;
    uint32_t last = block.block.first + block.block.count - 1, to = 0;
    XrXirInstruction end = body->recipes[last].instruction;
    SourceCleanupExit left = {.error = UINT32_MAX};
    if (body->recipes[last].leave) {
        to = body->recipes[last].leave - 1;
        left.follow = end.targets[0];
        if (body->recipes[last].error) left.error = body->recipes[last].error - 1;
    } else if (end.op == XR_XIR_RETURN || end.op == XR_XIR_THROW) {
        if (!source_cleanup_leave_function(x, b, last, &left.follow)) return false;
        if (end.op == XR_XIR_THROW) left.error = end.args[0];
    } else {
        return true;
    }
    if (!source_cleanup_chain(x, block.frontier, to, 0, &left)) return false;
    SourceInstructionRecipe *exit = &body->recipes[last];
    exit->instruction = (XrXirInstruction){.op = XR_XIR_JUMP, .type = XR_XIR_UNIT, .targets = {left.follow}};
    exit->leave = exit->error = 0;
    exit->crosses = true;
    return true;
}

/* Two exits may reach one copy only when every binding has the same state on
 * both. A function that never moves a binding away satisfies that everywhere;
 * otherwise each exit keeps its own copy and the checker decides on it. */
static bool source_cleanup_may_share(const SourceFunction *body) {
    for (uint32_t i = 0; i < body->count; ++i) {
        XrXirOp op = body->recipes[i].instruction.op;
        if (op == XR_XIR_CELL_TAKE || op == XR_XIR_VALUE_TAKE) return false;
    }
    return true;
}

/* A probe of unreachable code reads the region and then restores it, so its
 * expansion works on copies of the arrays that an exit rewrites. */
static bool source_cleanup_detach(SourceContext *ctx) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    SourceInstructionRecipe *recipes = source_recipe_storage(ctx, body->capacity, sizeof(*recipes));
    SourceBlockRecipe *blocks = source_recipe_storage(ctx, body->block_capacity, sizeof(*blocks));
    if (!recipes || !blocks ||
        !source_copy_bytes(ctx, NULL, recipes, body->recipes, body->count * sizeof(*recipes)) ||
        !source_copy_bytes(ctx, NULL, blocks, body->blocks, body->block_count * sizeof(*blocks))) return false;
    body->recipes = recipes;
    body->blocks = blocks;
    return true;
}

/* A template never runs. Its throw sites, handlers and scope events went to
 * the copies, and the handlers that remain are numbered without a gap. */
static bool source_cleanup_prune(SourceContext *ctx) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t parameters = ctx->functions[ctx->function].parameter_count;
    for (SourceThrowRecipe **at = &body->throw_recipes; *at;) {
        if (!source_cleanup_recipe_in_template(body, (*at)->instruction)) { at = &(*at)->next; continue; }
        *at = (*at)->next;
        --body->throw_count;
    }
    for (SourceRouteRecipe **at = &body->route_recipes; *at;) {
        if (!source_cleanup_recipe_in_template(body, (*at)->instruction)) { at = &(*at)->next; continue; }
        *at = (*at)->next;
        --body->route_count;
    }
    body->lexical_spare = 0;
    for (SourceLexicalEvent **at = &body->lexical_events; *at;) {
        if (!source_cleanup_in_template(body, (*at)->event.block)) at = &(*at)->next;
        else *at = (*at)->next;
    }
    if (!body->handler_count) return true;
    SourceHandlerRecipe **order = source_alloc(ctx, body->handler_count, sizeof(*order));
    if (!order) return false;
    for (SourceHandlerRecipe **at = &body->handler_recipes; *at;) {
        SourceHandlerRecipe *handler = *at;
        if (handler->error >= parameters &&
            source_cleanup_recipe_in_template(body, handler->error - parameters)) {
            *at = handler->next;
            continue;
        }
        order[handler->identity - 1] = handler;
        at = &handler->next;
    }
    uint32_t live = 0;
    for (uint32_t h = 0; h < body->handler_count; ++h)
        if (order[h]) order[h]->identity = ++live;
    body->handler_count = live;
    return true;
}

static bool source_cleanup_expand(SourceContext *ctx, bool seal) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->cleanups) return true;
    if (!seal && !source_cleanup_detach(ctx)) return false;
    uint32_t frontier = body->frontier;
    SourceBlockReference current = body->current_block;
    bool returned = ctx->returned;
    SourceCleanupExpansion x = {.ctx = ctx, .body = body,
        .parameters = ctx->functions[ctx->function].parameter_count,
        .share = source_cleanup_may_share(body), .facts = seal, .root = UINT32_MAX,
        .timed = ctx->identities[ctx->function].test_timeout_milliseconds != 0};
    for (SourceCleanup *cleanup = body->cleanups; cleanup; cleanup = cleanup->next)
        cleanup->copy_block = cleanup->copy_first = cleanup->unit_return = cleanup->unwind = UINT32_MAX;
    /* Copies append blocks, and those blocks can leave cleanups of their own.
     * All exits come first, so a record of a template describes such a copy
     * and not the one of a cancelled wait whenever there are both. */
    for (uint32_t left = 0, covered = 0; covered < body->block_count;) {
        if (!source_request_poll(ctx, body->node)) return false;
        bool exits = left < body->block_count;
        uint32_t b = exits ? left++ : covered++;
        if (source_cleanup_in_template(body, b)) continue;
        if (!(exits ? source_cleanup_exit(&x, b) : source_cleanup_cover(&x, b))) return false;
    }
    body->frontier = frontier;
    body->current_block = current;
    ctx->returned = returned;
    return !seal || source_cleanup_prune(ctx);
}
