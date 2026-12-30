/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_test_plan.c - Read-only consumers of the owned test plan
 */
#include "xlir_test_plan_internal.h"
#include "xlir_internal.h"

XR_FUNC bool xr_lir_test_plan_catalog(const XrLirTestPlan *plan, XrLirTestCatalogView *output) {
    if (!plan || !plan->catalog || !output) return false;
    *output = (XrLirTestCatalogView){plan->source_sha256, plan->catalog, plan->role_count};
    return true;
}

XR_FUNC XrLirFunction xr_lir_test_plan_initializer(const XrLirTestPlan *plan) {
    return plan ? plan->lowered.entry : (XrLirFunction){0};
}

XR_FUNC uint32_t xr_lir_test_plan_role_count(const XrLirTestPlan *plan) {
    return plan ? plan->role_count : 0;
}

XR_FUNC XrLirStatus xr_lir_test_plan_role_at(const XrLirTestPlan *plan, uint32_t ordinal,
    XrLirTestPlanRole *output) {
    if (!plan || ordinal >= plan->role_count || !output) return XR_LIR_INVALID_ARGUMENT;
    const XrLirTestBinding *role = &plan->roles[ordinal];
    XrLirTestPlanRole view = {.role = role->role, .name = role->name, .name_length = role->name_length,
        .timeout_milliseconds = role->timeout_milliseconds, .panic_code = role->panic_code, .synchronous = role->synchronous};
    if (role->function != UINT32_MAX && role->role != XR_XIR_TEST_ROLE_SKIP) {
        XrLirStatus status = xr_lir_function_at(plan->lowered.module, role->function, &view.function);
        if (status != XR_LIR_OK) return status;
    }
    *output = view;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_test_plan_check_role(const XrLirTestPlan *plan, uint32_t ordinal,
    XrLirFunction function) {
    XrLirTestPlanRole role;
    if (!function.id || xr_lir_test_plan_role_at(plan, ordinal, &role) != XR_LIR_OK ||
        function.module != role.function.module || function.id != role.function.id)
        return XR_LIR_INVALID_ARGUMENT;
    return XR_LIR_OK;
}

XR_FUNC const char *xr_lir_test_plan_select_deadline(const XrLirTestPlan *plan, uint32_t ordinal,
    const XrLirFunction *actions, uint32_t count, uint32_t milliseconds, XrLirTestDeadline *output) {
    XrLirTestPlanRole role;
    XrLirFunction initializer = xr_lir_test_plan_initializer(plan);
    if (!milliseconds || milliseconds > INT32_MAX || !output || !actions || !count || !initializer.module ||
        count > xr_lir_function_count(initializer.module) ||
        xr_lir_test_plan_role_at(plan, ordinal, &role) != XR_LIR_OK || role.role != XR_XIR_TEST_ROLE_TEST ||
        !plan->roles[ordinal].automatic_deadline || !role.function.id)
        return "deadline requires a test role that declares one";
    if (milliseconds != role.timeout_milliseconds)
        return "deadline budget differs from the Checked test declaration";
    uint32_t action = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (actions[i].module != role.function.module || actions[i].id != role.function.id) continue;
        if (action) return "deadline action appears twice";
        action = i + 1;
    }
    if (!action) return "deadline action is not selected";
    /* The session schedules the error boundary. Its guarded callee owns
     * the checks and cleanup, so compile the deadline into that body. */
    const XrLirFunctionData *boundary = &initializer.module->functions[role.function.id - 1];
    if (!boundary->test_error_boundary || !boundary->entry || boundary->entry > boundary->block_count)
        return "deadline requires a test error boundary";
    const XrLirBlockData *entry = &boundary->blocks[boundary->entry - 1];
    if (entry->instruction_count != 1 || entry->instructions[0].view.op != XR_LIR_INVOKE)
        return "deadline requires a direct test action";
    uint32_t body = entry->instructions[0].view.callee;
    if (!body || body > initializer.module->function_count) return "deadline requires a valid test action";
    *output = (XrLirTestDeadline){.action=action, .function=body, .milliseconds=milliseconds};
    return NULL;
}

XR_FUNC uint32_t xr_lir_test_plan_deadline_count(const XrLirTestPlan *plan) {
    uint32_t count = 0;
    for (uint32_t i = 0; plan && i < plan->role_count; ++i)
        count += plan->roles[i].automatic_deadline;
    return count;
}

