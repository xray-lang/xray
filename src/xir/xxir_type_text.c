/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_type_text.c - A type as a program writes it
 */
#include "xxir_type_text.h"
#include "../module/xmodule_identity_internal.h"
#include "../shared/xr_param_mode.h"
#include "../shared/xr_type_names_core.h"
#include <stdio.h>
#include <string.h>

#define TYPE_TEXT_DEPTH 128u

static bool type_text(const XrXirTypeText *t, XrXirType type, uint32_t depth);

XR_FUNC const char *xr_xir_type_scalar_name(XrXirType type) {
    switch (type) {
    case XR_XIR_UNIT: return TYPE_NAME_UNIT;
    case XR_XIR_BOOL: return TYPE_NAME_BOOL;
    case XR_XIR_RUNE: return TYPE_NAME_RUNE;
    case XR_XIR_I8: return TYPE_NAME_I8;
    case XR_XIR_I16: return TYPE_NAME_I16;
    case XR_XIR_I32: return TYPE_NAME_I32;
    case XR_XIR_I64: return TYPE_NAME_I64;
    case XR_XIR_U8: return TYPE_NAME_U8;
    case XR_XIR_U16: return TYPE_NAME_U16;
    case XR_XIR_U32: return TYPE_NAME_U32;
    case XR_XIR_U64: return TYPE_NAME_U64;
    case XR_XIR_F32: return TYPE_NAME_F32;
    case XR_XIR_F64: return TYPE_NAME_F64;
    case XR_XIR_STRING: return TYPE_NAME_STRING;
    case XR_XIR_JSON_VALUE: return "JSON.Value";
    default: return NULL;
    }
}

// ---------------------------------------------------------------------------
// Named types
// ---------------------------------------------------------------------------

static bool type_text_origin(const XrXirNominalDeclaration *declaration, XrModuleIdentityOriginView *origin) {
    return declaration->module.length && declaration->module.bytes &&
        xr_module_identity_origin_view(declaration->module.bytes, declaration->module.length, origin) &&
        origin->kind == XR_MODULE_IDENTITY_STDLIB;
}
static bool type_text_same(const char *bytes, size_t length, const char *name) {
    return length == strlen(name) && !memcmp(bytes, name, length);
}
/* The prelude needs no import, so no module stands before its types. */
static bool type_text_prelude(const XrModuleIdentityOriginView *origin) {
    return type_text_same(origin->namespace_id, origin->namespace_length, "prelude");
}
XR_FUNC const char *xr_xir_type_space(const XrXirNominalDeclaration *declaration) {
    XrModuleIdentityOriginView origin;
    return type_text_same(declaration->name.bytes, declaration->name.length, "Match") &&
        type_text_origin(declaration, &origin) && type_text_prelude(&origin) ? "Regex." : "";
}
static bool type_text_nominal(const XrXirTypeText *t, const XrXirTypeNode *node, uint32_t depth) {
    if (!t->nominals || !t->nominals->declarations || node->nominal.declaration >= t->nominals->count) return false;
    const XrXirNominalDeclaration *declaration = &t->nominals->declarations[node->nominal.declaration];
    const char *space = xr_xir_type_space(declaration);
    XrModuleIdentityOriginView origin;
    if (t->qualify && type_text_origin(declaration, &origin) && !type_text_prelude(&origin) &&
        (!xr_value_format_write(t->sink, origin.namespace_id, origin.namespace_length) ||
            !xr_value_format_text(t->sink, "."))) return false;
    if (!xr_value_format_text(t->sink, space) ||
        !xr_value_format_write(t->sink, declaration->name.bytes, declaration->name.length)) return false;
    if (!node->nominal.argument_count) return true;
    if (!node->nominal.arguments || !xr_value_format_text(t->sink, "<")) return false;
    for (uint32_t n = 0; n < node->nominal.argument_count; ++n)
        if ((n && !xr_value_format_text(t->sink, ", ")) || !type_text(t, node->nominal.arguments[n], depth + 1)) return false;
    return xr_value_format_text(t->sink, ">") != 0;
}

// ---------------------------------------------------------------------------
// Types made of others
// ---------------------------------------------------------------------------

