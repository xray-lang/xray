/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_interface_members.c - Bounded inherited application consistency
 *
 * KEY CONCEPT:
 *   Composed substitutions use the existing structural type matcher; original
 *   declarations keep every obligation even when member lookup can merge names.
 */
#include "xty_interface_members.h"
#include "xcompile_memory.h"
#include "xty_pool.h"
#include "xty_nominal.h"
#include "xty_match_internal.h"
#include "../base/xmalloc.h"
#include <string.h>

typedef struct MemberMemory { struct MemberMemory *next; } MemberMemory;
typedef struct MemberApplication {
    struct MemberApplication *next;
    uint32_t declaration, count, index;
    XrXirType *arguments;
} MemberApplication;
typedef struct MemberRequirement {
    struct MemberRequirement *next;
    XrXirInterfaceRequirement value;
} MemberRequirement;
typedef struct MemberTypeValue {
    struct MemberTypeValue *next;
    XrXirType source, result;
} MemberTypeValue;
typedef struct MemberTypeMap { MemberTypeValue *values; } MemberTypeMap;
typedef struct MemberTypeWalk {
    struct MemberTypeWalk *parent;
    XrXirType source;
    uint32_t next;
} MemberTypeWalk;
typedef struct MemberContext {
    const XrXirInterfaceTable *table;
    const XrXirTypes *source, *base;
    XrXirTypes types;
    uint32_t capacity, root_count, ambient_count;
    bool nodes_owned;
    XrXirType *root_arguments;
    MemberMemory *memory;
    XirReadScratch *read;
    MemberApplication *applications, *tail;
    MemberRequirement *requirements;
    uint32_t application_count, requirement_count;
    XrXirCompileContext remaining;
    uint64_t nominal_work;
    XrXirStatus status;
} MemberContext;
struct XrXirInterfaceClosure {
    MemberMemory *memory;
    XirReadScratch *read;
    XrXirTypes types;
    XrXirInterfaceApplication *applications;
    XrXirInterfaceRequirement *requirements;
    uint32_t application_count, requirement_count;
};

static void *member_reserve(MemberContext *c, uint64_t count, size_t size, bool clear) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!count || c->status != XR_XIR_OK) return NULL;
    if (count > (SIZE_MAX - sizeof(MemberMemory)) / size ||
(sizeof(MemberMemory) + count * size > SIZE_MAX)) {
        c->status = XR_XIR_BUDGET; return NULL;
    }
    size_t bytes = sizeof(MemberMemory) + (size_t)count * size;
    MemberMemory *memory = xir_read_scratch_alloc(&c->remaining,c->read,bytes,clear,&allocation_status);
    if (!memory) { c->status = allocation_status; return NULL; }

    memory->next = c->memory; c->memory = memory; return memory + 1;
}
static void *member_alloc(MemberContext *c, uint64_t count, size_t size) {
    return member_reserve(c, count, size, true);
}
static void member_dispose(MemberContext *c) {
    while (c->memory) { MemberMemory *next = c->memory->next; xir_read_scratch_release(c->read,c->memory); c->memory = next; }
}
static bool member_identity(MemberContext *c, uint32_t count) {
    if (count > XR_XIR_TYPE_PARAMETER_LIMIT-XR_XIR_TYPE_PARAMETER_BASE) {
        c->status = XR_XIR_BAD_TYPE; return false;
    }
    if (count <= c->root_count) return true;
    XrXirType *arguments = member_alloc(c,count,sizeof(*arguments));
    if (!arguments || !((c)->status == XR_XIR_OK)) return false;
    for (uint32_t p = 0; p < count; ++p) arguments[p] = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE+p);
    c->root_arguments = arguments; c->root_count = count; return true;
}
/* Distinct pool views request structural comparison even for closed nodes.
 * Root parameters retain their declaration context through identity arguments. */
