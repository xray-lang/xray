/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_callback_paths.inc.c - Fields that stay lent while a callback runs
 *
 * KEY CONCEPT:
 *   A function can lend a field of an object and call one of its callbacks
 *   meanwhile. Which code that is, only its callers know. So the function says
 *   which fields the callback must leave alone, and each direct call checks the
 *   function that it passes. A caller that passes a callback of its own says
 *   the same of that one. A call that does not name the function cannot check
 *   anything, so such a function is neither a value nor a method that a base
 *   or an interface stands for.
 */
#include "xxir_effect_callback_paths_internal.h"

/* Whether the callers can check what they pass for PARAMETER. */
static bool effect_callback_checkable(const EffectModuleQuery *q, uint32_t parameter) {
    const XrXirType type = q->module->functions[q->function].parameters[parameter];
    return !q->ends && q->instruction != UINT32_MAX && !xr_xir_type_is_c_callable(q->module->types, type) &&
        xr_xir_held_signature(q->module->types, type) != NULL;
}

/* The callback PARAMETER runs while FIELD is lent. */
static void effect_callback_path_add(EffectModuleQuery *q, uint32_t parameter, uint32_t field) {
    EffectCheckedRoots *roots = q->roots;
    for (uint32_t i = 0; i < roots->callback_paths; ++i) {
        const XirCallbackPath *path = &roots->callback_path[i];
        if (path->function == q->function && path->parameter == parameter && path->field == field) return;
    }
    if (roots->callback_paths == roots->callback_path_capacity) {
        XirCallbackPath *grown = xir_compile_array_grow(q->context, roots->callback_path, roots->callback_paths,
            sizeof(*grown), &roots->callback_path_capacity, &q->status);
        if (!grown) return;
        roots->callback_path = grown;
    }
    roots->callback_path[roots->callback_paths++] = (XirCallbackPath){q->function, parameter, field, q->instruction};
}

/* The places that name each function, as one list for each of them. */
typedef struct EffectFunctionUse {
    uint32_t function, instruction, next;
} EffectFunctionUse;

typedef struct EffectFunctionUses {
    EffectFunctionUse *items;
    uint32_t *heads, count, capacity;
} EffectFunctionUses;

static bool effect_names_function(const XrXirInstruction *op) {
    return xr_xir_op_references_function(op->op) || op->op == XR_XIR_CLASS_METHOD_REF;
}

static XrXirStatus effect_function_uses_new(const XrXirCompileContext *context, const XrXirModule *module,
    EffectFunctionUses *uses) {
    XrXirStatus status = XR_XIR_OK;
    uses->heads = xir_compile_calloc(context, module->function_count, sizeof(*uses->heads), &status);
    for (uint32_t f = module->function_count; status == XR_XIR_OK && f-- > 0;) {
        const XrXirFunction *body = &module->functions[f];
        for (uint32_t i = body->instruction_count; i-- > 0;) {
            const XrXirInstruction *op = &body->instructions[i];
            if (!effect_names_function(op)) continue;
            if (op->immediate < 0 || (uint64_t)op->immediate >= module->function_count) return XR_XIR_BAD_STRUCTURE;
            if (uses->count == uses->capacity) {
                EffectFunctionUse *grown = xir_compile_array_grow(context, uses->items, uses->count,
                    sizeof(*grown), &uses->capacity, &status);
                if (!grown) return status;
                uses->items = grown;
            }
            uses->items[uses->count++] = (EffectFunctionUse){f, i, uses->heads[op->immediate]};
            uses->heads[op->immediate] = uses->count;
        }
    }
    return status;
}

static void effect_function_uses_free(EffectFunctionUses *uses) {
    xr_compile_resources_free(uses->items);
    xr_compile_resources_free(uses->heads);
}

/* The instruction that calls the function that USE names, or NULL if none does.
 * It gives the parameter PARAMETER the operand ARGUMENT. */
static const XrXirInstruction *effect_callback_path_call(const XrXirFunction *body, const EffectFunctionUse *use,
    uint32_t parameter, uint32_t *argument) {
    const XrXirInstruction *op = &body->instructions[use->instruction];
    uint32_t first = 0, count = 0;
    if (op->op != XR_XIR_CLASS_METHOD_REF) {
        if (!xr_xir_direct_argument_range(op, &first, &count) || parameter >= count) return NULL;
        *argument = body->operands[first + parameter];
        return op;
    }
    /* The reference holds the receiver. What overrides the method asks for no more than it. */
    const XrXirInstruction *call = op + 1;
    if (use->instruction + 1 >= body->instruction_count || !parameter || parameter > call->args[1] ||
        !xir_class_method_called(op, call, body->parameter_count + use->instruction)) return NULL;
    *argument = body->operands[call->args[0] + parameter - 1];
    return call;
}

