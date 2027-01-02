/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_module_interface.c - Fingerprint a closed subset of Source interfaces
 *
 * KEY CONCEPT: The program tree supplies the complete export inventory. The
 * Checked owner supplies the admitted signatures and their observable effects.
 */
#include "xxir_module_interface.h"
#include "xxir_construction.h"
#include "xxir_drain.h"
#include "xxir_prelude_source_internal.h"
#include "xxir_type_selection.h"
#include "../types/xty_comparison.h"
#include "../types/xcompile_memory.h"
#include "xxir_effect_module_export_internal.h"
#include "xxir_internal.h"
#include "../types/xty_class_hierarchy_internal.h"
#include "../types/xty_receive_control.h"
#include "../types/xty_pool.h"
#include "../types/xty_view_internal.h"
#include "xxir_value.h"
#include "base/xsha256.h"
#include "shared/xr_param_mode.h"
#include "shared/xr_source_words.h"
#include "hir/xhir_tree.h"
#include "module/xmodule_graph.h"
#include "toolchain/xcompiler_session.h"
#include <stdlib.h>
#include <string.h>

typedef struct InterfaceType {
    union {
        XrFingerprint digest;
        struct { uint32_t parent, next, previous, order, low; } pending;
    };
    enum { INTERFACE_UNSEEN, INTERFACE_VISITING, INTERFACE_NAMED, INTERFACE_READY } state;
} InterfaceType;

typedef struct ModuleInterface {
    const XrHirTreeView *tree;
    const struct SourceContext *source;
    bool exports_nominals;
    const XrXirArtifact *checked;
    const XrXirDeclarations *declarations;
    XrCompileRequestControl *control;
    InterfaceType *types;
    uint8_t *view_flags;
    XirDrains drains;
    uint32_t next_default;
    uint32_t progress;
} ModuleInterface;

static XrXirStatus interface_step(ModuleInterface *context) {
    return xir_receive_step(context->control, &context->progress);
}