static bool type_text_parameter(const XrXirTypeText *t, XrXirType type) {
    uint32_t ordinal = (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE;
    const char *name = t->parameter ? t->parameter(t->context, ordinal) : NULL;
    if (name) return xr_value_format_text(t->sink, name) != 0;
    char text[32];
    int length = snprintf(text, sizeof(text), "T%u", ordinal);
    return length > 0 && (size_t)length < sizeof(text) && xr_value_format_write(t->sink, text, (size_t)length);
}
static bool type_text_fixed_array(const XrXirTypeText *t, const XrXirTypeNode *node, uint32_t depth) {
    char text[24];
    int length = snprintf(text, sizeof(text), "; %u]", node->parameter_count);
    return xr_value_format_text(t->sink, "[") && type_text(t, node->element, depth + 1) && length > 0 &&
        (size_t)length < sizeof(text) && xr_value_format_write(t->sink, text, (size_t)length);
}
static bool type_text_nullable(const XrXirTypeText *t, const XrXirTypeNode *node, uint32_t depth) {
    /* The `?` after a function type belongs to its result. */
    const bool callable = xr_xir_type_is_callable(t->types, node->element);
    return (!callable || xr_value_format_text(t->sink, "(")) && type_text(t, node->element, depth + 1) &&
        xr_value_format_text(t->sink, callable ? ")?" : "?");
}
static bool type_text_members(const XrXirTypeText *t, const XrXirTypeNode *node, const char *between, uint32_t depth) {
    if (node->parameter_count && !node->parameters) return false;
    for (uint32_t n = 0; n < node->parameter_count; ++n) {
        const XrXirCallableParameter *parameter = &node->parameters[n];
        const bool callable = node->kind == XR_XIR_TYPE_CALLABLE;
        const bool rest = callable && node->flags & XR_XIR_CALLABLE_REST && n + 1 == node->parameter_count;
        XrXirType type = parameter->type;
        /* The function takes the rest as an array; its caller writes the elements. */
        if (rest && xr_xir_type_is_array(t->types, type)) type = xr_xir_type_node(t->types, type)->element;
        /* A cell says `ref` itself. */
        if ((n && !xr_value_format_text(t->sink, between)) || (rest && !xr_value_format_text(t->sink, "...")) ||
            (callable && parameter->mode == XR_PARAM_MOVE && !xr_value_format_text(t->sink, "move ")) ||
            !type_text(t, type, depth + 1)) return false;
    }
    return true;
}
static bool type_text_tuple(const XrXirTypeText *t, const XrXirTypeNode *node, uint32_t depth) {
    return xr_value_format_text(t->sink, "(") && type_text_members(t, node, ", ", depth) &&
        xr_value_format_text(t->sink, node->parameter_count == 1 ? ",)" : ")");
}
static bool type_text_callable(const XrXirTypeText *t, const XrXirTypeNode *node, uint32_t depth) {
    const uint32_t says = node->flags;
    return xr_value_format_text(t->sink, says & XR_XIR_CALLABLE_SUSPENDS ? "suspend " : "") &&
        xr_value_format_text(t->sink, says & XR_XIR_CALLABLE_MAIN ? "main " : says & XR_XIR_CALLABLE_PINNED ? "pinned " :
            says & XR_XIR_CALLABLE_SENDABLE ? "sendable " : "") &&
        xr_value_format_text(t->sink, "fn(") && type_text_members(t, node, ", ", depth) &&
        xr_value_format_text(t->sink, ")") && (node->element == XR_XIR_NEVER ||
            (xr_value_format_text(t->sink, " throws(") && type_text(t, node->element, depth + 1) &&
                xr_value_format_text(t->sink, ")"))) &&
        xr_value_format_text(t->sink, " -> ") && type_text(t, node->result, depth + 1);
}
static const char *type_text_family(const XrXirTypeNode *node) {
    switch (node->kind) {
    case XR_XIR_TYPE_ARRAY: return "Array";
    case XR_XIR_TYPE_MAP: return "Map";
    case XR_XIR_TYPE_SET: return "Set";
    case XR_XIR_TYPE_SLICE: return "Slice";
    case XR_XIR_TYPE_MUT_SLICE: return "MutSlice";
    case XR_XIR_TYPE_ATOMIC: return "Atomic";
    case XR_XIR_TYPE_TASK: return node->flags & XR_XIR_TASK_THREAD ? "Thread" : "Task";
    case XR_XIR_TYPE_ITERATOR: return "Iterator";
    case XR_XIR_TYPE_SENDER: return "Sender";
    case XR_XIR_TYPE_RECEIVER: return "Receiver";
    case XR_XIR_TYPE_PTR: return "Ptr";
    case XR_XIR_TYPE_MUT_PTR: return "MutPtr";
    default: return NULL;
    }
}
static bool type_text_applied(const XrXirTypeText *t, const XrXirTypeNode *node, uint32_t depth) {
    const char *name = type_text_family(node);
    /* An iterator that cannot fail is written with one argument. */
    const bool pair = node->kind == XR_XIR_TYPE_MAP ||
        (node->kind == XR_XIR_TYPE_ITERATOR && node->result != XR_XIR_NEVER) ||
        (node->kind == XR_XIR_TYPE_TASK && !(node->flags & XR_XIR_TASK_THREAD));
    return name && xr_value_format_text(t->sink, name) && xr_value_format_text(t->sink, "<") &&
        type_text(t, node->element, depth + 1) &&
        (!pair || (xr_value_format_text(t->sink, ", ") && type_text(t, node->result, depth + 1))) &&
        xr_value_format_text(t->sink, ">");
}
static bool type_text(const XrXirTypeText *t, XrXirType type, uint32_t depth) {
    if (depth >= TYPE_TEXT_DEPTH || (t->proceed && !t->proceed(t->context))) return false;
    const char *scalar = xr_xir_type_scalar_name(type);
    if (scalar) return xr_value_format_text(t->sink, scalar) != 0;
    if (type == XR_XIR_ERROR) return xr_value_format_text(t->sink, "Error") != 0;
    if (type == XR_XIR_NEVER) return xr_value_format_text(t->sink, "Never") != 0;
    if (type == XR_XIR_BUFFER_STORAGE) return xr_value_format_text(t->sink, "__BufferStorage") != 0;
    if ((uint32_t)type >= XR_XIR_TYPE_PARAMETER_BASE && (uint32_t)type < XR_XIR_TYPE_PARAMETER_LIMIT)
        return type_text_parameter(t, type);
    const XrXirTypeNode *known = t->types ? xr_xir_type_node(t->types, type) : NULL;
    if (!known) return false;
    /* The pool can move while the parameter names are asked for. */
    const XrXirTypeNode node = *known;
    switch (node.kind) {
    case XR_XIR_TYPE_NOMINAL: return type_text_nominal(t, &node, depth);
    case XR_XIR_TYPE_FIXED_ARRAY: return type_text_fixed_array(t, &node, depth);
    case XR_XIR_TYPE_CELL: return xr_value_format_text(t->sink, "ref ") && type_text(t, node.element, depth + 1);
    case XR_XIR_TYPE_NULLABLE: return type_text_nullable(t, &node, depth);
    case XR_XIR_TYPE_TUPLE: return type_text_tuple(t, &node, depth);
    case XR_XIR_TYPE_UNION:
    case XR_XIR_TYPE_DATA_UNION: return type_text_members(t, &node, " | ", depth);
    case XR_XIR_TYPE_CALLABLE: return type_text_callable(t, &node, depth);
    default: return type_text_applied(t, &node, depth);
    }
}
XR_FUNC bool xr_xir_type_text(const XrXirTypeText *text, XrXirType type) {
    return text && type_text(text, type, 0);
}

// ---------------------------------------------------------------------------
// Constraints
// ---------------------------------------------------------------------------

typedef struct TypeTextMarker { uint32_t marker; const char *name; } TypeTextMarker;
#define XR_XIR_PREDICATE_VALUE_EQUAL XR_XIR_CONSTRAINT_EQUAL
#define XR_XIR_PREDICATE_COMPARABLE XR_XIR_CONSTRAINT_COMPARABLE
#define XR_XIR_PREDICATE_ATOMIC_VALUE XR_XIR_CONSTRAINT_ATOMIC_VALUE
#define XR_XIR_PREDICATE_ATOMIC_NUMBER XR_XIR_CONSTRAINT_ATOMIC_NUMBER
#define XR_XIR_PREDICATE_ATOMIC_BOOLEAN XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN
#define XR_XIR_PREDICATE_COPYABLE XR_XIR_CONSTRAINT_COPYABLE
#define XR_XIR_PREDICATE_INTEGER XR_XIR_CONSTRAINT_INTEGER
static const TypeTextMarker type_text_markers[] = {
#define XR_BUILTIN_PREDICATE(spelling, arity, identity) {XR_XIR_PREDICATE_##identity, spelling},
#include "../../stdlib/prelude/builtin_symbols.def"
    {XR_XIR_CONSTRAINT_HASHABLE, "Hashable"},
    {XR_XIR_CONSTRAINT_SENDABLE, "Sendable"},
    {XR_XIR_CONSTRAINT_ERROR, "Error"},
    {XR_XIR_CONSTRAINT_JSON_ENCODABLE, "JSON.Encodable"},
    {XR_XIR_CONSTRAINT_JSON_DECODABLE, "JSON.Decodable"},
};
static bool type_text_interface(const XrXirTypeText *t, const XrXirInterfaceApplication *application) {
    const XrXirInterfaceTable *table = t->types ? t->types->interfaces : NULL;
    if (!table || application->declaration >= table->count ||
        (application->argument_count && !application->arguments)) return false;
    const XrXirLiteral name = table->declarations[application->declaration].name;
    if (!xr_value_format_write(t->sink, name.bytes, name.length)) return false;
    for (uint32_t n = 0; n < application->argument_count; ++n)
        if (!xr_value_format_text(t->sink, n ? ", " : "<") || !type_text(t, application->arguments[n], 1)) return false;
    return !application->argument_count || xr_value_format_text(t->sink, ">");
}
XR_FUNC bool xr_xir_constraint_text(const XrXirTypeText *text, const XrXirConstraint *constraint) {
    if (!text || !constraint || (constraint->interface_count && !constraint->interfaces)) return false;
    bool first = true;
    for (size_t n = 0; n < XR_COUNTOF(type_text_markers); ++n) {
        if (!(constraint->markers & type_text_markers[n].marker)) continue;
        if ((!first && !xr_value_format_text(text->sink, " & ")) ||
            !xr_value_format_text(text->sink, type_text_markers[n].name)) return false;
        first = false;
    }
    for (uint32_t n = 0; n < constraint->interface_count; ++n) {
        if ((!first && !xr_value_format_text(text->sink, " & ")) ||
            !type_text_interface(text, &constraint->interfaces[n])) return false;
        first = false;
    }
    return true;
}
