/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_escape.c - Local callable lifetime restrictions and capture closure
 *
 * KEY CONCEPT:
 *   Local storage preserves restrictions. Publication checks consume those
 *   restrictions, while capture edges also check the nested function body.
 */
#include "../base/xchecks.h"
#include "xxir_escape.h"
#include "../types/xcompile_memory.h"
#include "../types/xty_inline_bytes.h"
#include "../types/xty_move_only.h"
#include "../types/xty_pool.h"
#include "xxir_view_types_internal.h"
#include "xxir_lifetime.h"
#include "xxir_stored_types.h"
#include "../types/xty_interface.h"
#include "../types/xty_receive_control.h"
#include "../shared/xerror_codes.h"
#include "../shared/xr_utf8_core.h"
#include "../base/xhash.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct XirEscapeNode {
    uint32_t head, parameter;
    XrXirType type; /* What a BINDING holds; the type of any other value. */
    bool binding;
} XirEscapeNode;
typedef struct XirEscapeOrigin { uint32_t parameter, borrowed, turn; } XirEscapeOrigin;
typedef struct XirEscapeFunction { uint32_t parameters, captures, physical_values; } XirEscapeFunction;

typedef struct XirEscapeEdge { uint32_t target, next; } XirEscapeEdge;
typedef enum XirEscapeUseKind { XIR_ESCAPE_FUNCTION_VALUE, XIR_ESCAPE_CELL_PUBLICATION } XirEscapeUseKind;
typedef struct XirEscapeUse {
    uint32_t function, instruction, value, storage;
    const char *reason;
    XirEscapeUseKind kind;
    XirStoragePointKind point;
} XirEscapeUse;
typedef struct XirEscapeCapture {
    uint32_t source, result;
    uint8_t kind;     /* XrXirEscapeCapture */
    const char *name; /* what the function value calls it, or NULL */
} XirEscapeCapture;
typedef struct XirEscapeConstructor { uint32_t function, value; } XirEscapeConstructor;
typedef struct XirEscapeObservation {
    uint32_t function, instruction, value;
    XirStoragePointKind point;
} XirEscapeObservation;

struct XrXirEscapeFacts { XirRestrictionView view; };

typedef struct XirEscape {
    const XrXirCompileContext *memory;
    const XrXirModule *module;
    const XrXirEscapeDeclaration *declarations;
    XrCompileRequestControl *control;
    XirEscapeNode *nodes;
    XirEscapeFunction *functions;
    XirEscapeEdge *edges;
    XirEscapeUse *uses;
    XirEscapeCapture *captures;
    XirEscapeConstructor *constructors;
    uint32_t *offsets;
    uint32_t count, edge_count, edge_capacity, progress;
    uint32_t use_count, use_capacity, capture_count, capture_capacity;
    uint32_t constructor_count, constructor_capacity;
    XrXirStatus status;
} XirEscape;

struct XrXirEscapeBuilder {
    XirEscape graph;
    XrXirCompileContext memory;
    XrXirModule module;
    XrXirDeclarations identities;
    XrXirEscapeDeclaration *declarations;
    uint32_t *observed;
    XirEscapeObservation *observations;
    uint32_t observation_count, observation_capacity;
    struct XirRestrictionSolver *point_preparation;
    bool finished;
};

static void escape_points_free(XrXirEscapeBuilder *);

XR_FUNC void xr_xir_escape_facts_free(XrXirEscapeFacts *facts) {
    if (!facts) return;
    if (facts->view.functions) for (uint32_t f = 0; f < facts->view.function_count; ++f) {
        xr_compile_resources_free((void *)facts->view.functions[f].intrinsic);
        xr_compile_resources_free((void *)facts->view.functions[f].flows);
    }
    xr_compile_resources_free((void *)facts->view.functions);
    xr_compile_resources_free((void *)facts->view.formulas);
    xr_compile_resources_free((void *)facts->view.inputs);
    xr_compile_resources_free((void *)facts->view.points);
    xr_compile_resources_free((void *)facts->view.placements);
    xr_compile_resources_free(facts);
}

