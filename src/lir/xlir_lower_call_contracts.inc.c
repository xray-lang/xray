/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_call_contracts.inc.c - Call arguments, targets and error contracts
 *
 * KEY CONCEPT:
 *   A checked call determines which owners stay with the caller on each outcome.
 */
static bool lower_sleep_compare(XrXirOp op) {
    return op == XR_XIR_EQ_INT || op == XR_XIR_NE_INT || op == XR_XIR_LT_INT || op == XR_XIR_LE_INT ||
        op == XR_XIR_GT_INT || op == XR_XIR_GE_INT;
}

static bool lower_delay(const XrXirModule *m, const XrXirInstruction *op) {
    const XrNativeEntry *entry = op->op == XR_XIR_CALL && op->immediate >= 0 &&
        (uint64_t)op->immediate < m->function_count ?
        xr_native_entry(m->declarations->functions[op->immediate].native_callable) : NULL;
    return entry && xr_native_entry_delay(entry);
}

/* Whether CALL runs a small forward-only function whose sole effect is one
 * wait of a scalar length before it returns. */
static bool lower_sleep_call(const XrXirModule *m, const XrXirInstruction *call) {
    if (call->op != XR_XIR_CALL || call->immediate < 0 || (uint64_t)call->immediate >= m->function_count ||
        call->args[1] != 1 || call->type != XR_XIR_UNIT) return false;
    const XrXirFunction *fn = &m->functions[call->immediate];
    if (fn->parameter_count != 1 || fn->parameters[0] != XR_XIR_I64 || fn->result != XR_XIR_UNIT ||
        !lower_empty_error(fn->error_type) || !fn->block_count || fn->block_count > 32 ||
        fn->instruction_count > 96) return false;
    bool wait = false;
    for (uint32_t b = 0; b < fn->block_count; ++b) {
        const XrXirBlock block = fn->blocks[b];
        for (uint32_t n = 0; n < block.count; ++n) {
            const XrXirInstruction *op = &fn->instructions[block.first + n];
            if ((op->op == XR_XIR_CONST_INT && op->type == XR_XIR_I64) || lower_sleep_compare(op->op) ||
                op->op == XR_XIR_RETURN) continue;
            if (op->op == XR_XIR_PHI && !n && b && op->type == XR_XIR_I64) continue;
            if ((op->op == XR_XIR_BRANCH || op->op == XR_XIR_JUMP) && op->targets[0] > b &&
                (op->op == XR_XIR_JUMP || op->targets[1] > b)) continue;
            if (lower_delay(m, op) && n + 2 == block.count &&
                fn->instructions[block.first + n + 1].op == XR_XIR_RETURN) {
                wait = true;
                continue;
            }
            return false;
        }
    }
    return wait;
}

static bool lower_fail_edge(LowerFunction *, uint32_t, uint32_t);
/* An expired test deadline ends the function the way a cancelled wait does. */
static bool lower_deadline_check(LowerFunction *f, uint32_t b) {
    XrLirInstruction check = {.op=XR_LIR_TEST_DEADLINE,.type=XR_LIR_UNIT,.source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[b], &check)) && lower_fail_edge(f, b, 0);
}
static bool lower_scope_wait(LowerFunction *f, uint32_t b, uint32_t scope) {
    XrLirValue group = {0};
    XrLirInstruction wait = {.op=XR_LIR_SCOPE_WAIT,.type=XR_LIR_UNIT,.operands=&group,.operand_count=1,
        .source=lower_source(f->owner)};
    return lower_value(f, scope, &group) &&
        lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[b], &wait)) && lower_fail_edge(f, b, 0);
}
/* An owner that a checked call borrows stays with the caller, whose selected
 * edges move or retire it. */
static bool lower_invoke_owner_parameter(const Lower *c, XrXirType type) {
    return xr_lir_block_owner_type(c->module, lower_type(c, type));
}

static const XrXirTypeNode *lower_invoke_callable(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *call) {
    if ((call->op != XR_XIR_CALL_INDIRECT && call->op != XR_XIR_INVOKE_INDIRECT) || call->immediate < 0 ||
        (uint64_t)call->immediate >= (uint64_t)f->parameter_count + f->instruction_count) return NULL;
    return xr_xir_callable_signature(c->source->types, xr_xir_operand_type(f, (uint32_t)call->immediate));
}

