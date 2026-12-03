/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Receive a lexical task group from verified Closed XIR. A Never error bound
 * removes business errors only; a group still owns its panic/cancel drain. */
#ifndef XLIR_SCOPE_PLAN_H
#define XLIR_SCOPE_PLAN_H
#include "../xir/xxir_instruction_flow.h"
#include "../xir/xxir_types.h"

typedef struct XrLirScopePlan {
    uint32_t group, frontier, join_block, normal_block, error_block, member_count;
} XrLirScopePlan;

/* Source emits a body block followed by a separate join block. The group's
 * synthetic defer remains active on both successors. Read existing ordinals
 * directly so that cold Checked and warm specializations have one contract. */
static inline const char *xr_lir_scope_plan(const XrXirModule *m, const XrXirFunction *f,
    uint32_t body, XrLirScopePlan *out) {
    const XrXirBlock *block = &f->blocks[body];
    const XrXirInstruction *begin = &f->instructions[block->first];
    if (begin->op != XR_XIR_SCOPE_BEGIN || !block->frontier ||
        block->first != block->frontier ||
        f->instructions[block->frontier - 1].op != XR_XIR_CLEANUP_REGISTER)
        return "task scope without its lexical cleanup registration";
    if (begin->immediate != 0) return "isolated task scope";
    const XrXirTypeNode *type = xr_xir_type_node(m->types, begin->type);
    if (!type || type->kind != XR_XIR_TYPE_TASK || type->element != XR_XIR_UNIT ||
        type->result != XR_XIR_NEVER) return "task scope with a non-Never error bound";
    XrLirScopePlan plan = {.group = f->parameter_count + block->first, .frontier = block->frontier};
    bool additional_body = false;
    for (uint32_t n = 1; n < block->count; ++n) {
        const XrXirInstruction *op = &begin[n];
        if (op->op == XR_XIR_CLEANUP_REGISTER) return "task scope with nested cleanup registration";
        if (op->op != XR_XIR_SCOPED_GO) {
            additional_body |= n + 1 < block->count && op->op != XR_XIR_CONST_INT;
            continue;
        }
        if (f->operands[op->args[0]] != plan.group) return "aliased task scope membership";
        ++plan.member_count;
    }
    const XrXirInstruction *jump = &begin[block->count - 1];
    if (jump->op != XR_XIR_JUMP) return "task scope with non-linear body control flow";
    plan.join_block = jump->targets[0];
    const XrXirBlock *join_block = &f->blocks[plan.join_block];
    const XrXirInstruction *join = &f->instructions[join_block->first];
    if (join_block->count != 1 || join->op != XR_XIR_SCOPE_JOIN)
        return "task scope with non-linear body control flow";
    if (join->immediate) return "task scope with an early exit";
    if (!plan.member_count || join->args[0] != plan.group || join_block->frontier != plan.frontier)
        return "task scope without a direct lexical member and matching join";
    plan.normal_block = join->targets[0];
    plan.error_block = join->targets[1];
    const XrXirBlock *normal = &f->blocks[plan.normal_block], *error = &f->blocks[plan.error_block];
    const XrXirInstruction *leave = &f->instructions[normal->first], *marker = &f->instructions[error->first];
    uint32_t parent, handler;
    if (xr_xir_cleanup_frontier(f, plan.frontier, &parent, &handler) != XR_XIR_OK ||
        f->instructions[plan.frontier - 1].targets[0] != body)
        return "task scope without its lexical cleanup registration";
    if (block->panic || join_block->panic || normal->panic || error->panic || handler)
        return "task scope with a panic handler";
    if (normal->frontier != plan.frontier || normal->count != 1 || leave->op != XR_XIR_CLEANUP_LEAVE ||
        leave->immediate != parent || error->frontier != plan.frontier || error->count != 2 || marker->op != XR_XIR_INVOKE_ERROR ||
        marker->immediate != join_block->first || marker[1].op != XR_XIR_THROW ||
        marker[1].args[0] != f->parameter_count + error->first)
        return "task scope with a noncanonical cleanup or error continuation";
    /* First receiving shape transfers no user handle. Any other operation can
     * observe a child, create a new obligation, or require an abrupt landing. */
    if (additional_body) return "task scope with an observed child or additional body operation";
    *out = plan;
    return NULL;
}
#endif