/* Checks the function that one USE passes for the parameter of PATH. */
static XirCallbackPathUse effect_callback_path_use(EffectModuleQuery *q, XirCallbackPath path,
    const EffectFunctionUse *use) {
    const XrXirFunction *body = &q->module->functions[use->function];
    uint32_t actual = 0;
    const XrXirInstruction *call = effect_callback_path_call(body, use, path.parameter, &actual);
    if (!call) return XIR_CALLBACK_PATH_VALUE;
    actual = xr_xir_borrowed_binding(body, actual);
    const XrXirType type = xr_xir_operand_type(body, actual);
    if (!xr_xir_held_signature(q->module->types, type)) return XIR_CALLBACK_PATH_CALL;
    q->function = use->function;
    q->instruction = (uint32_t) (call - body->instructions);
    EffectModuleTarget target = {.kind = EFFECT_MODULE_FIELD, .property = EFFECT_MODULE_ACCESS, .identity = path.field};
    target.reach = xir_type_reach(q->context, q->module->types, q->roots->reach, &q->status);
    if (!target.reach) return XIR_CALLBACK_PATH_KEPT;
    /* The function checks what it hands to the callback. Of a type parameter only the caller knows what it is. */
    if (xir_type_reaches_by_running(target.reach, effect_module_object(target), type)) return XIR_CALLBACK_PATH_CALL;
    XirModuleBorrowConflict conflict = EFFECT_MODULE_NO_CONFLICT;
    return effect_module_conflict_run(q, q->roots->function[use->function].first + actual, target, &conflict) ?
        XIR_CALLBACK_PATH_CALL : XIR_CALLBACK_PATH_KEPT;
}

static bool effect_callback_path_known(const EffectCheckedRoots *roots, uint32_t function, XirCallbackPath path) {
    for (uint32_t i = 0; i < roots->callback_paths; ++i) {
        const XirCallbackPath *known = &roots->callback_path[i];
        if (known->function == function && known->parameter == path.parameter && known->field == path.field) return true;
    }
    return false;
}

/* Whether a call can get to the function of PATH by the name of another method. */
static XrXirStatus effect_callback_path_method(const XrXirCompileContext *context, const XrXirModule *module,
    const EffectCheckedRoots *roots, XrCompileRequestControl *control, XirCallbackPath path, XirCallbackPathFailure *failure) {
    const XrXirDeclarations *declarations = module->declarations;
    XrXirStatus status = XR_XIR_OK;
    if (declarations->functions[path.function].promises & XR_XIR_FUNCTION_OVERRIDE) {
        XirClassMethodIndex methods = {0};
        uint32_t base = UINT32_MAX;
        status = xir_compile_class_method_index_prepare(context, module, &methods, control);
        if (status == XR_XIR_OK) status = xir_compile_class_method_overridden(module, &methods, path.function, &base, control);
        xir_compile_class_method_index_free(&methods);
        if (status == XR_XIR_OK && base != UINT32_MAX && !effect_callback_path_known(roots, base, path)) {
            failure->use = XIR_CALLBACK_PATH_OVERRIDE;
            return status;
        }
    }
    const XrXirImplementationTable *table = declarations->implementations;
    for (uint32_t r = 0; table && status == XR_XIR_OK && r < table->count; ++r)
        for (uint32_t b = 0; b < table->records[r].binding_count; ++b) {
            if (table->records[r].bindings[b].function != path.function) continue;
            failure->use = XIR_CALLBACK_PATH_IMPLEMENTATION;
            return status;
        }
    return status;
}

/* The list of paths grows while it is read: each caller that passes a callback of
 * its own adds one. */
static XrXirStatus effect_callback_paths_verify(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirEffects *effects, XrCompileRequestControl *control, XrXirDiagnostic *diagnostic) {
    EffectCheckedRoots *roots = effects->checked_roots;
    if (!roots || !roots->callback_paths) return XR_XIR_OK;
    XirCallbackPathFailure failure = {.use = XIR_CALLBACK_PATH_KEPT};
    XrXirDiagnostic location = {XR_XIR_BAD_TYPE, UINT32_MAX, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_CALLBACK_PATH, 0};
    EffectFunctionUses uses = {0};
    uint32_t progress = 0;
    XrXirStatus status = effect_function_uses_new(context, module, &uses);
    EffectModuleQuery query = {.context = context, .roots = roots, .module = module};
    for (uint32_t i = 0; status == XR_XIR_OK && failure.use == XIR_CALLBACK_PATH_KEPT && i < roots->callback_paths; ++i) {
        const XirCallbackPath path = roots->callback_path[i];
        for (uint32_t u = uses.heads[path.function]; status == XR_XIR_OK && u && failure.use == XIR_CALLBACK_PATH_KEPT;
            u = uses.items[u - 1].next) {
            const EffectFunctionUse *use = &uses.items[u - 1];
            status = xir_receive_step(control, &progress);
            if (status != XR_XIR_OK) break;
            failure = (XirCallbackPathFailure){effect_callback_path_use(&query, path, use), path};
            location.function = use->function;
            location.instruction = use->instruction;
            status = query.status;
        }
    }
    for (uint32_t i = 0; status == XR_XIR_OK && failure.use == XIR_CALLBACK_PATH_KEPT && i < roots->callback_paths; ++i) {
        failure.path = roots->callback_path[i];
        status = effect_callback_path_method(context, module, roots, control, failure.path, &failure);
        location.function = failure.path.function;
        location.instruction = failure.path.instruction;
    }
    effect_function_uses_free(&uses);
    if (status != XR_XIR_OK || failure.use == XIR_CALLBACK_PATH_KEPT) return status;
    roots->callback_path_failure = failure;
    if (diagnostic) *diagnostic = location;
    return XR_XIR_BAD_TYPE;
}

XR_FUNC XrXirStatus xir_effects_callback_path_failure(const XrXirEffects *effects, XirCallbackPathFailure *output) {
    if (!effects || !effects->checked_roots || !output) return XR_XIR_BAD_STRUCTURE;
    *output = effects->checked_roots->callback_path_failure;
    return XR_XIR_OK;
}
