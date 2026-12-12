/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Receive a lexical task group from verified Closed XIR. The group owns its
 * panic/cancel drain; a non-Never error bound adds the first member business
 * error, which the join reports on its error continuation. */
#ifndef XLIR_SCOPE_PLAN_H
#define XLIR_SCOPE_PLAN_H
#include "../xir/xxir_instruction_flow.h"
#include "../xir/xxir_operand_roles.h"
#include "../xir/xxir_types.h"

typedef struct XrLirScopePlan {
    uint32_t group, frontier, join_block, normal_block, error_block, member_count;
    uint32_t observed_count;
    uint32_t watched_spawn[XR_LIR_SCOPE_CAPTURE_SLOTS], observed_await[XR_LIR_SCOPE_CAPTURE_SLOTS];
    uint32_t observer_cell[XR_LIR_SCOPE_CAPTURE_SLOTS], observer_read[XR_LIR_SCOPE_CAPTURE_SLOTS];
    bool process_wait;
    /* The members' business error union; Never when no member may throw. */
    XrXirType error;
} XrLirScopePlan;

XR_FUNC const XrXirFunction *xr_lir_checked_sleep_wrapper(const XrXirModule *, const XrXirInstruction *);
typedef bool (*XrLirScopeProcessProof)(const void *, const XrXirFunction *, uint32_t frontier, uint32_t producer);

/* A direct spawn carries its actual worker and operands. The source reference
 * for an immediately invoked capture-free literal can therefore be redundant. */
static inline bool xr_lir_scope_worker_reference(const XrXirBlock *block,
    const XrXirFunction *f, const XrXirInstruction *op) {
    return op->op == XR_XIR_FUNCTION_REF && !op->args[1] &&
        op + 1 < f->instructions + block->first + block->count &&
        xr_xir_op_is_scoped_spawn(op[1].op) && op[1].immediate == op->immediate;
}

/* A direct observation consumes a spawn in this group. Its implicit
 * failure edge cannot recover inside the scope. The lowerer authenticates
 * the exact nominal type of a nullable observation. */
static inline const XrXirInstruction *xr_lir_scope_observed_await(const XrXirModule *m,
    const XrXirFunction *f, uint32_t block, const XrXirInstruction *await) {
    const XrXirBlock *body = &f->blocks[block];
    if (await->op != XR_XIR_TASK_AWAIT || !body->frontier || body->frontier >= f->instruction_count ||
        f->instructions[body->frontier].op != XR_XIR_SCOPE_BEGIN ||
        await != &f->instructions[body->first + body->count - 1] ||
        await->targets[1] != block + 1 || await->targets[0] != block + 2 ||
        await->targets[0] >= f->block_count || await->args[0] < f->parameter_count ||
        await->args[0] - f->parameter_count >= (uint32_t)(await - f->instructions)) return NULL;
    const XrXirInstruction *spawn = &f->instructions[await->args[0] - f->parameter_count];
    /* A named mutable binding can still be a single-use handle. Admission
     * below also proves that neither its cell nor its single read is aliased. */
    if (spawn->op == XR_XIR_CELL_READ) {
        if (spawn != await - 1 || spawn->args[0] < f->parameter_count ||
            spawn->args[0] - f->parameter_count >= (uint32_t)(spawn - f->instructions)) return NULL;
        const XrXirInstruction *cell = &f->instructions[spawn->args[0] - f->parameter_count];
        if (cell->op != XR_XIR_CELL_NEW || cell == f->instructions ||
            cell->args[0] != f->parameter_count + (uint32_t)(cell - f->instructions) - 1 ||
            xr_xir_cell_element(m->types,cell->type) != spawn->type) return NULL;
        spawn = cell - 1;
    }
    if (!xr_xir_op_is_scoped_spawn(spawn->op) ||
        f->operands[spawn->args[0]] != f->parameter_count + body->frontier) return NULL;
    const XrXirTypeNode *type = xr_xir_type_node(m->types,spawn->type);
    if (!type || type->kind != XR_XIR_TYPE_TASK || type->result != XR_XIR_NEVER ||
        (type->element == XR_XIR_UNIT ? body->count < 2 || spawn != await - 1 :
         type->element != XR_XIR_I64 && !xr_xir_type_is_nullable(m->types,type->element))) return NULL;
    const XrXirBlock *error = &f->blocks[block + 1], *normal = &f->blocks[block + 2];
    const XrXirInstruction *marker = &f->instructions[error->first];
    if (normal->frontier != body->frontier || error->frontier != body->frontier || error->panic ||
        error->count != 2 || marker->op != XR_XIR_INVOKE_ERROR ||
        marker->immediate != await - f->instructions || marker[1].op != XR_XIR_THROW ||
        marker[1].args[0] != f->parameter_count + error->first) return NULL;
    return spawn;
}

