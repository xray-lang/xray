/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_iterator_plan.inc.c - Project physical waits for the selected producers
 *
 * A receiver proof can exclude a waiting producer. The converse is false:
 * a parameter is opaque and yield parks a producer even when its caller
 * always gets an element synchronously. Only the selected executable knows
 * which producer bodies and test deadlines exist.
 */
#include "xxir_call_requirements.h"

static bool effect_iterator_pull_sync(const XrXirArtifact *artifact, uint32_t function, uint32_t instruction) {
    if (!artifact || artifact->module.stage != XR_XIR_CHECKED || function >= artifact->module.function_count)
        return false;
    EffectModuleProjection projection;
    uint32_t origin;
    if (effect_module_producer(artifact, &projection) != XR_XIR_OK ||
        effect_module_export_function(&projection, function, &origin) != XR_XIR_OK) return false;
    const XrXirArtifact *producer = projection.producer;
    const XrXirEffects *effects = producer->program_final ? producer->program_final : producer->checked_effects;
    if (!effects || !effect_final_outcomes(effects) || !effects->checked_roots ||
        !xir_effects_context_matches(&producer->context, effects, producer->module.function_count)) return false;
    const EffectCheckedRoots *roots = effects->checked_roots;
    const XrXirFunction *body = &producer->module.functions[origin];
    if (roots->templates != producer->module.function_count || origin >= roots->functions ||
        instruction >= body->instruction_count)
        return false;
    const XrXirInstruction *pull = &body->instructions[instruction];
    const XrXirInstruction *actual = &artifact->module.functions[function].instructions[instruction];
    const EffectCheckFunction *row = &roots->function[origin];
    if (!xr_xir_op_advances_iterator(pull->op) || actual->op != pull->op || actual->args[0] != pull->args[0] ||
        row->parameters != body->parameter_count || row->values != (uint64_t)body->parameter_count + body->instruction_count ||
        row->first >= roots->nodes || row->values > roots->nodes - row->first || pull->args[0] >= row->values ||
        !effect_iterator_type(producer->module.types, xr_xir_operand_type(body, pull->args[0]))) return false;
    return !effect_checked_suspend_mask(roots, row->first + pull->args[0]);
}

/* A missing producer set during admission must not prune a cleanup edge.
 * Once complete, a program with no generator needs no waiting frames. */
XR_FUNC bool xir_effects_iterator_waits(const XrXirArtifact *artifact, const XirIteratorPlan *plan,
    uint32_t function, uint32_t instruction) {
    if (!plan || !plan->complete || !artifact || function >= artifact->module.function_count) return true;
    const XrXirFunction *body = &artifact->module.functions[function];
    if (instruction >= body->instruction_count) return true;
    const XrXirInstruction *op = &body->instructions[instruction];
    if (!xr_xir_op_advances_iterator(op->op)) return true;
    XrXirType type = xr_xir_operand_type(body, op->args[0]);
    if (!effect_iterator_type(artifact->module.types, type)) return true;
    uint32_t input = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (input >= plan->type_count) return true;
    return plan->waits && plan->waits[input] && !effect_iterator_pull_sync(artifact, function, instruction);
}

