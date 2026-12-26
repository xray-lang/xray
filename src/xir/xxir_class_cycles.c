/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_class_cycles.c - Strong ownership edges of specialized types
 *
 * KEY CONCEPT:
 *   A closed program names every closure it can make. A function type therefore
 *   owns what the closures of that type capture, and what those of a type that
 *   converts to it capture, and nothing else. A type that no closure has owns
 *   nothing, because no value of it can exist. The program names every class as
 *   well, so a reference to a class owns an object of that class or of one that
 *   extends it.
 */
#include "xxir_class_cycles.h"
#include "xxir_internal.h"
#include "xxir_native_callable.h"
#include "xxir_operand_roles.h"
#include "../types/xty_nominal.h"
#include "../types/xty_receive_control.h"
#include "../types/xty_pool.h"
#include "../shared/xnative_declaration.h"

struct XrXirClassCycles {
    const XrXirArtifact *artifact;
};

typedef struct ClassCycleVertex {
    uint32_t number, low;
    bool active, self_edge, unknown;
} ClassCycleVertex;

typedef struct ClassCycleFrame {
    uint32_t index, next, count;
} ClassCycleFrame;

/* What a value of each function type can own: held[first[t]] up to
 * held[first[t + 1]] are the captures of its closures and the function types
 * that convert to it. */
typedef struct ClassCycleCallables {
    uint32_t *first;
    XrXirType *held;
    /* Used while the table is built. MADE marks the types that a closure has.
     * A bucket chains those with one parameter list and result; a link names
     * the next type plus one. */
    uint8_t *made, *kept;
    uint32_t *next, *bucket, *link, steps;
} ClassCycleCallables;

/* Whether an edge leads to a vertex, to no class handle, or to a type that this
 * pass knows nothing about. */
typedef enum ClassCycleTarget { CLASS_CYCLE_VERTEX, CLASS_CYCLE_NOTHING, CLASS_CYCLE_ANYTHING } ClassCycleTarget;

/* What a reference to a class can hold: members[first[d]] up to
 * members[first[d + 1]] are the instances of declaration D and the families of
 * the classes that extend it directly. A family is a vertex of its own after
 * those of the types. So a reference is one edge, however many classes extend
 * its class. A family has every instance of a generic declaration, because no
 * declaration says which instance of its parent an instance extends. */
typedef struct ClassCycleFamilies {
    uint8_t *extended;
    uint32_t *first, *members;
} ClassCycleFamilies;

typedef struct ClassCycleWalk {
    const XrXirModule *module;
    const XrXirCompileContext *context;
    XrCompileRequestControl *control;
    const XrXirTypes *types;
    ClassCycleFamilies families;
    ClassCycleCallables callables;
    bool only_leaf_slots;
    ClassCycleVertex *vertices;
    ClassCycleFrame *frames;
    uint32_t *active;
    uint8_t *kinds;
    uint8_t *kept_cells; /* By type: something that outlives a call keeps a Cell of it. */
    uint32_t numbered, depth, active_count;
} ClassCycleWalk;

static bool class_cycle_leaf(XrXirType type) {
    /* JSON and Buffer Storage own no class handles. The pointer origin
     * references only the byte payload. */
    return type == XR_XIR_UNIT || type == XR_XIR_NEVER || type == XR_XIR_BOOL ||
        type == XR_XIR_RUNE || type == XR_XIR_STRING || type == XR_XIR_JSON_VALUE ||
        type == XR_XIR_BUFFER_STORAGE || xr_xir_type_is_number(type);
}