static void interface_integer(XrSHA256Context *hash, uint32_t value) {
    const uint8_t bytes[] = {(uint8_t)value, (uint8_t)(value >> 8),
        (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    xr_sha256_update(hash, bytes, sizeof(bytes));
}

static void interface_text(XrSHA256Context *hash, const char *bytes, uint32_t length) {
    interface_integer(hash, length);
    if (length) xr_sha256_update(hash, (const uint8_t *)bytes, length);
}

static int interface_digest_compare(const void *left, const void *right) {
    const XrFingerprint *a = left;
    const XrFingerprint *b = right;
    return memcmp(a->bytes, b->bytes, sizeof(a->bytes));
}

static XrXirStatus interface_set(ModuleInterface *context, XrSHA256Context *hash, XrFingerprint *entries, uint32_t count) {
    interface_integer(hash, count);
    if (count > 1) qsort(entries, count, sizeof(*entries), interface_digest_compare);
    for (uint32_t i = 0; i < count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        xr_sha256_update(hash, entries[i].bytes, sizeof(entries[i].bytes));
    }
    return XR_XIR_OK;
}

/* The payload of an erased Error and the backing storage of a string
 * are private to the implementation. Each has one built-in type. */
static bool interface_builtin(XrXirType type) {
    return type == XR_XIR_ERROR || type == XR_XIR_STRING || type == XR_XIR_BOOL || type == XR_XIR_RUNE ||
        xr_xir_type_is_number(type);
}

/* A ref parameter names the value in the caller's Cell. A callable in
 * that Cell would also need a contract for its changing contents. */
static bool interface_parameter_type(const XrXirTypes *types, uint32_t mode, XrXirType *type) {
    if (mode != XR_PARAM_REF) return true;
    *type = xr_xir_cell_element(types, *type);
    return *type != XR_XIR_UNIT && !xr_xir_held_signature(types, *type);
}

/* These views state access by kind. Only ordinary direct parameters can
 * use them without a separate loan or a returned origin. */
static bool interface_input_only(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && (node->kind == XR_XIR_TYPE_PTR || node->kind == XR_XIR_TYPE_MUT_PTR ||
        node->kind == XR_XIR_TYPE_MUT_SLICE);
}

static void interface_nominal_name(XrSHA256Context *hash, const XrXirNominalDeclaration *record) {
    interface_text(hash, record->module.bytes, record->module.length);
    interface_text(hash, record->name.bytes, record->name.length);
    interface_integer(hash, record->kind);
}

/* A recursive group names its own declarations. Neither a pool index nor
 * an unfinished structural digest can be a reference to a declaration. */
static bool interface_type(const ModuleInterface *context, XrSHA256Context *hash, XrXirType type,
    bool direct_input) {
    if (interface_builtin(type) || type == XR_XIR_UNIT || type == XR_XIR_NEVER) {
        interface_integer(hash, 0);
        interface_integer(hash, type);
        return true;
    }
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    const XrXirTypes *types = context->checked->module.types;
    if (!context->types || index >= types->count || (!direct_input && interface_input_only(types, type))) return false;
    if (context->types[index].state == INTERFACE_NAMED) {
        interface_integer(hash, 2);
        interface_nominal_name(hash, &types->nominals->declarations[types->nodes[index].nominal.declaration]);
        return true;
    }
    if (context->types[index].state != INTERFACE_READY) return false;
    const XrFingerprint *digest = &context->types[index].digest;
    interface_integer(hash, 1);
    xr_sha256_update(hash, digest->bytes, sizeof(digest->bytes));
    return true;
}

static bool interface_component(const ModuleInterface *context, XrSHA256Context *hash, XrXirType type) {
    return interface_type(context, hash, type, false);
}

static const XrHirNode *interface_child(const XrHirTreeView *tree, const XrHirNode *node, uint32_t index) {
    const XrHirId child = index < node->count ? tree->links[node->first + index] : 0;
    return child ? &tree->nodes[child - 1] : NULL;
}

static XrXirStatus interface_project_nominal(ModuleInterface *context, XrSHA256Context *hash,
    const XrXirTypeNode *node) {
    const XrXirNominalTable *table = context->checked->module.types->nominals;
    const uint32_t d = node->nominal.declaration;
    const XrXirNominalDeclaration *record = &table->declarations[d];
    XirInterfaceNominal origin = xir_source_interface_nominal(context->source, d);
    if (!origin.simple) return XR_XIR_UNSUPPORTED;
    if (!origin.node || origin.module >= context->declarations->module_count ||
        xr_xir_type_node(context->checked->module.types, origin.type) != node) return XR_XIR_BAD_STRUCTURE;
    interface_nominal_name(hash, record);
    interface_integer(hash, record->flags);
    const XrHirDefinition *owner = &context->tree->definitions[origin.node->data - 1];
    /* Stringable is the only admitted implementation. A method of the
     * same name by itself does not grant this conformance. */
    interface_integer(hash, context->tree->signatures[owner->signature - 1].interfaces != 0);
    if (record->kind == XR_XIR_NOMINAL_STRUCT) {
        const XrXirConstructionRow *init = xr_xir_compile_construction_row(context->checked->construction, d);
        if (!init || init->field_count != record->field_count ||
            (init->field_count && !init->field_initializers)) return XR_XIR_BAD_STRUCTURE;
        if (!!(owner->flags & XR_HIR_DEF_DERIVES_JSON) != !!(record->flags & XR_XIR_NOMINAL_DERIVE_JSON))
            return XR_XIR_BAD_STRUCTURE;
        interface_integer(hash, init->default_initializer != 0);
        interface_integer(hash, record->field_count);
        /* Private fields still contribute storage, copying and sending
         * obligations. Their visibility grants no construction rights. */
        for (uint32_t i = 0; i < record->field_count; ++i) {
            XrXirStatus status = interface_step(context);
            if (status != XR_XIR_OK) return status;
            const XrXirNominalField *field = &record->fields[i];
            if (field->flags & ~(XR_XIR_FIELD_PRIVATE | XR_XIR_FIELD_PROTECTED | XR_XIR_FIELD_MUTABLE))
                return XR_XIR_UNSUPPORTED;
            const XrHirNode *member = interface_child(context->tree, origin.node, i);
            const uint32_t helper = init->field_initializers[i];
            if (!member || member->kind != XR_HIR_NODE_MEMBER ||
                !!interface_child(context->tree, member, 0) != !!helper) return XR_XIR_BAD_STRUCTURE;
            if (helper && xir_source_interface_field(context->source, d, helper - 1) != member)
                return XR_XIR_BAD_STRUCTURE;
            interface_text(hash, field->name.bytes, field->name.length);
            interface_integer(hash, field->flags);
            if (!interface_component(context, hash, field->type)) return XR_XIR_UNSUPPORTED;
        }
        return XR_XIR_OK;
    }
    /* Tag ordinals and payload positions are observable. Delimit each
     * variant even when two variants use identical field names. */
    interface_integer(hash, record->variant_count);
    uint32_t next = 0;
    for (uint32_t i = 0; i < record->variant_count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        const XrXirNominalVariant *variant = &record->variants[i];
        if (variant->field_begin != next || variant->field_count > record->field_count - next)
            return XR_XIR_BAD_STRUCTURE;
        interface_text(hash, variant->name.bytes, variant->name.length);
        interface_integer(hash, variant->field_count);
        for (uint32_t j = 0; j < variant->field_count; ++j) {
            status = interface_step(context);
            if (status != XR_XIR_OK) return status;
            const XrXirNominalField *field = &record->fields[next++];
            if (field->flags) return XR_XIR_UNSUPPORTED;
            interface_text(hash, field->name.bytes, field->name.length);
            if (!interface_component(context, hash, field->type)) return XR_XIR_UNSUPPORTED;
        }
    }
    if (next != record->field_count) return XR_XIR_BAD_STRUCTURE;
    return XR_XIR_OK;
}

static XrXirStatus interface_project_type(ModuleInterface *context, const XrXirTypeNode *node,
    InterfaceType *row) {
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    interface_integer(&hash, node->kind);
    switch (node->kind) {
    case XR_XIR_TYPE_NOMINAL: {
        XrXirStatus status = interface_project_nominal(context, &hash, node);
        if (status != XR_XIR_OK) return status;
        break;
    }
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_SET:
    case XR_XIR_TYPE_SLICE:
    case XR_XIR_TYPE_SENDER: case XR_XIR_TYPE_RECEIVER: case XR_XIR_TYPE_ATOMIC:
    case XR_XIR_TYPE_FIXED_ARRAY: case XR_XIR_TYPE_MAP:
        if (node->kind == XR_XIR_TYPE_FIXED_ARRAY) interface_integer(&hash, node->parameter_count);
        if (!interface_component(context, &hash, node->element)) return XR_XIR_UNSUPPORTED;
        if (node->kind == XR_XIR_TYPE_MAP && !interface_component(context, &hash, node->result)) return XR_XIR_UNSUPPORTED;
        break;
    case XR_XIR_TYPE_PTR: case XR_XIR_TYPE_MUT_PTR:
        if (node->element != XR_XIR_U8 || !interface_component(context, &hash, node->element)) return XR_XIR_UNSUPPORTED;
        break;
    case XR_XIR_TYPE_MUT_SLICE:
        if (!xr_xir_unsigned_window_element(node->element) || !interface_component(context, &hash, node->element))
            return XR_XIR_UNSUPPORTED;
        break;
    case XR_XIR_TYPE_ITERATOR: case XR_XIR_TYPE_TASK:
        /* A Thread shares the Task representation. Its public operations
         * differ even when both carry the same value and never throw. */
        if (!interface_component(context, &hash, node->result) || !interface_component(context, &hash, node->element))
            return XR_XIR_UNSUPPORTED;
        if (node->kind == XR_XIR_TYPE_TASK) interface_integer(&hash, node->flags);
        break;
    case XR_XIR_TYPE_UNION: case XR_XIR_TYPE_DATA_UNION: {
        /* Checked removes duplicate members and orders them by pool identity.
         * Across checks only the set of structural identities is stable. */
        XrXirStatus status = XR_XIR_OK;
        XrFingerprint *members = xir_compile_calloc(&context->checked->context,
            node->parameter_count, sizeof(*members), &status);
        if (!members) return status;
        uint32_t count = 0;
        for (; count < node->parameter_count; ++count) {
            status = interface_step(context);
            if (status != XR_XIR_OK) break;
            XrSHA256Context member;
            xr_sha256_init(&member);
            if (!interface_component(context, &member, node->parameters[count].type)) break;
            xr_sha256_final(&member, members[count].bytes);
        }
        if (count == node->parameter_count) status = interface_set(context, &hash, members, count);
        xr_compile_resources_free(members);
        if (status != XR_XIR_OK) return status;
        if (count != node->parameter_count) return XR_XIR_UNSUPPORTED;
        break;
    }
    case XR_XIR_TYPE_CALLABLE: case XR_XIR_TYPE_TUPLE:
        if (node->kind == XR_XIR_TYPE_CALLABLE) {
            if (!interface_component(context, &hash, node->element) || node->flags & ~(XR_XIR_CALLABLE_WAIT |
                XR_XIR_CALLABLE_SENDABLE | XR_XIR_CALLABLE_REST | XR_XIR_CALLABLE_THREAD)) return XR_XIR_UNSUPPORTED;
            /* A returned view needs a lender contract, including when a
             * callback returns it inside a tuple or optional. */
            if (view_flags_at(context->checked->module.types, context->view_flags, node->result)) return XR_XIR_UNSUPPORTED;
            interface_integer(&hash, node->flags);
            if (!interface_component(context, &hash, node->result)) return XR_XIR_UNSUPPORTED;
        }
        interface_integer(&hash, node->parameter_count);
        for (uint32_t p = 0; p < node->parameter_count; ++p) {
            XrXirStatus status = interface_step(context);
            if (status != XR_XIR_OK) return status;
            const XrXirCallableParameter *parameter = &node->parameters[p];
            XrXirType type = parameter->type;
            if (node->kind == XR_XIR_TYPE_CALLABLE) {
                if (!interface_parameter_type(context->checked->module.types, parameter->mode, &type)) return XR_XIR_UNSUPPORTED;
                interface_integer(&hash, parameter->mode);
                interface_integer(&hash, parameter->escaping);
            }
            if (!interface_component(context, &hash, type)) return XR_XIR_UNSUPPORTED;
        }
        break;
    default: return XR_XIR_UNSUPPORTED;
    }
    xr_sha256_final(&hash, row->digest.bytes);
    if (row->state != INTERFACE_NAMED) row->state = INTERFACE_READY;
    return XR_XIR_OK;
}

static int interface_index_compare(const void *left, const void *right) {
    const uint32_t a = *(const uint32_t *)left, b = *(const uint32_t *)right;
    return (a > b) - (a < b);
}

/* Once references to this group's named declarations stop at the name,
 * the remaining structural dependencies precede their users in the checked
 * type pool. Hash complete declaration bodies as a set, so neither the DFS
 * entry nor the order of independent declarations affects any member. */
static XrXirStatus interface_recursive_group(ModuleInterface *context, uint32_t top, uint32_t count) {
    const XrXirTypes *types = context->checked->module.types;
    XrXirStatus status = XR_XIR_OK;
    uint32_t *members = xir_compile_calloc(&context->checked->context, count, sizeof(*members), &status);
    if (!members) return status;
    uint32_t names = 0;
    for (uint32_t i = 0; i < count; ++i) {
        status = interface_step(context);
        if (status != XR_XIR_OK) break;
        members[i] = top;
        InterfaceType *row = &context->types[top];
        if (types->nodes[top].kind == XR_XIR_TYPE_NOMINAL) {
            row->state = INTERFACE_NAMED;
            ++names;
        }
        top = row->pending.previous;
    }
    XrFingerprint *declarations = NULL;
    if (status == XR_XIR_OK && !names) status = XR_XIR_BAD_STRUCTURE;
    if (status == XR_XIR_OK) {
        declarations = xir_compile_calloc(&context->checked->context, names, sizeof(*declarations), &status);
        if (declarations) qsort(members, count, sizeof(*members), interface_index_compare);
    }
    uint32_t written = 0;
    for (int named = 0; named < 2; ++named) {
        for (uint32_t i = 0; status == XR_XIR_OK && i < count; ++i) {
            status = interface_step(context);
            InterfaceType *row = &context->types[members[i]];
            if (status != XR_XIR_OK) break;
            if ((row->state == INTERFACE_NAMED) != named) continue;
            status = interface_project_type(context, &types->nodes[members[i]], row);
            if (status == XR_XIR_OK && named) declarations[written++] = row->digest;
        }
    }
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    if (status == XR_XIR_OK) status = interface_set(context, &hash, declarations, written);
    XrFingerprint group;
    if (status == XR_XIR_OK) xr_sha256_final(&hash, group.bytes);
    for (uint32_t i = 0; status == XR_XIR_OK && i < count; ++i) {
        status = interface_step(context);
        if (status != XR_XIR_OK) break;
        InterfaceType *row = &context->types[members[i]];
        xr_sha256_init(&hash);
        interface_integer(&hash, UINT32_MAX); /* distinct from every type kind */
        xr_sha256_update(&hash, group.bytes, sizeof(group.bytes));
        xr_sha256_update(&hash, row->digest.bytes, sizeof(row->digest.bytes));
        xr_sha256_final(&hash, row->digest.bytes);
        row->state = INTERFACE_READY;
    }
    xr_compile_resources_free(declarations);
    xr_compile_resources_free(members);
    return status;
}

/* Iterative Tarjan search only follows public signatures. The return path
 * and live component stack share the storage of the unfinished digests. */
static XrXirStatus interface_resolve_type(ModuleInterface *context, uint32_t index) {
    const XrXirTypes *types = context->checked->module.types;
    if (context->types[index].state == INTERFACE_READY) return XR_XIR_OK;
    context->types[index].pending.parent = UINT32_MAX;
    uint32_t top = UINT32_MAX, depth = 0;
    while (index != UINT32_MAX) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        InterfaceType *row = &context->types[index];
        const XrXirTypeNode *node = &types->nodes[index];
        if (row->state == INTERFACE_UNSEEN) {
            row->state = INTERFACE_VISITING;
            row->pending.previous = top;
            top = index;
            row->pending.order = row->pending.low = depth++;
        }
        uint32_t next = row->pending.next;
        XrXirType child = XR_XIR_UNIT;
        bool more;
        if (node->kind == XR_XIR_TYPE_NOMINAL) {
            const XrXirNominalTable *table = types->nominals;
            uint32_t d = node->nominal.declaration;
            if (!table || !table->declarations || d >= table->count) return XR_XIR_BAD_STRUCTURE;
            const XrXirNominalDeclaration *record = &table->declarations[d];
            if (!next) {
                uint32_t allowed = XR_XIR_NOMINAL_MOVE_ONLY | XR_XIR_NOMINAL_COMPARISONS;
                if (record->kind == XR_XIR_NOMINAL_STRUCT)
                    allowed |= XR_XIR_NOMINAL_MODULE_LITERAL | XR_XIR_NOMINAL_ALIGN_MASK | XR_XIR_NOMINAL_DERIVE_JSON;
                else if (record->kind != XR_XIR_NOMINAL_ENUM) return XR_XIR_UNSUPPORTED;
                if (!record->exported || record->parameter_count || record->native.native_id || record->flags & ~allowed)
                    return XR_XIR_UNSUPPORTED;
            }
            more = next < record->field_count;
            if (more) child = record->fields[next].type;
        } else if (next == 0) {
            more = true;
            child = node->element;
        } else if (next == 1) {
            more = true;
            child = node->result;
        } else {
            more = next - 2 < xr_xir_type_parameter_slots(node);
            if (more) {
                const XrXirCallableParameter *parameter = &node->parameters[next - 2];
                child = parameter->type;
                if (node->kind == XR_XIR_TYPE_CALLABLE && !interface_parameter_type(types, parameter->mode, &child))
                    return XR_XIR_UNSUPPORTED;
            }
        }
        if (!more) {
            uint32_t parent = row->pending.parent;
            if (row->pending.low == row->pending.order) {
                uint32_t count = depth - row->pending.order;
                uint32_t previous = row->pending.previous;
                status = count == 1 ? interface_project_type(context, node, row) :
                    interface_recursive_group(context, top, count);
                if (status != XR_XIR_OK) return status;
                top = previous;
                depth -= count;
            } else if (row->pending.low < context->types[parent].pending.low)
                context->types[parent].pending.low = row->pending.low;
            index = parent;
            continue;
        }
        if (next == UINT32_MAX) return XR_XIR_OVERFLOW;
        ++row->pending.next;
        uint32_t target = (uint32_t)child - XR_XIR_CONSTRUCTED_TYPE_BASE;
        if (target >= types->count || context->types[target].state == INTERFACE_READY) continue;
        if (context->types[target].state == INTERFACE_VISITING) {
            if (context->types[target].pending.order < row->pending.low)
                row->pending.low = context->types[target].pending.order;
            continue;
        }
        context->types[target].pending.parent = index;
        index = target;
    }
    return XR_XIR_OK;
}

static XrXirStatus interface_signature_type(ModuleInterface *context, XrSHA256Context *hash,
    XrXirType type, bool result) {
    if (!result && type == XR_XIR_UNIT) return XR_XIR_UNSUPPORTED;
    const XrXirTypes *types = context->checked->module.types;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (node) {
        uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
        if (!context->types) {
            XrXirStatus status = XR_XIR_OK;
            context->types = xir_compile_calloc(&context->checked->context, types->count, sizeof(*context->types), &status);
            if (!context->types) return status;
            status = xir_compile_view_flags_new(&context->checked->context, types, &context->view_flags);
            if (status != XR_XIR_OK) return status;
        }
        if (result && node->kind != XR_XIR_TYPE_SLICE && view_flags_at(types, context->view_flags, type))
            return XR_XIR_UNSUPPORTED;
        XrXirStatus status = interface_resolve_type(context, index);
        if (status != XR_XIR_OK) return status;
    }
    return interface_type(context, hash, type, !result) ? XR_XIR_OK : XR_XIR_UNSUPPORTED;
}

static bool interface_exported(const XrHirTreeView *tree, const XrHirNode *node) {
    if (node->kind == XR_HIR_NODE_DESTRUCTURE) {
        for (uint32_t i = 1; i < node->count; ++i) {
            const XrHirNode *part = interface_child(tree, node, i);
            if (part && interface_exported(tree, part)) return true;
        }
        return false;
    }
    return (node->kind == XR_HIR_NODE_FUNCTION || node->kind == XR_HIR_NODE_TYPE || node->kind == XR_HIR_NODE_BIND) &&
        tree->definitions[node->data - 1].flags & XR_HIR_DEF_EXPORTED;
}

/* `@strict` checks the body that it stands on. What another module can learn is
 * in the effects and in the promises of the function already. */
static bool interface_attributes_supported(const XrHirTreeView *tree, const XrHirSignature *signature) {
    for (uint32_t i = 0; i < signature->attribute_count; ++i) {
        const XrHirAttribute *attribute = &tree->attributes[signature->first_attribute + i];
        if (attribute->kind == ATTR_STRICT) continue;
        if (attribute->kind != ATTR_BY_TYPE || attribute->text || attribute->types) return false;
    }
    return true;
}

static XrXirStatus interface_declared_function(ModuleInterface *context, const XrHirNode *node) {
    if (node->kind != XR_HIR_NODE_FUNCTION) return XR_XIR_UNSUPPORTED;
    const XrHirTreeView *tree = context->tree;
    const XrHirDefinition *function = &tree->definitions[node->data - 1];
    const XrHirSignature *signature = &tree->signatures[function->signature - 1];
    if (function->flags & (XR_HIR_DEF_EXTERN | XR_HIR_DEF_GENERATOR) || !interface_attributes_supported(tree, signature) ||
        signature->origin_count || (signature->type_parameter_count && function->kind != XR_HIR_DEF_FUNCTION))
        return XR_XIR_UNSUPPORTED;
    for (uint32_t i = 2; i < node->count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        const XrHirNode *row = interface_child(tree, node, i);
        const XrHirDefinition *parameter = &tree->definitions[row->data - 1];
        /* Checked resolves a constructor's unannotated parameter from
         * the corresponding field in the declaring type. */
        if (!parameter->name || (!parameter->type && function->kind != XR_HIR_DEF_CONSTRUCTOR) ||
            interface_child(tree, row, 1) || (signature->type_parameter_count && interface_child(tree, row, 0)) ||
            !xr_param_mode_is_valid((XrParamMode)parameter->mode))
            return XR_XIR_UNSUPPORTED;
    }
    return XR_XIR_OK;
}

/* A value alone grants no method access. Public methods have
 * their own entries in the declaring module, outside the value digest
 * that can occur in their parameters and results. */
static XrXirStatus interface_declared_nominal(ModuleInterface *context, const XrHirNode *node,
    uint32_t *entries) {
    const XrHirTreeView *tree = context->tree;
    const XrHirDefinition *owner = &tree->definitions[node->data - 1];
    if (owner->kind != XR_HIR_DEF_ENUM && owner->kind != XR_HIR_DEF_STRUCT) return XR_XIR_UNSUPPORTED;
    const XrHirSignature *signature = &tree->signatures[owner->signature - 1];
    /* A derived hash is a public method without a written member node. */
    if (signature->hash) ++*entries;
    uint32_t first = signature->leading;
    if (first > node->count) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = first; i < node->count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        const XrHirNode *method = interface_child(tree, node, i);
        if (!method || method->kind != XR_HIR_NODE_FUNCTION) return XR_XIR_UNSUPPORTED;
        const XrHirDefinition *definition = &tree->definitions[method->data - 1];
        if (definition->kind != XR_HIR_DEF_METHOD &&
            !(owner->kind == XR_HIR_DEF_STRUCT && definition->kind == XR_HIR_DEF_CONSTRUCTOR))
            return XR_XIR_UNSUPPORTED;
        if (definition->flags & (XR_HIR_DEF_PRIVATE | XR_HIR_DEF_PROTECTED)) continue;
        status = interface_declared_function(context, method);
        if (status != XR_XIR_OK) return status;
        if (*entries == UINT32_MAX) return XR_XIR_OVERFLOW;
        ++*entries;
    }
    return XR_XIR_OK;
}