static XrParamMode lower_invoke_mode(const Lower *c, const XrXirFunction *callee, uint32_t parameter) {
    return xr_xir_declared_parameter_mode(c->source->types, callee->parameters[parameter],
        callee->consume_parameters, callee->consume_parameter_count, parameter);
}
/* Whether PARAMETER of CALLEE receives its argument as an ordinary value. */
static bool lower_invoke_value_mode(const Lower *c, const XrXirFunction *callee, uint32_t parameter) {
    return lower_invoke_mode(c, callee, parameter) != XR_PARAM_REF;
}

/* A formal of the caller that its own caller still owns. */
static bool lower_invoke_borrows_formal(const Lower *c, const XrXirFunction *caller,
    uint32_t argument, XrXirType type) {
    return argument < caller->parameter_count && lower_invoke_owner_parameter(c, type) &&
        !lower_formal_adopted(c, (uint32_t)(caller - c->source->functions), false, argument);
}

/* The callee releases the argument of a formal it owns, however it returns.
 * A function value declares those formals in its type. */
static bool lower_call_consumes(const Lower *c, const XrXirFunction *f, const XrXirInstruction *call,
    const LowerClassCall *method, uint32_t a) {
    const XrXirTypeNode *signature = method ? NULL : lower_invoke_callable(c, f, call);
    if (signature) return signature->parameters[a].mode == XR_PARAM_MOVE &&
        xr_lir_block_owner_type(c->module, lower_type(c, signature->parameters[a].type));
    /* A scoped spawn names its group ahead of the arguments. */
    uint32_t group = !method && xr_xir_op_is_scoped_spawn(call->op);
    return a >= group &&
        (method || xr_xir_op_passes_arguments(call->op)) &&
        lower_formal_adopted(c, method ? method->callee - 1 : (uint32_t)call->immediate, false, a - group);
}

