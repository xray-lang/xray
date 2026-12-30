/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_threads.c - Which code may call a function that asks for a thread
 *
 * KEY CONCEPT:
 *   A node comes before the nodes under it. Each tells those under it what is
 *   known of the thread there and what becomes of a function that stands there.
 */
#include "xhir_threads.h"
#include "../base/xchecks.h"
#include "../shared/xnative_declaration.h"
#include "../types/xty_pool.h"

enum { THREAD_POLL_NODES = 4096 };

typedef enum ThreadPlace {
    THREAD_KEPT,   /* the value may be called later, from anywhere its type allows */
    THREAD_CALLED, /* the callee of a call */
    THREAD_LENT,   /* a parameter that is called before the call returns, on the same thread */
    THREAD_BODY    /* the function of a closure, whose level the closure tells */
} ThreadPlace;

typedef struct ThreadState {
    bool seen;
    uint8_t place;     /* ThreadPlace */
    uint8_t stated;    /* one more than the XrHirThreadLevel of the function type that a value is converted to */
    uint8_t level;     /* XrHirThreadLevel of the code here */
    uint8_t runs;      /* that of what a call or a callee here starts, which `go` changes */
    bool task;         /* `go` tells it */
    XrHirDefId around;
} ThreadState;

typedef struct Threads {
    const XrHirTreeView *view;
    XrCompileResources *resources;
    XrCompileRequestControl *control;
    XrCompileResourceStatus status;
    uint32_t module, entry; /* the one that is read, and the one the program starts with */
    const bool *scripts;    /* the modules with statements that run */
    XrHirId first, end;
    ThreadState *states;
    XrHirThreadFaults found;
    uint32_t capacity;
} Threads;

static const XrHirNode *node_of(const Threads *t, XrHirId node) {
    return &t->view->nodes[node - 1];
}

static const XrHirDefinition *def_of(const Threads *t, XrHirDefId definition) {
    return &t->view->definitions[definition - 1];
}

/* A conversion stands behind every module, and what it converts does not. */
static XrHirId child_of(const Threads *t, const XrHirNode *row, uint32_t child) {
    XrHirId node = child < row->count ? t->view->links[row->first + child] : 0;
    while (node && node_of(t, node)->kind == XR_HIR_NODE_CONVERT)
        node = t->view->links[node_of(t, node)->first];
    return node;
}

/* The function type of a value, also of one that can be null. */
static const XrXirTypeNode *callable_type(const Threads *t, XrHirTypeId type) {
    const XrXirTypes *pool = t->view->pool;
    if (!type)
        return NULL;
    XrXirType value = xr_hir_type_of(type);
    if (xr_xir_type_is_nullable(pool, value))
        value = xr_xir_nullable_element(pool, value);
    return xr_xir_callable_signature(pool, value);
}

static XrHirThreadLevel type_level(const XrXirTypeNode *type) {
    return !type ? XR_HIR_THREAD_ANY : type->flags & XR_XIR_CALLABLE_MAIN ? XR_HIR_THREAD_MAIN :
        type->flags & XR_XIR_CALLABLE_PINNED ? XR_HIR_THREAD_PINNED : XR_HIR_THREAD_ANY;
}

static void tell(Threads *t, XrHirId node, ThreadState state) {
    if (node < t->first || node >= t->end)
        return;
    state.seen = true;
    t->states[node - t->first] = state;
}

/* What a value is converted to is known only here, on the way to it. */
static void tell_child(Threads *t, const XrHirNode *row, uint32_t child, ThreadState state) {
    const XrHirId node = child < row->count ? t->view->links[row->first + child] : 0;
    const XrXirTypeNode *type = node && node_of(t, node)->kind == XR_HIR_NODE_CONVERT ?
        callable_type(t, node_of(t, node)->type) : NULL;
    if (type)
        state.stated = (uint8_t)(type_level(type) + 1);
    tell(t, child_of(t, row, child), state);
}

static void tell_children(Threads *t, const XrHirNode *row, uint32_t from, ThreadState state) {
    for (uint32_t i = from; i < row->count; ++i)
        tell_child(t, row, i, state);
}

static void refuse(Threads *t, XrHirThreadFault fault) {
    if (t->status != XR_COMPILE_RESOURCE_OK)
        return;
    if (t->found.count == t->capacity) {
        const uint32_t capacity = t->capacity ? t->capacity * 2 : 8;
        void *grown = t->found.rows;
        t->status = xr_compile_resources_resize(t->resources, &grown, (size_t)capacity * sizeof(*t->found.rows));
        if (t->status != XR_COMPILE_RESOURCE_OK)
            return;
        t->found.rows = grown;
        t->capacity = capacity;
    }
    t->found.rows[t->found.count++] = fault;
}

