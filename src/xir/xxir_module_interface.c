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
#include "../types/xcompile_memory.h"
#include "xxir_effect_module_export_internal.h"
#include "xxir_internal.h"
#include "../types/xty_receive_control.h"
#include "../types/xty_pool.h"
#include "xxir_value.h"
#include "base/xsha256.h"
#include "shared/xr_source_words.h"
#include "hir/xhir_tree.h"
#include "module/xmodule_graph.h"
#include "toolchain/xcompiler_session.h"
#include <stdlib.h>
#include <string.h>

typedef struct ModuleInterface {
    const XrHirTreeView *tree;
    const XrXirArtifact *checked;
    const XrXirDeclarations *declarations;
    const XrXirSlotFacts *slots;
    XirInterfaceEffects effects;
    XrCompileRequestControl *control;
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

/* String has one stable built-in identity regardless of the backing storage
 * or literal pool. Passing modes, loans and state access are checked separately. */
static bool interface_builtin(XrXirType type) {
    return type == XR_XIR_STRING || type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type);
}

/* A constructed type number is local to this check. Encode the shape and
 * its built-in element instead. Reject nested and nominal types until their
 * full interface can be represented. */
static bool interface_signature_type(XrSHA256Context *hash, const XrXirTypes *types,
    XrXirType type, bool result) {
    bool array = xr_xir_type_is_array(types, type);
    XrXirType element = array ? xr_xir_array_element(types, type) : type;
    if (!interface_builtin(element) && !(result && !array && type == XR_XIR_UNIT)) return false;
    interface_integer(hash, array);
    interface_integer(hash, element);
    return true;
}