/* Closed XIR verifies each marker's unique predecessor and recoverable error. */
static bool lower_invoke_contract(Lower *c, const XrXirFunction *f, const XrXirInstruction *call) {
    const LowerClassCall *method = lower_invoke_method(c, f, call);
    bool indirect = call->op == XR_XIR_INVOKE_INDIRECT && !method;
    const XrXirTypeNode *signature = indirect ? lower_invoke_callable(c, f, call) : NULL;
    uint32_t target = method ? method->callee - 1 : (uint32_t)call->immediate;
    if (call->targets[0] == call->targets[1] ||
        (indirect ? !signature : target >= c->source->function_count ||
            (!method && (call->immediate < 0 || (uint64_t)call->immediate > UINT32_MAX))))
        return false;
    const XrXirFunction *callee = indirect ? NULL : &c->source->functions[target];
    if ((!indirect && !callee->block_count && !xir_strict_utf8_callable(c->source, target)) ||
        !xr_lir_internal_invoke_result_type(c->module, lower_type(c, call->type)) ||
        call->type != (indirect ? signature->result : callee->result) ||
        (uint64_t)call->args[1] + (method != NULL) !=
            (indirect ? signature->parameter_count : callee->parameter_count) ||
        call->args[0] > f->operand_count || call->args[1] > f->operand_count - call->args[0])
        return false;
    uint32_t count = indirect ? signature->parameter_count : callee->parameter_count;
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t argument = lower_invoke_argument(f, call, method, a);
        XrXirType type = indirect ? signature->parameters[a].type : callee->parameters[a];
        if (indirect && !lower_argument_fits(c, xr_xir_operand_type(f, argument), type)) return false;
        XrLirType carrier = lower_type(c, type);
        if (lir_pod_scalar(carrier) < XR_POD_SCALAR_COUNT) continue;
        /* A lent place goes to the callee as in an ordinary call. */
        if (xr_xir_type_is_cell(c->source->types, type)) {
            if (!lower_receive_type(c, type) || xr_xir_operand_type(f, argument) != type) return false;
            continue;
        }
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types,type);
        const XrXirType held = xr_xir_held_callable(c->source->types, type);
        if (held != XR_XIR_NEVER) {
            /* This call may be checked before the target's formals are received. */
            XrXirType actual = xr_xir_operand_type(f, argument);
            if (!lower_receive_type(c, type) || !lower_receive_type(c, actual)) return false;
            XrLirCallableType callback;
            if (xr_lir_callable_type_view(c->module, lower_type(c, held), &callback) != XR_LIR_OK ||
                !lower_argument_fits(c, actual, type)) return false;
            continue;
        }
        /* Any other value goes to the callee as in an ordinary call. */
        if (xr_lir_internal_invoke_result_type(c->module, carrier) || xr_lir_block_owner_type(c->module, carrier)) {
            /* A method that the class of its receiver inherits runs through a helper. */
            if ((xr_xir_operand_type(f, argument) != type && !(method && !a)) ||
                (!indirect && !lower_invoke_value_mode(c, callee, a)) ||
                (argument < f->parameter_count && !lower_invoke_value_mode(c, f, argument))) return false;
            continue;
        }
        if (!node) return false;
        if (node->kind == XR_XIR_TYPE_SLICE) {
            if (!lower_receive_type(c, type)) return false;
            continue;
        }
        if (!xr_lir_unsigned_window_element(lower_type(c, node->element))) return false;
        if (indirect && node->kind == XR_XIR_TYPE_MUT_SLICE && node->element == XR_XIR_U8) {
            const XrXirInstruction *begin = lower_place_definition(f, argument);
            if (begin && lower_buffer_scoped_call(c, begin)) continue;
        }
        if (indirect || node->kind != XR_XIR_TYPE_MUT_SLICE ||
            xr_xir_operand_type(f, f->operands[call->args[0] + a]) != type ||
            xr_xir_declared_parameter_mode(c->source->types, type, callee->consume_parameters,
                callee->consume_parameter_count, a) != XR_PARAM_READ ||
            xr_xir_function_parameter_escaping(callee, a)) return false;
    }
    if (!lower_term(c,f,call->targets[0]) || !lower_term(c,f,call->targets[1])) return false;
    const XrXirBlock *normal = &f->blocks[call->targets[0]], *failure = &f->blocks[call->targets[1]];
    uint32_t origin = (uint32_t)(call - f->instructions);
    const XrXirInstruction *first = &f->instructions[normal->first];
    if (call->type != XR_XIR_UNIT &&
        (first->immediate != origin || !((first->op == XR_XIR_INVOKE_RESULT && first->type == call->type) ||
            (first->op == XR_XIR_INVOKE_DISCARD && first->type == XR_XIR_UNIT)))) return false;
    const XrXirInstruction *marker = &f->instructions[failure->first];
    /* The landing receives the exact error as an ordinary owned value. Its
     * later uses are admitted where they are, cleanup code included. */
    return marker->op == XR_XIR_INVOKE_ERROR && marker->type == XR_XIR_ERROR && marker->immediate == origin;
}

/* The exact business error that a checked call, an await of a worker that may
 * throw, or a pull from a generator that may throw delivers on its failure
 * edge. Unit means none. */