/* A field that stays lent while a callback runs goes by the names of its class
 * and of itself. The caller may know neither, and still it can pass a function
 * that gets there through another function of the same module. */
static XrXirStatus interface_callback_path(const ModuleInterface *context, XirCallbackPath path, XrFingerprint *entry) {
    const XrXirNominalTable *table = context->checked->module.types->nominals;
    const uint32_t owner = path.field >> XIR_CLASS_FIELD_BITS, ordinal = path.field & ((1u << XIR_CLASS_FIELD_BITS) - 1u);
    if (path.field == XIR_CLASS_FIELD_ANY || !table || !table->declarations || owner >= table->count ||
        ordinal >= table->declarations[owner].field_count) return XR_XIR_UNSUPPORTED;
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    interface_integer(&hash, path.parameter);
    interface_nominal_name(&hash, &table->declarations[owner]);
    const XrXirLiteral name = table->declarations[owner].fields[ordinal].name;
    interface_text(&hash, name.bytes, name.length);
    xr_sha256_final(&hash, entry->bytes);
    return XR_XIR_OK;
}

static XrXirStatus interface_effects(ModuleInterface *context, uint32_t function,
    uint32_t slice_lender, XrSHA256Context *hash) {
    XirInterfaceSuspension suspends;
    XirInterfacePaths paths = {0};
    XrXirStatus status = xir_effects_interface_contract(context->checked, function, slice_lender, &paths, &suspends);
    if (status != XR_XIR_OK) return status;
    if (slice_lender != UINT32_MAX) interface_integer(hash, slice_lender);
    interface_integer(hash, suspends);
    for (uint32_t p = 0; p < context->checked->module.functions[function].parameter_count; ++p)
        if (xir_drains_parameter(&context->drains, function, p)) interface_integer(hash, p);
    interface_integer(hash, UINT32_MAX);
    /* Checked finds the paths in the order of the bodies, which is private. */
    XrFingerprint *entries = paths.count ?
        xir_compile_calloc(&context->checked->context, paths.count, sizeof(*entries), &status) : NULL;
    for (uint32_t i = 0; status == XR_XIR_OK && i < paths.count; ++i)
        status = interface_callback_path(context, paths.items[i], &entries[i]);
    if (status == XR_XIR_OK) status = interface_set(context, hash, entries, paths.count);
    xr_compile_resources_free(entries);
    xr_compile_resources_free(paths.items);
    return status;
}

