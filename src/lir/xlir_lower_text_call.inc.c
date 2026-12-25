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
            if (!value && op->op != XR_XIR_PLACE_READ) return false;
        }
    }
    return true;
}

/* Whether another closure of F names the variable CAPTURED, too. Such a
 * variable has an object of its own, which no direct call can borrow. */
static bool lower_text_capture_shared(const XrXirFunction *f, const XrXirInstruction *op, uint32_t captured) {
    for (uint32_t i = 0; i < f->instruction_count; ++i) {
        const XrXirInstruction *other = &f->instructions[i];
        for (uint32_t p = 0; other->op == XR_XIR_FUNCTION_REF && other != op && p < other->args[1]; ++p)
            if (xr_xir_borrowed_binding(f, f->operands[other->args[0] + p]) == captured) return true;
    }
    return false;
}
static bool lower_text_call_target(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_FUNCTION_REF || op->args[1] != 1 || f->block_count != 1 ||
        op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
        op->args[0] >= f->operand_count) return false;
    const XrXirFunction *target = &c->source->functions[op->immediate];
    if (target->parameter_count != 1 || target->consume_parameter_count || target->result != XR_XIR_STRING ||
        c->source->declarations->functions[op->immediate].capture_count != 1 ||
        !lower_empty_error(target->error_type) || lower_hidden_state(c,(uint32_t)op->immediate)) return false;
    uint32_t captured = xr_xir_borrowed_binding(f, f->operands[op->args[0]]);
    if (target->parameters[0] != XR_XIR_STRING &&
        (xr_xir_cell_element(c->source->types,target->parameters[0]) != XR_XIR_STRING ||
        captured < f->parameter_count || captured - f->parameter_count >= f->instruction_count ||
        f->instructions[captured - f->parameter_count].op != XR_XIR_LOCAL_NEW ||
        lower_text_capture_shared(f, op, captured))) return false;
    XrXirLifetime lifetime;
    XrXirFunctionEffects effects;
    return xr_xir_compile_closure_placement(c->request->closed,c->function,
        f->parameter_count + (uint32_t)(op-f->instructions),&lifetime) == XR_XIR_OK &&
        lifetime == XR_XIR_LIFETIME_ACTIVATION &&
        xr_xir_compile_specialization_control(c->request->closed,(uint32_t)op->immediate,&effects) == XR_XIR_OK &&
        effects.suspend == XR_XIR_EFFECT_NONE;
}

/* Nothing runs between VALUE and instruction USE but the ends of names. */
static bool lower_text_adjacent(const XrXirFunction *f, uint32_t value, uint32_t use) {
    uint32_t next = value - f->parameter_count + 1;
    while (next < use && f->instructions[next].op == XR_XIR_RELEASE) ++next;
    return next == use;
}

/* A closure keeps the String it captured, so a direct form keeps the owner of
 * that String until the closure at FIRST ends. In between the String may only
 * be lent: nothing may take its owner or give it a second name. A release in
 * between waits, and the plan rows of both releases name each other. */
static bool lower_text_capture_kept(const Lower *c, const XrXirFunction *f, uint32_t first, uint32_t *plan,
    uint32_t *end) {
    const XrXirInstruction *constructor = &f->instructions[first];
    *end = f->instruction_count;
    if (c->source->functions[constructor->immediate].parameters[0] != XR_XIR_STRING) return true;
    uint32_t captured = f->operands[constructor->args[0]], early = 0;
    for (uint32_t i = first + 1; i < f->instruction_count; ++i) {
        const XrXirInstruction *op = &f->instructions[i];
        if (op->op == XR_XIR_RELEASE) {
            if (op->args[0] == captured) early = i;
            if (op->args[0] != f->parameter_count + first) continue;
            if (early) { plan[early] = i + 1; plan[i] = early + 1; }
            *end = i;
            return true;
        }
        if (op->op == XR_XIR_FUNCTION_REF || op->op == XR_XIR_PRINT || op->op == XR_XIR_CONCAT_STRING ||
            (op->op == XR_XIR_CALL && op->immediate >= 0 && (uint64_t)op->immediate < c->source->function_count &&
             lower_core_builtin(c, (uint32_t)op->immediate))) continue;
        bool table = xr_xir_op_uses_operand_table(op->op);
        uint32_t count = xir_instruction_operand_count(f, op, c->source);
        for (uint32_t a = 0; a < count; ++a)
            if ((table ? f->operands[op->args[0] + a] : op->args[a]) == captured) return false;
    }
    return false;
}