static XrXirType lower_origin_error(const Lower *c, const XrXirFunction *f, const XrXirInstruction *origin) {
    if (origin->op == XR_XIR_INVOKE_INDIRECT) {
        const XrXirTypeNode *signature = lower_invoke_callable(c, f, origin);
        return signature ? signature->element : XR_XIR_UNIT;
    }
    if (lower_iterator_pull(origin->op)) {
        const XrXirTypeNode *iterator = xr_xir_type_node(c->source->types, xr_xir_operand_type(f, origin->args[0]));
        return iterator && !lower_empty_error(iterator->result) ? iterator->result : XR_XIR_UNIT;
    }
    if (origin->op == XR_XIR_TASK_AWAIT || origin->op == XR_XIR_SCOPE_JOIN) {
        XrXirType error = lower_task_error(c, xr_xir_operand_type(f, origin->args[0]));
        return error == XR_XIR_NEVER ? XR_XIR_UNIT : error;
    }
    if (origin->op != XR_XIR_INVOKE || origin->immediate < 0 ||
        (uint64_t)origin->immediate >= c->source->function_count) return XR_XIR_UNIT;
    return c->source->functions[origin->immediate].error_type;
}
static const XrXirInstruction *lower_invoke_origin(Lower *c, const XrXirFunction *f, uint32_t block,
    const XrXirInstruction *marker, bool error) {
    if (marker->immediate < 0 || (uint64_t)marker->immediate >= f->instruction_count) return NULL;
    const XrXirInstruction *call = &f->instructions[marker->immediate];
    if (call->op == XR_XIR_TASK_AWAIT_RESULT && !error && call->targets[0] == block &&
        marker == &f->instructions[f->blocks[block].first] && marker->op == XR_XIR_INVOKE_RESULT &&
        xr_xir_task_result_matches_task(c->source->types, marker->type, xr_xir_operand_type(f,call->args[0]))) return call;
    if (call->op == XR_XIR_TASK_AWAIT && !error && call->targets[0] == block &&
        marker == &f->instructions[f->blocks[block].first] &&
        xr_lir_task_handle(c->module, lower_type(c, xr_xir_operand_type(f, call->args[0]))) &&
        marker->op == XR_XIR_INVOKE_RESULT && marker->type == xr_xir_task_element(c->source->types, xr_xir_operand_type(f, call->args[0]))) return call;
    if (call->op == XR_XIR_TASK_AWAIT && error && call->targets[1] == block &&
        marker == &f->instructions[f->blocks[block].first] && marker->op == XR_XIR_INVOKE_ERROR &&
        xr_lir_task_handle(c->module, lower_type(c, xr_xir_operand_type(f, call->args[0]))) &&
        lower_task_error(c, xr_xir_operand_type(f, call->args[0])) != XR_XIR_NEVER) return call;
    if (call->op == XR_XIR_SCOPE_JOIN && error && call->targets[1] == block &&
        marker == &f->instructions[f->blocks[block].first] && marker->op == XR_XIR_INVOKE_ERROR &&
        lower_task_error(c, xr_xir_operand_type(f, call->args[0])) != XR_XIR_NEVER) return call;
    /* A pull leaves on its error edge only if the generator throws. */
    if (lower_iterator_pull(call->op)) {
        const XrXirType iterator = xr_xir_operand_type(f, call->args[0]);
        return (!error || lower_edge_count(c, f, call) == 2) && call->targets[error ? 1 : 0] == block &&
            marker == &f->instructions[f->blocks[block].first] && lower_iterator_type(c, iterator) ? call : NULL;
    }
    return (call->op == XR_XIR_INVOKE || call->op == XR_XIR_INVOKE_INDIRECT) &&
        call->targets[error ? 1 : 0] == block &&
        marker == &f->instructions[f->blocks[block].first] && lower_invoke_contract(c,f,call) ? call : NULL;
}


static bool lower_call_target_valid(Lower *c, uint32_t callee, bool invoke, bool checked_target) {
    const XrXirDeclarations *d = c->source->declarations;
    uint32_t owner = d->functions[c->function].module;
    uint32_t target = d->functions[callee].module;
    if (c->initializer_owner[callee] != UINT32_MAX)
        return lower_unsupported(c, "call back to module initializer");
    if (owner >= d->module_count || target >= d->module_count ||
        !c->active_modules[target] || !checked_target)
        return lower_unsupported(c, "module call authority");
    if (!invoke && !lower_empty_error(c->source->functions[callee].error_type))
        return lower_unsupported(c,"error-capable CALL without INVOKE");
    return true;
}