static inline bool xr_lir_scope_observed_result(const XrLirScopePlan *scope, const XrXirInstruction *result) {
    if (!result || result->op != XR_XIR_INVOKE_RESULT) return false;
    for (uint32_t slot = 0; slot < scope->observed_count; ++slot)
        if (result->immediate == scope->observed_await[slot]) return true;
    return false;
}

/* A verified observation can overwrite a local nullable binding defined
 * before the group. The ordinary local Cell check still prohibits escape. */
static inline bool xr_lir_scope_store_observation(const XrXirModule *m, const XrXirFunction *f,
    const XrLirScopePlan *scope, const XrXirInstruction *write) {
    uint32_t target = write->args[0], source = write->args[1];
    if (target < f->parameter_count || target >= scope->group || source < f->parameter_count ||
        source - f->parameter_count >= (uint32_t)(write - f->instructions)) return false;
    const XrXirInstruction *cell = &f->instructions[target - f->parameter_count];
    const XrXirInstruction *result = &f->instructions[source - f->parameter_count];
    return cell->op == XR_XIR_CELL_NEW && xr_lir_scope_observed_result(scope, result) &&
        xr_xir_type_is_nullable(m->types, result->type) && xr_xir_cell_element(m->types, cell->type) == result->type;
}

/* Source emits a body block followed by a separate join block. The group's
 * synthetic defer remains active on both successors. Read existing ordinals
 * directly so that cold Checked and warm specializations have one contract.
 * A panic handler can surround the scope only in a RECOVERED function, whose
 * join lands its failure. */