static bool member_equal(MemberContext *c, XrXirType a, XrXirType b) {
    if (!((c)->status == XR_XIR_OK)) return false;
    if (a == b) return true;
    XrXirTypes from = c->types;
    XrXirCompileContext match = c->remaining;
    XirTypeMatchRead use={&from,&c->types,c->root_arguments,c->root_count,a,b,c->read,false};
    XrXirStatus status = xir_type_match_read(&match,&use);

    if (status != XR_XIR_OK && status != XR_XIR_BAD_TYPE) c->status = status;
    return status == XR_XIR_OK;
}
static bool member_ready(MemberContext *c, const MemberApplication *app,
    const MemberTypeMap *map, XrXirType type, XrXirType *result) {
    if (!((c)->status == XR_XIR_OK)) return false;
    uint32_t id = (uint32_t)type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
        uint32_t index = id - XR_XIR_TYPE_PARAMETER_BASE;
        if (index >= app->count) { c->status = XR_XIR_BAD_TYPE; return false; }
        *result = app->arguments[index]; return true;
    }
    const XrXirTypeNode *node = xr_xir_type_node(c->source, type);
    if (!node || (!node->parameter_span && c->source == c->base)) { *result = type; return true; }
    for (MemberTypeValue *value = map->values; value && ((c)->status == XR_XIR_OK); value = value->next)
        if (value->source == type) { *result = value->result; return true; }
    return false;
}
static XrXirType member_remap(MemberContext *c, const MemberApplication *app,
    const MemberTypeMap *map, XrXirType type) {
    XrXirType result = XR_XIR_UNIT;
    if (!member_ready(c, app, map, type, &result) && c->status == XR_XIR_OK)
        c->status = XR_XIR_BAD_TYPE;
    return result;
}
static XrXirType member_node_raw(MemberContext *c, XrXirTypeNode node) {
    uint32_t limit = XR_XIR_CONSTRUCTED_TYPE_LIMIT - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (c->types.count == limit) { c->status = XR_XIR_BUDGET; return XR_XIR_UNIT; }
    if (c->types.count == c->capacity) {
        uint32_t capacity = c->capacity > limit / 2 ? limit : c->capacity ? c->capacity * 2 : 8;
        /* Materialize the borrowed prefix with a small tail for new descriptors. */
        if (!c->nodes_owned && c->capacity) {
            uint32_t tail = limit - c->capacity < 8 ? limit - c->capacity : 8;
            capacity = c->capacity + tail;
        }
        /* The visible prefix is copied below and each new descriptor is
         * assigned in full before count advances. Spare capacity is unread. */
        XrXirTypeNode *nodes = member_reserve(c, capacity, sizeof(*nodes), false);
        if (!nodes || !((c)->status == XR_XIR_OK)) return XR_XIR_UNIT;
        if (c->types.count) memcpy(nodes, c->types.nodes, c->types.count * sizeof(*nodes));
        c->types.nodes = nodes; c->capacity = capacity; c->nodes_owned = true;
    }
    if (!((c)->status == XR_XIR_OK)) return XR_XIR_UNIT;
    ((XrXirTypeNode *)c->types.nodes)[c->types.count] = node;
    return (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + c->types.count++);
}
static void member_span(MemberContext *c, XrXirTypeNode *node, XrXirType child) {
    uint32_t span = xr_xir_type_span(&c->types, child);
    if (span > node->parameter_span) node->parameter_span = span;
}
static XrXirType member_node(MemberContext *c,XrXirTypeNode node) {
    if (node.kind!=XR_XIR_TYPE_UNION) return member_node_raw(c,node);
    XrXirType *members=member_alloc(c,node.parameter_count,sizeof(*members));
    if (node.parameter_count && !members) return XR_XIR_UNIT;
    for (uint32_t p=0;p<node.parameter_count;++p) members[p]=node.parameters[p].type;
    XrXirErrorUnion normalized={0};
    c->status=xr_xir_compile_error_union(&c->remaining,&c->types,members,node.parameter_count,&normalized);
    if (c->status!=XR_XIR_OK) return XR_XIR_UNIT;
    if (normalized.scalar) return normalized.scalar;
    XrXirCallableParameter *parameters=member_alloc(c,normalized.count,sizeof(*parameters));
    if (parameters) memcpy(parameters,normalized.members,(size_t)normalized.count*sizeof(*parameters));
    xr_compile_resources_free(normalized.members);
    if (!parameters) return XR_XIR_UNIT;
    node.parameters=parameters;node.parameter_count=normalized.count;node.parameter_span=0;
    for (uint32_t p=0;p<node.parameter_count;++p) member_span(c,&node,parameters[p].type);
    return member_node_raw(c,node);
}
/* Map values and Task or Iterator error types sit beside the element. A
 * substitution that skips one keeps a type parameter of the interface inside a
 * signature that is then read as belonging to the implementing declaration. */