static bool lower_direct_call_valid(Lower *c, uint32_t callee, bool invoke) {
    bool authorized = xir_imports_direct_call(c->source, c->function, c->instruction, callee);
    const XrXirDeclarations *declarations = c->source->declarations;
    if (!authorized) {
        const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
        XrXirStatus status = xir_chosen_call_authorized(context, c->source,
            c->function, c->instruction, callee, &authorized);
        const XrXirFunctionIdentity *target = &declarations->functions[callee];
        if (status == XR_XIR_OK && !authorized && target->method_kind == XR_XIR_READ_METHOD &&
            !target->exported && target->member_access == XR_XIR_MEMBER_PUBLIC)
            status = xir_instance_call_visibility(c->source, c->function, c->instruction, callee, &authorized);
        /* An omitted argument becomes a call to a private helper. Only the
         * original default at this instruction can authorize that call. */
        if (status == XR_XIR_OK && !authorized && target->method_kind == XR_XIR_MEMBER_HELPER)
            status = xir_compile_default_call_origin(context, c->source, c->function, c->instruction, callee, &authorized);
        if (status == XR_XIR_OUT_OF_MEMORY) {
            lower_error(c,XR_LIR_OUT_OF_MEMORY,"cannot allocate requirement call proof");
            return false;
        }
        if (status != XR_XIR_OK) return lower_unsupported(c,"requirement call provenance");
    }
    return lower_call_target_valid(c,callee,invoke,authorized);
}

static bool lower_buffer_scoped_admit(Lower *, const XrXirFunction *, const XrXirInstruction *);

/* Checked certifies the direct receiver-to-storage return. Keep its natural
 * Slice in the caller's ownership plan instead of a second return keeper. */
static const XrXirBorrowReturn *lower_buffer_receiver_call(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *op, XrNativeValue lent, uint32_t *receiver) {
    uint32_t target;
    if (op->op == XR_XIR_CALL) {
        if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
            op->args[1] != 1 || op->args[0] >= f->operand_count)
            return NULL;
        target = (uint32_t)op->immediate;
        *receiver = f->operands[op->args[0]];
    } else if (op->op == XR_XIR_CALL_INDIRECT) {
        const LowerClassCall *method = lower_class_call(c, c->function, (uint32_t)(op - f->instructions));
        if (!method || method->override_count || op->args[1]) return NULL;
        target = method->callee - 1;
        *receiver = method->receiver;
    } else return NULL;
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(c->request->closed);
    const XrXirBorrowReturn *row = xir_borrow_return_find(construction, target);
    if (!row || xr_native_entry(row->native_callable)->result != lent || row->receiver || row->field)
        return NULL;
    XrXirType type = xr_xir_operand_type(f, *receiver);
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    return xir_mem_buffer_type(c->source->types, type) && node->nominal.declaration == row->nominal &&
        op->type == c->source->functions[target].result ? row : NULL;
}

static bool lower_buffer_bytes_admit(Lower *c, XrXirType receiver, XrXirType result) {
    c->views = c->arrays = true;
    return lower_receive_type(c, receiver) && lower_receive_type(c, XR_XIR_BUFFER_STORAGE) &&
        lower_receive_type(c, result);
}

static XrLirOp lower_buffer_pointer_operation(XrXirOp op) {
    switch (op) {
    case XR_XIR_PTR_READONLY: return XR_LIR_BUFFER_PTR_READONLY;
    case XR_XIR_PTR_OFFSET: return XR_LIR_BUFFER_PTR_OFFSET;
    case XR_XIR_PTR_LOAD: return XR_LIR_BUFFER_PTR_LOAD;
    case XR_XIR_PTR_STORE: return XR_LIR_BUFFER_PTR_STORE;
    case XR_XIR_PTR_COPY: return XR_LIR_BUFFER_PTR_COPY;
    default: return XR_LIR_OP_INVALID;
    }
}

static bool lower_buffer_pointer_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    const uint32_t *arguments = xr_xir_op_uses_operand_table(op->op) ? f->operands + op->args[0] : op->args;
    uint32_t pointers = op->op == XR_XIR_PTR_COPY ? 2u : 1u;
    for (uint32_t n = 0; n < pointers; ++n) {
        XrXirType pointer = xr_xir_operand_type(f, arguments[n]);
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types, pointer);
        if (!node || node->element != XR_XIR_U8 || !lower_receive_type(c, pointer))
            return lower_unsupported(c, "byte pointer operation requires its checked u8 type");
    }
    return lower_receive_type(c, op->type);
}

/* A direct go already carries the worker and its scalar captures. The
 * unobserved literal's Frame would only duplicate those values. Keep the
 * checked reference itself for the placement and Sendable proofs. */
