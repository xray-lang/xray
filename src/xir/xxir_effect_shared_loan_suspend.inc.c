/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_shared_loan_suspend.inc.c - Check what a suspension point leaves behind
 *
 * KEY CONCEPT:
 *   Call-site effects, live demand, and storage roots are independent facts.
 *   A cancelled wait also enters the unwind tree of its block, which reads
 *   values as that wait left them.
 */
#include "xxir_initialization.h"
#include "xxir_lifetime.h"
#include "xxir_view_liveness_internal.h"
#include "xxir_view_roots_internal.h"

typedef struct EffectSharedLoan {
    EffectCheckBuild *build;
    XirEffectInput input;
    XirViewRootResolver *resolver;
    XrXirDiagnostic *diagnostic;
    uint8_t *facts;
} EffectSharedLoan;

/* Whether the variable ROOT is one that a closure uses too. */
static bool effect_captured_root(const EffectCheckedRoots *roots, const XrXirModule *module, uint32_t function, uint32_t root) {
    const EffectCheckFunction row = roots->function[function];
    if (root < row.capture_count) return xr_xir_type_is_cell(module->types, module->functions[function].parameters[root]);
    for (uint32_t m = roots->node[row.first + root].module_sets[EFFECT_MODULE_ORIGIN]; m != UINT32_MAX;
        m = roots->module_member[m].next)
        if (roots->module_member[m].kind == EFFECT_MODULE_VARIABLE) return true;
    return false;
}

/* Whether other code can write what ROOT keeps while the lender waits. */
static bool effect_shared_root(const EffectSharedLoan *check, uint32_t function, uint32_t root) {
    const XrXirModule *module = check->input.module;
    const XrXirFunction *body = &module->functions[function];
    if (effect_captured_root(check->build->roots, module, function, root)) return true;
    switch (xr_xir_root_lifetime(module->types, body, root)) {
    case XR_XIR_LIFETIME_STATIC:
        return module->declarations->slots[body->instructions[root - body->parameter_count].immediate].mutable;
    case XR_XIR_LIFETIME_LONG:
        return true;
    default: return false;
    }
}

/* The root of the path or the loan that VALUE names. */
static uint32_t effect_loan_root(const XrXirFunction *body, uint32_t value) {
    for (uint32_t steps = 0; steps < body->instruction_count && value >= body->parameter_count; ++steps) {
        const XrXirInstruction *op = &body->instructions[value - body->parameter_count];
        switch (op->op) {
        case XR_XIR_FIELD_PLACE: case XR_XIR_INDEX_PLACE: case XR_XIR_UNWRAP_PLACE: case XR_XIR_PLACE_BORROW:
        case XR_XIR_RANGE_BORROW: case XR_XIR_COPY: case XR_XIR_OWNED_RETAIN:
        case XR_XIR_PLACE_LOAN: case XR_XIR_LOAN_PLACE: case XR_XIR_LOAN_OWNER:
            if (!effect_module_first_operand(body, op, &value)) return value;
            break;
        default: return value;
        }
    }
    return value;
}

static XrXirStatus effect_shared_loan_root(void *user, const XrXirCompileContext *context,
    const XrXirViewRootEvent *event) {
    (void)context;
    const EffectSharedLoan *check = user;
    const XrXirModule *module = check->input.module;
    if (event->kind == XR_XIR_VIEW_ROOT_MODULE && module->declarations->slots[event->root_value].mutable)
        return XR_XIR_BAD_TYPE;
    if (event->kind == XR_XIR_VIEW_ROOT_CELL && effect_shared_root(check, event->root_function, event->root_value))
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
    XrXirStatus status = XR_XIR_OK;
    if (effect_shared_root(check, function, effect_loan_root(body, value))) status = XR_XIR_BAD_TYPE;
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
            status == XR_XIR_BAD_TYPE ? XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND : XR_XIR_DIAGNOSTIC_NONE,
            status == XR_XIR_BAD_TYPE ? value + 1u : 0};
    return status;
}

