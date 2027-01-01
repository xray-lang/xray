/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_type_reach.c - What code may get to from a value, by the type of the value
 *
 * KEY CONCEPT:
 *   What a function or an Iterator holds stays hidden. For storage it counts as
 *   the target. For an object it does not: to get there takes to run it, and who
 *   asks about an object knows which functions run. Who asks about an Iterator
 *   says whether any function of the program holds one.
 *   A question follows the parts of one type until it meets the target, and
 *   visits each type and each class at most once, because they refer to each
 *   other in cycles. A class is extended only in its own file unless it is
 *   open, so a value of any other class is one of the classes that the table
 *   shows.
 */
#include "xxir_type_reach.h"
#include "../types/xty_nominal.h"
#include "../base/xchecks.h"
#include "../shared/xnative_declaration.h"

/* Types come first and classes behind them. Each has two visits, before and
 * after a function on the way was given what it asks for. */
struct XirTypeReach {
    const XrXirTypeNode *nodes;
    const XrXirNominalTable *table;
    uint32_t count, declarations;
    /* One plus the first type and the first child of each class, and what follows each. */
    uint32_t *type_of, *next_type, *child, *sibling;
    uint32_t *seen, *waiting;
    uint32_t round;
    uint8_t *varies; /* Whether a type parameter is a part of the type. */
};

typedef enum ReachWay {
    REACH_HELD, /* The target is a part of the value. */
    REACH_RUN,  /* A function in the value is given it. */
    REACH_ANY
} ReachWay;

typedef struct ReachSearch {
    XirTypeReach *r;
    XirReachTarget target;
    ReachWay way;
    bool storage, iterator; /* The target is storage or an Iterator, */
    bool open;              /* and its element type has a type parameter. */
    bool found;
    uint32_t waiting;
} ReachSearch;

static XrXirNominalIdentity reach_declaration(const XrXirNominalTable *table, uint32_t d) {
    if (table->identities) return table->identities[d];
    const XrXirNominalDeclaration *row = &table->declarations[d];
    return (XrXirNominalIdentity) {.field_count = row->field_count, .kind = row->kind, .flags = row->flags, .native = row->native,
        .parent = row->parent};
}

static bool reach_type_varies(const XirTypeReach *r, XrXirType type) {
    const uint32_t id = (uint32_t) type;
    return xr_xir_type_is_parameter(type) || (id >= XR_XIR_CONSTRUCTED_TYPE_BASE && id - XR_XIR_CONSTRUCTED_TYPE_BASE < r->count &&
        r->varies[id - XR_XIR_CONSTRUCTED_TYPE_BASE]);
}

static bool reach_node_varies(const XirTypeReach *r, const XrXirTypeNode *node) {
    if (node->kind == XR_XIR_TYPE_NOMINAL) {
        for (uint32_t a = 0; a < node->nominal.argument_count; ++a)
            if (reach_type_varies(r, node->nominal.arguments[a])) return true;
        return false;
    }
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(node); ++p)
        if (reach_type_varies(r, node->parameters[p].type)) return true;
    return reach_type_varies(r, node->element) || reach_type_varies(r, node->result);
}

static void reach_found(ReachSearch *s, bool ran) {
    s->found |= s->way == REACH_ANY || (s->way == REACH_RUN) == ran;
}

static void reach_push(ReachSearch *s, uint32_t row, bool ran) {
    const uint32_t visit = row * 2u + ran;
    if (s->r->seen[visit] == s->r->round) return;
    s->r->seen[visit] = s->r->round;
    s->r->waiting[s->waiting++] = visit;
}

/* An instance can make two Iterator types the same if one of them has a type parameter. */
static bool reach_iterator(const ReachSearch *s, XrXirType type) {
    const uint32_t row = (uint32_t) type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    return row < s->r->count && s->r->nodes[row].kind == XR_XIR_TYPE_ITERATOR &&
        (s->open || s->target.element == XR_XIR_NEVER || type == s->target.element || reach_type_varies(s->r, type));
}

static void reach_type(ReachSearch *s, XrXirType type, bool ran) {
    const uint32_t id = (uint32_t) type;
    if (s->iterator) {
        /* An error holds no Iterator. */
        s->found |= (s->target.parameters && xr_xir_type_is_parameter(type)) || reach_iterator(s, type);
        if (id >= XR_XIR_CONSTRUCTED_TYPE_BASE && id - XR_XIR_CONSTRUCTED_TYPE_BASE < s->r->count)
            reach_push(s, id - XR_XIR_CONSTRUCTED_TYPE_BASE, ran);
        return;
    }
    /* The storage of the last two is a container with no element type of the program. */
    if (s->storage && (xr_xir_type_is_parameter(type) || type == XR_XIR_BUFFER_STORAGE || type == XR_XIR_JSON_VALUE)) s->found = true;
    /* An error may be anything. */
    if (type == XR_XIR_ERROR || (s->target.place && (s->open || type == s->target.element))) reach_found(s, ran);
    if (id >= XR_XIR_CONSTRUCTED_TYPE_BASE && id - XR_XIR_CONSTRUCTED_TYPE_BASE < s->r->count)
        reach_push(s, id - XR_XIR_CONSTRUCTED_TYPE_BASE, ran);
}