static bool lower_direct_worker_reference(Lower *c, const XrXirBlock *block,
    const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_FUNCTION_REF || op + 1 >= f->instructions + block->first + block->count)
        return false;
    const XrXirInstruction *spawn = op + 1;
    uint32_t first, count;
    if (!xr_xir_op_is_spawn(spawn->op) || spawn->immediate != op->immediate ||
        !xr_xir_direct_argument_range(spawn, &first, &count) || op->args[1] > count ||
        op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0] ||
        first > f->operand_count || count > f->operand_count - first)
        return false;
    if (!op->args[1] && xr_xir_op_is_scoped_spawn(spawn->op)) return true;
    for (uint32_t p = 0; p < op->args[1]; ++p) {
        uint32_t capture = f->operands[op->args[0] + p];
        if (capture != f->operands[first + p] ||
            lir_pod_scalar(lower_type(c, xr_xir_operand_type(f, capture))) >= XR_POD_SCALAR_COUNT)
            return false;
    }
    return true;
}
/* Whether the function value that instruction I of BLOCK names is never made. */
static bool lower_reference_omitted(Lower *c, const XrXirFunction *f, const XrXirBlock *block, uint32_t i,
    uint8_t **uses, bool *omitted) {
    *omitted = lower_direct_worker_reference(c, block, f, &f->instructions[i]);
    if (!*omitted) return true;
    if (!lower_reference_uses(c, f, uses)) return false;
    *omitted = lower_unused_scope_reference(c, f, i, *uses);
    return true;
}

/* A Unit binding carries no data operand. Keep the checked binding in XIR and
 * omit its storage only when every use is a direct read or write. Inspect actual
 * operands once per affected function, including captures and phi inputs. */
static bool lower_unit_cell_uses(Lower *c, const XrXirFunction *f) {
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &f->instructions[i];
            if (xr_xir_op_borrows_binding(f, op)) continue;
            uint32_t count = xir_instruction_operand_count(f, op, c->source);
            uint32_t stride = op->op == XR_XIR_PHI ? 2u : 1u;
            bool table = xr_xir_op_uses_operand_table(op->op);
            for (uint32_t a = stride - 1; a < count; a += stride) {
                if (!a && (lower_state_read(f, op) || lower_state_write(f, op))) continue;
                uint32_t value = xr_xir_borrowed_binding(f, table ? f->operands[op->args[0] + a] : op->args[a]);
                const XrXirInstruction *cell = lower_place_definition(f, value);
                if (!cell || cell->op != XR_XIR_LOCAL_NEW || lower_binding_contents(c, f, value) != XR_XIR_UNIT) continue;
                c->block = b;
                c->instruction = i;
                return lower_unsupported(c, "observable local Unit Cell identity");
            }
        }
    }
    return true;
}
static const XrNativeEntry *lower_native_entry(const Lower *c, uint32_t function) {
    const XrNativeEntry *entry = xr_native_entry(c->source->declarations->functions[function].native_callable);
    return entry && (xr_native_entry_direct(entry) || xr_native_entry_external(entry)) &&
        xir_native_callable_verify(c->source, function) == XR_XIR_OK ? entry : NULL;
}
/* Such a native operation is called where it is used and has no function of its own. */
static bool lower_native_direct(const Lower *c, uint32_t function) {
    const XrNativeEntry *entry = lower_native_entry(c, function);
    return entry && xr_native_entry_direct(entry);
}

/* The caller has already excluded module storage. Never treat a parameter
 * or a borrowed Cell as a direct local definition. */
static bool lower_unit_cell_access(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    uint32_t value = lower_named_binding(f, op);
    const XrXirInstruction *cell = lower_place_definition(f, value);
    return cell && cell->op == XR_XIR_LOCAL_NEW && lower_binding_contents(c, f, value) == XR_XIR_UNIT;
}

#include "xlir_lower_text_call.inc.c"
/* A readonly Slice needs the direct loan ABI. The Checked reference already
 * selects that entry if it has no environment, no adaptation and no use as
 * data. Its signature must lend every argument without a change of mode. */