static uint32_t class_cycle_edge_count(const ClassCycleWalk *walk, uint32_t index, bool *unknown) {
    const XrXirTypes *types = walk->types;
    const XrXirTypeNode *node = &types->nodes[index];
    if (node->parameter_span) {
        *unknown = true;
        return 0;
    }
    switch (node->kind) {
    case XR_XIR_TYPE_CALLABLE:
        return walk->callables.first[index + 1] - walk->callables.first[index];
    case XR_XIR_TYPE_ARRAY:
    case XR_XIR_TYPE_SET:
    case XR_XIR_TYPE_NULLABLE:
    case XR_XIR_TYPE_CELL:
    case XR_XIR_TYPE_ATOMIC:
        return 1;
    /* Endpoints share a queue that owns the buffered element values. Parked
     * operations own their waiter and do not form a queue-to-task owner edge. */
    case XR_XIR_TYPE_SENDER:
    case XR_XIR_TYPE_RECEIVER:
        return 1;
    case XR_XIR_TYPE_FIXED_ARRAY:
        return node->parameter_count != 0;
    case XR_XIR_TYPE_MAP:
        return 2;
    /* A finished task owns its result or its error. What a running one owns
     * besides goes when it ends. */
    case XR_XIR_TYPE_TASK:
        return 2;
    case XR_XIR_TYPE_TUPLE:
    case XR_XIR_TYPE_DATA_UNION:
        if (node->parameters) return node->parameter_count;
        break;
    case XR_XIR_TYPE_NOMINAL: {
        const XrXirNominalTable *table = types->nominals;
        uint32_t declaration = node->nominal.declaration;
        if (!table || declaration >= table->count || (!table->declarations && !table->identities)) break;
        const XrXirNominalDeclaration *definition = table->declarations ? &table->declarations[declaration] : NULL;
        const XrXirNominalIdentity *identity = definition ? NULL : &table->identities[declaration];
        uint32_t fields = definition ? definition->field_count : identity->field_count;
        uint32_t native = definition ? definition->native.native_id : identity->native.native_id;
        /* These host resources have no edges to Xray class instances. */
        if (native == XR_NATIVE_DECLARATION_FILE_STORAGE && !fields && !node->nominal.field_count) return 0;
        uint32_t parent = definition ? definition->parent : identity->parent;
        if (native == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE && walk->only_leaf_slots &&
            !parent && !fields && !node->nominal.field_count &&
            xir_native_nominal_identity(types, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + index), native)) return 0;
        if ((native == XR_NATIVE_DECLARATION_NET_CONN_STORAGE || native == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE ||
                native == XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE) &&
            !parent && !fields && !node->nominal.field_count &&
            xir_native_nominal_identity(types, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + index), native)) return 0;
        /* An enum names all that it holds, whoever declares it. */
        const XrXirNominalKind kind = definition ? definition->kind : identity->kind;
        if ((!native || kind == XR_XIR_NOMINAL_ENUM) && node->nominal.field_count == fields &&
            (!fields || node->nominal.fields)) return fields;
        break;
    }
    default:
        break;
    }
    /* An opaque value may own an arbitrary class through its payload. */
    *unknown = true;
    return 0;
}

static XrXirType class_cycle_edge(const ClassCycleWalk *walk, uint32_t index, uint32_t edge) {
    const XrXirTypeNode *node = &walk->types->nodes[index];
    switch (node->kind) {
    case XR_XIR_TYPE_CALLABLE: return walk->callables.held[walk->callables.first[index] + edge];
    case XR_XIR_TYPE_NOMINAL: return node->nominal.fields[edge];
    case XR_XIR_TYPE_TUPLE:
    case XR_XIR_TYPE_DATA_UNION: return node->parameters[edge].type;
    case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_TASK: return edge ? node->result : node->element;
    default: return node->element;
    }
}

/* The operation names the environment of its operand once more. */
static bool class_cycle_alias(XrXirOp op) {
    return op == XR_XIR_COPY || op == XR_XIR_OWNED_RETAIN || op == XR_XIR_VALUE_TAKE || op == XR_XIR_FUNCTION_WEAKEN;
}

/* Whether operand A of OP serves no longer than OP itself. The language keeps
 * a parameter that is not declared escaping out of every lasting value. */
static bool class_cycle_lent(const XrXirModule *module, const XrXirFunction *body, const XrXirInstruction *op,
    uint32_t a) {
    if (op->op == XR_XIR_RELEASE) return true;
    if (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE) {
        const XrXirFunction *callee = &module->functions[op->immediate];
        return a < callee->parameter_count && xr_xir_type_is_callable(module->types, callee->parameters[a]) &&
            !xr_xir_function_parameter_escaping(callee, a) && xr_xir_declared_parameter_mode(module->types,
                callee->parameters[a], callee->consume_parameters, callee->consume_parameter_count, a) != XR_PARAM_MOVE;
    }
    if (op->op != XR_XIR_CALL_INDIRECT && op->op != XR_XIR_INVOKE_INDIRECT) return false;
    const XrXirTypeNode *signature = xr_xir_callable_signature(module->types,
        xr_xir_operand_type(body, (uint32_t)op->immediate));
    return signature && a < signature->parameter_count && !signature->parameters[a].escaping &&
        signature->parameters[a].mode != XR_PARAM_MOVE &&
        xr_xir_type_is_callable(module->types, signature->parameters[a].type);
}