/* The declaration that a name or a member stands for, or zero. */
static XrHirDefId named_declaration(const Threads *t, const XrHirNode *row) {
    XrHirDefId named = row->kind == XR_HIR_NODE_REFERENCE ? row->data :
        row->kind == XR_HIR_NODE_FIELD && row->member ? t->view->members[row->member - 1].target : 0;
    for (; named && def_of(t, named)->kind == XR_HIR_DEF_IMPORT; named = def_of(t, named)->target) {}
    return named;
}

/* The function or method that an expression names, or zero. */
static XrHirDefId named_function(const Threads *t, const XrHirNode *row) {
    if (row->kind == XR_HIR_NODE_SPECIALIZE) {
        const XrHirId callee = child_of(t, row, 0);
        return callee ? named_function(t, node_of(t, callee)) : 0;
    }
    const XrHirDefId named = named_declaration(t, row);
    const uint32_t kind = named ? def_of(t, named)->kind : XR_HIR_DEF_NONE;
    return kind == XR_HIR_DEF_FUNCTION || kind == XR_HIR_DEF_METHOD ? named : 0;
}

/* The declaration of the member of a built-in type that a callee names. */
static const XrNativeMemberDeclaration *native_member(const Threads *t, const XrHirNode *callee) {
    const XrHirMemberName *name = callee->kind == XR_HIR_NODE_FIELD && callee->member ?
        &t->view->members[callee->member - 1] : NULL;
    const XrNativeTypeDeclaration *type = name && name->native_type ? xr_native_declaration_by_id(name->native_type) : NULL;
    for (uint32_t i = 0; type && i < type->member_count; ++i)
        if (type->members[i].id == name->native)
            return &type->members[i];
    return NULL;
}

/* Whether an argument is only lent to the call and its type says nothing of a
 * thread, so what it asks for is asked of the caller. */
static bool lends_argument(const Threads *t, const XrHirCall *call, XrHirId callee, uint32_t parameter) {
    if (!parameter)
        return false;
    /* No built-in member keeps a function that its declaration writes out. */
    const XrNativeMemberDeclaration *member = callee ? native_member(t, node_of(t, callee)) : NULL;
    if (member)
        return parameter <= member->parameter_count &&
            xr_native_shape(member->parameters[parameter - 1].type)->kind == XR_NATIVE_SHAPE_FUNCTION;
    const XrXirTypeNode *type;
    bool escaping;
    if (call->callable) {
        const XrHirId function = def_of(t, call->callable)->node;
        const XrHirNode *row = function ? node_of(t, function) : NULL;
        const XrHirId place = row && row->kind == XR_HIR_NODE_FUNCTION ? child_of(t, row, parameter + 1) : 0;
        if (!place)
            return false;
        const XrHirDefinition *declared = def_of(t, node_of(t, place)->data);
        const XrHirTypeSyntax *written = declared->type ? &t->view->types[declared->type - 1] : NULL;
        type = callable_type(t, declared->value);
        escaping = written && written->flags & XR_HIR_SYNTAX_ESCAPING;
    } else {
        const XrXirTypeNode *signature = callee ? callable_type(t, node_of(t, callee)->type) : NULL;
        if (!signature || parameter > signature->parameter_count)
            return false;
        type = callable_type(t, xr_hir_type_id(signature->parameters[parameter - 1].type));
        escaping = signature->parameters[parameter - 1].escaping;
    }
    return type && !escaping && !(type->flags & (XR_XIR_CALLABLE_THREAD | XR_XIR_CALLABLE_SENDABLE));
}

/* What a value asks of the code that calls it. */
static XrHirThreadLevel value_level(const Threads *t, XrHirId value, XrHirDefId named) {
    return named ? xr_hir_thread_level(def_of(t, named)->flags) :
        value ? type_level(callable_type(t, node_of(t, value)->type)) : XR_HIR_THREAD_ANY;
}

/* A thread runs a call or a function value and stays the same until it ends. */
static void read_thread_start(Threads *t, const XrHirNode *row, ThreadState state) {
    const XrHirId body = child_of(t, row, 1);
    if (body && node_of(t, body)->kind != XR_HIR_NODE_CALL) {
        const XrHirDefId named = named_function(t, node_of(t, body));
        const XrHirThreadLevel asked = value_level(t, body, named);
        if (asked > XR_HIR_THREAD_PINNED)
            refuse(t, (XrHirThreadFault){XR_HIR_THREAD_CALL, asked, body, named, state.around, true});
    }
    tell(t, body, (ThreadState){.place = THREAD_CALLED, .level = state.level, .runs = XR_HIR_THREAD_PINNED,
        .task = true, .around = state.around});
}

