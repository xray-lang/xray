/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_release_query.inc.c - Whether the end of an Iterator conflicts with a loan
 *
 * KEY CONCEPT:
 *   Only what a generator does behind a yield that its consumer leaves for good
 *   counts here: its cleanups, and the end of the Iterators that it holds
 *   itself. The instructions of the generator say what that uses.
 */

/* Marks the instructions that run when the generator ends at one of its yields. */
static bool effect_closer_runs(EffectModuleQuery *q, EffectCloser *closer) {
    if (closer->runs) return true;
    const XrXirFunction *body = &q->module->functions[closer->function];
    uint8_t *runs = xir_compile_calloc(q->context, (size_t) body->instruction_count + 1, 1, &q->status);
    uint8_t *reached = xir_compile_calloc(q->context, body->block_count, 1, &q->status);
    uint32_t *order = xir_compile_calloc(q->context, body->block_count, sizeof(*order), &q->status);
    uint32_t count = 0;
    for (uint32_t b = 0; runs && reached && order && b < body->block_count; ++b) {
        const XrXirBlock *block = &body->blocks[b];
        bool yields = false;
        for (uint32_t i = block->first; i < block->first + block->count; ++i) yields |= body->instructions[i].op == XR_XIR_GENERATOR_YIELD;
        if (!yields || !block->unwind || reached[block->unwind - 1]) continue;
        reached[block->unwind - 1] = 1;
        order[count++] = block->unwind - 1;
    }
    for (uint32_t at = 0; at < count; ++at) {
        const XrXirBlock *block = &body->blocks[order[at]];
        memset(runs + block->first, 1, block->count);
        uint32_t targets[3], edges = xr_xir_block_successors(body, order[at], targets);
        for (uint32_t e = 0; e < edges; ++e) {
            if (reached[targets[e]]) continue;
            reached[targets[e]] = 1;
            order[count++] = targets[e];
        }
    }
    xr_compile_resources_free(order);
    xr_compile_resources_free(reached);
    if (q->status == XR_XIR_OK) closer->runs = runs;
    else xr_compile_resources_free(runs);
    return q->status == XR_XIR_OK;
}

/* Whether instruction I of the generator names the storage of TARGET, or for a
 * field uses a value that leads to its object. */
static bool effect_closer_names(const EffectModuleQuery *q, uint32_t i, EffectModuleTarget target) {
    const XrXirTypes *types = q->module->types;
    const XrXirFunction *body = &q->module->functions[q->function];
    const XrXirInstruction *op = &body->instructions[i];
    const bool table = xr_xir_op_uses_operand_table(op->op);
    const uint32_t count = xir_instruction_operand_count(body, op, q->module), step = op->op == XR_XIR_PHI ? 2u : 1u;
    for (uint32_t a = step - 1u; op->op != XR_XIR_RELEASE && a < count; a += step) {
        const uint32_t operand = table ? body->operands[op->args[0] + a] : op->args[a];
        uint32_t slot = UINT32_MAX;
        if (target.kind == EFFECT_MODULE_FIELD) {
            const XrXirType type = xr_xir_place_type(types, body, operand);
            if (effect_module_object_type(types, type) && effect_module_target_type(target, type)) return true;
        } else if (target.kind == EFFECT_MODULE_CAPTURE) {
            if (xir_storage_root(types, body, operand) == target.identity) return true;
        } else if (xir_module_slot_root(q->module, body, operand, &slot) &&
            (slot == target.identity || target.identity == UINT32_MAX)) return true;
    }
    return false;
}

/* Whether the end of the generator that Q asks about uses TARGET. What the
 * generator writes, its terms say; what it uses in any way, its operands do. */
static bool effect_closer_uses(EffectModuleQuery *q, const EffectCloser *closer, EffectModuleTarget target,
    XirModuleBorrowConflict *conflict) {
    const XrXirFunction *body = &q->module->functions[closer->function];
    const EffectCheckedRoots *roots = q->roots;
    for (uint32_t s = roots->node[roots->function[closer->function].root].module_seeds; s != UINT32_MAX; s = roots->module_seed[s].next) {
        const EffectModuleSeed seed = roots->module_seed[s];
        if (seed.property == target.property && seed.instruction < body->instruction_count &&
            closer->runs[seed.instruction] && effect_module_target_matches(q, target, (EffectModuleMember) {.kind = seed.kind,
                .identity = seed.identity})) return true;
    }
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        if (!closer->runs[i]) continue;
        if (target.property == EFFECT_MODULE_ACCESS && effect_closer_names(q, i, target)) return true;
        if (effect_module_borrow_conflict(q, &body->instructions[i], i, UINT32_MAX, target, conflict)) return true;
    }
    return false;
}

/* A generator knows a variable of the function around it as one of its own
 * captures. Which one, its type has to say. */