/* The element of a container, whose storage may be the storage asked for. An
 * instance can make two types the same if one of them has a type parameter. */
static void reach_element(ReachSearch *s, XrXirType element, bool ran) {
    if (s->storage && (s->open || element == s->target.element || reach_type_varies(s->r, element))) s->found = true;
    reach_type(s, element, ran);
}

/* An object of a class below the target class has the fields of the target. */
static bool reach_descends(const XrXirNominalTable *table, uint32_t d, uint32_t ancestor) {
    for (uint32_t steps = 0; steps <= table->count; ++steps) {
        if (d == ancestor) return true;
        const uint32_t parent = reach_declaration(table, d).parent;
        if (!parent || parent > table->count) return false;
        d = parent - 1u;
    }
    return false;
}

/* Whether an object of the class D is one that the question asks about. */
static bool reach_is_target(const ReachSearch *s, uint32_t d, bool is_class) {
    if (s->storage || s->iterator) return false;
    return s->target.declaration == XIR_REACH_EVERY_CLASS ? is_class : reach_descends(s->r->table, d, s->target.declaration);
}

/* What a value of the class D is, apart from the fields of the class itself. */
static void reach_object(ReachSearch *s, uint32_t d, bool ran) {
    const XirTypeReach *r = s->r;
    const XrXirNominalIdentity row = reach_declaration(r->table, d);
    /* A buffer keeps bytes that views borrow; every other native value is a handle of the host. */
    if (s->storage && (row.native.native_id == XR_NATIVE_DECLARATION_BUFFER_STORAGE ||
        row.native.native_id == XR_NATIVE_DECLARATION_BUFFER_PTR || row.native.native_id == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR))
        s->found = true;
    const bool is_class = row.kind == XR_XIR_NOMINAL_CLASS;
    /* Another file may extend it with any field. */
    if ((is_class && (row.flags & XR_XIR_NOMINAL_OPEN)) || reach_is_target(s, d, is_class)) reach_found(s, ran);
    for (uint32_t child = r->child[d]; child; child = r->sibling[child - 1u]) reach_push(s, r->count + child - 1u, ran);
}

/* The fields that the declaration of D says. What it says about its own type
 * parameters, the arguments of a type answer. */
static void reach_fields(ReachSearch *s, uint32_t d, bool ran) {
    const XrXirNominalDeclaration *declaration = &s->r->table->declarations[d];
    for (uint32_t f = 0; f < declaration->field_count && declaration->fields; ++f) reach_type(s, declaration->fields[f].type, ran);
}

static void reach_nominal(ReachSearch *s, const XrXirNominalType *type, bool ran) {
    const bool known = type->declaration < s->r->declarations && (s->r->table->declarations || type->fields || !type->field_count);
    /* The arguments do not answer for the containers inside. */
    if (!known || (s->storage && type->argument_count)) {
        reach_found(s, ran);
        return;
    }
    reach_object(s, type->declaration, ran);
    if (s->r->table->declarations) reach_fields(s, type->declaration, ran);
    for (uint32_t a = 0; a < type->argument_count; ++a) reach_type(s, type->arguments[a], ran);
    for (uint32_t f = 0; f < type->field_count && type->fields; ++f) reach_type(s, type->fields[f], ran);
}

static void reach_node(ReachSearch *s, const XrXirTypeNode *node, bool ran) {
    switch (node->kind) {
    case XR_XIR_TYPE_CALLABLE:
        /* A sendable function holds no part of the program that anything can change. */
        s->found |= (s->storage || s->target.functions) && !(node->flags & XR_XIR_CALLABLE_SENDABLE);
        for (uint32_t p = 0; s->way != REACH_HELD && p < node->parameter_count; ++p) reach_type(s, node->parameters[p].type, true);
        break;
    /* A pointer may be anywhere in a container, but never at a field that holds one. */
    case XR_XIR_TYPE_ITERATOR: case XR_XIR_TYPE_PTR: case XR_XIR_TYPE_MUT_PTR:
        s->found |= s->storage;
        reach_type(s, node->element, ran);
        reach_type(s, node->result, ran);
        break;
    case XR_XIR_TYPE_NOMINAL: reach_nominal(s, &node->nominal, ran); break;
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION: case XR_XIR_TYPE_UNION:
        for (uint32_t p = 0; p < node->parameter_count; ++p) reach_type(s, node->parameters[p].type, ran);
        break;
    case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_TASK:
        reach_type(s, node->element, ran);
        reach_type(s, node->result, ran);
        break;
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_FIXED_ARRAY: case XR_XIR_TYPE_SLICE: case XR_XIR_TYPE_MUT_SLICE:
        reach_element(s, node->element, ran);
        break;
    default: reach_type(s, node->element, ran); break;
    }
}