static inline const char *xr_lir_scope_plan(const XrXirModule *m, const XrXirFunction *f, uint32_t body,
    XrLirScopeProcessProof process_proof, const void *proof_context, bool recovered, XrLirScopePlan *out) {
    const XrXirBlock *block = &f->blocks[body];
    const XrXirInstruction *begin = &f->instructions[block->first];
    if (begin->op != XR_XIR_SCOPE_BEGIN || !block->frontier ||
        block->first != block->frontier ||
        f->instructions[block->frontier - 1].op != XR_XIR_CLEANUP_REGISTER)
        return "task scope without its lexical cleanup registration";
    if (begin->immediate != 0) return "isolated task scope";
    const XrXirTypeNode *type = xr_xir_type_node(m->types, begin->type);
    if (!type || type->kind != XR_XIR_TYPE_TASK || type->element != XR_XIR_UNIT)
        return "task scope without a Unit group type";
    XrLirScopePlan plan = {.group = f->parameter_count + block->first, .frontier = block->frontier,
        .error = type->result};
    bool additional_body = false, checked_wait = false, endpoint_effect = false, string_member = false;
    uint32_t await_error = 0, handle_cells = 0, observed_cells = 0;
    const XrXirBlock *join_block = NULL;
    const XrXirInstruction *join = NULL;
    for (uint32_t b = body; b < f->block_count && !join; ++b) {
        const XrXirBlock *part = &f->blocks[b];
        if (part->frontier != plan.frontier) return "task scope with non-linear body control flow";
        if (part->panic && !recovered) return "task scope with a panic handler";
        if (b == await_error) continue;
        for (uint32_t n = b == body; n < part->count; ++n) {
            const XrXirInstruction *op = &f->instructions[part->first + n];
            if (op->op == XR_XIR_CLEANUP_REGISTER) return "task scope with nested cleanup registration";
            if (xr_xir_op_is_scoped_spawn(op->op)) {
                if (f->operands[op->args[0]] != plan.group) return "aliased task scope membership";
                for (uint32_t a = 1; a < op->args[1]; ++a)
                    string_member |= xr_xir_operand_type(f,f->operands[op->args[0] + a]) == XR_XIR_STRING;
                ++plan.member_count;
                continue;
            }
            if (n + 1 == part->count) {
                if (op->op == XR_XIR_SCOPE_JOIN && part->count == 1) {
                    join = op;
                    join_block = part;
                    plan.join_block = b;
                } else if (op->op == XR_XIR_TASK_AWAIT) {
                    const XrXirInstruction *spawn = xr_lir_scope_observed_await(m,f,b,op);
                    if (!spawn || plan.observed_count == XR_LIR_SCOPE_CAPTURE_SLOTS ||
                        (plan.observed_count && (spawn->type != f->instructions[plan.watched_spawn[0]].type ||
                         xr_xir_task_element(m->types,spawn->type) == XR_XIR_UNIT ||
                         spawn == &f->instructions[plan.watched_spawn[0]])))
                        return "task scope with non-linear body control flow";
                    uint32_t slot = plan.observed_count++;
                    plan.watched_spawn[slot] = (uint32_t)(spawn - f->instructions);
                    plan.observed_await[slot] = (uint32_t)(op - f->instructions);
                    uint32_t operand = op->args[0] - f->parameter_count;
                    if (operand != plan.watched_spawn[slot]) {
                        plan.observer_read[slot] = operand;
                        plan.observer_cell[slot] = f->instructions[operand].args[0] - f->parameter_count;
                        observed_cells += 2;
                    }
                    await_error = op->targets[1];
                    checked_wait = true;
                } else if (op->op != XR_XIR_JUMP && op->op != XR_XIR_BRANCH)
                    return "task scope with non-linear body control flow";
                continue;
            }
            if ((op->op == XR_XIR_CELL_READ && xr_xir_task_element(m->types, op->type) == XR_XIR_I64) ||
                (op->op == XR_XIR_CELL_NEW && xr_xir_task_element(m->types,xr_xir_operand_type(f,op->args[0])) == XR_XIR_I64)) {
                ++handle_cells;
                continue;
            }
            switch (op->op) {
            case XR_XIR_FUNCTION_WEAKEN:
                /* Checked callable weakening preserves the existing owner. */
                break;
            case XR_XIR_FUNCTION_REF:
                additional_body |= !xr_lir_scope_worker_reference(part, f, op);
                break;
            case XR_XIR_SLOT_LOAD:
                endpoint_effect = true;
                additional_body |= !xr_xir_type_is_sender(m->types,op->type) &&
                    !xr_xir_type_is_receiver(m->types,op->type);
                break;
            case XR_XIR_CONST_INT: case XR_XIR_CELL_READ: case XR_XIR_ADD_INT:
                additional_body |= op->type != XR_XIR_I64;
                break;
            case XR_XIR_CELL_NEW: case XR_XIR_LT_INT:
                additional_body |= xr_xir_operand_type(f,op->args[0]) != XR_XIR_I64;
                break;
            case XR_XIR_CELL_WRITE:
                additional_body |= xr_xir_operand_type(f,op->args[1]) != XR_XIR_I64 &&
                    !xr_lir_scope_store_observation(m,f,&plan,op);
                break;
            case XR_XIR_CHANNEL_SEND: case XR_XIR_CHANNEL_CLOSE:
                endpoint_effect = true;
                break;
            case XR_XIR_INVOKE_RESULT:
                additional_body |= !xr_lir_scope_observed_result(&plan,op);
                break;
            case XR_XIR_NULLABLE_IS_SOME: {
                uint32_t value = op->args[0];
                const XrXirInstruction *result = value >= f->parameter_count &&
                    value - f->parameter_count < f->instruction_count ?
                    &f->instructions[value - f->parameter_count] : NULL;
                additional_body |= !xr_lir_scope_observed_result(&plan,result);
                break;
            }
            case XR_XIR_TIMER_AFTER_MS: case XR_XIR_TASK_YIELD:
                checked_wait = true;
                break;
            case XR_XIR_CALL:
                if (xr_lir_checked_sleep_wrapper(m, op)) checked_wait = true;
                else additional_body = true;
                break;
            case XR_XIR_CLASS_METHOD_REF:
            case XR_XIR_CALL_INDIRECT: {
                bool reference = op->op == XR_XIR_CLASS_METHOD_REF;
                uint32_t producer = part->first + n - !reference;
                if (process_proof && (reference || n) && process_proof(proof_context,f,plan.frontier,producer))
                    plan.process_wait = checked_wait = true;
                else additional_body = true;
                break;
            }
            default: additional_body = true; break;
            }
        }
    }
    if (!join || !plan.member_count) return "task scope with non-linear body control flow";
    if (join->immediate) return "task scope with an early exit";
    if (join->args[0] != plan.group) return "task scope without a matching lexical join";
    for (uint32_t b = body; b < plan.join_block; ++b) {
        bool observation_error = false;
        for (uint32_t slot = 0; slot < plan.observed_count; ++slot)
            observation_error |= f->instructions[plan.observed_await[slot]].targets[1] == b;
        if (observation_error) continue;
        const XrXirBlock *part = &f->blocks[b];
        const XrXirInstruction *branch = &f->instructions[part->first + part->count - 1];
        if (branch->op == XR_XIR_TASK_AWAIT) continue;
        for (uint32_t e = 0; e < (branch->op == XR_XIR_BRANCH ? 2u : 1u); ++e)
            if (branch->targets[e] <= body || branch->targets[e] > plan.join_block)
                return "task scope with an edge escaping its lexical body";
    }
    plan.normal_block = join->targets[0];
    plan.error_block = join->targets[1];
    const XrXirBlock *normal = &f->blocks[plan.normal_block], *error = &f->blocks[plan.error_block];
    const XrXirInstruction *leave = &f->instructions[normal->first], *marker = &f->instructions[error->first];
    uint32_t parent, handler;
    if (xr_xir_cleanup_frontier(f, plan.frontier, &parent, &handler) != XR_XIR_OK ||
        f->instructions[plan.frontier - 1].targets[0] != body)
        return "task scope without its lexical cleanup registration";
    if ((block->panic || join_block->panic || normal->panic || error->panic || handler) && !recovered)
        return "task scope with a panic handler";
    if (normal->frontier != plan.frontier || normal->count != 1 || leave->op != XR_XIR_CLEANUP_LEAVE ||
        leave->immediate != parent || error->frontier != plan.frontier || error->count != 2 || marker->op != XR_XIR_INVOKE_ERROR ||
        marker->immediate != join_block->first || marker[1].op != XR_XIR_THROW ||
        marker[1].args[0] != f->parameter_count + error->first)
        return "task scope with a noncanonical cleanup or error continuation";
    /* Other operations may retain a handle, create a new obligation, or
     * require a separate abrupt landing. */
    if (handle_cells != observed_cells) return "task scope with an unobserved task binding";
    if (additional_body) return "task scope with an observed child or additional body operation";
    if (checked_wait && endpoint_effect) return "timer scope with an unguarded endpoint operation";
    if (checked_wait && string_member) return "timer scope with a managed String member argument";
    if (checked_wait && plan.error != XR_XIR_NEVER) return "timer scope with a non-Never error bound";
    *out = plan;
    return NULL;
}
#endif