XR_FUNC XrXirStatus xr_xir_escape_facts_view(const XrXirEscapeFacts *facts, XirRestrictionView *output) {
    if (!facts || !output) return XR_XIR_BAD_STRUCTURE;
    *output = facts->view;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xr_xir_escape_function_match(const XrXirFunction *actual,
    const XrXirFunction *required, const char **reason) {
    if (reason) *reason = NULL;
    if (!actual || !required) return XR_XIR_BAD_STRUCTURE;
    if (actual->parameter_count != required->parameter_count) return XR_XIR_OK;
    for (uint32_t p = 0; p < actual->parameter_count; ++p)
        if (xr_xir_function_parameter_escaping(actual, p) != xr_xir_function_parameter_escaping(required, p)) {
            if (reason) *reason = "whether this function may keep a parameter after the call must be the same as in the required signature";
            return XR_XIR_BAD_TYPE;
        }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xr_xir_escape_callable_match(const XrXirFunction *actual, uint32_t offset,
    const XrXirTypeNode *required, const char **reason) {
    if (reason) *reason = NULL;
    if (!actual || !required || offset > actual->parameter_count) return XR_XIR_BAD_STRUCTURE;
    if (actual->parameter_count - offset != required->parameter_count) return XR_XIR_OK;
    for (uint32_t p = 0; p < required->parameter_count; ++p)
        if (xr_xir_function_parameter_escaping(actual, p + offset) != (required->parameters[p].escaping != 0)) {
            if (reason) *reason = "whether this function may keep a parameter after the call must be the same as in the required signature";
            return XR_XIR_BAD_TYPE;
        }
    return XR_XIR_OK;
}

static bool escape_poll(XirEscape *owner) {
    if (owner->status == XR_XIR_OK)
        owner->status = xir_receive_step(owner->control, &owner->progress);
    return owner->status == XR_XIR_OK;
}

static uint32_t escape_node(XirEscape *owner, uint32_t function, uint32_t value) {
    if (function >= owner->module->function_count ||
        value >= owner->offsets[function + 1] - owner->offsets[function]) {
        owner->status = XR_XIR_BAD_STRUCTURE;
        return UINT32_MAX;
    }
    return owner->offsets[function] + value;
}

static bool escape_edge(XirEscape *owner, uint32_t source, uint32_t target) {
    if (source >= owner->count || target >= owner->count) {
        owner->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    if (owner->edge_count == owner->edge_capacity) {
        XirEscapeEdge *grown = xir_compile_array_grow(owner->memory, owner->edges,
            owner->edge_count, sizeof(*grown), &owner->edge_capacity, &owner->status);
        if (!grown) return false;
        owner->edges = grown;
    }
    uint32_t index = owner->edge_count++;
    owner->edges[index] = (XirEscapeEdge){target, owner->nodes[source].head};
    owner->nodes[source].head = index;
    return true;
}

static bool escape_value_edge(XirEscape *owner, uint32_t function,
    uint32_t source, uint32_t target) {
    uint32_t from = escape_node(owner, function, source);
    uint32_t to = escape_node(owner, function, target);
    return owner->status == XR_XIR_OK && escape_edge(owner, from, to);
}

static bool escape_prepare(XirEscape *owner) {
    uint32_t functions = owner->module->function_count;
    owner->offsets = xir_compile_calloc(owner->memory, (size_t)functions + 1,
        sizeof(*owner->offsets), &owner->status);
    if (!owner->offsets) return false;
    uint64_t count = 0;
    for (uint32_t f = 0; f < functions; ++f) {
        const XrXirFunction *body = &owner->module->functions[f];
        count += (uint64_t)body->parameter_count + body->instruction_count;
        if (count > UINT32_MAX) {owner->status = XR_XIR_OVERFLOW; return false;}
        owner->offsets[f + 1] = (uint32_t)count;
    }
    owner->count = (uint32_t)count;
    owner->functions = functions ? xir_compile_calloc(owner->memory, functions,
        sizeof(*owner->functions), &owner->status) : NULL;
    if (functions && !owner->functions) return false;
    for (uint32_t f = 0; f < functions; ++f) {
        uint32_t captures = owner->module->declarations ? owner->module->declarations->functions[f].capture_count : 0;
        owner->functions[f] = (XirEscapeFunction){owner->module->functions[f].parameter_count,
            captures, owner->offsets[f + 1] - owner->offsets[f]};
    }
    if (!count) return true;
    owner->nodes = xir_compile_calloc(owner->memory, owner->count, sizeof(*owner->nodes), &owner->status);
    if (!owner->nodes) return false;
    for (uint32_t n = 0; n < owner->count; ++n) owner->nodes[n].head = UINT32_MAX;
    for (uint32_t f = 0; f < functions; ++f) {
        const XrXirFunction *body = &owner->module->functions[f];
        uint32_t captures = owner->module->declarations ? owner->module->declarations->functions[f].capture_count : 0;
        if (captures > body->parameter_count) {
            owner->status = XR_XIR_BAD_STRUCTURE;
            return false;
        }
        for (uint32_t p = 0; p < body->parameter_count; ++p) {
            uint32_t node = owner->offsets[f] + p;
            owner->nodes[node].type = body->parameters[p];
            if (p >= captures && xr_xir_type_holds_function(owner->module->types, body->parameters[p]) &&
                !xr_xir_function_parameter_escaping(body, p)) owner->nodes[node].parameter = node + 1;
        }
    }
    return true;
}

/* Whether the result of OP is its operand under another name or type. */
static bool escape_same_value(const XirEscape *owner, const XrXirInstruction *op) {
    return op->op == XR_XIR_COPY || op->op == XR_XIR_SCALAR_COPY || op->op == XR_XIR_OWNED_RETAIN ||
        op->op == XR_XIR_FUNCTION_WEAKEN || op->op == XR_XIR_VALUE_TAKE ||
        xr_xir_op_same_function(owner->module->types, op);
}

static bool escape_alias(XirEscape *owner, uint32_t f, uint32_t i, const XrXirInstruction *op) {
    const XrXirFunction *body = &owner->module->functions[f];
    uint32_t result = body->parameter_count + i;
    if (escape_same_value(owner, op)) return escape_value_edge(owner, f, op->args[0], result);
    switch (op->op) {
    case XR_XIR_PHI:
        for (uint32_t a = 1; a < op->args[1]; a += 2)
            if (!escape_value_edge(owner, f, body->operands[op->args[0] + a], result)) return false;
        return true;
    case XR_XIR_FUNCTION_REF:
        if (op->immediate < 0 || (uint64_t)op->immediate >= owner->module->function_count) {
            owner->status = XR_XIR_BAD_STRUCTURE;
            return false;
        }
        for (uint32_t a = 0; a < op->args[1]; ++a)
            if (!escape_value_edge(owner, f, xr_xir_borrowed_binding(body, body->operands[op->args[0] + a]), result))
                return false;
        return true;
    default: return true;
    }
}

/* Why an argument of this parameter outlives the call, or NULL. */
static const char *escape_parameter_reason(const XirEscape *owner, const XrXirFunction *target, uint32_t ordinal) {
    if (ordinal >= target->parameter_count) return "an unknown parameter";
    if (xr_xir_type_is_cell(owner->module->types, target->parameters[ordinal])) return NULL;
    if (xr_xir_function_parameter_escaping(target, ordinal)) return "an escaping parameter";
    return xr_xir_type_holds_function(owner->module->types, target->parameters[ordinal]) ? NULL :
        "a generic or stored value parameter";
}

/* A default value goes to its parameter, and any other result to an unknown place. */
static const char *escape_result_reason(const XirEscape *owner, uint32_t f) {
    const XrXirDefaultTable *defaults = owner->module->defaults;
    if (!defaults || !xr_xir_type_holds_function(owner->module->types, owner->module->functions[f].result)) return "a return";
    for (uint32_t d = 0; d < defaults->count; ++d) {
        const XrXirDefaultBinding *binding = &defaults->records[d];
        if (binding->function == f) return escape_parameter_reason(owner, &owner->module->functions[binding->owner], binding->ordinal);
    }
    return "a return";
}

static const char *escape_argument_reason(XirEscape *owner, uint32_t f,
    const XrXirInstruction *op, uint32_t ordinal) {
    const XrXirFunction *body = &owner->module->functions[f];
    if (xr_xir_op_is_spawn(op->op) || op->op == XR_XIR_GENERATOR_NEW)
        return "a task or generator";
    if (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE ||
        op->op == XR_XIR_FUNCTION_REF) {
        if (op->immediate < 0 || (uint64_t)op->immediate >= owner->module->function_count) return "an unknown callee";
        const XrXirFunction *target = &owner->module->functions[op->immediate];
        if (owner->module->declarations &&
            ordinal < owner->module->declarations->functions[op->immediate].capture_count) return NULL;
        return escape_parameter_reason(owner, target, ordinal);
    }
    const XrXirTypeNode *signature = NULL;
    if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT)
        signature = xr_xir_callable_signature(owner->module->types, xr_xir_operand_type(body, (uint32_t)op->immediate));
    if (xr_xir_op_is_requirement(op->op)) {
        const XrXirInterfaceTable *table = owner->module->types ? owner->module->types->interfaces : NULL;
        if (!ordinal) return "an interface receiver";
        --ordinal;
        if (table && xr_xir_required_interface(op) < table->count &&
            xr_xir_required_member(op) < table->declarations[xr_xir_required_interface(op)].method_count)
            signature = xr_xir_callable_signature(owner->module->types,
                table->declarations[xr_xir_required_interface(op)].methods[xr_xir_required_member(op)].signature);
    }
    if (!signature || ordinal >= signature->parameter_count) return "an unknown callee";
    if (xr_xir_type_is_cell(owner->module->types, signature->parameters[ordinal].type)) return NULL;
    if (signature->parameters[ordinal].escaping) return "an escaping parameter";
    return xr_xir_type_holds_function(owner->module->types, signature->parameters[ordinal].type) ? NULL :
        "a generic or stored value parameter";
}

/* The object that an instruction gives to the method value it makes, or NULL. */
static const XrXirEscapeObject *escape_object(const XirEscape *owner, uint32_t f, uint32_t instruction) {
    const XrXirEscapeDeclaration *row = owner->declarations ? &owner->declarations[f] : NULL;
    uint32_t first = 0, end = row ? row->object_count : 0;
    while (first < end) {
        const uint32_t middle = first + (end - first) / 2;
        if (row->objects[middle].instruction < instruction) first = middle + 1;
        else end = middle;
    }
    return row && first < row->object_count && row->objects[first].instruction == instruction ? &row->objects[first] : NULL;
}

static bool escape_record_capture(XirEscape *owner, XirEscapeCapture capture) {
    if (owner->capture_count == owner->capture_capacity) {
        XirEscapeCapture *grown = xir_compile_array_grow(owner->memory, owner->captures,
            owner->capture_count, sizeof(*grown), &owner->capture_capacity, &owner->status);
        if (!grown) return false;
        owner->captures = grown;
    }
    owner->captures[owner->capture_count++] = capture;
    return true;
}

static bool escape_record_captures(XirEscape *owner, uint32_t f, uint32_t i, const XrXirInstruction *op) {
    if (op->op != XR_XIR_FUNCTION_REF) return true;
    const XrXirFunction *body = &owner->module->functions[f];
    if (owner->constructor_count == owner->constructor_capacity) {
        XirEscapeConstructor *grown = xir_compile_array_grow(owner->memory, owner->constructors,
            owner->constructor_count, sizeof(*grown), &owner->constructor_capacity, &owner->status);
        if (!grown) return false;
        owner->constructors = grown;
    }
    owner->constructors[owner->constructor_count++] = (XirEscapeConstructor){f, body->parameter_count + i};
    uint32_t result = owner->offsets[f] + body->parameter_count + i;
    const XrXirEscapeDeclaration *closure = owner->declarations ? &owner->declarations[op->immediate] : NULL;
    const XrXirEscapeObject *object = escape_object(owner, f, i);
    /* The function takes nothing along, so the value itself is what stays. */
    if (closure && closure->given && !escape_record_capture(owner,
        (XirEscapeCapture){result, result, XR_XIR_ESCAPE_CAPTURE_MOVED, closure->given})) return false;
    for (uint32_t a = 0; a < op->args[1] && escape_poll(owner); ++a) {
        uint32_t value = body->operands[op->args[0] + a];
        uint32_t source = escape_node(owner, f, xr_xir_borrowed_binding(body, value)), flags = 0;
        if (owner->status != XR_XIR_OK) return false;
        XrXirType type = xr_xir_operand_type(body, value);
        owner->status = xr_xir_compile_view_type_flags(owner->memory, owner->module->types, type, &flags);
        if (owner->status != XR_XIR_OK) return false;
        const uint8_t kind = object ? (a ? XR_XIR_ESCAPE_CAPTURE_FREE : object->capture) :
            closure && closure->captures ? closure->captures[a] : XR_XIR_ESCAPE_CAPTURE_FREE;
        if (!flags && kind == XR_XIR_ESCAPE_CAPTURE_FREE) continue;
        if (!escape_record_capture(owner, (XirEscapeCapture){source, result, kind,
            object ? object->name : closure && closure->names ? closure->names[a] : NULL})) return false;
    }
    return owner->status == XR_XIR_OK;
}

static const char *escape_parameter_label(const char *name, char label[100]) {
    size_t count = 0;
    while (count < 96 && name[count]) ++count;
    if (!name[count]) return name;
    while (count && xr_utf8_core_is_continuation((uint8_t)name[count])) --count;
    memcpy(label, name, count);
    memcpy(label + count, "...", 4);
    return label;
}

/* How many loops of its function stand around what makes a variable, plus one.
 * Zero stands for a capture, which every variable of the function comes after. */
static uint32_t escape_turns(const XirEscape *owner, uint32_t function, uint32_t value) {
    const uint32_t parameters = owner->functions[function].parameters;
    if (value < parameters) return 0;
    const uint32_t *turns = owner->declarations ? owner->declarations[function].turns : NULL;
    XR_DCHECK(turns && value < owner->functions[function].physical_values, "a function with a closure that ends with a turn has its loops counted");
    return turns ? turns[value - parameters] + 1 : 0;
}
/* The same for the variable of a `for` head at NODE. */
static uint32_t escape_turn_depth(const XirEscape *owner, uint32_t node) {
    uint32_t function = 0, end = owner->module->function_count;
    while (function < end) {
        const uint32_t middle = function + (end - function) / 2;
        if (owner->offsets[middle + 1] <= node) function = middle + 1;
        else end = middle;
    }
    return escape_turns(owner, function, node - owner->offsets[function]);
}

/* What a function value takes along of a value, as strictly as any of them. */
static const XirEscapeCapture *escape_captured(const XirEscape *owner, uint32_t origin) {
    const XirEscapeCapture *found = NULL;
    for (uint32_t c = 0; c < owner->capture_count; ++c) {
        const XirEscapeCapture *capture = &owner->captures[c];
        if (capture->source == origin && (!found || capture->kind > found->kind)) found = capture;
    }
    return found;
}

XR_FUNC uint32_t xr_xir_escape_capture_text(const XrXirTypes *types, XrXirType type, uint8_t capture,
    const char *name, const char *reason, char *text, size_t capacity) {
    const XrXirType held = xr_xir_type_is_cell(types, type) ? xr_xir_cell_element(types, type) : type;
    char label[100];
    const char *quote = name ? "`" : "", *used = name ? escape_parameter_label(name, label) : "a value";
    if (capture == XR_XIR_ESCAPE_CAPTURE_TURN) {
        const char *fixed = name && !strcmp(name, "index") ? "current" : "index";
        snprintf(text, capacity, "E0341: this function value uses %s%s%s, which the `for` changes after each turn, so it cannot "
            "escape through %s; write `const %s = %s` in the loop and let it use `%s`",
            quote, used, quote, reason, fixed, name ? used : "...", fixed);
        return XR_ERR_ANALYZE_LOOP_CAPTURE;
    }
    if (capture == XR_XIR_ESCAPE_CAPTURE_MOVED) {
        snprintf(text, capacity, "E0382: this function value uses %s%s%s, whose value is given away with `move`, so it cannot "
            "escape through %s; let it use a `copy`, or give a `copy` away", quote, used, quote, reason);
        return XR_ERR_ANALYZE_BORROW_CONFLICT;
    }
    if (capture == XR_XIR_ESCAPE_CAPTURE_ONCE) {
        const XrXirTypeNode *node = xr_xir_type_node(types, xr_xir_type_move_only(types, held));
        const XrXirLiteral declared = node ? types->nominals->declarations[node->nominal.declaration].name : (XrXirLiteral){"", 0};
        snprintf(text, capacity, "E0383: this function value uses %s%s%s, and %s%.*s%s, so it cannot escape through %s",
            quote, used, quote, node ? "a `" : "nothing says that its value can be copied",
            (int)(declared.length < 80 ? declared.length : 80), declared.bytes, node ? "` cannot be copied" : "", reason);
        return XR_ERR_ANALYZE_BORROW_ESCAPE;
    }
    const uint32_t bytes = xr_xir_type_inline_bytes(types, held);
    const bool large = bytes > XR_XIR_COPY_BYTES;
    const uint32_t code = large ? XR_ERR_ANALYZE_LARGE_COPY : XR_ERR_ANALYZE_BORROW_ESCAPE;
    char size[96] = "is only borrowed here";
    if (large) snprintf(size, sizeof(size), "takes %u bytes and is only borrowed here", bytes);
    snprintf(text, capacity, "E0%u: this function value uses %s%s%s %s, so it cannot escape through %s; let it use a `copy`",
        code, quote, used, name ? "`, which" : " that", size, reason);
    return code;
}

static XrXirStatus escape_reject_origin(XirEscape *owner, uint32_t f, uint32_t i,
    XirEscapeOrigin restricted, const char *reason, XrXirEscapeDiagnostic *diagnostic) {
    if (!reason || (!restricted.parameter && !restricted.borrowed && !restricted.turn)) return XR_XIR_OK;
    diagnostic->function = f;
    diagnostic->instruction = i;
    diagnostic->code = XR_ERR_ANALYZE_FUNCTION_ESCAPE;
    const uint32_t origin = (restricted.parameter ? restricted.parameter :
        restricted.turn ? restricted.turn : restricted.borrowed) - 1;
    uint32_t function = 0;
    while (function + 1 < owner->module->function_count && owner->offsets[function + 1] <= origin) ++function;
    const uint32_t parameter = origin - owner->offsets[function];
    const char *const *names = owner->declarations ? owner->declarations[function].names : NULL;
    const char *name = names && parameter < owner->functions[function].parameters ? names[parameter] : NULL;
    if (restricted.parameter) {
        char label[100];
        name = name ? escape_parameter_label(name, label) : "callback";
        const bool nullable = !xr_xir_callable_signature(owner->module->types, owner->nodes[origin].type);
        snprintf(diagnostic->message, sizeof(diagnostic->message), "E0398: parameter '%s' cannot escape through %s. "
            "Declare '%s: %sescaping fn(...)%s'", name, reason, name, nullable ? "(" : "", nullable ? ")?" : "");
        return XR_XIR_BAD_TYPE;
    }
    const XirEscapeCapture *captured = escape_captured(owner, origin);
    diagnostic->code = xr_xir_escape_capture_text(owner->module->types, owner->nodes[origin].type,
        captured ? captured->kind : XR_XIR_ESCAPE_CAPTURE_LENT, name ? name : captured ? captured->name : NULL,
        reason, diagnostic->message, sizeof(diagnostic->message));
    return XR_XIR_BAD_TYPE;
}

static XrXirStatus escape_use(XirEscape *owner, uint32_t f, uint32_t i,
    uint32_t value, uint32_t storage, const char *reason) {
    if (!reason) return XR_XIR_OK;
    if (owner->use_count == owner->use_capacity) {
        XirEscapeUse *grown = xir_compile_array_grow(owner->memory, owner->uses,
            owner->use_count, sizeof(*grown), &owner->use_capacity, &owner->status);
        if (!grown) return owner->status;
        owner->uses = grown;
    }
    owner->uses[owner->use_count++] = (XirEscapeUse){f, i, value, storage, reason,
        XIR_ESCAPE_FUNCTION_VALUE, XIR_STORAGE_BEFORE};
    return XR_XIR_OK;
}

/* Storing a Cell publishes the binding it refers to, not a function value. */
static XrXirStatus escape_stored_use(XirEscape *owner, uint32_t f, uint32_t i, uint32_t value, const char *reason) {
    const XrXirFunction *body = &owner->module->functions[f];
    bool cell = xr_xir_type_is_cell(owner->module->types, xr_xir_operand_type(body, value));
    XrXirStatus status = escape_use(owner, f, i, cell ? xr_xir_borrowed_binding(body, value) : value, UINT32_MAX, reason);
    if (status == XR_XIR_OK && reason && cell) owner->uses[owner->use_count - 1].kind = XIR_ESCAPE_CELL_PUBLICATION;
    return status;
}

static XrXirStatus escape_record_uses(XirEscape *owner, uint32_t f, uint32_t i, const XrXirInstruction *op) {
    const XrXirFunction *body = &owner->module->functions[f];
    switch (op->op) {
    case XR_XIR_RETURN: {
        if (body->result == XR_XIR_UNIT) return XR_XIR_OK;
        const char *reason = escape_result_reason(owner, f);
        XrXirStatus status = escape_use(owner, f, i, op->args[0], UINT32_MAX, reason);
        if (status == XR_XIR_OK && reason) owner->uses[owner->use_count - 1].point = XIR_STORAGE_NORMAL;
        return status;
    }
    case XR_XIR_GENERATOR_YIELD:
        return escape_use(owner, f, i, op->args[0], UINT32_MAX, "a task or generator");
    case XR_XIR_JSON_VALUE_INJECT: return escape_use(owner, f, i, op->args[0], UINT32_MAX, "JSON value storage");
    case XR_XIR_DATA_UNION_INJECT: return escape_use(owner, f, i, op->args[0], UINT32_MAX, "data-union storage");
    case XR_XIR_NULLABLE_SOME:
        return xr_xir_nullable_is_unit(owner->module->types, op->type) ||
            xr_xir_type_holds_function(owner->module->types, op->type) ? XR_XIR_OK :
            escape_use(owner, f, i, op->args[0], UINT32_MAX, "nullable storage");
    case XR_XIR_CHANNEL_TRY_SEND: case XR_XIR_CHANNEL_SEND: case XR_XIR_CHANNEL_SEND_TIMEOUT:
    case XR_XIR_CHANNEL_RECV_OR: {
        uint32_t channel = body->operands[op->args[0]];
        if (xr_xir_channel_element(owner->module->types, xr_xir_operand_type(body, channel)) == XR_XIR_UNIT) return XR_XIR_OK;
        return escape_use(owner, f, i, body->operands[op->args[0] + 1], UINT32_MAX,
            op->op == XR_XIR_CHANNEL_RECV_OR ? "a generic or stored value parameter" : "channel storage");
    }
    case XR_XIR_ARRAY_REPEAT: case XR_XIR_ARRAY_PUSH: case XR_XIR_CLASS_SET: case XR_XIR_STRUCT_SET: case XR_XIR_SET_ADD:
        return escape_use(owner, f, i, op->args[1], UINT32_MAX, "field or collection storage");
    case XR_XIR_PLACE_INIT: case XR_XIR_PLACE_WRITE: {
        const XrXirTypes *types = owner->module->types;
        if (xr_xir_stored_contents_operands(types, body, op) < 2) return XR_XIR_OK;
        const char *reason = op->op == XR_XIR_PLACE_INIT ? "module storage" : "a ref or stored place";
        XrXirLifetime lifetime = xr_xir_root_lifetime(types, body, xr_xir_path_root(body, op->args[0]));
        /* A module or an object keeps the value longer than any call. */
        if (lifetime == XR_XIR_LIFETIME_STATIC || lifetime == XR_XIR_LIFETIME_LONG)
            return escape_use(owner, f, i, op->args[1], UINT32_MAX, reason);
        if (xr_xir_place_kind(body, op->args[0]) == XR_XIR_PLACE_LOCAL &&
            body->instructions[op->args[0] - body->parameter_count].op == XR_XIR_LOCAL_UNINIT) return XR_XIR_OK;
        /* A binding keeps it as long as the binding itself is kept. */
        uint32_t storage = escape_node(owner, f, op->args[0]);
        if (owner->status != XR_XIR_OK) return owner->status;
        return escape_use(owner, f, i, op->args[1], storage, reason);
    }
    default: break;
    }
    bool call = op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE || op->op == XR_XIR_CALL_INDIRECT ||
        op->op == XR_XIR_INVOKE_INDIRECT || xr_xir_op_is_requirement(op->op) ||
        op->op == XR_XIR_FUNCTION_REF ||
        xr_xir_op_is_spawn(op->op) || op->op == XR_XIR_GENERATOR_NEW;
    bool store = op->op == XR_XIR_ARRAY_NEW || op->op == XR_XIR_ARRAY_SET || op->op == XR_XIR_MAP_NEW || op->op == XR_XIR_MAP_LITERAL ||
        op->op == XR_XIR_MAP_SET || op->op == XR_XIR_SET_NEW || op->op == XR_XIR_STRUCT_NEW ||
        op->op == XR_XIR_CLASS_NEW || op->op == XR_XIR_TUPLE_NEW || op->op == XR_XIR_ENUM_NEW;
    if (!call && !store) return XR_XIR_OK;
    for (uint32_t a = 0; a < op->args[1]; ++a) {
        if (!escape_poll(owner)) return owner->status;
        if (xr_xir_op_is_scoped_spawn(op->op) && !a) continue;
        const char *reason = call ? escape_argument_reason(owner, f, op, a) : "aggregate or collection storage";
        bool stores = xr_xir_op_is_spawn(op->op) || op->op == XR_XIR_GENERATOR_NEW;
        uint32_t value = body->operands[op->args[0] + a];
        XrXirStatus status = stores ? escape_stored_use(owner, f, i, value, reason) :
            escape_use(owner, f, i, value, UINT32_MAX, reason);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

XR_FUNC void xr_xir_escape_builder_free(XrXirEscapeBuilder *builder) {
    if (!builder) return;
    escape_points_free(builder);
    if (builder->declarations) for (uint32_t f = 0; f < builder->module.function_count; ++f) {
        XrXirEscapeDeclaration row = builder->declarations[f];
        for (uint32_t o = 0; row.objects && o < row.object_count; ++o)
            xr_compile_resources_free((void *)row.objects[o].name);
        xr_compile_resources_free((void *)row.objects);
        if (row.names) for (uint32_t p = 0; p < builder->module.functions[f].parameter_count; ++p)
            xr_compile_resources_free((void *)row.names[p]);
        xr_compile_resources_free((void *)row.names);
        xr_compile_resources_free((void *)row.captures);
        xr_compile_resources_free((void *)row.turns);
        xr_compile_resources_free((void *)row.given);
    }
    xr_compile_resources_free(builder->declarations);
    xr_compile_resources_free(builder->observed);
    xr_compile_resources_free(builder->observations);
    xr_compile_resources_free(builder->graph.nodes);
    xr_compile_resources_free(builder->graph.functions);
    xr_compile_resources_free(builder->graph.edges);
    xr_compile_resources_free(builder->graph.offsets);
    xr_compile_resources_free(builder->graph.uses);
    xr_compile_resources_free(builder->graph.captures);
    xr_compile_resources_free(builder->graph.constructors);
    xr_compile_resources_free(builder);
}

/* A copy of a spelling that the builder owns. */
static char *escape_text_copy(XirEscape *owner, const char *input) {
    size_t length = 0;
    owner->status = xir_receive_strlen(owner->control, input, &length);
    char *text = owner->status == XR_XIR_OK ? xir_compile_alloc(owner->memory, length + 1, &owner->status) : NULL;
    if (text) owner->status = xir_receive_copy(owner->control, text, input, length + 1);
    return text;
}

static bool escape_objects_copy(XirEscape *owner, const XrXirEscapeDeclaration *input, XrXirEscapeDeclaration *output) {
    if (!input->object_count) return true;
    XrXirEscapeObject *objects = xir_compile_calloc(owner->memory, input->object_count, sizeof(*objects), &owner->status);
    if (!objects) return false;
    output->objects = objects;
    output->object_count = input->object_count;
    for (uint32_t o = 0; o < input->object_count && escape_poll(owner); ++o) {
        const XrXirEscapeObject row = input->objects[o];
        if (o && row.instruction <= objects[o - 1].instruction) owner->status = XR_XIR_BAD_STRUCTURE;
        objects[o] = (XrXirEscapeObject){.instruction = row.instruction, .capture = row.capture};
        if (row.name && owner->status == XR_XIR_OK) objects[o].name = escape_text_copy(owner, row.name);
    }
    return owner->status == XR_XIR_OK;
}

static bool escape_declaration_copy(XrXirEscapeBuilder *builder, const XrXirEscapeDeclaration *input) {
    XirEscape *owner = &builder->graph;
    uint32_t count = builder->module.function_count;
    builder->declarations = count ? xir_compile_calloc(owner->memory, count,
        sizeof(*builder->declarations), &owner->status) : NULL;
    if (count && !builder->declarations) return false;
    owner->declarations = builder->declarations;
    for (uint32_t f = 0; f < count && escape_poll(owner); ++f) {
        const uint32_t physical = builder->module.functions[f].parameter_count;
        if (!escape_objects_copy(owner, &input[f], &builder->declarations[f])) break;
        if (input[f].captures && physical) {
            uint8_t *captures = xir_compile_calloc(owner->memory, physical, sizeof(*captures), &owner->status);
            if (!captures) break;
            builder->declarations[f].captures = captures;
            owner->status = xir_receive_copy(owner->control, captures, input[f].captures, physical * sizeof(*captures));
            if (owner->status != XR_XIR_OK) break;
        }
        if (input[f].given && !(builder->declarations[f].given = escape_text_copy(owner, input[f].given))) break;
        const uint32_t instructions = builder->module.functions[f].instruction_count;
        if (input[f].turns && instructions) {
            uint32_t *turns = xir_compile_calloc(owner->memory, instructions, sizeof(*turns), &owner->status);
            if (!turns) break;
            builder->declarations[f].turns = turns;
            owner->status = xir_receive_copy(owner->control, turns, input[f].turns, instructions * sizeof(*turns));
            if (owner->status != XR_XIR_OK) break;
        }
        if (!input[f].names || !physical) continue;
        const char **names = xir_compile_calloc(owner->memory, physical, sizeof(*names), &owner->status);
        if (!names) break;
        builder->declarations[f].names = names;
        for (uint32_t p = 0; p < physical && escape_poll(owner); ++p)
            if (input[f].names[p]) names[p] = escape_text_copy(owner, input[f].names[p]);
    }
    return owner->status == XR_XIR_OK;
}

XR_FUNC XrXirStatus xr_xir_escape_builder_new(const XrXirCompileContext *memory, const XrXirModule *module,
    const XrXirEscapeDeclaration *declarations, XrCompileRequestControl *control, XrXirEscapeBuilder **output) {
    if (!xir_compile_context_valid(memory) || !module || !output || *output ||
        (module->function_count && !module->functions)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = XR_XIR_OK;
    XrXirEscapeBuilder *builder = xir_compile_calloc(memory, 1, sizeof(*builder), &status);
    if (!builder) return status;
    builder->memory = *memory; builder->module = *module;
    if (module->declarations) {
        builder->identities = *module->declarations;
        builder->module.declarations = &builder->identities;
    }
    XirEscape *owner = &builder->graph;
    *owner = (XirEscape){.memory = &builder->memory, .module = &builder->module,
        .control = control, .status = XR_XIR_OK};
    if (declarations) escape_declaration_copy(builder, declarations);
    if (owner->status == XR_XIR_OK) {
        builder->observed = module->function_count ? xir_compile_calloc(memory, module->function_count,
            sizeof(*builder->observed), &owner->status) : NULL;
        if (owner->status == XR_XIR_OK) escape_prepare(owner);
    }
    status = owner->status;
    if (status != XR_XIR_OK) {xr_xir_escape_builder_free(builder); return status;}
    *output = builder;
    return XR_XIR_OK;
}

static bool escape_observation(XrXirEscapeBuilder *builder, uint32_t f, uint32_t i,
    uint32_t value, XirStoragePointKind point) {
    XirEscape *owner = &builder->graph;
    if (value >= owner->functions[f].physical_values) {owner->status = XR_XIR_BAD_STRUCTURE; return false;}
    if (xr_xir_place_kind(&owner->module->functions[f], value) != XR_XIR_PLACE_NONE) return true;
    XrXirType type = owner->nodes[owner->offsets[f] + value].type;
    if (!xr_xir_type_holds_function(owner->module->types, type)) return true;
    for (uint32_t n = builder->observation_count; n; --n) {
        XirEscapeObservation row = builder->observations[n - 1];
        if (row.function != f || row.instruction != i) break;
        if (row.value == value && row.point == point) return true;
    }
    if (builder->observation_count == builder->observation_capacity) {
        XirEscapeObservation *grown = xir_compile_array_grow(owner->memory, builder->observations,
            builder->observation_count, sizeof(*grown), &builder->observation_capacity, &owner->status);
        if (!grown) return false;
        builder->observations = grown;
    }
    builder->observations[builder->observation_count++] = (XirEscapeObservation){f, i, value, point};
    return true;
}

static bool escape_observe_points(XrXirEscapeBuilder *builder, uint32_t f, uint32_t i,
    const XrXirInstruction *op, uint32_t use_first) {
    XirEscape *owner = &builder->graph;
    for (uint32_t u = use_first; u < owner->use_count; ++u)
        if (owner->uses[u].kind == XIR_ESCAPE_FUNCTION_VALUE &&
            !escape_observation(builder, f, i, owner->uses[u].value, owner->uses[u].point)) return false;
    if (op->op == XR_XIR_FUNCTION_WEAKEN &&
        !escape_observation(builder, f, i, op->args[0], XIR_STORAGE_BEFORE)) return false;
    if ((op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) &&
        !escape_observation(builder, f, i, (uint32_t)op->immediate, XIR_STORAGE_BEFORE)) return false;
    bool call = xr_xir_op_references_function(op->op) || op->op == XR_XIR_CALL_INDIRECT ||
        op->op == XR_XIR_INVOKE_INDIRECT || xr_xir_op_is_requirement(op->op);
    if (call) for (uint32_t p = 0; p < op->args[1]; ++p)
        if (!escape_observation(builder, f, i, owner->module->functions[f].operands[op->args[0] + p],
            XIR_STORAGE_BEFORE)) return false;
    return true;
}

XR_FUNC XrXirStatus xr_xir_escape_builder_observe(XrXirEscapeBuilder *builder,
    uint32_t function, uint32_t instruction, const XrXirInstruction *op) {
    if (!builder || builder->finished || builder->point_preparation || !op || function >= builder->module.function_count ||
        instruction >= builder->module.functions[function].instruction_count ||
        op != &builder->module.functions[function].instructions[instruction] ||
        instruction != builder->observed[function]) return XR_XIR_BAD_STRUCTURE;
    XirEscape *owner = &builder->graph;
    if (!escape_poll(owner)) return owner->status;
    ++builder->observed[function];
    uint32_t use_first = owner->use_count;
    XirEscapeNode *node = &owner->nodes[owner->offsets[function] + owner->functions[function].parameters + instruction];
    node->type = op->type;
    node->binding = xr_xir_place_is_binding(xr_xir_place_op_kind(op->op));
    if (escape_alias(owner, function, instruction, op) && escape_record_captures(owner, function, instruction, op))
        owner->status = escape_record_uses(owner, function, instruction, op);
    if (owner->status == XR_XIR_OK) escape_observe_points(builder, function, instruction, op, use_first);
    return owner->status;
}

#include "xxir_escape_terms.inc.c"