XR_FUNC const char *xr_lir_test_plan_select_deadlines(const XrLirTestPlan *plan,
    const XrLirFunction *actions, uint32_t action_count, XrLirTestDeadline *items, uint32_t deadline_count) {
    if (!plan || deadline_count != xr_lir_test_plan_deadline_count(plan) || (deadline_count && !items))
        return "invalid deadline inventory for this test plan";
    uint32_t next = 0;
    for (uint32_t i = 0; i < plan->role_count; ++i) {
        if (!plan->roles[i].automatic_deadline) continue;
        const char *error = xr_lir_test_plan_select_deadline(plan, i, actions, action_count,
            plan->roles[i].timeout_milliseconds, &items[next]);
        if (error) return error;
        ++next;
    }
    return NULL;
}

/* Control only moves forward through a function between two probes. */
static bool deadline_forward(const XrLirModule *m, uint32_t function) {
    for (uint32_t b = 0; b < m->functions[function - 1].block_count; ++b) {
        bool repeat;
        if (xr_lir_block_may_repeat(m, (XrLirBlock){m, function, b + 1}, &repeat) != XR_LIR_OK || repeat) return false;
    }
    return true;
}

static bool deadline_text(const XrLirModule *m, uint32_t function, uint32_t depth);

/* What compares values and makes their text for a failed expectation. */
static bool deadline_text_step(const XrLirModule *m, const XrLirInstructionView *op, uint32_t depth) {
    switch (op->op) {
    case XR_LIR_CONST: case XR_LIR_ICMP: case XR_LIR_FCMP: case XR_LIR_INTCAST: case XR_LIR_FCAST:
    case XR_LIR_STRING_LITERAL: case XR_LIR_STRING_I64: case XR_LIR_STRING_F64: case XR_LIR_STRING_CONCAT:
    case XR_LIR_STRING_EQUAL: case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN:
    case XR_LIR_STRING_RETAIN: case XR_LIR_STRING_DROP:
    case XR_LIR_CONDBR: case XR_LIR_BR: case XR_LIR_RET: return true;
    /* A scalar formatter can take the traversal counter by reference without
     * using it. Only its frame slot is inert: reads, writes and escapes are
     * excluded here and in every callee. */
    case XR_LIR_CELL_NEW: return op->type == XR_LIR_I64_CELL;
    case XR_LIR_CALL: return deadline_text(m, op->callee, depth);
    default: return xr_lir_display_point(m, op);
    }
}

/* A function that only compares such values or only makes their text. */
enum { DEADLINE_TEXT_DEPTH = 8 };
static bool deadline_text(const XrLirModule *m, uint32_t function, uint32_t depth) {
    const XrLirFunctionData *text = function && function <= m->function_count ? &m->functions[function - 1] : NULL;
    if (!text || depth == DEADLINE_TEXT_DEPTH || text->kind == XR_LIR_FUNCTION_EXTERNAL || text->may_suspend ||
        text->error || (text->result != XR_LIR_STRING && text->result != XR_LIR_I1) || text->test_deadline_guarded || text->test_error_boundary ||
        !deadline_forward(m, function)) return false;
    for (uint32_t b = 0; b < text->block_count; ++b) {
        const XrLirBlockData *block = &text->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i)
            if (!deadline_text_step(m, &block->instructions[i].view, depth + 1)) return false;
    }
    return true;
}

/* A comparison may finish by constructing TestFailure, with the text of its
 * values. Only an acyclic leaf that cannot suspend or perform I/O is safe
 * between probes. */
static bool deadline_expectation(const XrLirModule *m, const XrLirFunctionData *body,
    const XrLirInstructionView *invoke) {
    const XrLirFunctionData *leaf = &m->functions[invoke->callee - 1];
    if (invoke->op != XR_LIR_INVOKE || !body->test_deadline_guarded || leaf->may_suspend ||
        leaf->error != body->error || leaf->result != XR_LIR_UNIT ||
        leaf->test_deadline_guarded || leaf->test_error_boundary || !deadline_forward(m, invoke->callee)) return false;
    bool failure = false;
    for (uint32_t b = 0; b < leaf->block_count; ++b) {
        const XrLirBlockData *block = &leaf->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            if (op->op == XR_LIR_SUM_NEW && op->type == body->error) failure = true;
            else if (op->op != XR_LIR_RETURN_ERROR && !deadline_text_step(m, op, 0)) return false;
        }
    }
    return failure;
}