static const XrHirNode *interface_child(const XrHirTreeView *tree, const XrHirNode *node, uint32_t index) {
    const XrHirId child = index < node->count ? tree->links[node->first + index] : 0;
    return child ? &tree->nodes[child - 1] : NULL;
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

static XrXirStatus interface_declared_function(ModuleInterface *context, const XrHirNode *node) {
    if (node->kind != XR_HIR_NODE_FUNCTION) return XR_XIR_UNSUPPORTED;
    const XrHirTreeView *tree = context->tree;
    const XrHirDefinition *function = &tree->definitions[node->data - 1];
    const XrHirSignature *signature = &tree->signatures[function->signature - 1];
    if (function->flags & (XR_HIR_DEF_EXTERN | XR_HIR_DEF_GENERATOR) || signature->attribute_count ||
        signature->type_parameter_count || signature->origin_count ||
        signature->throws_syntax != XR_THROWS_OMITTED) return XR_XIR_UNSUPPORTED;
    for (uint32_t i = 2; i < node->count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        const XrHirNode *row = interface_child(tree, node, i);
        const XrHirDefinition *parameter = &tree->definitions[row->data - 1];
        if (!parameter->name || !parameter->type || parameter->flags & XR_HIR_DEF_REST ||
            interface_child(tree, row, 0) || interface_child(tree, row, 1) || parameter->mode != XR_PARAM_READ)
            return XR_XIR_UNSUPPORTED;
    }
    return XR_XIR_OK;
}

/* Slot effects use names from this exact construction owner. Witness locations
 * and physical slot numbers can change with an implementation-only edit. */
static XrXirStatus interface_state_set(ModuleInterface *interface, XirModuleEffectSpan span,
    XrSHA256Context *hash) {
    const XrXirDeclarations *declarations = interface->declarations;
    const XirInterfaceEffects *effects = &interface->effects;
    if (span.first > effects->term_count || span.count > effects->term_count - span.first ||
        span.count > UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = XR_XIR_OK;
    XrFingerprint *entries = span.count ? xir_compile_calloc(&interface->checked->context,
        span.count, sizeof(*entries), &status) : NULL;
    if (span.count && !entries) return status;

    for (size_t i = 0; i < span.count; ++i) {
        status = interface_step(interface);
        if (status != XR_XIR_OK) break;
        const XirModuleEffectTerm *term = &effects->terms[span.first + i];
        if (term->kind != XIR_MODULE_EFFECT_SLOT) { status = XR_XIR_UNSUPPORTED; break; }
        if (term->identity >= declarations->slot_count) { status = XR_XIR_BAD_STRUCTURE; break; }
        const XrXirSlot *slot = &declarations->slots[term->identity];
        const XrXirSlotFact *name = &interface->slots->rows[term->identity];
        if (slot->module >= declarations->module_count || !name->name_length ||
            !name->name || name->slot != term->identity) { status = XR_XIR_BAD_STRUCTURE; break; }
        XrXirType type = slot->mutable ? xr_xir_cell_element(interface->checked->module.types, slot->type) : slot->type;
        if (!interface_builtin(type)) { status = XR_XIR_UNSUPPORTED; break; }
        const XrXirSourceModule *owner = &declarations->modules[slot->module];
        XrSHA256Context entry;
        xr_sha256_init(&entry);
        interface_text(&entry, owner->name, owner->name_length);
        interface_text(&entry, name->name, name->name_length);
        interface_integer(&entry, type);
        interface_integer(&entry, slot->mutable);
        xr_sha256_final(&entry, entries[i].bytes);
    }
    if (status == XR_XIR_OK) status = interface_set(interface, hash, entries, (uint32_t)span.count);
    xr_compile_resources_free(entries);
    return status;
}

static XrXirStatus interface_effects(ModuleInterface *interface, uint32_t function,
    XrSHA256Context *hash) {
    const XrXirEffects *owner = interface->checked->checked_effects;
    const XrXirEffectFacts facts = xr_xir_effects_read(owner, function);
    if (facts.status != XR_XIR_OK || function >= interface->effects.function_count)
        return XR_XIR_BAD_STRUCTURE;
    const XirModuleEffectFunction *effects = &interface->effects.functions[function];
    if (effects->result_origin.count || effects->callback_loans.count) return XR_XIR_UNSUPPORTED;
    /* There can be no slot terms when the program has no module storage and
     * this projection admits neither reference parameters nor captured values. */
    if (!interface->effects.module_access_complete && interface->effects.slot_count)
        return XR_XIR_UNSUPPORTED;
    interface_integer(hash, facts.control.suspend);
    interface_integer(hash, facts.control.throws);
    interface_integer(hash, facts.root.requires_root);
    interface_integer(hash, facts.root.unresolved);
    interface_integer(hash, facts.root.requires_pinned);
    interface_integer(hash, xr_xir_effects_task_creation(owner, function));
    interface_integer(hash, xr_xir_effects_go_safe(owner, function) == XR_XIR_OK);
    XrXirStatus status = interface_state_set(interface, effects->access, hash);
    return status != XR_XIR_OK ? status : interface_state_set(interface, effects->write, hash);
}

static XrXirStatus interface_function(ModuleInterface *interface, uint32_t index,
    XrFingerprint *output) {
    const XrXirModule *module = &interface->checked->module;
    const XrXirFunctionIdentity *identity = &interface->declarations->functions[index];
    const XrXirFunction *function = &module->functions[index];
    if (identity->method_kind != XR_XIR_NON_MEMBER || identity->native_callable || identity->capture_count ||
        identity->test_role || (identity->promises & ~(XR_XIR_FUNCTION_NO_SUSPEND | XR_XIR_FUNCTION_DECLARED_NO_SUSPEND |
            XR_XIR_FUNCTION_UNSAFE)) ||
        function->consume_parameter_count || function->escaping_parameter_count ||
        function->error_type != XR_XIR_NEVER) return XR_XIR_UNSUPPORTED;

    const XrXirParameterNames *labels = xr_xir_parameter_names_find(interface->declarations,
        XR_XIR_PARAMETER_FUNCTION, index, 0);
    if (!labels || labels->parameter_offset || labels->count != function->parameter_count ||
        (labels->count && !labels->names) || !function->name_length) return XR_XIR_BAD_STRUCTURE;
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    interface_text(&hash, function->name, function->name_length);
    interface_integer(&hash, identity->promises);
    interface_integer(&hash, labels->count);
    for (uint32_t p = 0; p < labels->count; ++p) {
        XrXirStatus step = interface_step(interface);
        if (step != XR_XIR_OK) return step;
        if (!labels->names[p].length ||
            !interface_signature_type(&hash, module->types, function->parameters[p], false))
            return XR_XIR_UNSUPPORTED;
        interface_text(&hash, labels->names[p].bytes, labels->names[p].length);
    }
    if (!interface_signature_type(&hash, module->types, function->result, true)) return XR_XIR_UNSUPPORTED;
    XrXirStatus status = interface_effects(interface, index, &hash);
    if (status == XR_XIR_OK) xr_sha256_final(&hash, output->bytes);
    return status;
}

/* Index only requested modules and their direct dependencies. Each row owns
 * a disjoint span of the export digests. All rows share the same checked
 * effect export and the same single walk over function identities. */
typedef struct InterfaceRow {
    uint32_t begin, count, written;
    bool selected;
    uint32_t request, last_importer; /* one-based, zero means unseen */
    XrFingerprint surface;
} InterfaceRow;

static XrXirStatus interface_inventory(ModuleInterface *context, const XrModuleSpec *spec,
    uint32_t ordinal, InterfaceRow *row, uint32_t *total) {
    if (spec->kind != XR_MOD_FILE || spec->authority.kind != XR_MODULE_IDENTITY_SCRIPT ||
        !spec->source_text || !context->tree->modules[ordinal].root) return XR_XIR_UNSUPPORTED;
    if (row->selected || ordinal >= context->declarations->module_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceModule *module = &context->declarations->modules[ordinal];
    if (!spec->canonical || module->name_length != strlen(spec->canonical) ||
        memcmp(module->name, spec->canonical, module->name_length)) return XR_XIR_BAD_STRUCTURE;
    row->selected = true;
    row->begin = *total;
    const XrHirNode *program = &context->tree->nodes[context->tree->modules[ordinal].root - 1];
    for (uint32_t i = 0; i < program->count; ++i) {
        XrXirStatus status = interface_step(context);
        if (status != XR_XIR_OK) return status;
        const XrHirNode *node = interface_child(context->tree, program, i);
        if (node->kind == XR_HIR_NODE_DECLARE) node = interface_child(context->tree, node, 0);
        /* Re-exports are public syntax without a declaration visibility flag. */
        if (node->kind == XR_HIR_NODE_EXPORT) return XR_XIR_UNSUPPORTED;
        if (!interface_exported(context->tree, node)) continue;
        status = interface_declared_function(context, node);
        if (status != XR_XIR_OK) return status;
        if (*total == UINT32_MAX) return XR_XIR_OVERFLOW;
        ++*total;
        ++row->count;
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
    static const uint8_t domain[] = "xray-source-interface-v3";
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    xr_sha256_update(&hash, domain, sizeof(domain));
    interface_identity(&hash, module, xr_xir_compile_artifact_target(context->checked));
    XrXirStatus status = interface_effects(context, module->initializer, &hash);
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
    const XrHirTreeView *tree, const XrXirArtifact *checked, const char *const *canonical, size_t module_count,
    bool dependencies, XirModuleInputs *scratch) {
    if (!graph || !tree || tree->module_count != (uint32_t)graph->spec_count || !checked || !canonical || !scratch || !checked->checked_effects ||
        checked->module.stage != XR_XIR_CHECKED || checked->context.resources != graph->resources ||
        !checked->module.declarations || graph->spec_count <= 0 || !module_count ||
        module_count > (size_t)graph->spec_count || (!dependencies && module_count != 1))
        return XR_XIR_BAD_STRUCTURE;
    const XrXirDeclarations *declarations = checked->module.declarations;
    if (!xr_xir_target_is_host(xr_xir_compile_artifact_target(checked))) return XR_XIR_BAD_LAYOUT;
    XrCompileRequestControl *control = xr_compile_session_request(graph->compiler_session);
    XrXirStatus status = xir_receive_poll(control);
    if (status != XR_XIR_OK) return status;
    ModuleInterface context = {.tree = tree, .checked = checked, .declarations = declarations, .control = control,
        .slots = xr_xir_compile_construction_slots(checked->construction)};
    if (!context.slots || context.slots->count != declarations->slot_count) return XR_XIR_BAD_STRUCTURE;
    InterfaceRow single = {0};
    InterfaceRow *rows = NULL;
    int ordinal = -1;
    uint32_t total = 0;
    if (dependencies) {
        rows = xir_compile_calloc(&checked->context, (size_t)graph->spec_count, sizeof(*rows), &status);
        if (!rows) return status;
        status = interface_select(&context, graph, canonical, module_count, rows, &total);
    } else {
        if (!*canonical || !**canonical ||
            xr_compile_module_graph_find(graph, *canonical, &ordinal) != XR_MODULE_OK) return XR_XIR_BAD_STRUCTURE;
        if (ordinal < 0) return XR_XIR_UNRESOLVED;
        if (ordinal >= graph->spec_count) return XR_XIR_BAD_STRUCTURE;
        status = interface_inventory(&context, &graph->specs[ordinal], (uint32_t)ordinal, &single, &total);
    }

    if (status == XR_XIR_OK) status = xir_effects_interface_copy(checked, &context.effects);
    XrFingerprint *entries = NULL;
    if (status == XR_XIR_OK && total)
        entries = xir_compile_calloc(&checked->context, total, sizeof(*entries), &status);
    for (uint32_t f = 0; status == XR_XIR_OK && f < checked->module.function_count; ++f) {
        status = interface_step(&context);
        if (status != XR_XIR_OK) break;
        const XrXirFunctionIdentity *identity = &declarations->functions[f];
        if (!identity->exported) continue;
        uint32_t owner = identity->module;
        InterfaceRow *row = rows && owner < (uint32_t)graph->spec_count ? &rows[owner] :
            ordinal >= 0 && owner == (uint32_t)ordinal ? &single : NULL;
        if (!row || !row->selected) continue;
        if (row->written == row->count) { status = XR_XIR_BAD_STRUCTURE; break; }
        status = interface_function(&context, f, &entries[row->begin + row->written++]);
    }
    if (status == XR_XIR_OK && !rows)
        status = interface_surface(&context, &single, (uint32_t)ordinal, entries, &scratch->surface);
    if (rows) {
        for (int i = 0; status == XR_XIR_OK && i < graph->spec_count; ++i) {
            status = interface_step(&context);
            if (status == XR_XIR_OK && rows[i].selected)
                status = interface_surface(&context, &rows[i], (uint32_t)i, entries, &rows[i].surface);
        }
        if (status == XR_XIR_OK) status = interface_inputs(&context, graph, rows, scratch);
    }
    xr_compile_resources_free(entries);
    xir_effects_interface_free(&context.effects);
    xr_compile_resources_free(rows);
    if (status == XR_XIR_OK) status = xir_receive_poll(control);
    return status;
}