static void read_call(Threads *t, XrHirId node, const XrHirNode *row, ThreadState state) {
    if (row->flags & XR_HIR_FLAG_THREAD) {
        read_thread_start(t, row, state);
        return;
    }
    const XrHirCall *call = row->data ? &t->view->calls[row->data - 1] : NULL;
    const XrHirId callee = child_of(t, row, 0);
    const XrHirDefId named = callee ? named_function(t, node_of(t, callee)) : 0;
    const XrHirDefId runs = call && call->callable ? call->callable : named;
    const XrHirThreadLevel asked = value_level(t, callee, runs);
    if (asked > state.runs)
        refuse(t, (XrHirThreadFault){XR_HIR_THREAD_CALL, asked, node, runs, state.around, state.task});
    tell(t, callee, (ThreadState){.place = THREAD_CALLED, .level = state.level, .runs = state.runs, .task = state.task,
        .around = state.around});
    for (uint32_t i = 1; i < row->count; ++i) {
        const XrHirArgument *argument = call ? &t->view->arguments[call->first_argument + i - 1] : NULL;
        const bool lent = argument && lends_argument(t, call, callee, argument->parameter);
        tell_child(t, row, i, (ThreadState){.place = lent ? THREAD_LENT : THREAD_KEPT,
            .level = lent ? state.runs : state.level, .runs = state.level, .around = state.around});
    }
}

/* A variable of a file that only declares outlives every caller and has one
 * place for the whole program, so only the main thread uses it. The statements
 * of its own file run before anything else can. What a function uses of the
 * variables of a script has rules of its own. */
static void read_variable(Threads *t, XrHirId node, const XrHirNode *row, const ThreadState *state) {
    const XrHirDefId named = named_declaration(t, row);
    const XrHirDefinition *variable = named ? def_of(t, named) : NULL;
    if (state->level == XR_HIR_THREAD_MAIN || !variable || variable->kind != XR_HIR_DEF_BINDING ||
        !(variable->flags & XR_HIR_DEF_MUTABLE) || t->scripts[variable->module] || !variable->parent ||
        def_of(t, variable->parent)->kind != XR_HIR_DEF_MODULE || (variable->module == t->module && !state->around))
        return;
    refuse(t, (XrHirThreadFault){XR_HIR_THREAD_VARIABLE, XR_HIR_THREAD_MAIN, node, named, state->around, state->task});
}

/* A function used as a value: a name, or what an expression gives. */
static void read_value(Threads *t, XrHirId node, const XrHirNode *row, const ThreadState *state) {
    const XrHirDefId named = named_function(t, row);
    const XrXirTypeNode *type = callable_type(t, row->type);
    if (state->place == THREAD_CALLED || !type)
        return;
    const XrHirThreadLevel asked = value_level(t, node, named);
    const XrHirThreadLevel stated = state->stated ? (XrHirThreadLevel)(state->stated - 1) : type_level(type);
    if (state->place == THREAD_LENT && asked > state->level)
        refuse(t, (XrHirThreadFault){XR_HIR_THREAD_CALL, asked, node, named, state->around, state->task});
    else if (state->place != THREAD_LENT && asked > stated)
        refuse(t, (XrHirThreadFault){XR_HIR_THREAD_VALUE, asked, node, named, state->around, false});
}

/* A closure has the level that its type states. One that is called where it
 * stands, or only lent to a call, runs with the code around it. */
static uint8_t closure_level(const Threads *t, const XrHirNode *row, const ThreadState *state) {
    const XrXirTypeNode *type = callable_type(t, row->type);
    const XrHirThreadLevel stated = type_level(type);
    if (state->place == THREAD_CALLED)
        return state->runs;
    return stated == XR_HIR_THREAD_ANY && state->place == THREAD_LENT &&
        !(type && type->flags & XR_XIR_CALLABLE_SENDABLE) ? state->level : (uint8_t)stated;
}