/* A default runs only on omission. Its checked result is already the
 * declared field or parameter type. Neither helper identity nor the
 * expression's implementation is visible in the calling module. */
static XrXirStatus interface_default_effects(ModuleInterface *context, XrSHA256Context *hash, uint32_t function) {
    const XrXirModule *module = &context->checked->module;
    if (function >= module->function_count) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = interface_signature_type(context, hash, module->functions[function].error_type, false);
    return status == XR_XIR_OK ? interface_effects(context, function, UINT32_MAX, hash) : status;
}

/* The checked table and the function traversal both use physical argument
 * order. Skip private and unselected declarations once for the entire batch. */
static XrXirStatus interface_argument_default(ModuleInterface *context, XrSHA256Context *hash,
    uint32_t function, uint32_t ordinal, uint32_t offset) {
    const XrXirModule *module = &context->checked->module;
    const XrXirDefaultTable *table = module->defaults;
    const XrXirDefaultBinding *binding = NULL;
    while (table && context->next_default < table->count) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        const XrXirDefaultBinding *row = &table->records[context->next_default];
        if (row->owner > function || (row->owner == function && row->ordinal > ordinal)) break;
        ++context->next_default;
        if (row->owner < function) continue;
        if (row->ordinal != ordinal || row->owner_kind != XR_XIR_DEFAULT_PARAMETER) return XR_XIR_BAD_STRUCTURE;
        binding = row;
        break;
    }
    bool binds_callback;
    if (!xir_source_interface_argument(context->source, function, ordinal - offset, binding, &binds_callback))
        return XR_XIR_BAD_STRUCTURE;
    interface_integer(hash, binding != NULL);
    if (!binding) return XR_XIR_OK;
    if (binds_callback) {
        bool may_suspend;
        XrXirStatus status = xir_effects_interface_default_callback(context->checked, binding->function, &may_suspend);
        if (status != XR_XIR_OK) return status;
        interface_integer(hash, may_suspend);
    }
    return interface_default_effects(context, hash, binding->function);
}