static bool member_has_second_component(const XrXirTypeNode *node) {
    return node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_TASK ||
        node->kind == XR_XIR_TYPE_ITERATOR;
}
/* A complete descent may leave the immutable source descriptor unchanged.
 * Only identical pool IDs preserve its fields, flags and parameter modes. */
static bool member_reuses_node(MemberContext *c, const MemberApplication *app,
    const MemberTypeMap *map, const XrXirTypeNode *node) {
    if (!((c)->status == XR_XIR_OK) || c->source != c->base) return false;
    uint32_t count = node->kind == XR_XIR_TYPE_CALLABLE ? node->parameter_count + 2 :
        node->kind == XR_XIR_TYPE_NOMINAL ? node->nominal.argument_count :
        (node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind==XR_XIR_TYPE_DATA_UNION) ? node->parameter_count :
        member_has_second_component(node) ? 2 : 1;
    uint32_t span = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (!((c)->status == XR_XIR_OK)) return false;
        XrXirType original = node->element;
        if (node->kind == XR_XIR_TYPE_CALLABLE && i <= node->parameter_count)
            original = i == node->parameter_count ? node->result : node->parameters[i].type;
        else if (node->kind == XR_XIR_TYPE_NOMINAL) original = node->nominal.arguments[i];
        else if ((node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind==XR_XIR_TYPE_DATA_UNION)) original = node->parameters[i].type;
        else if (i && member_has_second_component(node)) original = node->result;
        XrXirType actual = member_remap(c,app,map,original);
        if (c->status != XR_XIR_OK || actual != original) return false;
        uint32_t child_span = xr_xir_type_span(&c->types,actual);
        if (child_span > span) span = child_span;
    }
    return span == node->parameter_span && c->status == XR_XIR_OK;
}
static XrXirType member_substitute_node(MemberContext *c, const MemberApplication *app,
    const MemberTypeMap *map, XrXirTypeNode node) {
    node.parameter_span = 0;
    if (node.kind == XR_XIR_TYPE_CALLABLE || node.kind == XR_XIR_TYPE_TUPLE || node.kind == XR_XIR_TYPE_UNION || node.kind==XR_XIR_TYPE_DATA_UNION) {
        XrXirCallableParameter *parameters = member_alloc(c, node.parameter_count, sizeof(*parameters));
        if (node.parameter_count && !parameters) return XR_XIR_UNIT;
        for (uint32_t p = 0; p < node.parameter_count && c->status == XR_XIR_OK; ++p) {
            parameters[p] = node.parameters[p];
            parameters[p].type = member_remap(c, app, map, parameters[p].type);
            if (node.kind == XR_XIR_TYPE_CALLABLE && c->status == XR_XIR_OK)
                parameters[p].escaping = xr_xir_substituted_parameter_escaping(c->source, &node.parameters[p],
                    &c->types, parameters[p].type);
            member_span(c, &node, parameters[p].type);
        }
        node.parameters = parameters;
        if (node.kind == XR_XIR_TYPE_CALLABLE) {
            node.result = member_remap(c, app, map, node.result);
            member_span(c, &node, node.result);
            node.element = member_remap(c, app, map, node.element);
            member_span(c, &node, node.element);
        }
    } else if (node.kind == XR_XIR_TYPE_NOMINAL) {
        if (c->source != c->base) {
            c->status = xir_nominal_identity_match(c->source,c->base,node.nominal.declaration,
                &c->nominal_work,NULL);
            if (c->status != XR_XIR_OK) return XR_XIR_UNIT;
        }
        XrXirType *arguments = member_alloc(c, node.nominal.argument_count, sizeof(*arguments));
        if (node.nominal.argument_count && !arguments) return XR_XIR_UNIT;
        for (uint32_t a = 0; a < node.nominal.argument_count && c->status == XR_XIR_OK; ++a) {
            arguments[a] = member_remap(c, app, map, node.nominal.arguments[a]);
            member_span(c, &node, arguments[a]);
        }
        node.nominal.arguments = arguments;
        /* Equality uses the nominal declaration and arguments, not field layout. */
        node.nominal.fields = NULL; node.nominal.field_count = 0;
    } else {
        node.element = member_remap(c, app, map, node.element); member_span(c, &node, node.element);
        if (member_has_second_component(&node)) {
            node.result = member_remap(c, app, map, node.result);
            member_span(c, &node, node.result);
        }
    }
    return c->status == XR_XIR_OK ? member_node(c, node) : XR_XIR_UNIT;
}
static MemberTypeWalk *member_type_push(MemberContext *c, MemberTypeWalk *parent, XrXirType type) {
    MemberTypeWalk *frame = member_alloc(c, 1, sizeof(*frame));
    if (frame) *frame = (MemberTypeWalk){parent,type,0};
    return frame;
}
/* Only referenced abstract nodes enter this sparse substitution cache. Closed
 * descriptors stay in the original pool; every descent follows a smaller ID. */