/* Marks each operation of BODY whose function value something may keep. */
static XrXirStatus class_cycle_kept(ClassCycleWalk *walk, const XrXirFunction *body) {
    uint8_t *kept = walk->callables.kept;
    for (uint32_t i = 0; i < body->instruction_count; ++i) kept[i] = 0;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        XrXirStatus status = xir_receive_step(walk->control, &walk->callables.steps);
        if (status != XR_XIR_OK) return status;
        const XrXirInstruction *op = &body->instructions[i];
        if (class_cycle_alias(op->op) || xr_xir_op_uses_owner_slots(op->op)) continue;
        bool phi = op->op == XR_XIR_PHI, table = xr_xir_op_uses_operand_table(op->op);
        uint32_t operands = xir_instruction_operand_count(body, op, walk->module);
        for (uint32_t a = phi; a < operands; a += phi ? 2u : 1u) {
            uint32_t value = table ? body->operands[op->args[0] + a] : op->args[a];
            if (!xr_xir_type_is_callable(walk->types, xr_xir_operand_type(body, value)) ||
                class_cycle_lent(walk->module, body, op, a)) continue;
            while (value >= body->parameter_count && !kept[value - body->parameter_count]) {
                const XrXirInstruction *made = &body->instructions[value - body->parameter_count];
                kept[value - body->parameter_count] = 1;
                if (!class_cycle_alias(made->op)) break;
                value = made->args[0];
            }
        }
    }
    return XR_XIR_OK;
}

/* Counts what type INDEX holds, or stores it once every count is known. */
static XrXirStatus class_cycle_hold(ClassCycleCallables *callables, uint32_t index, XrXirType type) {
    if (class_cycle_leaf(type)) return XR_XIR_OK;
    if (callables->held) callables->held[callables->next[index]++] = type;
    else if (callables->first[index + 1]++ == UINT32_MAX) return XR_XIR_OVERFLOW;
    return XR_XIR_OK;
}

/* What each closure that something keeps captures. A bound method captures its
 * receiver. */
static XrXirStatus class_cycle_captures(ClassCycleWalk *walk) {
    ClassCycleCallables *callables = &walk->callables;
    for (uint32_t f = 0; f < walk->module->function_count; ++f) {
        const XrXirFunction *body = &walk->module->functions[f];
        bool ready = false;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            XrXirStatus status = xir_receive_step(walk->control, &callables->steps);
            if (status != XR_XIR_OK) return status;
            const XrXirInstruction *op = &body->instructions[i];
            bool method = op->op == XR_XIR_CLASS_METHOD_REF;
            if (op->op != XR_XIR_FUNCTION_REF && !method) continue;
            if (!xr_xir_type_is_callable(walk->types, op->type)) return XR_XIR_BAD_TYPE;
            uint32_t index = (uint32_t)op->type - XR_XIR_CONSTRUCTED_TYPE_BASE, captures = method ? 1 : op->args[1];
            callables->made[index] = 1;
            if (captures && !ready) {
                status = class_cycle_kept(walk, body);
                if (status != XR_XIR_OK) return status;
                ready = true;
            }
            for (uint32_t c = 0; captures && callables->kept[i] && c < captures; ++c) {
                status = class_cycle_hold(callables, index,
                    xr_xir_operand_type(body, method ? op->args[0] : body->operands[op->args[0] + c]));
                if (status != XR_XIR_OK) return status;
            }
        }
    }
    return XR_XIR_OK;
}

/* A conversion between function types keeps the parameters and the result. */
static uint32_t class_cycle_bucket(const XrXirTypes *types, uint32_t index) {
    const XrXirTypeNode *node = &types->nodes[index];
    uint32_t hash = (uint32_t)node->result;
    for (uint32_t p = 0; p < node->parameter_count; ++p) hash = hash * 31u + (uint32_t)node->parameters[p].type;
    return hash % types->count;
}

/* A closure can be named by any type that its own type converts to, and no
 * operation has to tell where that happens. */