static XrXirStatus effect_shared_loan_live(void *user, const XrXirCompileContext *context,
    const XrXirViewLiveEvent *event) {
    (void)context;
    EffectSharedLoan *check = user;
    if (event->kind != XR_XIR_VIEW_LIVE_INSTRUCTION || !(check->facts[event->instruction] & XIR_INSTRUCTION_SUSPENDS)) return XR_XIR_OK;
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

/* A cleanup that a cancelled wait runs may read only what every such wait
 * leaves in place. Before the effects were closed a call that never waits
 * looked like one that does, so this could not be decided earlier. A timed
 * test can also stop at the jump that closes a loop. */
static XrXirStatus effect_unwind_values(EffectSharedLoan *check, uint32_t function) {
    const XrXirFunction *body = &check->input.module->functions[function];
    for (uint32_t i = 0; i < body->instruction_count && effect_check_poll(check->build); ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        check->facts[i] &= XIR_INSTRUCTION_SUSPENDS;
        if (!check->facts[i] || xr_xir_instruction_may_cancel(op)) continue;
        /* A block would not name its unwind tree for any other operation. */
        if (op->op != XR_XIR_SCOPE_BEGIN && op->op != XR_XIR_SCOPE_JOIN) return XR_XIR_BAD_STRUCTURE;
        check->facts[i] = 0;
    }
    bool timed = xr_xir_function_timed_test(check->input.module->declarations, function);
    for (uint32_t b = 0; timed && b < body->block_count; ++b) {
        uint32_t end = body->blocks[b].first + body->blocks[b].count - 1;
        if (body->blocks[b].unwind && body->instructions[end].op == XR_XIR_JUMP)
            check->facts[end] = XIR_INSTRUCTION_SUSPENDS;
    }
    return check->build->status != XR_XIR_OK ? check->build->status :
        xir_compile_unwind_values_check(check->build->memory, check->input.module, function, check->facts, check->diagnostic);
}

static XrXirStatus effect_shared_loan_function(EffectSharedLoan *check, uint32_t function) {
    EffectCheckBuild *build = check->build;
    const EffectCheckedRoots *roots = build->roots;
    const XrXirFunction *body = &check->input.module->functions[function];
    uint32_t node = roots->function[function].root;
    /* A generator hands its task to the consumer at each yield. */
    const XrXirDeclarations *declarations = check->input.module->declarations;
    const bool yields = declarations && (declarations->functions[function].promises & XR_XIR_FUNCTION_GENERATOR);
    if (!body->instruction_count || (!yields && !effect_checked_waits(roots, node) &&
        !xr_xir_function_timed_test(declarations, function))) return XR_XIR_OK;
    bool has_view = false, has_ref = false, unwinds = false;
    for (uint32_t b = 0; b < body->block_count; ++b) unwinds |= body->blocks[b].unwind != 0;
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
    if (build->status != XR_XIR_OK || (!has_view && !has_ref && !unwinds)) return build->status;
    if (body->instruction_count > build->memory->limits.frame_bytes) return XR_XIR_BUDGET;
    XrXirStatus status = XR_XIR_OK;
    check->facts = xir_compile_calloc(build->memory, body->instruction_count, 1, &status);
    if (!check->facts) return status;
    effect_instruction_facts(build, function, check->facts);
    for (uint32_t b = 0; status == XR_XIR_OK && b < body->block_count && effect_check_poll(build); ++b) {
        const XrXirBlock *block = &body->blocks[b];
        for (uint32_t i = block->first; status == XR_XIR_OK && i < block->first + block->count && effect_check_poll(build); ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (!(check->facts[i] & XIR_INSTRUCTION_SUSPENDS) || !effect_module_borrow_op(op->op)) continue;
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
    if (status == XR_XIR_OK && unwinds) status = effect_unwind_values(check, function);
    xr_compile_resources_free(check->facts);
    check->facts = NULL;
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