/* The release that instruction I performs: its own, one that waited for a
 * closure to end here, or none. */
static uint32_t lower_text_release(const uint32_t *plan, const XrXirFunction *f, uint32_t i) {
    uint32_t origin = lower_text_origin(f, plan, f->instructions[i].args[0]);
    if (!plan || (!plan[i] && !origin)) return i;
    return origin && plan[i] ? plan[i] - 1 : UINT32_MAX;
}

/* Several closures can keep one String. Its owner ends with the last of them. */
static void lower_text_merge(const XrXirFunction *f, uint32_t *plan, uint32_t *known, uint32_t first) {
    for (uint32_t i = first; i < f->instruction_count; ++i) {
        if (!plan[i]) continue;
        bool waits = f->instructions[i].op == XR_XIR_RELEASE && !lower_text_origin(f, plan, f->instructions[i].args[0]);
        if (waits && known[i]) {
            uint32_t former = known[i] - 1, latter = plan[i] - 1;
            if (former > latter) { plan[latter] = 0; continue; }
            known[former] = 0;
        }
        known[i] = plan[i];
    }
}

static bool lower_text_call_uses(Lower *c, const XrXirFunction *f, uint32_t first, uint32_t *plan) {
    XrXirFunctionEffects caller;
    if (xr_xir_compile_specialization_control(c->request->closed, c->function, &caller) != XR_XIR_OK)
        return false;
    bool synchronous = caller.suspend == XR_XIR_EFFECT_NONE;
    uint32_t end = 0;
    if (!lower_text_capture_kept(c, f, first, plan, &end)) return false;
    /* A single block has definition order. Propagate the constructor id
     * only through identity copies and local bindings with no writes. Visit
     * every ordinary operand as well as the separately encoded callee. */
    for (uint32_t i = first; i < f->instruction_count; ++i) {
        const XrXirInstruction *op = &f->instructions[i];
        if (xr_xir_op_uses_owner_slots(op->op) || op->op == XR_XIR_RELEASE) continue;
        if (i == first) plan[i] = i + 1;
        uint32_t count = xir_instruction_operand_count(f, op, c->source);
        bool table = xr_xir_op_uses_operand_table(op->op);
        bool phi = op->op == XR_XIR_PHI;
        for (uint32_t a = phi ? 1 : 0; a < count; a += phi ? 2 : 1) {
            uint32_t value = table ? f->operands[op->args[0] + a] : op->args[a];
            uint32_t origin = lower_text_origin(f, plan, value);
            if (!origin) continue;
            if (count != 1 || (op->op != XR_XIR_COPY && op->op != XR_XIR_LOCAL_NEW && !xr_xir_op_reads_binding(f, op)) ||
                (!synchronous && !lower_text_adjacent(f, value, i)))
                return false;
            plan[i] = origin;
        }
        if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
            uint32_t value = (uint32_t)op->immediate;
            uint32_t origin = lower_text_origin(f, plan, value);
            if (!origin) continue;
            if (op->op != XR_XIR_CALL_INDIRECT || op->args[1] || op->type != XR_XIR_STRING ||
                (!synchronous && !lower_text_adjacent(f, value, i)))
                return false;
            if (i > end) return false;
            plan[i] = origin;
        }
    }
    return true;
}

/* A frame capture needs no physical environment only if every use is a direct
 * call or an unobservable binding. Every constructor proves its own uses. */
static bool lower_text_direct_capture(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    XR_DCHECK(op->op == XR_XIR_FUNCTION_REF && op->args[1] == 1, "expected one frame capture");
    uint32_t *known = c->text_calls ? c->text_calls[c->function] : NULL;
    if (known && known[c->instruction]) return true;
    if (!lower_text_call_target(c, f, op)) return false;
    if (!lower_text_capture_reads(c, &c->source->functions[op->immediate])) return false;
    if (!c->text_calls) c->text_calls = lower_alloc(c, c->source->function_count, sizeof(*c->text_calls));
    if (!c->text_calls) return false;
    uint32_t *plan = lower_alloc(c, f->instruction_count, sizeof(*plan));
    if (!plan) return false;
    bool direct = lower_text_call_uses(c, f, c->instruction, plan);
    if (direct && !known) c->text_calls[c->function] = plan;
    else if (direct) lower_text_merge(f, plan, known, c->instruction);
    if (!direct || known) xr_free(plan);
    return direct;
}