static XrXirStatus class_cycle_conversions(ClassCycleWalk *walk) {
    ClassCycleCallables *callables = &walk->callables;
    for (uint32_t t = 0; t < walk->types->count; ++t) {
        if (walk->types->nodes[t].kind != XR_XIR_TYPE_CALLABLE) continue;
        uint32_t source = callables->bucket[class_cycle_bucket(walk->types, t)];
        for (; source; source = callables->link[source - 1]) {
            XrXirStatus status = xir_receive_step(walk->control, &callables->steps);
            if (status != XR_XIR_OK) return status;
            XrXirType from = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + source - 1);
            if (source - 1 == t) continue;
            status = xr_xir_compile_callable_weakening(walk->context, walk->types, from,
                (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + t));
            if (status == XR_XIR_BAD_TYPE) continue;
            if (status == XR_XIR_OK) status = class_cycle_hold(callables, t, from);
            if (status != XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}

/* One pass counts and one stores. */
static XrXirStatus class_cycle_fill(ClassCycleWalk *walk) {
    ClassCycleCallables *callables = &walk->callables;
    uint32_t count = walk->types->count;
    XrXirStatus status = class_cycle_captures(walk);
    for (uint32_t t = 0; status == XR_XIR_OK && t < count; ++t) {
        if (!callables->made[t]) continue;
        uint32_t *bucket = &callables->bucket[class_cycle_bucket(walk->types, t)];
        callables->link[t] = *bucket;
        *bucket = t + 1;
    }
    if (status == XR_XIR_OK) status = class_cycle_conversions(walk);
    for (uint32_t t = 0; status == XR_XIR_OK && t < count; ++t) {
        callables->next[t] = callables->first[t];
        if (callables->first[t + 1] > UINT32_MAX - callables->next[t]) status = XR_XIR_OVERFLOW;
        else callables->first[t + 1] += callables->next[t];
    }
    if (status != XR_XIR_OK || !callables->first[count]) return status;
    callables->held = xir_compile_calloc(walk->context, callables->first[count], sizeof(*callables->held), &status);
    if (status == XR_XIR_OK) status = class_cycle_captures(walk);
    if (status == XR_XIR_OK) status = class_cycle_conversions(walk);
    return status;
}

/* Runs when the first class that can hold a function value is reached. */
static XrXirStatus class_cycle_callables(ClassCycleWalk *walk) {
    ClassCycleCallables *callables = &walk->callables;
    uint32_t count = walk->types->count, longest = 0;
    for (uint32_t f = 0; f < walk->module->function_count; ++f)
        if (walk->module->functions[f].instruction_count > longest) longest = walk->module->functions[f].instruction_count;
    XrXirStatus status = XR_XIR_OK;
    callables->first = xir_compile_calloc(walk->context, (size_t)count + 1, sizeof(*callables->first), &status);
    callables->made = xir_compile_calloc(walk->context, count, sizeof(*callables->made), &status);
    callables->kept = xir_compile_calloc(walk->context, longest, sizeof(*callables->kept), &status);
    callables->next = xir_compile_calloc(walk->context, count, sizeof(*callables->next), &status);
    callables->bucket = xir_compile_calloc(walk->context, count, sizeof(*callables->bucket), &status);
    callables->link = xir_compile_calloc(walk->context, count, sizeof(*callables->link), &status);
    if (status == XR_XIR_OK) status = class_cycle_fill(walk);
    xr_compile_resources_free(callables->link);
    xr_compile_resources_free(callables->bucket);
    xr_compile_resources_free(callables->next);
    xr_compile_resources_free(callables->kept);
    xr_compile_resources_free(callables->made);
    return status;
}

static uint32_t class_cycle_parent(const XrXirNominalTable *table, uint32_t declaration) {
    return table->declarations ? table->declarations[declaration].parent : table->identities[declaration].parent;
}

static bool class_cycle_class(const XrXirTypes *types, uint32_t index) {
    return xr_xir_type_is_class(types, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + index));
}

/* The members of D are counted at first[d + 2], so the sum leaves their start
 * at first[d + 1]. Storing them moves that entry to their end, which is where
 * the members of the next declaration start. */
static XrXirStatus class_cycle_families(ClassCycleWalk *walk) {
    ClassCycleFamilies *families = &walk->families;
    const XrXirTypes *types = walk->types;
    const XrXirNominalTable *table = types->nominals;
    uint32_t steps = 0;
    XrXirStatus status = XR_XIR_OK;
    families->first = xir_compile_calloc(walk->context, (size_t)table->count + 2, sizeof(*families->first), &status);
    families->members = xir_compile_calloc(walk->context, (size_t)types->count + table->count,
        sizeof(*families->members), &status);
    if (status != XR_XIR_OK) return status;
    for (uint32_t t = 0; t < types->count; ++t)
        if (class_cycle_class(types, t)) ++families->first[types->nodes[t].nominal.declaration + 2];
    for (uint32_t d = 0; d < table->count; ++d)
        if (class_cycle_parent(table, d)) ++families->first[class_cycle_parent(table, d) + 1];
    for (uint32_t d = 0; d < table->count; ++d) families->first[d + 2] += families->first[d + 1];
    for (uint32_t t = 0; t < types->count; ++t) {
        status = xir_receive_step(walk->control, &steps);
        if (status != XR_XIR_OK) return status;
        if (class_cycle_class(types, t))
            families->members[families->first[types->nodes[t].nominal.declaration + 1]++] = t;
    }
    for (uint32_t d = 0; d < table->count; ++d) {
        status = xir_receive_step(walk->control, &steps);
        if (status != XR_XIR_OK) return status;
        uint32_t parent = class_cycle_parent(table, d);
        if (parent) families->members[families->first[parent]++] = types->count + d;
    }
    return XR_XIR_OK;
}

/* Finds the vertex that edge EDGE of vertex INDEX leads to. */
static ClassCycleTarget class_cycle_target(const ClassCycleWalk *walk, uint32_t index, uint32_t edge,
    uint32_t *target) {
    const ClassCycleFamilies *families = &walk->families;
    const XrXirTypes *types = walk->types;
    if (index >= types->count) {
        *target = families->members[families->first[index - types->count] + edge];
        return CLASS_CYCLE_VERTEX;
    }
    XrXirType type = class_cycle_edge(walk, index, edge);
    if (class_cycle_leaf(type)) return CLASS_CYCLE_NOTHING;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node) return CLASS_CYCLE_ANYTHING;
    *target = xr_xir_type_is_class(types, type) && families->extended[node->nominal.declaration] ?
        types->count + node->nominal.declaration : (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    return CLASS_CYCLE_VERTEX;
}

static XrXirStatus class_cycle_enter(ClassCycleWalk *walk, uint32_t index) {
    bool family = index >= walk->types->count;
    if (!family && walk->types->nodes[index].kind == XR_XIR_TYPE_CALLABLE && !walk->callables.first) {
        XrXirStatus status = class_cycle_callables(walk);
        if (status != XR_XIR_OK) return status;
    }
    ClassCycleVertex *vertex = &walk->vertices[index];
    vertex->number = vertex->low = ++walk->numbered;
    vertex->active = true;
    const uint32_t *members = family ? &walk->families.first[index - walk->types->count] : NULL;
    uint32_t count = family ? members[1] - members[0] : class_cycle_edge_count(walk, index, &vertex->unknown);
    walk->frames[walk->depth++] = (ClassCycleFrame){index, 0, count};
    walk->active[walk->active_count++] = index;
    return XR_XIR_OK;
}

static void class_cycle_finish_component(ClassCycleWalk *walk, uint32_t root) {
    uint32_t end = walk->active_count, member;
    bool unknown = false;
    do {
        member = walk->active[--walk->active_count];
        ClassCycleVertex *vertex = &walk->vertices[member];
        vertex->active = false;
        unknown |= vertex->unknown;
    } while (member != root);
    bool cyclic = end - walk->active_count > 1 || walk->vertices[root].self_edge;
    XrXirClassCycleKind kind = unknown ? XR_XIR_CLASS_CYCLE_UNKNOWN :
        cyclic ? XR_XIR_CLASS_CYCLE_POSSIBLE : XR_XIR_CLASS_CYCLE_ACYCLIC;
    for (uint32_t n = walk->active_count; n < end; ++n) walk->kinds[walk->active[n]] = (uint8_t)kind;
}

/* Only a closure names the Cell of a captured variable, so a Cell that no kept
 * closure captures lies on no cycle, whatever its contents may own. */
static XrXirStatus class_cycle_cells(ClassCycleWalk *walk) {
    const XrXirTypes *types = walk->types;
    bool cells = false, functions = false;
    for (uint32_t t = 0; t < types->count; ++t) {
        cells |= types->nodes[t].kind == XR_XIR_TYPE_CELL;
        functions |= types->nodes[t].kind == XR_XIR_TYPE_CALLABLE;
    }
    if (!cells || !functions) return XR_XIR_OK;
    XrXirStatus status = walk->callables.first ? XR_XIR_OK : class_cycle_callables(walk);
    if (status != XR_XIR_OK) return status;
    walk->kept_cells = xir_compile_calloc(walk->context, types->count, 1, &status);
    if (status != XR_XIR_OK) return status;
    for (uint32_t n = 0; n < walk->callables.first[types->count]; ++n)
        if (xr_xir_type_is_cell(types, walk->callables.held[n]))
            walk->kept_cells[(uint32_t)walk->callables.held[n] - XR_XIR_CONSTRUCTED_TYPE_BASE] = 1;
    return XR_XIR_OK;
}

static XrXirStatus class_cycle_walk(ClassCycleWalk *walk) {
    uint32_t steps = 0;
    XrXirStatus prepared = class_cycle_cells(walk);
    if (prepared != XR_XIR_OK) return prepared;
    for (uint32_t root = 0; root < walk->types->count; ++root) {
        /* Only a class or the Cell of a captured variable is ever asked about. */
        if (walk->vertices[root].number) continue;
        if (walk->types->nodes[root].kind == XR_XIR_TYPE_CELL) {
            if (!walk->kept_cells || !walk->kept_cells[root]) {
                walk->kinds[root] = XR_XIR_CLASS_CYCLE_ACYCLIC;
                continue;
            }
        } else if (!class_cycle_class(walk->types, root)) continue;
        XrXirStatus status = class_cycle_enter(walk, root);
        if (status != XR_XIR_OK) return status;
        while (walk->depth) {
            status = xir_receive_step(walk->control, &steps);
            if (status != XR_XIR_OK) return status;
            ClassCycleFrame *frame = &walk->frames[walk->depth - 1];
            ClassCycleVertex *vertex = &walk->vertices[frame->index];
            if (frame->next == frame->count) {
                if (vertex->low == vertex->number) class_cycle_finish_component(walk, frame->index);
                if (--walk->depth) {
                    ClassCycleVertex *parent = &walk->vertices[walk->frames[walk->depth - 1].index];
                    if (vertex->low < parent->low) parent->low = vertex->low;
                    if (!vertex->active && walk->kinds[frame->index] == XR_XIR_CLASS_CYCLE_UNKNOWN)
                        parent->unknown = true;
                }
                continue;
            }

            uint32_t index = 0;
            ClassCycleTarget target = class_cycle_target(walk, frame->index, frame->next++, &index);
            vertex->unknown |= target == CLASS_CYCLE_ANYTHING;
            if (target != CLASS_CYCLE_VERTEX) continue;
            ClassCycleVertex *next = &walk->vertices[index];
            if (!next->number) {
                status = class_cycle_enter(walk, index);
                if (status != XR_XIR_OK) return status;
            } else if (next->active) {
                vertex->self_edge |= index == frame->index;
                if (next->number < vertex->low) vertex->low = next->number;
            } else if (walk->kinds[index] == XR_XIR_CLASS_CYCLE_UNKNOWN) {
                vertex->unknown = true;
            }
        }
    }
    return xir_receive_poll(walk->control);
}

/* The private storage currently erases its payload type. Only a closed
 * program whose actual factories all install values without Class edges proves this
 * storage cannot own a Class. A mere reference to its name is insufficient. */
static XrXirStatus class_cycle_leaf_slots(const XrXirModule *module, XrCompileRequestControl *control,
    uint32_t *steps, bool *only_leaf_slots) {
    bool found = false;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *body = &module->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            XrXirStatus status = xir_receive_step(control, steps);
            if (status != XR_XIR_OK) return status;
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op != XR_XIR_CLASS_NEW || !xir_native_nominal_identity(module->types, op->type,
                XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE)) continue;
            XrXirType payload = xr_xir_operand_type(body, body->operands[op->args[0]]);
            if (payload != XR_XIR_I64 && payload != XR_XIR_STRING &&
                xr_xir_array_element(module->types, payload) != XR_XIR_I64) return XR_XIR_OK;
            found = true;
        }
    }
    *only_leaf_slots = found;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xr_xir_class_cycles_build(const XrXirArtifact *artifact, XrXirClassCycles **empty,
    XrCompileRequestControl *control) {
    if (!artifact || !empty || *empty) return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    if (module->stage != XR_XIR_CHECKED || module->linkage_kind != XR_XIR_PROGRAM ||
        !xir_effect_evidence_is_instance(module)) return XR_XIR_BAD_STAGE;
    XrXirStatus status = xir_receive_poll(control);
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(artifact);
    const XrXirTypes *types = module->types;
    uint32_t count = types ? types->count : 0;
    const XrXirNominalTable *nominals = types ? types->nominals : NULL;
    uint32_t declarations = nominals ? nominals->count : 0;
    if ((count && !types->nodes) || (declarations && !nominals->declarations && !nominals->identities))
        return XR_XIR_BAD_STRUCTURE;
    /* A type has one vertex and a family of classes has one. */
    if (count > UINT32_MAX - declarations) return XR_XIR_OVERFLOW;
    uint32_t vertex_count = count + declarations;
    XrXirClassCycles *cycles = xir_compile_calloc(context, 1, sizeof(*cycles) + vertex_count, &status);
    ClassCycleVertex *vertices = xir_compile_calloc(context, vertex_count, sizeof(*vertices), &status);
    ClassCycleFrame *frames = xir_compile_calloc(context, vertex_count, sizeof(*frames), &status);
    uint32_t *active = xir_compile_calloc(context, vertex_count, sizeof(*active), &status);
    uint8_t *extended = xir_compile_calloc(context, declarations, sizeof(*extended), &status);
    ClassCycleWalk walk = {.module=module, .context=context, .control=control, .types=types,
        .families={.extended=extended}, .vertices=vertices, .frames=frames, .active=active};
    if (status == XR_XIR_OK) {
        uint32_t steps = 0;
        bool has_protected_slot = false, has_parent = false;
        for (uint32_t n = 0; status == XR_XIR_OK && n < declarations; ++n) {
            uint32_t parent = class_cycle_parent(nominals, n);
            uint32_t native = nominals->declarations ? nominals->declarations[n].native.native_id :
                nominals->identities[n].native.native_id;
            has_protected_slot |= native == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE;
            if (parent > declarations) status = XR_XIR_BAD_STRUCTURE;
            else if (parent) extended[parent - 1] = has_parent = true;
            if (status == XR_XIR_OK) status = xir_receive_step(control, &steps);
        }
        walk.kinds = (uint8_t *)(cycles + 1);
        if (status == XR_XIR_OK && has_protected_slot)
            status = class_cycle_leaf_slots(module, control, &steps, &walk.only_leaf_slots);
        if (status == XR_XIR_OK && has_parent) status = class_cycle_families(&walk);
        if (status == XR_XIR_OK && count) status = class_cycle_walk(&walk);
    }
    xr_compile_resources_free(walk.kept_cells);
    xr_compile_resources_free(walk.callables.held);
    xr_compile_resources_free(walk.callables.first);
    xr_compile_resources_free(walk.families.members);
    xr_compile_resources_free(walk.families.first);
    xr_compile_resources_free(extended);
    xr_compile_resources_free(active);
    xr_compile_resources_free(frames);
    xr_compile_resources_free(vertices);
    if (status == XR_XIR_OK) {
        cycles->artifact = artifact;
        *empty = cycles;
    } else xr_compile_resources_free(cycles);
    return status;
}

XR_FUNC XrXirStatus xr_xir_class_cycles_query(const XrXirClassCycles *cycles, const XrXirArtifact *artifact,
    XrXirType type, XrXirClassCycleKind *output) {
    if (!cycles || cycles->artifact != artifact || !output) return XR_XIR_BAD_STRUCTURE;
    const XrXirTypes *types = xr_xir_compile_artifact_module(artifact)->types;
    if (!xr_xir_type_is_class(types, type) && !xr_xir_type_is_cell(types, type)) return XR_XIR_BAD_TYPE;
    const uint8_t *kinds = (const uint8_t *)(cycles + 1);
    *output = (XrXirClassCycleKind)kinds[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE];
    return XR_XIR_OK;
}

XR_FUNC void xr_xir_class_cycles_free(XrXirClassCycles *cycles) {
    xr_compile_resources_free(cycles);
}
