/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_shared_loan_suspend.inc.c - Check shared loans at suspension points
 *
 * KEY CONCEPT:
 *   Call-site effects, live demand, and storage roots are independent facts.
 */
#include "xxir_view_liveness_internal.h"
#include "xxir_view_roots_internal.h"

typedef struct EffectSharedLoan {
    EffectCheckBuild *build;
    XirEffectInput input;
    XirViewRootResolver *resolver;
    XrXirDiagnostic *diagnostic;
    uint8_t *suspends;
} EffectSharedLoan;

/* Direct invocations can substitute a nonsuspending callback even when the
 * callee's open declaration may suspend. Read the target equation and apply
 * its actual arguments without merging any other site in the caller. */
static bool effect_shared_loan_call_may_suspend(const EffectCheckedRoots *roots,
    const EffectCheckCall *call) {
    const EffectCheckFunction *callee = &roots->function[roots->node[call->target].function];
    if (call->target != callee->root || call->fixed_effects ||
        call->protocol == EFFECT_CALL_WORKER_SPAWN || call->protocol == EFFECT_CALL_MAIN_SPAWN) return false;
    const uint64_t *terms = effect_check_suspend_bits(roots, call->target);
    if (terms[0] & 3u) return true;
    for (uint64_t term = 0; term < (uint64_t)callee->parameters * 2; ++term) {
        if (!(terms[(term + 2) / 64] & (UINT64_C(1) << ((term + 2) % 64)))) continue;
        uint32_t parameter = (uint32_t)(term % callee->parameters);
        bool contents = term >= callee->parameters;
        if (parameter >= call->count) {
            if (call->protocol == 1 && roots->node[(contents ? callee->contents : callee->first) + parameter].suspend_bound)
                return true;
            continue;
        }
        if (call->suspend_projected) {
            bool substituted = false;
            for (uint32_t a = call->suspend_actuals; a != UINT32_MAX; a = roots->suspend_actual[a].next) {
                const EffectCheckSuspendActual *actual = &roots->suspend_actual[a];
                if (actual->parameter != term) continue;
                substituted = true;
                if (actual->formula ? effect_checked_suspend_mask(roots, actual->source) != 0 :
                    (effect_check_suspend_bits(roots, actual->source)[0] & 3u) != 0) return true;
            }
            if (substituted) continue;
        }
        uint32_t argument = roots->argument[call->first + parameter];
        if (contents) {
            const EffectCheckFunction *caller = &roots->function[roots->node[argument].function];
            argument = caller->contents + argument - caller->first;
        }
        if (effect_checked_suspend_mask(roots, argument)) return true;
    }
    return false;
}

static XrXirStatus effect_shared_loan_root(void *user, const XrXirCompileContext *context,
    const XrXirViewRootEvent *event) {
    (void)context;
    const EffectSharedLoan *check = user;
    const XrXirModule *module = check->input.module;
    if (event->kind == XR_XIR_VIEW_ROOT_MODULE) return XR_XIR_BAD_TYPE;
    if (event->kind == XR_XIR_VIEW_ROOT_CELL && event->root_function != event->function)
        return XR_XIR_BAD_TYPE;
    for (uint32_t p = 0; p < event->step_count; ++p)
        if (event->steps[p].operation == XR_XIR_FIELD_PLACE &&
            xr_xir_type_is_class(module->types, event->steps[p].container)) return XR_XIR_BAD_TYPE;
    return XR_XIR_OK;
}

static XrXirStatus effect_shared_loan_check(EffectSharedLoan *check, uint32_t function,
    uint32_t block, uint32_t point, uint32_t value) {
    const XrXirModule *module = check->input.module;
    const XrXirFunction *body = &module->functions[function];
    uint32_t root = 0;
    XrXirStatus status = XR_XIR_OK;
    if (xir_module_slot_root(module, body, value, &root) ||
        effect_module_lent_field(module->types, body, value, &root)) status = XR_XIR_BAD_TYPE;
    else if (effect_module_view_type(module->types, xr_xir_operand_type(body, value))) {
        if (!check->resolver)
            status = xir_compile_view_root_resolver_new(check->build->memory, check->input, &check->resolver, NULL);
        if (status == XR_XIR_OK) {
            XirViewRootRequest request = {.function=function,.value=value,.instruction=point};
            status = xir_compile_view_root_resolver_query(check->resolver, &request,
                effect_shared_loan_root, check, NULL, check->build->control);
        }
    }
    if (status != XR_XIR_OK && check->diagnostic)
        *check->diagnostic = (XrXirDiagnostic){status,function,block,point,
            status == XR_XIR_BAD_TYPE ? XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND : XR_XIR_DIAGNOSTIC_NONE,0};
    return status;
}