/* Only declaration binders are public. The argument vector also stored
 * in XrXirGeneric belongs to calls inside the implementation. */
static XrXirStatus interface_binders(ModuleInterface *context, XrSHA256Context *hash, uint32_t index,
    uint32_t *binders) {
    const XrXirFunctionIdentity *identity = &context->declarations->functions[index];
    const XrXirGeneric *table = context->checked->module.generics;
    const XrXirGeneric *generic = table ? &table[index] : NULL;
    const uint32_t count = generic ? generic->parameter_count : 0;
    if (identity->method_kind == XR_XIR_NON_MEMBER) {
        if (!xir_source_interface_binders(context->source, index, count)) return XR_XIR_UNSUPPORTED;
    } else if (count) return XR_XIR_UNSUPPORTED;
    if (count && (identity->promises & XR_XIR_FUNCTION_REST)) return XR_XIR_UNSUPPORTED;
    interface_integer(hash, count);
    for (uint32_t p = 0; p < count; ++p) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        const XrXirConstraint *constraint = &generic->constraints[p];
        if (xr_xir_binder_kind(generic, p) != XR_XIR_BINDER_TYPE || constraint->interface_count)
            return XR_XIR_UNSUPPORTED;
        interface_integer(hash, constraint->markers);
    }
    *binders = count;
    return XR_XIR_OK;
}

/* A whole, owned parameter carries no borrowed path into a substituted
 * type. Keep open components out of the shared structural digest table. */