static XrXirType member_resolve(MemberContext *c, const MemberApplication *app,
    MemberTypeMap *map, XrXirType type) {
    XrXirType result = XR_XIR_UNIT;
    if (member_ready(c,app,map,type,&result)) return result;
    if (c->status != XR_XIR_OK) return XR_XIR_UNIT;
    MemberTypeWalk *frame = member_type_push(c,NULL,type);
    while (frame && ((c)->status == XR_XIR_OK)) {
        const XrXirTypeNode *node = xr_xir_type_node(c->source,frame->source);
        if (!node) { c->status = XR_XIR_BAD_TYPE; break; }
        uint32_t components = node->kind == XR_XIR_TYPE_NOMINAL ? node->nominal.argument_count :
            node->kind == XR_XIR_TYPE_CALLABLE ? node->parameter_count + 2 :
            (node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind==XR_XIR_TYPE_DATA_UNION) ? node->parameter_count :
            member_has_second_component(node) ? 2 : 1;
        if (frame->next == components) {
            result = member_reuses_node(c,app,map,node) ? frame->source :
                member_substitute_node(c,app,map,*node);
            MemberTypeValue *value = member_alloc(c,1,sizeof(*value));
            if (!value) break;
            *value = (MemberTypeValue){map->values,frame->source,result}; map->values = value;
            frame = frame->parent; continue;
        }
        XrXirType child = node->element;
        if (frame->next && member_has_second_component(node)) child = node->result;
        if (node->kind == XR_XIR_TYPE_NOMINAL) child = node->nominal.arguments[frame->next];
        if ((node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind==XR_XIR_TYPE_DATA_UNION)) child = node->parameters[frame->next].type;
        if (node->kind == XR_XIR_TYPE_CALLABLE && frame->next <= node->parameter_count)
            child = frame->next < node->parameter_count ? node->parameters[frame->next].type : node->result;
        if (member_ready(c,app,map,child,&result)) { ++frame->next; continue; }
        if (c->status != XR_XIR_OK) break;
        if ((uint32_t)child >= (uint32_t)frame->source) { c->status = XR_XIR_BAD_TYPE; break; }
        frame = member_type_push(c,frame,child);
    }
    return c->status == XR_XIR_OK ? member_remap(c,app,map,type) : XR_XIR_UNIT;
}
static void member_application(MemberContext *c, uint32_t declaration, XrXirType *arguments) {
    uint32_t count = c->table->declarations[declaration].parameter_count;
    for (MemberApplication *a = c->applications; a && ((c)->status == XR_XIR_OK); a = a->next) {
        if (a->declaration != declaration) continue;
        bool same = true;
        for (uint32_t p = 0; p < count && same; ++p) same = member_equal(c, a->arguments[p], arguments[p]);
        if (same) return;
    }
    MemberApplication *app = member_alloc(c, 1, sizeof(*app));
    if (!app) return;
    if (c->application_count == UINT32_MAX) { c->status = XR_XIR_BUDGET; return; }
    app->declaration = declaration; app->count = count; app->arguments = arguments;
    app->index = c->application_count++;
    if (c->tail) c->tail->next = app; else c->applications = app;
    c->tail = app;
}
static void member_roots(MemberContext *c, const XrXirInterfaceApplication *roots, uint32_t count);
static bool member_condition_contains(MemberContext *c, XrXirConstraint facts, XrXirConstraint required) {
    if (!((c)->status == XR_XIR_OK) || (facts.markers & required.markers) != required.markers) return false;
    MemberContext parents = {0}; parents.read=c->read;parents.table = c->table; parents.source = c->source;
    XrXirTypes input = c->types; parents.base = &input; parents.remaining = c->remaining;
    parents.ambient_count = c->root_count;
    member_roots(&parents,facts.interfaces,facts.interface_count);
    bool compatible = parents.status == XR_XIR_OK;
    for (uint32_t r = 0; compatible && r < required.interface_count; ++r) {
        const XrXirInterfaceApplication *wanted = &required.interfaces[r]; bool found = false;
        for (MemberApplication *a = parents.applications; a && ((&parents)->status == XR_XIR_OK); a = a->next) {
            if (a->declaration != wanted->declaration || a->count != wanted->argument_count) continue;
            bool same = true;
            for (uint32_t p = 0; same && p < a->count; ++p) {
                XrXirCompileContext match = parents.remaining;
                XirTypeMatchRead use={&parents.types,&c->types,c->root_arguments,c->root_count,a->arguments[p],wanted->arguments[p],c->read,false};
                XrXirStatus status = xir_type_match_read(&match,&use);

                if (status != XR_XIR_OK && status != XR_XIR_BAD_TYPE) parents.status = status;
                same = status == XR_XIR_OK;
            }
            if (same) { found = true; break; }
        }
        compatible = found && parents.status == XR_XIR_OK;
    }

    if (parents.status != XR_XIR_OK) c->status = parents.status;
    member_dispose(&parents); return compatible && c->status == XR_XIR_OK;
}
static XrXirConstraint member_constraint(MemberContext *c, const MemberApplication *substitution,
    MemberTypeMap *map, XrXirConstraint input) {
    XrXirConstraint output = {input.markers,NULL,input.interface_count};
    XrXirInterfaceApplication *apps = member_alloc(c,input.interface_count,sizeof(*apps));
    output.interfaces = apps;
    for (uint32_t i = 0; i < input.interface_count && ((c)->status == XR_XIR_OK); ++i) {
        apps[i] = input.interfaces[i];
        XrXirType *arguments = member_alloc(c,apps[i].argument_count,sizeof(*arguments));
        for (uint32_t a = 0; a < apps[i].argument_count && ((c)->status == XR_XIR_OK); ++a)
            arguments[a] = member_resolve(c,substitution,map,apps[i].arguments[a]);
        apps[i].arguments = arguments;
    }
    return output;
}
static void member_requirement(MemberContext *c, const MemberApplication *app,
    uint32_t member, XrXirType signature, const XrXirConstraint *constraints) {
    const XrXirInterfaceMethod *method = &c->table->declarations[app->declaration].methods[member];
    for (MemberRequirement *r = c->requirements; r; r = r->next) {
        if (!((c)->status == XR_XIR_OK)) return;
        if (r->value.name.length != method->name.length ||
            memcmp(r->value.name.bytes, method->name.bytes, r->value.name.length)) continue;
        bool compatible = r->value.receiver == method->receiver &&
            r->value.own_parameter_count == method->own_parameter_count && member_equal(c,r->value.signature,signature);
        for (uint32_t p = 0; compatible && p < method->own_parameter_count; ++p)
            compatible = member_condition_contains(c,r->value.constraints[p],constraints[p]) &&
                member_condition_contains(c,constraints[p],r->value.constraints[p]);
        if (!compatible) {
            if (c->status == XR_XIR_OK) c->status = XR_XIR_BAD_TYPE;
            return;
        }
    }
    MemberRequirement *requirement = member_alloc(c, 1, sizeof(*requirement));
    if (!requirement) return;
    if (c->requirement_count == UINT32_MAX) { c->status = XR_XIR_BUDGET; return; }
    requirement->next = c->requirements;
    requirement->value = (XrXirInterfaceRequirement){app->index,app->declaration,member,
        signature,method->name,method->receiver,method->own_parameter_count,constraints};
    c->requirements = requirement;
    ++c->requirement_count;
}
static void member_expand_methods(MemberContext *c, const MemberApplication *app) {
    const XrXirInterfaceDeclaration *d = &c->table->declarations[app->declaration];
    for (uint32_t m = 0; m < d->method_count && ((c)->status == XR_XIR_OK); ++m) {
        const XrXirInterfaceMethod *method = &d->methods[m]; uint32_t own = method->own_parameter_count;
        uint32_t limit = XR_XIR_TYPE_PARAMETER_LIMIT-XR_XIR_TYPE_PARAMETER_BASE;
        if (own > limit-c->ambient_count || own > limit-app->count) { c->status = XR_XIR_BAD_TYPE; return; }
        if (!member_identity(c,c->ambient_count+own)) return;
        MemberApplication substitution = *app; substitution.count += own;
        substitution.arguments = member_alloc(c,substitution.count,sizeof(*substitution.arguments));
        for (uint32_t p = 0; p < substitution.count && ((c)->status == XR_XIR_OK); ++p)
            substitution.arguments[p] = p < app->count ? app->arguments[p] :
                (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE+c->ambient_count+p-app->count);
        MemberTypeMap map = {0};
        XrXirType signature = member_resolve(c,&substitution,&map,method->signature);
        XrXirConstraint *constraints = member_alloc(c,own,sizeof(*constraints));
        for (uint32_t p = 0; p < own && ((c)->status == XR_XIR_OK); ++p)
            constraints[p] = member_constraint(c,&substitution,&map,method->constraints[p]);
        if (c->status == XR_XIR_OK) member_requirement(c,app,m,signature,constraints);
    }
}
static void member_expand_parents(MemberContext *c, const MemberApplication *app) {
    const XrXirInterfaceDeclaration *d = &c->table->declarations[app->declaration];
    MemberTypeMap map = {0};
    for (uint32_t p = 0; p < d->parent_count && ((c)->status == XR_XIR_OK); ++p) {
        const XrXirInterfaceApplication *parent = &d->parents[p];
        XrXirType *arguments = member_alloc(c, parent->argument_count, sizeof(*arguments));
        if (parent->argument_count && !arguments) return;
        for (uint32_t a = 0; a < parent->argument_count && c->status == XR_XIR_OK; ++a)
            arguments[a] = member_resolve(c, app, &map, parent->arguments[a]);
        if (c->status == XR_XIR_OK) member_application(c, parent->declaration, arguments);
    }
}
static void member_roots(MemberContext *c, const XrXirInterfaceApplication *roots, uint32_t count) {
    if (c->base) {
        c->types = *c->base; c->types.interfaces = NULL;
        c->capacity = c->types.count; c->nodes_owned = false;
    }
    for (uint32_t r = 0; r < count && ((c)->status == XR_XIR_OK); ++r) {
        const XrXirInterfaceApplication *root = &roots[r];
        if (!c->table || root->declaration >= c->table->count ||
            (!!root->arguments != !!root->argument_count) ||
            root->argument_count != c->table->declarations[root->declaration].parameter_count) {
            c->status = XR_XIR_BAD_STRUCTURE; return;
        }
        for (uint32_t a = 0; a < root->argument_count && ((c)->status == XR_XIR_OK); ++a) {
            uint32_t span = xr_xir_type_span(c->base,root->arguments[a]);
            if (span > c->ambient_count) { c->status = XR_XIR_BAD_TYPE; return; }
        }
    }
    if (!member_identity(c,c->ambient_count)) return;
    for (uint32_t r = 0; r < count && ((c)->status == XR_XIR_OK); ++r) {
        const XrXirInterfaceApplication *root = &roots[r];
        XrXirType *arguments = member_alloc(c,root->argument_count,sizeof(*arguments));
        if (root->argument_count && !arguments) return;
        if (!((c)->status == XR_XIR_OK)) return;
        if (root->argument_count) memcpy(arguments,root->arguments,root->argument_count * sizeof(*arguments));
        member_application(c,root->declaration,arguments);
    }
    for (MemberApplication *app = c->applications; app && ((c)->status == XR_XIR_OK); app = app->next)
        member_expand_parents(c, app);
}
static XrXirInterfaceClosure *member_publish(MemberContext *c) {
    XrXirInterfaceClosure *closure = member_alloc(c,1,sizeof(*closure));
    if (!closure) return NULL;
    closure->types = c->types;
    closure->applications = member_alloc(c,c->application_count,sizeof(*closure->applications));
    closure->requirements = member_alloc(c,c->requirement_count,sizeof(*closure->requirements));
    if (c->status != XR_XIR_OK) return NULL;
    for (MemberApplication *app = c->applications; app && ((c)->status == XR_XIR_OK); app = app->next)
        closure->applications[app->index] = (XrXirInterfaceApplication){app->declaration,app->arguments,app->count};
    uint32_t index = c->requirement_count;
    for (MemberRequirement *r = c->requirements; r && ((c)->status == XR_XIR_OK); r = r->next)
        closure->requirements[--index] = r->value;
    if (c->status != XR_XIR_OK) return NULL;
    closure->application_count = c->application_count; closure->requirement_count = c->requirement_count;
    closure->read=c->read;closure->memory = c->memory; c->memory = NULL;
    return closure;
}
static XrXirStatus member_closure_build(const XrXirCompileContext *compile_context, const XrXirInterfaceClosureRoots *request, XrXirInterfaceClosure **output,XirReadScratch *read) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;

    if (!request || !output || !budget || (!!request->roots != !!request->root_count) ||
        (request->table && (!request->table->count || !request->table->declarations))) return XR_XIR_BAD_STRUCTURE;
    MemberContext c = {0}; c.read=read;c.table = request->table; c.source = request->types;
    c.base = request->types; c.remaining = *budget; c.ambient_count = request->ambient_parameter_count;
    if (!member_identity(&c,c.ambient_count)) { member_dispose(&c); return c.status; }
    member_roots(&c,request->roots,request->root_count);
    for (MemberApplication *app = c.applications; app && ((&c)->status == XR_XIR_OK); app = app->next)
        member_expand_methods(&c,app);
    XrXirInterfaceClosure *result = c.status == XR_XIR_OK ? member_publish(&c) : NULL;
    if (c.status == XR_XIR_OK) *output = result;
    if (c.status == XR_XIR_OK) *budget = c.remaining;
    member_dispose(&c); return c.status;
}
static XrXirStatus member_closure_substitute(const XrXirCompileContext *compile_context, const XrXirInterfaceClosureRequest *request, XrXirInterfaceClosure **output,XirReadScratch *read) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;

    if (!request || !budget || !output || (!!request->roots != !!request->root_count) ||
        (!!request->arguments != !!request->argument_count)) return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceTable *table = request->source_types ? request->source_types->interfaces : NULL;
    if (request->root_count && (!table || !table->declarations)) return XR_XIR_BAD_STRUCTURE;
    MemberContext c = {0}; c.read=read;c.table = table; c.source = request->source_types;
    c.base = request->actual_types; c.remaining = *budget; c.nominal_work = budget->limits.instructions;
    c.ambient_count = request->ambient_parameter_count;
    if (!member_identity(&c,c.ambient_count)) { member_dispose(&c); return c.status; }
    if (c.base) { c.types = *c.base; c.capacity = c.types.count; c.nodes_owned = false; }
    MemberApplication substitution = {0};
    substitution.arguments = (XrXirType *)request->arguments; substitution.count = request->argument_count;
    MemberTypeMap map = {0};
    for (uint32_t a = 0; a < request->argument_count && ((&c)->status == XR_XIR_OK); ++a) {
        uint32_t span = xr_xir_type_span(c.base,request->arguments[a]);
        if (span > c.ambient_count) c.status = XR_XIR_BAD_TYPE;
    }
    for (uint32_t r = 0; r < request->root_count && ((&c)->status == XR_XIR_OK); ++r) {
        const XrXirInterfaceApplication *root = &request->roots[r];
        if (root->declaration >= table->count || (!!root->arguments != !!root->argument_count) ||
            root->argument_count != table->declarations[root->declaration].parameter_count) {
            c.status = XR_XIR_BAD_STRUCTURE; break;
        }
        XrXirType *arguments = member_alloc(&c,root->argument_count,sizeof(*arguments));
        for (uint32_t a = 0; a < root->argument_count && ((&c)->status == XR_XIR_OK); ++a)
            arguments[a] = member_resolve(&c,&substitution,&map,root->arguments[a]);
        if (c.status == XR_XIR_OK) member_application(&c,root->declaration,arguments);
    }
    for (MemberApplication *app = c.applications; app && ((&c)->status == XR_XIR_OK); app = app->next)
        member_expand_parents(&c,app);
    for (MemberApplication *app = c.applications; app && ((&c)->status == XR_XIR_OK); app = app->next)
        member_expand_methods(&c,app);
    XrXirInterfaceClosure *result = c.status == XR_XIR_OK ? member_publish(&c) : NULL;
    if (c.status == XR_XIR_OK) *output = result;
    if (c.status == XR_XIR_OK) *budget = c.remaining;
    member_dispose(&c); return c.status;
}
XR_FUNC XrXirStatus xr_xir_compile_interface_closure_build(const XrXirCompileContext *context,const XrXirInterfaceClosureRoots *request,XrXirInterfaceClosure **output) {
    return member_closure_build(context,request,output,NULL);
}
XR_FUNC XrXirStatus xir_interface_closure_read_build(const XrXirCompileContext *context,const XrXirInterfaceClosureRoots *request,XrXirInterfaceClosure **output,XirReadScratch *memory) {
    return member_closure_build(context,request,output,memory);
}
XR_FUNC XrXirStatus xr_xir_compile_interface_closure_substitute(const XrXirCompileContext *context,const XrXirInterfaceClosureRequest *request,XrXirInterfaceClosure **output) {
    return member_closure_substitute(context,request,output,NULL);
}
XR_FUNC XrXirStatus xir_interface_closure_read_substitute(const XrXirCompileContext *context,const XrXirInterfaceClosureRequest *request,XrXirInterfaceClosure **output,XirReadScratch *memory) {
    return member_closure_substitute(context,request,output,memory);
}
XR_FUNC const XrXirTypes *xr_xir_interface_closure_types(const XrXirInterfaceClosure *closure) {
    return closure ? &closure->types : NULL;
}
XR_FUNC uint32_t xr_xir_interface_closure_application_count(const XrXirInterfaceClosure *closure) {
    return closure ? closure->application_count : 0;
}
XR_FUNC const XrXirInterfaceApplication *xr_xir_interface_closure_application(
    const XrXirInterfaceClosure *closure, uint32_t index) {
    return closure && index < closure->application_count ? &closure->applications[index] : NULL;
}
XR_FUNC uint32_t xr_xir_interface_closure_requirement_count(const XrXirInterfaceClosure *closure) {
    return closure ? closure->requirement_count : 0;
}
XR_FUNC const XrXirInterfaceRequirement *xr_xir_interface_closure_requirement(
    const XrXirInterfaceClosure *closure, uint32_t index) {
    return closure && index < closure->requirement_count ? &closure->requirements[index] : NULL;
}
XR_FUNC void xr_xir_compile_interface_closure_free(XrXirInterfaceClosure *closure) {
    MemberMemory *memory = closure ? closure->memory : NULL;
    XirReadScratch *read=closure?closure->read:NULL;
    while (memory) { MemberMemory *next = memory->next; xir_read_scratch_release(read,memory); memory = next; }
}
XR_FUNC XrXirStatus xr_xir_compile_interfaces_verify_members_verified(const XrXirCompileContext *compile_context, const XrXirInterfaceTable *table, const XrXirTypes *types) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    if (!budget || (table && (!table->count || !table->declarations))) return XR_XIR_BAD_STRUCTURE;
    if (!table) return XR_XIR_OK;
    XrXirCompileContext remaining = *budget;
    for (uint32_t root = 0; root < table->count; ++root) {
        MemberContext c = {0}; c.table = table; c.source = types; c.base = types; c.remaining = remaining;
        uint32_t count = table->declarations[root].parameter_count;
        c.ambient_count = count;
        XrXirType *arguments = member_alloc(&c,count,sizeof(*arguments));
        for (uint32_t a = 0; a < count && ((&c)->status == XR_XIR_OK); ++a)
            arguments[a] = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + a);
        XrXirInterfaceApplication application = {root,arguments,count};
        if (c.status == XR_XIR_OK) member_roots(&c,&application,1);
        for (MemberApplication *app = c.applications; app && ((&c)->status == XR_XIR_OK); app = app->next)
            member_expand_methods(&c,app);
        member_dispose(&c);
        if (c.status != XR_XIR_OK) return c.status;
        /* No closure escapes: all context-owned reservations were released. */

        remaining = c.remaining;
    }
    *budget = remaining; return XR_XIR_OK;
}