XR_FUNC XrXirStatus xir_effects_iterator_plan(const XrXirArtifact *artifact, const uint32_t *selected,
    uint32_t count, XirLocalWait local, const void *context, XirIteratorPlan *empty) {
    if (!artifact || !local || !empty || empty->waits || empty->type_count || empty->complete || empty->cleanups ||
        (count && !selected) || count > artifact->module.function_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *module = &artifact->module;
    if (module->stage != XR_XIR_CHECKED || !module->declarations) return XR_XIR_BAD_STAGE;
    const XrXirCompileContext *memory = &artifact->context;
    const size_t types = module->types ? module->types->count : 0;
    XirIteratorPlan plan = {0};
    XrXirStatus status = XR_XIR_OK;
    XirCallUse *uses = NULL;
    uint32_t edges = 0, capacity = 0;
    size_t *heads = NULL;
    bool seeded = false, pulls = false;
    /* A cycle of pulls cannot introduce a physical wait. Collect local
     * waits and cleanup obligations before allocating any reverse edges. */
    for (uint32_t n = count; n; --n) {
        uint32_t f = selected[n - 1];
        if (f >= module->function_count) { status = XR_XIR_BAD_STRUCTURE; goto done; }
        if (!(module->declarations->functions[f].promises & XR_XIR_FUNCTION_GENERATOR)) continue;
        const XrXirFunction *body = &module->functions[f];
        if (!effect_iterator_type(module->types, body->result)) { status = XR_XIR_BAD_TYPE; goto done; }
        if (!plan.waits) {
            plan.waits = xir_compile_calloc(memory, types, 1, &status);
            if (!plan.waits) goto done;
        }
        uint32_t result = (uint32_t)body->result - XR_XIR_CONSTRUCTED_TYPE_BASE;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op == XR_XIR_CLEANUP_ENTER || op->op == XR_XIR_CLEANUP_ENTER_ERROR) plan.cleanups = true;
            if (plan.waits[result]) {
                if (plan.cleanups) break;
                continue;
            }
            if (op->op == XR_XIR_GENERATOR_YIELD) continue;
            if (xr_xir_op_advances_iterator(op->op)) {
                XrXirType type = xr_xir_operand_type(body, op->args[0]);
                if (!effect_iterator_type(module->types, type)) { status = XR_XIR_BAD_TYPE; goto done; }
                if (type != body->result) pulls = true;
                continue;
            }
            if (!local(context, f, i)) continue;
            plan.waits[result] = 1;
            seeded = true;
        }
    }
    /* Only bodies still waiting for a decision need dependencies. Their
     * pull operands and result types were checked in the first traversal. */
    for (uint32_t n = seeded && pulls ? count : 0; n; --n) {
        uint32_t f = selected[n - 1];
        if (!(module->declarations->functions[f].promises & XR_XIR_FUNCTION_GENERATOR)) continue;
        const XrXirFunction *body = &module->functions[f];
        uint32_t result = (uint32_t)body->result - XR_XIR_CONSTRUCTED_TYPE_BASE;
        if (plan.waits[result]) continue;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (!xr_xir_op_advances_iterator(op->op)) continue;
            XrXirType type = xr_xir_operand_type(body, op->args[0]);
            if (type == body->result || effect_iterator_pull_sync(artifact, f, i)) continue;
            uint32_t input = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (plan.waits[input]) {
                plan.waits[result] = 1;
                break;
            }
            if (!heads) {
                heads = xir_compile_calloc(memory, types, sizeof(*heads), &status);
                if (!heads) goto done;
                for (size_t t = 0; t < types; ++t) heads[t] = SIZE_MAX;
            }
            /* Repeated pulls of the same input in a body share one edge. */
            if (heads[input] != SIZE_MAX && uses[heads[input]].caller == result) continue;
            if (edges == capacity) {
                XirCallUse *next = xir_compile_array_grow(memory, uses, edges, sizeof(*uses), &capacity, &status);
                if (!next) goto done;
                uses = next;
            }
            uses[edges] = (XirCallUse){result, heads[input]};
            heads[input] = edges++;
        }
    }
    if (edges) {
        size_t *queue = xir_compile_calloc(memory, types, sizeof(*queue), &status);
        if (!queue) goto done;
        xir_require_callers(types, heads, uses, plan.waits, 1, queue);
        xr_compile_resources_free(queue);
    }
    plan.type_count = types;
    plan.complete = true;
    *empty = plan;
done:
    xr_compile_resources_free(heads);
    xr_compile_resources_free(uses);
    if (!plan.complete) xr_compile_resources_free(plan.waits);
    return status;
}