static XrXirStatus effect_shared_loan_live(void *user, const XrXirCompileContext *context,
    const XrXirViewLiveEvent *event) {
    (void)context;
    EffectSharedLoan *check = user;
    if (event->kind != XR_XIR_VIEW_LIVE_INSTRUCTION || !check->suspends[event->instruction]) return XR_XIR_OK;
    const XrXirFunction *body = &check->input.module->functions[event->function];
    for (uint32_t p = 0; p < event->before.count; ++p) {
        if (!effect_check_poll(check->build)) return check->build->status;
        if (!(event->before.bits[p / 64] & (UINT64_C(1) << (p % 64)))) continue;
        uint32_t value = event->before.values[p];
        if (!effect_module_view_type(check->input.module->types, xr_xir_operand_type(body, value))) continue;
        XrXirStatus status = effect_shared_loan_check(check, event->function, event->block, event->instruction, value);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

static XrXirStatus effect_shared_loan_function(EffectSharedLoan *check, uint32_t function) {
    EffectCheckBuild *build = check->build;
    const EffectCheckedRoots *roots = build->roots;
    const XrXirFunction *body = &check->input.module->functions[function];
    uint32_t node = roots->function[function].root;
    if (!body->instruction_count || !effect_checked_suspend_mask(roots, node)) return XR_XIR_OK;
    bool has_view = false, has_ref = false;
    for (uint32_t p = 0; p < body->parameter_count && effect_check_poll(build); ++p)
        has_view |= effect_module_view_type(check->input.module->types, body->parameters[p]);
    for (uint32_t i = 0; i < body->instruction_count && effect_check_poll(build); ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        has_view |= effect_module_view_type(check->input.module->types, op->type);
        if (effect_module_borrow_op(op->op))
            for (uint32_t a = 0; a < op->args[1]; ++a)
                has_ref |= effect_module_loan_operand(check->input.module->types, body,
                    body->operands[op->args[0] + a]);
    }
    if (build->status != XR_XIR_OK || (!has_view && !has_ref)) return build->status;
    if (body->instruction_count > build->memory->limits.frame_bytes) return XR_XIR_BUDGET;
    XrXirStatus status = XR_XIR_OK;
    check->suspends = xir_compile_calloc(build->memory, body->instruction_count, 1, &status);
    if (!check->suspends) return status;
    for (uint32_t c = roots->node[node].calls; c != UINT32_MAX && effect_check_poll(build); c = roots->call[c].next) {
        const EffectCheckCall *call = &roots->call[c];
        if (call->instruction < body->instruction_count && effect_shared_loan_call_may_suspend(roots, call))
            check->suspends[call->instruction] = 1;
    }
    for (uint32_t b = 0; status == XR_XIR_OK && b < body->block_count && effect_check_poll(build); ++b) {
        const XrXirBlock *block = &body->blocks[b];
        for (uint32_t i = block->first; status == XR_XIR_OK && i < block->first + block->count && effect_check_poll(build); ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            XrXirFunctionEffects effect = {0};
            effect_seed_opcode(op->op, &effect);
            check->suspends[i] |= effect.suspend == XR_XIR_EFFECT_MAY || (effect_iterator_pull(op->op) &&
                effect_checked_suspend_mask(roots, roots->function[function].first + op->args[0]));
            if (!check->suspends[i] || !effect_module_borrow_op(op->op)) continue;
            for (uint32_t a = 0; status == XR_XIR_OK && a < op->args[1]; ++a) {
                uint32_t value = body->operands[op->args[0] + a];
                if (effect_module_loan_operand(check->input.module->types, body, value))
                    status = effect_shared_loan_check(check, function, b, i, value);
            }
        }
    }
    if (status == XR_XIR_OK) status = build->status;
    if (status == XR_XIR_OK && has_view)
        status = xir_compile_view_liveness_function_verified(build->memory, check->input.module,
            function, effect_shared_loan_live, check, NULL, build->control);
    xr_compile_resources_free(check->suspends);
    check->suspends = NULL;
    return status;
}

static XrXirStatus effect_shared_loans_suspend(EffectCheckBuild *build, XirEffectInput input,
    XrXirDiagnostic *diagnostic) {
    EffectSharedLoan check = {.build=build,.input=input,.diagnostic=diagnostic};
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t f = 0; status == XR_XIR_OK && f < input.module->function_count; ++f)
        status = effect_shared_loan_function(&check, f);
    xir_compile_view_root_resolver_free(check.resolver);
    return status;
}