static bool lower_direct_slice_reference(Lower *c, const XrXirFunction *f,
    const XrXirInstruction *op, uint8_t **uses) {
    uint32_t target = (uint32_t)op->immediate;
    const XrXirFunction *body = &c->source->functions[target];
    const XrXirTypes *types = c->source->types;
    const XrXirTypeNode *signature = xr_xir_callable_signature(types, op->type);
    if (!signature || !signature->parameter_count || signature->parameter_count != body->parameter_count ||
        !body->block_count || body->consume_parameter_count || !lower_empty_error(signature->element) ||
        !lower_empty_error(body->error_type) || signature->result != body->result ||
        xr_xir_type_is_view(types, body->result) || xr_xir_type_is_c_callable(types, op->type) ||
        c->source->declarations->functions[target].capture_count || lower_hidden_state(c, target)) return false;
    bool borrowed = false;
    for (uint32_t p = 0; p < body->parameter_count; ++p) {
        XrXirType type = body->parameters[p];
        const XrXirType written = signature->parameters[p].type;
        /* A callback's type says whether it may wait only above this level. */
        if (written != type && (!xr_xir_callable_signature(types, type) || !lower_receive_type(c, type) ||
                lower_type(c, written) != lower_type(c, type))) return false;
        if (signature->parameters[p].mode != XR_PARAM_READ) return false;
        const XrXirTypeNode *shape = xr_xir_type_node(types, type);
        if (shape && shape->kind == XR_XIR_TYPE_MUT_SLICE) return false;
        borrowed |= shape && shape->kind == XR_XIR_TYPE_SLICE;
    }
    if (!borrowed || !(lower_control(c, target) & LOWER_HAS_CONTROL) ||
        !lower_reference_uses(c, f, uses) || (*uses)[c->instruction] != LOWER_CALL_RECEIVER) return false;
    XrXirLifetime lifetime;
    if (xr_xir_compile_closure_placement(c->request->closed, c->function, f->parameter_count + c->instruction,
        &lifetime) != XR_XIR_OK || lifetime != XR_XIR_LIFETIME_ACTIVATION) return false;
    if (!c->direct_refs || !c->direct_refs[c->function]) {
        uint32_t *plan = lower_new_direct_plan(c, f);
        if (!plan) return false;
        c->direct_refs[c->function] = plan;
    }
    c->direct_refs[c->function][c->instruction] = c->instruction + 1;
    return true;
}

#include "xlir_lower_boxes.inc.c"
static bool lower_c_callable(const Lower *c, XrLirType type) {
    XrLirCallableType signature;
    return xr_lir_callable_type_view(c->module, type, &signature) == XR_LIR_OK && (signature.flags & XR_LIR_CALLABLE_C_ABI);
}
/* The one signature that the references of CALLEE share. A reference for C has
 * a helper of its own where the function is also an ordinary value. */
static bool lower_closure_type(Lower *c, uint32_t callee, XrLirType type) {
    if (!c->closure_types) {
        c->closure_types = lower_alloc(c, c->source->function_count, sizeof(*c->closure_types));
        if (!c->closure_types) return false;
    }
    XrLirType *shared = &c->closure_types[callee];
    if (*shared && lower_c_callable(c, *shared) != lower_c_callable(c, type)) {
        if (lower_c_callable(c, *shared)) *shared = type;
        return true;
    }
    if (!*shared || xr_lir_callable_accepts(c->module, *shared, type)) *shared = type;
    else if (!xr_lir_callable_accepts(c->module, type, *shared))
        return lower_unsupported(c, "function reference signature conversion");
    return true;
}
static bool lower_method_value_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op,
    const LowerClassCall *method) {
    XrXirType receiver = xr_xir_operand_type(f, method->receiver);
    if (!lower_receive_type(c, receiver) || !lower_receive_type(c, op->type)) return false;
    for (uint32_t j = 0; j <= method->override_count; ++j) {
        uint32_t target = j ? method->overrides[j - 1] : method->callee - 1;
        if (!lower_call_target_valid(c, target, true, true) || !lower_mark(c, target)) return false;
    }
    /* Any other shape is the target of its helper. */
    return method->override_count || receiver != c->source->functions[method->callee - 1].parameters[0] ||
        lower_closure_type(c, method->callee - 1, lower_type(c, op->type));
}