/* Only a terminal timer in a forward-only scalar wrapper can consume the
 * root's budget. Its caller must poll before resuming the guest body. */
static bool deadline_timer(const XrLirModule *m, const XrLirFunctionData *body,
    const XrLirBlockData *caller, uint32_t position) {
    const XrLirInstructionView *call = &caller->instructions[position].view;
    const XrLirFunctionData *leaf = &m->functions[call->callee - 1];
    if (call->op != XR_LIR_CALL || !body->test_deadline_guarded || !body->may_suspend ||
        !leaf->may_suspend || leaf->error || leaf->result != XR_LIR_UNIT ||
        leaf->test_deadline_guarded || leaf->test_error_boundary ||
        leaf->parameter_count != 1 || leaf->parameter_types[0] != XR_LIR_I64) return false;
    const XrLirBlockData *resume = caller;
    uint32_t next = position + 1;
    if (next + 2 == caller->instruction_count && caller->instructions[next].view.op == XR_LIR_FAIL_STATUS &&
        caller->instructions[next + 1].view.op == XR_LIR_FAIL_BR) {
        resume = &body->blocks[caller->instructions[next + 1].view.edges[0].target - 1];
        next = 0;
    }
    if (next >= resume->instruction_count) return false;
    const XrLirInstructionView *poll = &resume->instructions[next].view;
    if (poll->op != XR_LIR_TEST_DEADLINE) return false;
    bool timer = false;
    for (uint32_t b = 0; b < leaf->block_count; ++b) {
        const XrLirBlockData *block = &leaf->blocks[b];
        bool repeat;
        if (xr_lir_block_may_repeat(m, (XrLirBlock){m, call->callee, b + 1}, &repeat) != XR_LIR_OK ||
            repeat) return false;
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *op = &block->instructions[i].view;
            switch (op->op) {
            case XR_LIR_CONST: case XR_LIR_ICMP: case XR_LIR_BR: case XR_LIR_CONDBR:
            case XR_LIR_FAIL_STATUS: case XR_LIR_FAIL_BR: case XR_LIR_FAIL_RETURN: case XR_LIR_RET: break;
            case XR_LIR_CALL_NATIVE:
                if (!xr_native_entry_delay(xr_native_entry((uint32_t)op->bits))) return false;
                timer = true;
                break;
            default: return false;
            }
        }
    }
    return timer;
}

/* A deadline projection may replace only a verified guard in an action that cannot also be called, bound or started by guest code. */
XR_FUNC bool xr_lir_test_deadline_root_guarded(const XrLirModule *input, uint32_t deadline) {
    if (!input || !deadline || deadline > input->function_count) return false;
    if (!input->functions[deadline - 1].test_deadline_guarded) return false;
    bool guarded = false, invoked = false;
    for (uint32_t f = 0; f < input->function_count; ++f) {
        const XrLirFunctionData *function = &input->functions[f];
        bool body = f + 1 == deadline;
        for (uint32_t b = 0; b < function->block_count; ++b) {
            const XrLirBlockData *block = &function->blocks[b];
            if (body && function->may_suspend) {
                bool repeat;
                if (xr_lir_block_may_repeat(input, (XrLirBlock){input, deadline, b + 1}, &repeat) != XR_LIR_OK ||
                    repeat) return false;
            }
            for (uint32_t n = 0; n < block->instruction_count; ++n) {
                const XrLirInstructionView *v = &block->instructions[n].view;
                if (v->callee == deadline) {
                    if (invoked || !function->test_error_boundary || v->op != XR_LIR_INVOKE) return false;
                    invoked = true;
                }
                if (!body) continue;
                if (xr_lir_internal_suspends(v)) return false;
                if (v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO ||
                    v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT) return false;
                if (v->callee) {
                    if (v->callee > input->function_count) return false;
                    const XrLirFunctionData *callee = &input->functions[v->callee - 1];
                    if (callee->kind != XR_LIR_FUNCTION_EXTERNAL && !deadline_expectation(input, function, v) &&
                        !deadline_timer(input, function, block, n)) return false;
                }
                guarded |= v->op == XR_LIR_TEST_DEADLINE;
            }
        }
    }
    return invoked && guarded;
}