static bool reach_search(XirTypeReach *r, XirReachTarget target, XrXirType type, ReachWay way) {
    ReachSearch s = {.r = r, .target = target, .way = way, .storage = target.declaration == UINT32_MAX,
        .iterator = target.declaration == XIR_REACH_ITERATOR};
    s.open = (s.storage || s.iterator) && reach_type_varies(r, target.element);
    if (++r->round == 0) {
        memset(r->seen, 0, ((size_t) r->count + r->declarations) * 2u * sizeof(*r->seen));
        r->round = 1;
    }
    reach_type(&s, type, false);
    while (!s.found && s.waiting) {
        const uint32_t visit = r->waiting[--s.waiting], row = visit / 2u;
        const bool ran = visit % 2u;
        if (row < r->count) {
            reach_node(&s, &r->nodes[row], ran);
            continue;
        }
        /* A value of a parent class may be one of this class. A finished program shows its fields only in its types. */
        const uint32_t d = row - r->count;
        reach_object(&s, d, ran);
        if (r->table->declarations) reach_fields(&s, d, ran);
        for (uint32_t n = r->table->declarations ? 0 : r->type_of[d]; n; n = r->next_type[n - 1u]) reach_push(&s, n - 1u, ran);
    }
    return s.found;
}

static void reach_link(XirTypeReach *r) {
    for (uint32_t n = r->count; n-- > 0;) {
        const uint32_t d = r->nodes[n].kind == XR_XIR_TYPE_NOMINAL ? r->nodes[n].nominal.declaration : UINT32_MAX;
        if (d >= r->declarations) continue;
        r->next_type[n] = r->type_of[d];
        r->type_of[d] = n + 1u;
    }
    for (uint32_t d = r->declarations; d-- > 0;) {
        const uint32_t parent = reach_declaration(r->table, d).parent;
        if (!parent || parent > r->declarations) continue;
        XR_DCHECK(!r->table->declarations || !r->table->declarations[d].parameter_count,
            "nothing would answer for the type parameters of a class that a value of its parent hides");
        r->sibling[d] = r->child[parent - 1u];
        r->child[parent - 1u] = d + 1u;
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t n = 0; n < r->count; ++n) {
            if (r->varies[n] || !reach_node_varies(r, &r->nodes[n])) continue;
            r->varies[n] = 1;
            changed = true;
        }
    }
}

XR_FUNC XirTypeReach *xir_type_reach(const XrXirCompileContext *context, const XrXirTypes *types,
    XirTypeReach **cache, XrXirStatus *status) {
    if (*cache && (*cache)->nodes == types->nodes && (*cache)->count == types->count) return *cache;
    const XrXirNominalTable *table = types->nominals;
    const uint32_t declarations = table && (table->declarations || table->identities) ? table->count : 0;
    const size_t rows = (size_t) types->count + declarations;
    XirTypeReach *r = xir_compile_calloc(context, 1,
        sizeof(*r) + (rows * 4u + types->count + (size_t) declarations * 3u) * sizeof(uint32_t) + types->count, status);
    if (!r) return NULL;
    *r = (XirTypeReach) {.nodes = types->nodes, .table = table, .count = types->count, .declarations = declarations};
    r->seen = (uint32_t *) (r + 1);
    r->waiting = r->seen + rows * 2u;
    r->next_type = r->waiting + rows * 2u;
    r->type_of = r->next_type + types->count;
    r->child = r->type_of + declarations;
    r->sibling = r->child + declarations;
    r->varies = (uint8_t *) (r->sibling + declarations);
    reach_link(r);
    xir_type_reach_free(*cache);
    *cache = r;
    return r;
}

XR_FUNC void xir_type_reach_free(XirTypeReach *cache) {
    xr_compile_resources_free(cache);
}

XR_FUNC bool xir_type_reaches(XirTypeReach *reach, XirReachTarget target, XrXirType type) {
    return reach_search(reach, target, type, target.declaration == UINT32_MAX ? REACH_ANY : REACH_HELD);
}

XR_FUNC bool xir_type_reaches_by_running(XirTypeReach *reach, XirReachTarget target, XrXirType type) {
    return reach_search(reach, target, type, REACH_RUN);
}