static void read_node(Threads *t, XrHirId node) {
    const XrHirNode *row = node_of(t, node);
    const ThreadState state = t->states[node - t->first];
    if (!state.seen || row->flags & XR_HIR_FLAG_GONE)
        return;
    ThreadState inner = {.level = state.level, .runs = state.level, .task = state.task, .around = state.around};
    ThreadState same = inner;
    same.place = state.place == THREAD_LENT ? THREAD_LENT : THREAD_KEPT;
    same.stated = state.stated;
    switch ((XrHirNodeKind)row->kind) {
    case XR_HIR_NODE_FUNCTION:
        if (state.place != THREAD_BODY) {
            inner.level = inner.runs = (uint8_t)xr_hir_thread_level(def_of(t, row->data)->flags);
            inner.task = false;
        }
        inner.around = row->data;
        tell_children(t, row, 0, inner);
        break;
    case XR_HIR_NODE_CLOSURE:
        inner.level = inner.runs = closure_level(t, row, &state);
        inner.task = state.task && state.place != THREAD_KEPT;
        inner.place = THREAD_BODY;
        tell_children(t, row, 0, inner);
        break;
    case XR_HIR_NODE_TYPE:
        inner = (ThreadState){.level = XR_HIR_THREAD_ANY, .runs = XR_HIR_THREAD_ANY, .around = row->data};
        tell_children(t, row, 0, inner);
        break;
    case XR_HIR_NODE_GO:
        if (row->flags & XR_HIR_FLAG_MAIN && state.level != XR_HIR_THREAD_MAIN)
            refuse(t, (XrHirThreadFault){XR_HIR_THREAD_START, XR_HIR_THREAD_MAIN, node, 0, state.around, state.task});
        inner.task = true;
        inner.runs = row->flags & XR_HIR_FLAG_MAIN ? XR_HIR_THREAD_MAIN :
            row->flags & XR_HIR_FLAG_PINNED ? XR_HIR_THREAD_PINNED : XR_HIR_THREAD_ANY;
        tell_children(t, row, 0, inner);
        break;
    case XR_HIR_NODE_CALL:
        read_call(t, node, row, state);
        read_value(t, node, row, &state);
        break;
    case XR_HIR_NODE_CONDITIONAL:
        tell_child(t, row, 0, inner);
        tell_children(t, row, 1, same);
        break;
    case XR_HIR_NODE_OPTIONAL_ELSE: case XR_HIR_NODE_OPTIONAL_FORCE: case XR_HIR_NODE_MOVE: case XR_HIR_NODE_COPY:
        tell_children(t, row, 0, same);
        break;
    case XR_HIR_NODE_SPECIALIZE:
        read_value(t, node, row, &state);
        inner.place = THREAD_CALLED; /* what it names was read here */
        tell_children(t, row, 0, inner);
        break;
    default:
        read_variable(t, node, row, &state);
        read_value(t, node, row, &state);
        tell_children(t, row, 0, inner);
        break;
    }
}

XR_FUNC XrCompileResourceStatus xr_hir_threads_check(const XrHirTreeView *view, XrCompileResources *resources,
    XrCompileRequestControl *control, uint32_t module, uint32_t entry, const bool *scripts, XrHirThreadFaults *output) {
    if (!view || !resources || !scripts || !output || output->rows || module >= view->module_count)
        return XR_COMPILE_RESOURCE_BAD_ARGUMENT;
    const XrHirModule *row = &view->modules[module];
    if (!row->root)
        return XR_COMPILE_RESOURCE_OK;
    XR_CHECK(row->root == row->first_node, "the nodes of a module start with the module");
    Threads t = {.view = view, .resources = resources, .control = control,
        .module = module, .entry = entry, .scripts = scripts,
        .first = row->first_node, .end = row->first_node + row->node_count};
    t.status = xr_compile_resources_calloc(resources, row->node_count, sizeof(*t.states), (void **)&t.states);
    if (t.status != XR_COMPILE_RESOURCE_OK)
        return t.status;
    const bool marked = node_of(&t, row->root)->flags & XR_HIR_FLAG_MAIN;
    if (marked && module != entry)
        refuse(&t, (XrHirThreadFault){XR_HIR_THREAD_ENTRY, XR_HIR_THREAD_MAIN, row->root, 0, 0, false});
    const uint8_t level = marked ? XR_HIR_THREAD_MAIN : XR_HIR_THREAD_ANY;
    tell(&t, row->root, (ThreadState){.level = level, .runs = level});
    for (XrHirId node = t.first; node < t.end && t.status == XR_COMPILE_RESOURCE_OK; ++node) {
        if (control && node % THREAD_POLL_NODES == 0)
            t.status = xr_compile_request_control_poll(control);
        if (t.status == XR_COMPILE_RESOURCE_OK)
            read_node(&t, node);
    }
    xr_compile_resources_free(t.states);
    if (t.status == XR_COMPILE_RESOURCE_OK)
        *output = t.found;
    else
        xr_compile_resources_free(t.found.rows);
    return t.status;
}