static bool effect_closer_conflict(const EffectModuleQuery *q, EffectCloser *closer, EffectModuleTarget target,
    XirModuleBorrowConflict *conflict, XrXirStatus *status) {
    const XrXirTypes *types = q->module->types;
    const XrXirFunction *body = &q->module->functions[closer->function];
    EffectModuleQuery inner = {.context = q->context, .roots = q->roots, .module = q->module, .function = closer->function, .ends = true};
    bool found = false;
    if (effect_closer_runs(&inner, closer)) {
        if (target.kind != EFFECT_MODULE_VARIABLE && target.kind != EFFECT_MODULE_CAPTURE) {
            found = effect_closer_uses(&inner, closer, target, conflict);
        } else {
            const XrXirType lent = xr_xir_contents(types, xr_xir_operand_type(&q->module->functions[q->function], target.identity));
            const uint32_t captures = q->roots->function[closer->function].capture_count;
            for (uint32_t c = 0; !found && c < captures; ++c) {
                if (!xr_xir_type_is_cell(types, body->parameters[c]) || xr_xir_cell_element(types, body->parameters[c]) != lent) continue;
                target.kind = EFFECT_MODULE_CAPTURE;
                target.identity = c;
                found = effect_closer_uses(&inner, closer, target, conflict);
            }
        }
    }
    *status = inner.status;
    return found && inner.status == XR_XIR_OK;
}

/* Whether the end of a value of TYPE conflicts with a loan of TARGET. A cleanup
 * can end another Iterator, which asks the same of the generators not met yet. */
static bool effect_module_conflict_ended(EffectModuleQuery *q, XrXirType type, EffectModuleTarget target,
    XirModuleBorrowConflict *conflict) {
    EffectCheckedRoots *roots = q->roots;
    if (!roots->closers || q->status != XR_XIR_OK) return false;
    if (!roots->ended_reach) roots->ended_reach = xir_compile_calloc(q->context, 1, sizeof(*roots->ended_reach), &q->status);
    XirTypeReach *reach = roots->ended_reach ? xir_type_reach(q->context, roots->terms ? &roots->terms->types : q->module->types,
        roots->ended_reach, &q->status) : NULL;
    if (!reach) return false;
    if (!q->ends && ++roots->closer_round == 0) {
        for (uint32_t c = 0; c < roots->closers; ++c) roots->closer[c].round = 0;
        roots->closer_round = 1;
    }
    for (uint32_t c = 0; c < roots->closers; ++c) {
        EffectCloser *closer = &roots->closer[c];
        if (closer->round == roots->closer_round ||
            !xir_type_reaches(reach, effect_release_target(roots, q->module->functions[closer->function].result), type)) continue;
        closer->round = roots->closer_round;
        XirModuleBorrowConflict found = {0};
        if (!effect_closer_conflict(q, closer, target, &found, &q->status)) {
            if (q->status != XR_XIR_OK) return false;
            continue;
        }
        effect_module_conflict_target(target, conflict);
        conflict->access_function = found.ends ? found.access_function : closer->function;
        conflict->access_instruction = UINT32_MAX;
        conflict->unknown = found.unknown;
        conflict->ends = true;
        return true;
    }
    return false;
}

/* Checks what instruction OP itself ends. Running an Iterator whose generator is
 * known says all that its end can use. */
static bool effect_module_conflict_release(EffectModuleQuery *q, uint32_t instruction, EffectModuleTarget target,
    XirModuleBorrowConflict *conflict) {
    if (!q->roots->closers) return false;
    const XrXirTypes *types = q->module->types;
    const XrXirFunction *body = &q->module->functions[q->function];
    uint32_t holder;
    const XrXirType type = effect_release_type(types, body, &body->instructions[instruction], &holder);
    if (type == XR_XIR_NEVER || xir_type_plain(type)) return false;
    XirTypeReach *reach = xir_type_reach(q->context, types, q->roots->reach, &q->status);
    if (!reach || effect_release_idle(q->roots, reach, types, body, instruction)) return false;
    if (holder != UINT32_MAX && effect_iterator_type(types, type)) {
        const EffectCheckFunction row = q->roots->function[q->function];
        const uint32_t place = xr_xir_borrowed_binding(body, holder);
        const bool stored = xr_xir_place_kind(body, place) != XR_XIR_PLACE_NONE ||
            xr_xir_type_is_cell(types, xr_xir_operand_type(body, place));
        XirModuleBorrowConflict runs = {0};
        if (!effect_module_conflict_set(q, (stored ? row.contents : row.first) + place, target.property, target, &runs)) return false;
    }
    return effect_module_conflict_ended(q, type, target, conflict);
}

XR_FUNC bool xir_effects_ends_iterator(const XrXirEffects *effects, const XrXirModule *module, uint32_t function,
    uint32_t instruction) {
    const EffectCheckedRoots *roots = effects ? effects->checked_roots : NULL;
    if (!roots || !roots->closers || function >= roots->templates) return false;
    const XrXirFunction *body = &module->functions[function];
    uint32_t holder;
    const XrXirType type = effect_release_type(module->types, body, &body->instructions[instruction], &holder);
    return type != XR_XIR_NEVER && !xir_type_plain(type);
}
