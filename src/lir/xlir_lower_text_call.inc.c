/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Devirtualize a synchronous frame closure without extending a String borrow.
 * Its environment is never observed. The ordinary call borrows the original
 * binding at the call, not the value held at closure creation. */
static uint32_t lower_text_origin(const XrXirFunction *f, const uint32_t *plan, uint32_t value) {
    if (!plan || value < f->parameter_count) return 0;
    uint32_t i = value - f->parameter_count;
    return i < f->instruction_count && f->instructions[i].op != XR_XIR_CALL_INDIRECT ?
        plan[i] : 0;
}

static uint32_t lower_text_binding(const Lower *c, const XrXirFunction *f, uint32_t value) {
    return lower_text_origin(f, c->text_calls ? c->text_calls[c->function] : NULL, value);
}

/* A managed String ref can write through its place. Admit the Cell as a
 * direct-call argument only when the checked body merely reads that place.
 * In particular, a second capture or forwarding by ref is not a read. */
static bool lower_text_capture_reads(const Lower *c, const XrXirFunction *target) {
    if (target->parameters[0] == XR_XIR_STRING) return true;
    for (uint32_t i = 0; i < target->instruction_count; ++i) {
        const XrXirInstruction *op = &target->instructions[i];
        if (xr_xir_op_uses_owner_slots(op->op)) continue;
        uint32_t count = xir_instruction_operand_count(target, op, c->source);
        bool table = xr_xir_op_uses_operand_table(op->op), phi = op->op == XR_XIR_PHI;
        for (uint32_t a = phi ? 1 : 0; a < count; a += phi ? 2 : 1) {
            uint32_t value = table ? target->operands[op->args[0] + a] : op->args[a];
            if (!value && op->op != XR_XIR_CELL_READ) return false;
        }
    }
    return true;
}

static bool lower_text_call_target(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_FUNCTION_REF || op->args[1] != 1 || f->block_count != 1 ||
        op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
        op->args[0] >= f->operand_count) return false;
    const XrXirFunction *target = &c->source->functions[op->immediate];
    if (target->parameter_count != 1 || target->consume_parameter_count || target->result != XR_XIR_STRING ||
        c->source->declarations->functions[op->immediate].capture_count != 1 ||
        !lower_empty_error(target->error_type) || lower_hidden_state(c,(uint32_t)op->immediate)) return false;
    uint32_t captured = f->operands[op->args[0]];
    if (target->parameters[0] != XR_XIR_STRING) {
        if (xr_xir_cell_element(c->source->types,target->parameters[0]) != XR_XIR_STRING ||
            captured < f->parameter_count || captured - f->parameter_count >= f->instruction_count ||
            !xr_xir_op_makes_cell(f->instructions[captured - f->parameter_count].op) ||
            lower_module_cell(c,c->function,captured) != UINT32_MAX) return false;
    }
    XirClosureStorage storage;
    XrXirFunctionEffects effects;
    return xr_xir_compile_closure_placement(c->request->closed,c->function,
        f->parameter_count + (uint32_t)(op-f->instructions),&storage) == XR_XIR_OK &&
        storage == XIR_CLOSURE_FRAME &&
        xr_xir_compile_specialization_control(c->request->closed,(uint32_t)op->immediate,&effects) == XR_XIR_OK &&
        effects.suspend == XR_XIR_EFFECT_NONE;
}

static const char *lower_text_call_uses(Lower *c, const XrXirFunction *f, uint32_t first, uint32_t *plan) {
    XrXirFunctionEffects caller;
    if (xr_xir_compile_specialization_control(c->request->closed, c->function, &caller) != XR_XIR_OK)
        return "String closure requires verified suspension facts";
    bool synchronous = caller.suspend == XR_XIR_EFFECT_NONE;
    /* A single block has definition order. Propagate the constructor id
     * only through identity copies and local bindings with no writes. Visit
     * every ordinary operand as well as the separately encoded callee. */
    for (uint32_t i = first; i < f->instruction_count; ++i) {
        const XrXirInstruction *op = &f->instructions[i];
        if (xr_xir_op_uses_owner_slots(op->op) || op->op == XR_XIR_RELEASE) continue;
        if (i == first || lower_text_call_target(c, f, op)) plan[i] = i + 1;
        uint32_t count = xir_instruction_operand_count(f, op, c->source);
        bool table = xr_xir_op_uses_operand_table(op->op);
        bool phi = op->op == XR_XIR_PHI;
        for (uint32_t a = phi ? 1 : 0; a < count; a += phi ? 2 : 1) {
            uint32_t value = table ? f->operands[op->args[0] + a] : op->args[a];
            uint32_t origin = lower_text_origin(f, plan, value);
            if (!origin) continue;
            if (count != 1 || (op->op != XR_XIR_COPY && !xr_xir_op_makes_cell(op->op) && op->op != XR_XIR_CELL_READ) ||
                (!synchronous && value - f->parameter_count + 1 != i))
                return "String closure binding has an observable use";
            plan[i] = origin;
        }
        if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
            uint32_t value = (uint32_t)op->immediate;
            uint32_t origin = lower_text_origin(f, plan, value);
            if (!origin) continue;
            if (op->op != XR_XIR_CALL_INDIRECT || op->args[1] || op->type != XR_XIR_STRING ||
                (!synchronous && value - f->parameter_count + 1 != i))
                return "String closure requires a synchronous direct call";
            plan[i] = origin;
        }
    }
    return NULL;
}

/* A frame capture needs no physical environment only if every use is a
 * direct call or an unobservable binding. The use plan is shared by the
 * caller, but each constructor must prove its own access to the capture. */
static bool lower_text_direct_capture(Lower *c, const XrXirFunction *f, const XrXirInstruction *op,
    const char **reason) {
    XR_DCHECK(op->op == XR_XIR_FUNCTION_REF && op->args[1] == 1, "expected one frame capture");
    const uint32_t *known = c->text_calls ? c->text_calls[c->function] : NULL;
    if (known ? !known[c->instruction] : !lower_text_call_target(c, f, op)) return false;
    if (!lower_text_capture_reads(c, &c->source->functions[op->immediate])) {
        *reason = "String closure capture requires read-only access";
        return false;
    }
    if (known) return true;
    if (!c->text_calls) c->text_calls = lower_alloc(c, c->source->function_count, sizeof(*c->text_calls));
    if (!c->text_calls) return false;
    uint32_t *plan = lower_alloc(c, f->instruction_count, sizeof(*plan));
    if (!plan) return false;
    const char *problem = lower_text_call_uses(c, f, c->instruction, plan);
    if (problem) {
        xr_free(plan);
        *reason = problem;
        return false;
    }
    c->text_calls[c->function] = plan;
    return true;
}