static XrXirStatus interface_function_type(ModuleInterface *context, XrSHA256Context *hash, XrXirType type,
    uint32_t binders, bool result) {
    if (xr_xir_type_is_parameter(type)) {
        uint32_t ordinal = (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE;
        if (ordinal >= binders) return XR_XIR_BAD_STRUCTURE;
        interface_integer(hash, 3); /* Distinct from builtins, structural types and named references. */
        interface_integer(hash, ordinal);
        return XR_XIR_OK;
    }
    if (binders && !interface_builtin(type) && type != XR_XIR_UNIT) return XR_XIR_UNSUPPORTED;
    return interface_signature_type(context, hash, type, result);
}

static XrXirStatus interface_function(ModuleInterface *interface, uint32_t index,
    XrFingerprint *output) {
    const XrXirFunctionIdentity *identity = &interface->declarations->functions[index];
    const XrXirFunction *function = &interface->checked->module.functions[index];
    const uint32_t declared = XR_XIR_FUNCTION_SUSPENDS | XR_XIR_FUNCTION_UNSAFE | XR_XIR_FUNCTION_REST |
        XR_XIR_FUNCTION_NO_ALLOC | XR_XIR_FUNCTION_THREAD_FLAGS;
    if (identity->member_access != XR_XIR_MEMBER_PUBLIC || identity->native_callable || identity->capture_count ||
        identity->test_role || (identity->promises & ~(XR_XIR_FUNCTION_NO_SUSPEND | declared))) return XR_XIR_UNSUPPORTED;

    XirInterfaceNominal owner = {0};
    if (identity->method_kind != XR_XIR_NON_MEMBER) {
        if (identity->method_kind != XR_XIR_STATIC_METHOD && identity->method_kind != XR_XIR_READ_METHOD &&
            identity->method_kind != XR_XIR_CONSTRUCTOR)
            return XR_XIR_UNSUPPORTED;
        if (!identity->nominal_owner) return XR_XIR_BAD_STRUCTURE;
        owner = xir_source_interface_nominal(interface->source, identity->nominal_owner - 1);
        if (!owner.simple || owner.module != identity->module) return XR_XIR_UNSUPPORTED;
        if (identity->method_kind == XR_XIR_CONSTRUCTOR && function->result != owner.type)
            return XR_XIR_BAD_STRUCTURE;
    } else if (identity->nominal_owner) return XR_XIR_BAD_STRUCTURE;
    const uint32_t offset = identity->method_kind == XR_XIR_READ_METHOD ? 1u : 0u;
    const XrXirParameterNames *labels = xr_xir_parameter_names_find(interface->declarations,
        XR_XIR_PARAMETER_FUNCTION, index, 0);
    if (!labels || labels->parameter_offset != offset || function->parameter_count < offset ||
        labels->count != function->parameter_count - offset ||
        (labels->count && !labels->names) || !function->name_length) return XR_XIR_BAD_STRUCTURE;
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    interface_text(&hash, function->name, function->name_length);
    const bool by_type = xir_type_selection_applies(interface->declarations, index);
    interface_integer(&hash, by_type);
    interface_integer(&hash, identity->method_kind);
    uint32_t binders;
    XrXirStatus status = interface_binders(interface, &hash, index, &binders);
    if (status != XR_XIR_OK) return status;
    /* Instance methods carry the owner and mode in the physical receiver.
     * Constructors return their owner. Static methods need it explicitly. */
    if (identity->method_kind == XR_XIR_STATIC_METHOD) {
        XrXirStatus step = interface_signature_type(interface, &hash, owner.type, false);
        if (step != XR_XIR_OK) return step;
    }
    status = interface_signature_type(interface, &hash, function->error_type, false);
    if (status != XR_XIR_OK) return status;
    /* A private CFn conversion requires a synchronous body without changing
     * the exported declaration. Only written promises belong to the signature. */
    interface_integer(&hash, identity->promises & declared);
    interface_integer(&hash, labels->count);
    const XrXirTypes *types = interface->checked->module.types;
    const XrXirTypeNode *result = xr_xir_type_node(types, function->result);
    bool returns_slice = result && result->kind == XR_XIR_TYPE_SLICE;
    uint32_t lender = UINT32_MAX;
    for (uint32_t p = 0; p < function->parameter_count; ++p) {
        XrXirStatus step = interface_step(interface);
        if (step != XR_XIR_OK) return step;
        if (p >= offset && !labels->names[p - offset].length) return XR_XIR_UNSUPPORTED;
        XrXirType type = function->parameters[p];
        uint32_t mode = xr_xir_declared_parameter_mode(types, type, function->consume_parameters,
            function->consume_parameter_count, p);
        if (binders && (mode == XR_PARAM_REF || (xr_xir_type_is_parameter(type) &&
            mode != XR_PARAM_MOVE && !(by_type && mode == XR_PARAM_READ))))
            return XR_XIR_UNSUPPORTED;
        if (!interface_parameter_type(types, mode, &type)) return XR_XIR_UNSUPPORTED;
        if (p < offset && (type != owner.type || (mode != XR_PARAM_READ && mode != XR_PARAM_REF)))
            return XR_XIR_BAD_STRUCTURE;
        if ((mode != XR_PARAM_READ || returns_slice) && interface_input_only(types, type)) return XR_XIR_UNSUPPORTED;
        interface_integer(&hash, mode);
        step = interface_function_type(interface, &hash, type, binders, false);
        if (step != XR_XIR_OK) return step;
        /* Only a direct read-only Slice can lend the result here. Choose
         * it from the checked signature before consulting the effect row. */
        if (returns_slice && (mode == XR_PARAM_REF || view_flags_at(types, interface->view_flags, type))) {
            if (lender != UINT32_MAX || mode != XR_PARAM_READ || type != function->result) return XR_XIR_UNSUPPORTED;
            lender = p;
        }
        bool escaping = xr_xir_function_parameter_escaping(function, p);
        interface_integer(&hash, escaping);
        if (!escaping && xr_xir_held_signature(types, type)) {
            XirInterfaceCallback callback;
            step = xir_effects_interface_callback(interface->checked, index, p, &callback);
            if (step != XR_XIR_OK) return step;
            interface_integer(&hash, callback);
        }
        /* Source packs the final read-only rest into an Array. Its name
         * is local to the body because callers pass these values by position. */
        if (p >= offset && (!(identity->promises & XR_XIR_FUNCTION_REST) || p + 1 < function->parameter_count)) {
            interface_text(&hash, labels->names[p - offset].bytes, labels->names[p - offset].length);
            step = interface_argument_default(interface, &hash, index, p, offset);
            if (step != XR_XIR_OK) return step;
        }
    }
    if (returns_slice && lender == UINT32_MAX) return XR_XIR_UNSUPPORTED;
    status = interface_function_type(interface, &hash, function->result, binders, true);
    if (status == XR_XIR_OK) status = interface_effects(interface, index, lender, &hash);
    if (status == XR_XIR_OK) xr_sha256_final(&hash, output->bytes);
    return status;
}

/* Every selected module owns a disjoint span of the export digests.
 * Walk each checked declaration table at most once for the whole batch. */
typedef struct InterfaceRow {
    uint32_t begin, count, written;
    bool selected;
    const XrFingerprint *prelude;
    uint32_t request, last_importer; /* one-based, zero means unseen */
    XrFingerprint surface;
} InterfaceRow;

typedef struct InterfaceExports {
    InterfaceRow *rows;
    InterfaceRow single;
    int ordinal, count;
    XrFingerprint *entries;
} InterfaceExports;

static XrXirStatus interface_entry(InterfaceExports *exports, uint32_t module, XrFingerprint **entry) {
    *entry = NULL;
    if (module >= (uint32_t)exports->count) return XR_XIR_OK;
    InterfaceRow *row = exports->rows ? &exports->rows[module] :
        (int)module == exports->ordinal ? &exports->single : NULL;
    if (!row || !row->selected || row->prelude) return XR_XIR_OK;
    if (row->written == row->count) return XR_XIR_BAD_STRUCTURE;
    *entry = &exports->entries[row->begin + row->written++];
    return XR_XIR_OK;
}

/* The implicit constructor runs all its defaults together. An explicit
 * constructor has its own function entry. Only a caller allowed to write
 * a literal can select a field default independently of a constructor. */
static XrXirStatus interface_initializers(ModuleInterface *context, XrSHA256Context *hash, uint32_t d) {
    const XrXirNominalTable *table = context->checked->module.types->nominals;
    const XrXirConstructionRow *row = xr_xir_compile_construction_row(context->checked->construction, d);
    if (!row) return XR_XIR_BAD_STRUCTURE;
    if (row->default_initializer) {
        interface_integer(hash, 0);
        XrXirStatus status = interface_default_effects(context, hash, row->default_initializer - 1);
        if (status != XR_XIR_OK) return status;
    }
    if (table->declarations[d].flags & XR_XIR_NOMINAL_MODULE_LITERAL) return XR_XIR_OK;
    uint32_t first = row->field_count;
    for (uint32_t i = 0; i < row->field_count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        if (!xr_xir_field_visible(table, d, i, 0)) return XR_XIR_OK;
        if (row->field_initializers[i] && first == row->field_count) first = i;
    }
    for (uint32_t i = first; i < row->field_count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        if (!row->field_initializers[i]) continue;
        interface_integer(hash, i + 1);
        status = interface_default_effects(context, hash, row->field_initializers[i] - 1);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

/* A public type may have no users. Its entry and every occurrence in a
 * signature use the same checked type digest. */
static XrXirStatus interface_nominals(ModuleInterface *context, InterfaceExports *exports) {
    const XrXirTypes *types = context->checked->module.types;
    const XrXirNominalTable *table = types ? types->nominals : NULL;
    if (!table || !table->declarations) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t d = 0; d < table->count; ++d) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        const XrXirNominalDeclaration *record = &table->declarations[d];
        if (!record->exported || (record->kind != XR_XIR_NOMINAL_ENUM && record->kind != XR_XIR_NOMINAL_STRUCT)) continue;
        XirInterfaceNominal origin = xir_source_interface_nominal(context->source, d);
        XrFingerprint *entry;
        status = interface_entry(exports, origin.module, &entry);
        if (status != XR_XIR_OK) return status;
        if (!entry) continue;
        if (!origin.simple) return XR_XIR_UNSUPPORTED;
        XrSHA256Context hash;
        xr_sha256_init(&hash);
        interface_integer(&hash, 0); /* Function entries start with a non-empty name. */
        status = interface_signature_type(context, &hash, origin.type, false);
        if (status != XR_XIR_OK) return status;
        if (record->kind == XR_XIR_NOMINAL_STRUCT) {
            status = interface_initializers(context, &hash, d);
            if (status != XR_XIR_OK) return status;
        }
        xr_sha256_final(&hash, entry->bytes);
    }
    return XR_XIR_OK;
}

static XrXirStatus interface_inventory(ModuleInterface *context, const XrModuleSpec *spec,
    uint32_t ordinal, InterfaceRow *row, uint32_t *total) {
    /* A standard library source file participates through its own
     * declarations and typed identity, just like an importing script.
     * A received artifact cannot supply those source declarations. */
    const bool script = spec->kind == XR_MOD_FILE && spec->authority.kind == XR_MODULE_IDENTITY_SCRIPT;
    const bool library = spec->kind == XR_MOD_STDLIB && spec->authority.kind == XR_MODULE_IDENTITY_STDLIB;
    if ((!script && !library) || spec->representation != XR_MODULE_SOURCE ||
        !spec->source_text || !context->tree->modules[ordinal].root) return XR_XIR_UNSUPPORTED;
    if (row->selected || ordinal >= context->declarations->module_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceModule *module = &context->declarations->modules[ordinal];
    if (!spec->canonical || module->name_length != strlen(spec->canonical) ||
        memcmp(module->name, spec->canonical, module->name_length)) return XR_XIR_BAD_STRUCTURE;
    row->selected = true;
    row->begin = *total;
    /* The generated prelude has a single compiler-owned source, including
     * its generic declarations. No other library file has this authority. */
    if (library && !strcmp(spec->canonical, XIR_PRELUDE_CANONICAL)) {
        if (spec->source_length != strlen(xir_prelude_source.text) ||
            memcmp(spec->source_text, xir_prelude_source.text, spec->source_length)) return XR_XIR_UNSUPPORTED;
        row->prelude = &spec->source_content_fingerprint;
        return XR_XIR_OK;
    }
    const XrHirNode *program = &context->tree->nodes[context->tree->modules[ordinal].root - 1];
    for (uint32_t i = 0; i < program->count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        const XrHirNode *node = interface_child(context->tree, program, i);
        if (node->kind == XR_HIR_NODE_DECLARE) node = interface_child(context->tree, node, 0);
        /* Re-exports are public syntax without a declaration visibility flag. */
        if (node->kind == XR_HIR_NODE_EXPORT) return XR_XIR_UNSUPPORTED;
        if (!interface_exported(context->tree, node)) continue;
        uint32_t entries = 1;
        if (node->kind == XR_HIR_NODE_TYPE) {
            context->exports_nominals = true;
            status = interface_declared_nominal(context, node, &entries);
        } else
            status = interface_declared_function(context, node);
        if (status != XR_XIR_OK) return status;
        if (entries > UINT32_MAX - *total) return XR_XIR_OVERFLOW;
        *total += entries;
        row->count += entries;
    }
    return XR_XIR_OK;
}

static void interface_identity(XrSHA256Context *hash, const XrXirSourceModule *module,
    const XrXirTarget *target) {
    interface_text(hash, module->name, module->name_length);
    interface_integer(hash, target->os);
    interface_integer(hash, target->architecture);
    interface_integer(hash, target->abi_version);
}

static XrXirStatus interface_surface(ModuleInterface *context, const InterfaceRow *row,
    uint32_t ordinal, XrFingerprint *entries, XrFingerprint *output) {
    if (row->written != row->count) return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceModule *module = &context->declarations->modules[ordinal];
    static const uint8_t domain[] = "xray-source-interface-v23";
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    xr_sha256_update(&hash, domain, sizeof(domain));
    interface_identity(&hash, module, xr_xir_compile_artifact_target(context->checked));
    interface_integer(&hash, row->prelude != NULL);
    if (row->prelude) xr_sha256_update(&hash, row->prelude->bytes, sizeof(row->prelude->bytes));
    XrXirStatus status = interface_effects(context, module->initializer, UINT32_MAX, &hash);
    if (status != XR_XIR_OK) return status;
    status = interface_set(context, &hash, row->count ? entries + row->begin : NULL, row->count);
    if (status != XR_XIR_OK) return status;
    xr_sha256_final(&hash, output->bytes);
    return XR_XIR_OK;
}

static XrXirStatus interface_select(ModuleInterface *context, const XrModuleGraph *graph,
    const char *const *names, size_t count, InterfaceRow *rows, uint32_t *total) {
    for (size_t i = 0; i < count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        if (!names[i] || !*names[i]) return XR_XIR_BAD_STRUCTURE;
        int ordinal = -1;
        if (xr_compile_module_graph_find(graph, names[i], &ordinal) != XR_MODULE_OK) return XR_XIR_BAD_STRUCTURE;
        if (ordinal < 0) return XR_XIR_UNRESOLVED;
        if (ordinal >= graph->spec_count || rows[ordinal].request) return XR_XIR_BAD_STRUCTURE;
        InterfaceRow *row = &rows[ordinal];
        row->request = (uint32_t)i + 1;
        const XrModuleSpec *spec = &graph->specs[ordinal];
        if (!row->selected) {
            status = interface_inventory(context, spec, (uint32_t)ordinal, row, total);
            if (status != XR_XIR_OK) return status;
        }
        if (spec->dep_count < 0 || spec->dep_count >= graph->spec_count ||
            (spec->dep_count && !spec->dep_indices)) return XR_XIR_BAD_STRUCTURE;
        for (int d = 0; d < spec->dep_count; ++d) {
            status = interface_step(context);
            if (status != XR_XIR_OK) return status;
            int dep = spec->dep_indices[d];
            if (dep < 0 || dep >= graph->spec_count || dep == ordinal ||
                rows[dep].last_importer == row->request) return XR_XIR_BAD_STRUCTURE;
            rows[dep].last_importer = row->request;
            if (!rows[dep].selected) {
                status = interface_inventory(context, &graph->specs[dep], (uint32_t)dep, &rows[dep], total);
                if (status != XR_XIR_OK) return status;
            }
        }
    }
    return XR_XIR_OK;
}

static XrXirStatus interface_inputs(ModuleInterface *context, const XrModuleGraph *graph,
    const InterfaceRow *rows, XirModuleInputs *scratch) {
    static const uint8_t domain[] = "xray-source-input-v2";
    for (int i = 0; i < graph->spec_count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        if (!rows[i].request) continue;
        const XrModuleSpec *spec = &graph->specs[i];
        XirModuleInputs *result = &scratch[rows[i].request - 1];
        result->surface = rows[i].surface;
        XrSHA256Context hash;
        xr_sha256_init(&hash);
        xr_sha256_update(&hash, domain, sizeof(domain));
        interface_identity(&hash, &context->declarations->modules[i], xr_xir_compile_artifact_target(context->checked));
        xr_sha256_update(&hash, spec->source_content_fingerprint.bytes, sizeof(spec->source_content_fingerprint.bytes));
        interface_integer(&hash, (uint32_t)spec->dep_count);
        /* Preserve first-import order even when the caller requests the
         * same modules in another order or several importers share a leaf. */
        for (int d = 0; d < spec->dep_count; ++d) {
            status = interface_step(context);
            if (status != XR_XIR_OK) return status;
            const XrFingerprint *surface = &rows[spec->dep_indices[d]].surface;
            xr_sha256_update(&hash, surface->bytes, sizeof(surface->bytes));
        }
        xr_sha256_final(&hash, result->input.bytes);
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_module_interface_project(const XrModuleGraph *graph,
    const XrHirTreeView *tree, const struct SourceContext *source, const XrXirArtifact *checked,
    const char *const *canonical, size_t module_count,
    bool dependencies, XirModuleInputs *scratch) {
    if (!graph || !tree || !source || tree->module_count != (uint32_t)graph->spec_count || !checked || !canonical || !scratch || !checked->checked_effects ||
        checked->module.stage != XR_XIR_CHECKED || checked->context.resources != graph->resources ||
        !checked->module.declarations || graph->spec_count <= 0 || !module_count ||
        module_count > (size_t)graph->spec_count || (!dependencies && module_count != 1))
        return XR_XIR_BAD_STRUCTURE;
    const XrXirDeclarations *declarations = checked->module.declarations;
    if (!xr_xir_target_is_host(xr_xir_compile_artifact_target(checked))) return XR_XIR_BAD_LAYOUT;
    XrCompileRequestControl *control = xr_compile_session_request(graph->compiler_session);
    XrXirStatus status = xir_receive_poll(control);
    if (status != XR_XIR_OK) return status;
    ModuleInterface context = {.tree = tree, .source = source, .checked = checked,
        .declarations = declarations, .control = control};
    const XirEffectInput input = {.module = &checked->module, .construction = checked->construction,
        .control = control};
    InterfaceExports exports = {.ordinal = -1, .count = graph->spec_count};
    uint32_t total = 0;
    if (dependencies) {
        exports.rows = xir_compile_calloc(&checked->context, (size_t)graph->spec_count, sizeof(*exports.rows), &status);
        if (!exports.rows) return status;
        status = interface_select(&context, graph, canonical, module_count, exports.rows, &total);
    } else {
        if (!*canonical || !**canonical ||
            xr_compile_module_graph_find(graph, *canonical, &exports.ordinal) != XR_MODULE_OK) return XR_XIR_BAD_STRUCTURE;
        if (exports.ordinal < 0) return XR_XIR_UNRESOLVED;
        if (exports.ordinal >= graph->spec_count) return XR_XIR_BAD_STRUCTURE;
        status = interface_inventory(&context, &graph->specs[exports.ordinal], (uint32_t)exports.ordinal, &exports.single, &total);
    }

    if (status == XR_XIR_OK) status = xir_effects_source_body_match_input(&checked->context, input, checked->checked_effects);
    if (status == XR_XIR_OK) status = xir_compile_drains_find(&checked->context, &checked->module, control, &context.drains);
    if (status == XR_XIR_OK && total)
        exports.entries = xir_compile_calloc(&checked->context, total, sizeof(*exports.entries), &status);
    if (status == XR_XIR_OK && context.exports_nominals) status = interface_nominals(&context, &exports);
    for (uint32_t f = 0; status == XR_XIR_OK && f < checked->module.function_count; ++f) {
        status = interface_step(&context);
        if (status != XR_XIR_OK) break;
        const XrXirFunctionIdentity *identity = &declarations->functions[f];
        if (!identity->exported) continue;
        if (identity->method_kind == XR_XIR_CONSTRUCTOR && identity->nominal_owner) {
            const XrXirConstructionRow *row = xr_xir_compile_construction_row(
                checked->construction, identity->nominal_owner - 1);
            if (row && row->default_initializer == f + 1) continue; /* in the type entry */
        }
        /* Parameter defaults and generated closures can also be member
         * helpers. Only a field declaration has a construction entry. */
        if (identity->method_kind == XR_XIR_MEMBER_HELPER && identity->nominal_owner &&
            xir_source_interface_field(source, identity->nominal_owner - 1, f)) continue;
        XrFingerprint *entry;
        status = interface_entry(&exports, identity->module, &entry);
        if (status == XR_XIR_OK && entry) status = interface_function(&context, f, entry);
    }
    if (status == XR_XIR_OK && !exports.rows)
        status = interface_surface(&context, &exports.single, (uint32_t)exports.ordinal, exports.entries, &scratch->surface);
    if (exports.rows) {
        for (int i = 0; status == XR_XIR_OK && i < graph->spec_count; ++i) {
            status = interface_step(&context);
            if (status == XR_XIR_OK && exports.rows[i].selected)
                status = interface_surface(&context, &exports.rows[i], (uint32_t)i, exports.entries, &exports.rows[i].surface);
        }
        if (status == XR_XIR_OK) status = interface_inputs(&context, graph, exports.rows, scratch);
    }
    xr_compile_resources_free(exports.entries);
    xr_compile_resources_free(context.view_flags);
    xir_compile_drains_free(&context.drains);
    xr_compile_resources_free(context.types);
    xr_compile_resources_free(exports.rows);
    if (status == XR_XIR_OK) status = xir_effects_source_body_match_input(&checked->context, input, checked->checked_effects);
    if (status == XR_XIR_OK) status = xir_receive_poll(control);
    return status;
}
