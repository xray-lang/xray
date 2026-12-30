/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_instruction.inc.c - Emit admitted LIR instructions and control transfers
 *
 * KEY CONCEPT:
 *   Operations use the selected calling convention and value homes.
 *   Each branch assigns its successor arguments before transferring control.
 */

/* The scratch holds the result's bits masked to its width. The conversion to a
 * signed type keeps those bits, which the generated file asserts of its C
 * compiler, and reads as a plain move, so the arithmetic around it can still be
 * vectorized. Copying the bits through an unsigned value instead makes MSVC
 * 19.44 take a negative constant for a large positive one inside a loop. */
static void c_reconstruct(LirC *c, XrLirType type, uint32_t result) {
    c_format(c, "    v%" PRIu32 " = (%s)v%" PRIu32 ";\n", result, c_type(c, type), c->scratch);
}
static const char *c_integer_binary_operator(XrLirOp op) {
    switch (op) {
    case XR_LIR_ADD: return " + ";
    case XR_LIR_SUB: return " - ";
    case XR_LIR_MUL: return " * ";
    case XR_LIR_BIT_AND: return " & ";
    case XR_LIR_BIT_OR: return " | ";
    case XR_LIR_BIT_XOR: return " ^ ";
    default: return NULL;
    }
}

/* Whether VALUE is the constant that has only the sign bit. */
static bool c_sign_bit(const LirC *c, uint32_t value) {
    const XrLirInstructionView *made =
        xr_lir_internal_value_definition(&c->request->module->functions[c->function.id - 1], value);
    return made && made->op == XR_LIR_CONST && made->bits == UINT64_C(1) << 63 &&
        (made->type == XR_LIR_I64 || made->type == XR_LIR_U64);
}
static void c_integer(LirC *c, const XrLirInstructionView *v) {
    if (v->type == XR_LIR_I1 || v->op == XR_LIR_CONST) {
        c_format(c, "    v%" PRIu32 " = ", v->result);
        c_integer_literal(c, v->type, v->bits);
        c_text(c, ";\n");
        return;
    }
    c_format(c, "    v%" PRIu32 " = (", c->scratch);
    /* MSVC takes `x * 2^63 >> 63` for x itself, which only a shift prevents. */
    const bool first = v->op == XR_LIR_MUL && c_sign_bit(c, v->operands[0]);
    if (first || (v->op == XR_LIR_MUL && c_sign_bit(c, v->operands[1]))) {
        c_text(c, "(uint64_t)");
        c_value(c, v->operands[first]);
        c_text(c, " << 63);\n");
        c_reconstruct(c, v->type, v->result);
        return;
    }
    if (v->op == XR_LIR_NEG)
        c_text(c, "UINT64_C(0) - ");
    c_text(c, "(uint64_t)");
    c_value(c, v->operands[0]);
    if (v->operand_count == 2) {
        c_text(c, c_integer_binary_operator(v->op));
        c_text(c, "(uint64_t)");
        c_value(c, v->operands[1]);
    }
    c_format(c, ") & UINT64_C(%" PRIu64 ");\n", c_mask(v->type));
    c_reconstruct(c, v->type, v->result);
}
static void c_shift(LirC *c, const XrLirInstructionView *v) {
    c_text(c, "    { uint64_t xrl_bits = (uint64_t)");
    c_value(c, v->operands[0]);
    c_text(c, ", xrl_amount = (uint64_t)");
    c_value(c, v->operands[1]);
    c_text(c, " & UINT64_C(63);\n");
    c_format(c, "        v%" PRIu32 " = (", c->scratch);
    if (v->op == XR_LIR_SHL)
        c_text(c, "xrl_bits << xrl_amount");
    else if (v->type <= XR_LIR_I64)
        c_text(c, "(uint64_t)((int64_t)xrl_bits >> xrl_amount)");
    else
        c_text(c, "xrl_bits >> xrl_amount");
    c_format(c, ") & UINT64_C(%" PRIu64 "); }\n", c_mask(v->type));
    c_reconstruct(c, v->type, v->result);
}

static void c_fneg(LirC *c, const XrLirInstructionView *v) {
    c_format(c, "    v%" PRIu32 " = %s-", v->result, v->type == XR_LIR_F32 ? "xrl_canonical_f32(" : "");
    c_value(c, v->operands[0]);
    c_text(c, v->type == XR_LIR_F32 ? ");\n" : ";\n");
}
static void c_float_operation(LirC *c, const XrLirInstructionView *v) {
    const char *symbol = NULL;
    if (v->op == XR_LIR_FCMP) {
        switch (v->predicate) {
            case XR_LIR_EQ: symbol = " == "; break;
            case XR_LIR_NE: symbol = " != "; break;
            case XR_LIR_LT: symbol = " < "; break;
            case XR_LIR_LE: symbol = " <= "; break;
            case XR_LIR_GT: symbol = " > "; break;
            case XR_LIR_GE: symbol = " >= "; break;
            default: c_error(c, XR_LIR_C_INVALID_LIR, "invalid floating predicate"); return;
        }
    } else {
        symbol = v->op == XR_LIR_FADD ? " + " : v->op == XR_LIR_FSUB ? " - " :
            v->op == XR_LIR_FMUL ? " * " : " / ";
    }
    c_format(c, "    v%" PRIu32 " = %s", v->result, v->type == XR_LIR_F32 ? "xrl_canonical_f32(" : "");
    c_value(c, v->operands[0]);
    c_text(c, symbol);
    c_value(c, v->operands[1]);
    c_text(c, v->type == XR_LIR_F32 ? ");\n" : ";\n");
}
static void c_float_conversion(LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_FCAST && v->type == XR_LIR_F32) {
        c_format(c, "    v%" PRIu32 " = xrl_narrow_f32(", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ");\n");
    } else if (v->op == XR_LIR_ITOF || v->op == XR_LIR_FCAST) {
        /* Cast directly to the requested precision. A binary64 intermediate
         * would lose sticky bits for large integers next to an f32 midpoint. */
        c_format(c, "    v%" PRIu32 " = (%s)", v->result, v->type == XR_LIR_F32 ? "float" : "double");
        c_value(c, v->operands[0]);
        c_text(c, ";\n");
    } else {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        const bool is_signed = v->type <= XR_LIR_I64;
        double below, above;
        xr_integer_f64_neighbours(8u << (v->type - (is_signed ? XR_LIR_I8 : XR_LIR_U8)), is_signed, &below, &above);
        c_text(c, "    if (!(");
        c_value(c, v->operands[0]); c_format(c, " > %.1f && ", below);
        c_value(c, v->operands[0]); c_format(c, " < %.1f))\n", above);
        c_format(c, "        xrt_fatal_typed(%s, UINT32_C(422), UINT32_C(%" PRIu32 "));\n    ", c_exec(c), source);
        c_value(c, v->result); c_format(c, " = (%s)", c_type(c, v->type));
        c_value(c, v->operands[0]); c_text(c, ";\n");
    }
}
static void c_task_copy_result(LirC *c, uint32_t target, const char *kind, uint32_t site) {
    c_format(c, "    { XrtManagedHeader *xrl_result = xrt_native_task_copy_managed(dependency, %s, %u);\n",
        kind, site);
    c_frame_home_store(c, c->homes->values[target].first_owner);
    c_text(c, "xrl_result); }\n");
}
/* A typed edge forwards its existing owners before the awaited result enters
 * its destination. The task still owns the observed owner on this edge. */
static void c_awaited_owner(LirC *c, const XrLirBlockView *target, uint32_t selected, uint32_t source) {
    const XrLirBlockData *block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
    const XrLirInstructionView *term = &block->instructions[c->instruction - 1].view;
    /* Only the value edge receives the awaited owner; the error edge receives E. */
    if (term->op != XR_LIR_TASK_AWAIT || selected != 1 || !c_task_owner_kind(term->type)) return;
    c->array_frame_block = 0;
    c_values_ensure(c, source);
    c_task_copy_result(c, target->parameters[0], c_task_owner_kind(term->type), source);
}

static void c_edge(LirC *c, const XrLirEdgeView *edge, uint32_t selected,
    uint32_t source, uint32_t offset) {
    bool local = (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) != 0;
    if (!local && c_values_edge(c, edge, selected, source, offset)) return;
    XrLirBlock target = {c->request->module, c->function.id, edge->target};
    XrLirBlockView block;
    xr_lir_block_view(c->request->module, target, &block);
    XR_DCHECK(block.parameter_count == edge->argument_count + offset, "validated edge matches its target");
    for (uint32_t a = 0; a < edge->argument_count; ++a)
        if (!local && c_managed_leaf(c, c_value_type(c, edge->arguments[a])) &&
            !xr_lir_home_stationary_edge(c->homes, edge->arguments[a], block.parameters[a + offset])) {
            c_error(c, XR_LIR_C_INVALID_LIR, "owned edge lost its common transfer");
            return;
        }
    c_text(c, "    {\n");
    bool scoped = c_held_entry_scope(c, edge->target);
    for (uint32_t a = 0; a < edge->argument_count && c->status == XR_LIR_C_OK; ++a) {
        if (xr_lir_home_stationary_edge(c->homes, edge->arguments[a], block.parameters[a + offset]) ||
            c_aliased(c, block.parameters[a + offset])) continue;
        uint64_t temp = (uint64_t) c->scratch + 1 + a;
        if (temp >= UINT32_C(8388608)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "C edge temporary index exceeds the W4 limit");
            return;
        }
        c_format(c, "        %s v%" PRIu64 " = ", c_type(c, c_value_type(c, edge->arguments[a])), temp);
        if (local && c->homes->values[edge->arguments[a]].owner_count) {
            c_text(c, "xrt_managed_home_take(&"); c_value(c, edge->arguments[a]); c_text(c, ")");
        } else c_value(c, edge->arguments[a]);
        c_text(c, ";\n");
        if (c_value_type(c, edge->arguments[a]) == XR_LIR_STATE_REF)
            c_format(c, "        XrtModuleAccess xrl_edge_access%" PRIu32
                " = xrl_access%" PRIu32 ";\n", a, edge->arguments[a]);
    }
    for (uint32_t a = 0; a < edge->argument_count && c->status == XR_LIR_C_OK; ++a) {
        if (xr_lir_home_stationary_edge(c->homes, edge->arguments[a], block.parameters[a + offset]) ||
            c_aliased(c, block.parameters[a + offset])) continue;
        if (local && c->homes->values[edge->arguments[a]].owner_count) {
            uint32_t target_id = block.parameters[a + offset];
            c_format(c, "        XrtManagedHeader *xrl_old%u = ", a);
            c_value(c, target_id); c_text(c, ";\n        "); c_value(c, target_id);
            c_format(c, " = v%" PRIu32 ";\n", c->scratch + 1 + a);
        } else c_format(c, "        v%" PRIu32 " = v%" PRIu32 ";\n", block.parameters[a + offset],
                 c->scratch + 1 + a);
        if (c_value_type(c, edge->arguments[a]) == XR_LIR_STATE_REF)
            c_format(c, "        xrl_access%" PRIu32 " = xrl_edge_access%" PRIu32 ";\n",
                block.parameters[a + offset], a);
    }
    if (local) {
        for (uint32_t a = 0; a < edge->argument_count && c_request_poll(c); ++a) {
            uint32_t id = block.parameters[a + offset];
            if (!c->homes->values[id].owner_count || xr_lir_home_stationary_edge(c->homes, edge->arguments[a], id) ||
                c_aliased(c, id)) continue;
            c_format(c, "        if (xrl_old%u) xrt_managed_drop(xrl_old%u);\n", a, a);
        }
    }
    c_held_edge(c, edge, &block, offset);
    if (scoped) c_text(c, "    }\n");
    c_loop_reads_edge(c, edge->target);
    c_held_entry(c, edge, &block, offset);
    if (offset) c_awaited_owner(c, &block, selected, source);
    c_format(c, "        goto bb%" PRIu32 ";\n    }\n", edge->target);
}
static void c_conditional(LirC *c, const XrLirInstructionView *v) {
    c_text(c, "    if (");
    c_condition(c, v->operands[0], false);
    c_text(c, ") {\n");
    c_edge(c, &v->edges[0], 1, 0, 0);
    c_text(c, "    } else {\n");
    c_edge(c, &v->edges[1], 2, 0, 0);
    c_text(c, "    }\n");
}

/* Every activation a step enters ends before the step goes on, so one read of
 * the context serves the whole body. */
/* A step stays on one thread and in one context until it returns, so it
 * looks the context up at most once. Most resumed steps never need it. */
static const char *c_exec(LirC *c) {
    return c_task_step(c, c->function.id) && !c_compact_task(c, c->function.id) ?
        "(xrl_exec ? xrl_exec : (xrl_exec = xrt_exec_current()))" : "xrt_exec_current()";
}
/* The status value of the cancellation edge after this instruction, or 0. */
static uint32_t c_failure_status(const LirC *c) {
    const XrLirBlockData *block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
    if (c->instruction >= block->instruction_count) return 0;
    const XrLirInstructionView *next = &block->instructions[c->instruction].view;
    return next->op == XR_LIR_FAIL_STATUS ? next->result : 0;
}
static void c_failure_branch(LirC *c, const XrLirInstructionView *v) {
    XrLirBlockView failure;
    const XrLirModule *module = c->request->module;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    /* Edges are emitted in their order: home transfers are read in sequence. */
    c_text(c, "    if (");
    c_value(c, v->operands[0]);
    c_text(c, " == 0) {\n");
    if (c->ready_success) {
        XR_CHECK(c->ready_success == v->operands[0], "a ready call jumps to its own normal transfer");
        c_format(c, "xrl_ready_success%" PRIu32 ": ;\n", c->ready_success);
        c->ready_success = 0;
    }
    c_edge(c, &v->edges[0], 1, 0, 0);
    c_text(c, "    } else {\n");
    /* A failed drive or step skips result construction. Its jump must
     * reach only the failure transfer, even when C cannot see the binding
     * that the runtime updated before the jump. */
    if (c->driven_failure) {
        XR_CHECK(c->driven_failure == v->operands[0], "a drive jumps to its own failure transfer");
        c_format(c, "xrl_driven_failure%" PRIu32 ": ;\n"
            "      v%" PRIu32 " = xrt_exec_current()->status;\n", c->driven_failure, c->driven_failure);
        c->driven_failure = 0;
    }
    c_format(c, "      v%" PRIu32 " = ", failure.parameters[0]);
    c_value(c, v->operands[0]);
    c_text(c, ";\n");
    c_edge(c, &v->edges[1], 2, 0, 1);
    c_text(c, "    }\n");
}

static void c_division(LirC *c, const XrLirInstructionView *v) {
    bool guarded = c_arithmetic_point(c, v);
    if (guarded) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        /* One volatile read keeps host constant propagation from diagnosing
         * guest code after a known panic as unreachable. The check and the
         * operation share the same captured value. */
        c_text(c, "    { volatile int64_t xrl_guard = ");
        c_value(c, v->operands[1]);
        c_text(c, ";\n    int64_t xrl_divisor = xrl_guard;\n");
        c_format(c, "    if (xrl_divisor == INT64_C(0)) "
            "xrt_fatal_arithmetic(%s, UINT32_C(%u), UINT32_C(%" PRIu32 "));\n",
            c_exec(c), v->op == XR_LIR_DIV ? 420u : 421u, source);
    }
    /* Select the wrapping pair before C can evaluate signed overflow. */
    c_format(c, "    v%" PRIu32 " = ", v->result);
    c_value(c, v->operands[0]);
    c_text(c, " == INT64_MIN && ");
    if (guarded)
        c_text(c, "xrl_divisor");
    else
        c_value(c, v->operands[1]);
    c_text(c, " == -INT64_C(1) ? ");
    c_text(c, v->op == XR_LIR_DIV ? "INT64_MIN" : "INT64_C(0)");
    c_text(c, " : ");
    c_value(c, v->operands[0]);
    c_text(c, v->op == XR_LIR_DIV ? " / " : " % ");
    if (guarded)
        c_text(c, "xrl_divisor");
    else
        c_value(c, v->operands[1]);
    c_text(c, guarded ? "; }\n" : ";\n");
}
/* A call of the synchronous entry of its callee. Consumed arguments have left
 * their homes already, and every outcome leaves by an edge. */
static void c_invoke_direct(LirC *c,const XrLirInstructionView *v,uint32_t source) {
    bool indirect = v->op == XR_LIR_INVOKE_INDIRECT;
    XrLirFunctionView callee = {0};
    XrLirCallableType signature = {0};
    if (indirect) {
        XR_CHECK(c_callable_type(c, c_value_type(c, v->operands[0]), &signature) && signature.throws,
            "verified indirect Invoke has its exact throwing signature");
        callee.result = signature.result;
        callee.error = signature.error_type;
    } else xr_lir_function_view(c->request->module,(XrLirFunction){c->request->module,v->callee},&callee);
    XrLirBlockView normal,failure;
    xr_lir_block_view(c->request->module,(XrLirBlock){c->request->module,c->function.id,v->edges[0].target},&normal);
    xr_lir_block_view(c->request->module,(XrLirBlock){c->request->module,c->function.id,v->edges[1].target},&failure);
    bool owned=c_values_owned_type(c,callee.result);
    /* An error that owns something lands in its home, which is empty until
     * the callee moves the thrown bytes in. */
    const XrLirValueHome *landing = c->homes ? &c->homes->values[failure.parameters[0]] : NULL;
    bool error_home = landing && (landing->value_home || landing->owner_count);
    if (owned || error_home) c_values_ensure(c,source);
    bool dispatch = c_status_handler(c, v->edges[1].target);
    /* The callee writes one output. Initialize the private receivers because
     * C compilers cannot correlate the volatile status with those writes. */
    if (callee.result != XR_LIR_UNIT && !owned)
        c_format(c,"    v%" PRIu32 " = (%s){0};\n",normal.parameters[0],c_type(c,callee.result));
    if (!error_home)
        c_format(c,"    v%" PRIu32 " = (%s){0};\n",failure.parameters[0],c_type(c,callee.error));
    /* Like a guarded division, keep both verified guest continuations
     * visible even when MSVC inlines a call with a constant argument. */
    c_text(c,"    { volatile uint8_t xrl_status = ");
    if (indirect) {
        c_callable_entry(c, v->operands[0], false);
        if (owned) c_callable_landing(c, normal.parameters[0]);
        c_text(c, ", ");
    } else {
        c_function_name(c, v->callee);
        c_text(c, "(");
        if (owned) {
            c_values_call_landing(c,v->callee,normal.parameters[0]);
            c_text(c,", ");
        }
    }
    for (uint32_t a = indirect; a < v->operand_count; ++a) {
        c_passed_argument(c, v, indirect ? signature.parameters[a - 1].type : callee.parameter_types[a], a);
        c_text(c,", ");
    }
    if (callee.result != XR_LIR_UNIT && !owned) c_format(c,"&v%" PRIu32 ", ",normal.parameters[0]);
    c_text(c,"&");
    c_value(c,failure.parameters[0]);
    c_text(c, ");\n");
    /* A host request or deadline can cancel a synchronous test. Its boundary must
     * retire its frame without reading the unwritten business error. */
    if (c->runtime && !dispatch && (c_call_may_cancel(c, v) ||
            c->request->module->functions[c->function.id - 1].test_error_boundary)) {
        c_text(c, "        if (xrl_status == XRT_STATUS_CANCEL) {\n");
        c_leave_pending(c, "            ");
        c_text(c, "        }\n");
    }
    if (!v->edges[0].argument_count) {
        c_format(c, "        if (xrl_status == UINT8_C(0)) goto bb%" PRIu32 ";\n"
            "        goto bb%" PRIu32 ";\n    }\n",
            v->edges[0].target, v->edges[1].target);
        return;
    }
    c_text(c, "        if (xrl_status == UINT8_C(0)) {\n");
    c_edge(c, &v->edges[0], 1, source, xr_lir_edge_parameter_offset(v, 0));
    c_text(c, "        }\n");
    c_edge(c, &v->edges[1], 2, source, xr_lir_edge_parameter_offset(v, 1));
    c_text(c, "    }\n");
}
static void c_invoke(LirC *c,const XrLirInstructionView *v,uint32_t source) {
    const bool moved = c_consumed_arguments_begin(c, v);
    c_invoke_direct(c, v, source);
    c_consumed_arguments_end(c, moved);
}

/* Each edge leaves inside its own arm, so the String and the error are both
 * written before the block that receives them. The status ends before that,
 * because an edge can declare its own. */
static void c_string_decode(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrLirModule *m = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(m, (XrLirBlock){m, c->function.id, v->edges[0].target}, &normal);
    xr_lir_block_view(m, (XrLirBlock){m, c->function.id, v->edges[1].target}, &failure);
    const XrLirValueHome *made = c->homes ? &c->homes->values[normal.parameters[0]] : NULL;
    if (!made || made->owner_count != 1 || made->first_owner == SIZE_MAX) {
        c_error(c, XR_LIR_C_INVALID_LIR, "strict decoding has no String result home");
        return;
    }
    c_values_ensure(c, source);
    c_text(c, "    { XrtManagedHeader *xrl_made = NULL;\n    { XrtManagedStatus status = xrt_window_strict_utf8(&");
    c_value(c, v->operands[0]);
    c_format(c, ", UINT32_C(%" PRIu32 "), &xrl_made);\n", source);
    c_view_require(c, source);
    c_text(c, "    }\n    if (xrl_made) {\n");
    c_frame_home_store(c, made->first_owner);
    c_text(c, "xrl_made);\n");
    c_edge(c, &v->edges[0], 1, source, xr_lir_edge_parameter_offset(v, 0));
    c_text(c, "    }\n    ");
    c_value(c, failure.parameters[0]);
    c_format(c, " = (%s){0};\n", c_type(c, c_value_type(c, failure.parameters[0])));
    c_edge(c, &v->edges[1], 2, source, xr_lir_edge_parameter_offset(v, 1));
    c_text(c, "    }\n");
}

/* The word that carries scalar message VALUE of TYPE, and the way back. */
/* What makes a word of a scalar of TYPE, up to the scalar. A closing
 * parenthesis follows it. */
static void c_word_open(LirC *c, XrLirType type) {
    c_text(c, type == XR_LIR_F64 ? "xrt_task_f64_word(" : type == XR_LIR_F32 ? "xrt_task_f32_word(" :
        type == XR_LIR_U64 ? "xrt_task_scalar_from_u64(" : type == XR_LIR_I64 ? "(" : "(int64_t)(");
}
static void c_word(LirC *c, XrLirType type, uint32_t value) {
    c_word_open(c, type);
    c_value(c, value);
    c_text(c, ")");
}
static void c_from_word(LirC *c, XrLirType type, const char *word) {
    if (type == XR_LIR_F64 || type == XR_LIR_F32) c_format(c, "xrt_task_word_%s(%s)", type == XR_LIR_F32 ? "f32" : "f64", word);
    else if (type == XR_LIR_I1) c_format(c, "%s != 0", word);
    else if (type == XR_LIR_I64) c_text(c, word);
    else c_format(c, "(%s)%s", c_type(c, type), word);
}
/* The argument that names the messages of a channel whose end has type
 * ENDPOINT: a builtin kind, or the row of the image for the owner form. */
static bool c_channel_owner_form(XrLirType message) {
    return !xr_lir_channel_scalar(message) && message != XR_LIR_STRING;
}
static bool c_channel_messages(LirC *c, XrLirType message, XrLirType endpoint) {
    if (!c_channel_owner_form(message)) {
        c_text(c, message == XR_LIR_STRING ? "XRT_VALUE_STRING" : "XRT_VALUE_I64");
        return true;
    }
    const XrtValuePlan *plan = NULL;
    uint32_t row = 0;
    if (xr_lir_value_layouts_lookup(c->value_layouts, (XrLirValueLayoutKey){message,
            xr_lir_channel_array_element(c->request->module, endpoint), 0}, &plan, &row) != XR_LIR_VALUE_LAYOUT_OK) {
        c_error(c, XR_LIR_C_INVALID_LIR, "a channel requires the layout of its messages");
        return false;
    }
    c_format(c, "&xrl_value_image, UINT32_C(%" PRIu32 ")", row);
    return true;
}
static void c_channel_new(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrLirModule *m = c->request->module;
    const XrLirValueHome *home = c->homes ? &c->homes->values[v->result] : NULL;
    XrLirType message = xr_lir_channel_pair_element(m, v->type);
    const XrLirRecordField *ends = NULL;
    uint32_t count = 0;
    if (!message || !home || home->owner_count != 2 || home->first_owner == SIZE_MAX ||
        xr_lir_aggregate_fields(m, v->type, &ends, &count) != XR_LIR_OK) {
        c_error(c, XR_LIR_C_INVALID_LIR, "channel construction requires two managed endpoint homes");
        return;
    }
    c_values_ensure(c, source);
    c_text(c, "    { XrtManagedHeader *xrl_sender = NULL, *xrl_receiver = NULL;\n");
    c_text(c, c_channel_owner_form(message) ? "    xrt_native_channel_owner_new(" : "    xrt_native_channel_new(");
    c_value(c, v->operands[0]);
    c_text(c, ", ");
    if (!c_channel_messages(c, message, ends[0].type)) return;
    c_format(c, ", &xrl_sender, &xrl_receiver, %" PRIu32 ");\n", source);
    c_frame_home_store(c, home->first_owner);
    c_text(c, "xrl_sender);\n");
    c_frame_home_store(c, home->first_owner + 1);
    c_text(c, "xrl_receiver); }\n");
}
/* The answer of a send. TAG and VALUE are C expressions without effects, and
 * a word VALUE still has to be read as the message type. Without a result, a
 * message that came back ends here. */
static void c_channel_sent(LirC *c, const XrLirInstructionView *v, XrLirType message, const char *tag,
                           const char *value, bool word) {
    const uint32_t variants = v->op == XR_LIR_CHANNEL_SEND ? 2 : 3;
    if (!v->result) {
        if (!word) c_format(c, "      if (%s != XRT_SEND_SENT) xrt_managed_drop(%s);\n", tag, value);
        else if (v->op == XR_LIR_CHANNEL_TRY_SEND) c_format(c, "      (void)%s;\n", tag);
        return;
    }
    c_text(c, "      ");
    c_value(c, v->result);
    c_format(c, " = (%s){0};\n      ", c_type(c, v->type));
    c_value(c, v->result);
    c_format(c, ".tag = (uint8_t)%s;\n", tag);
    for (uint32_t n = 1; n < variants; ++n) {
        c_format(c, "      if (%s == %s) ", tag, n == 1 ? "XRT_SEND_CLOSED" : "XRT_SEND_FULL");
        c_value(c, v->result);
        c_format(c, ".payload.variant%" PRIu32 ".f%" PRIu32 " = ", n, n - 1);
        if (word) c_from_word(c, message, value);
        else c_text(c, value);
        c_text(c, ";\n");
    }
}
static void c_channel_try_send(LirC *c, const XrLirInstructionView *v, XrLirType message, uint32_t source) {
    const bool scalar = xr_lir_channel_scalar(message), moved = c_consumed_arguments_begin(c, v);
    c_format(c, "    { %s xrl_message = ", scalar ? "int64_t" : "XrtManagedHeader *");
    if (scalar) c_word(c, message, v->operands[1]);
    else c_passed_argument(c, v, message, 1);
    c_format(c, ";\n      const uint32_t xrl_tag = xrt_native_channel_%s_try_send(", scalar ? "i64" : "owner");
    c_value(c, v->operands[0]);
    c_format(c, ", %sxrl_message, %" PRIu32 ");\n", scalar ? "" : "&", source);
    c_channel_sent(c, v, message, "xrl_tag", "xrl_message", scalar);
    c_text(c, "    }\n");
    c_consumed_arguments_end(c, moved);
}
static void c_channel_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    if (v->op == XR_LIR_CHANNEL_NEW) { c_channel_new(c, v, source); return; }
    if (v->op == XR_LIR_CHANNEL_TRY_RECV || v->op == XR_LIR_CHANNEL_TRY_SEND) {
        bool send = v->op == XR_LIR_CHANNEL_TRY_SEND;
        XrLirType message = xr_lir_channel_element(c->request->module, c_value_type(c, v->operands[0]), send);
        if (!message) { c_error(c, XR_LIR_C_INVALID_LIR, "missing Channel payload for operation"); return; }
        bool scalar = xr_lir_channel_scalar(message), word = scalar && message != XR_LIR_I64;
        const char *family = scalar ? "i64" : "owner";
        if (!scalar) c_values_ensure(c, source);
        if (send) { c_channel_try_send(c, v, message, source); return; }
        c_text(c, "    ");
        c_value(c, v->result);
        c_format(c, " = (%s){0};\n    %s", c_type(c, v->type), word ? "{ int64_t xrl_word = 0;\n    " : "");
        c_value(c, v->result);
        c_format(c, ".tag = (uint8_t)xrt_native_channel_%s_try_recv(", family);
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        if (word) c_text(c, "&xrl_word");
        else { c_text(c, "&"); c_value(c, v->result); c_text(c, ".payload.variant0.f0"); }
        c_format(c, ", %" PRIu32 ");\n", source);
        if (word) {
            c_text(c, "    ");
            c_value(c, v->result);
            c_text(c, ".payload.variant0.f0 = ");
            c_from_word(c, message, "xrl_word");
            c_text(c, "; }\n");
        }
        return;
    }
    c_text(c, "    ");
    if (v->result) c_format(c, "v%" PRIu32 " = ", v->result);
    c_format(c, "xrt_native_channel_%s(", v->op == XR_LIR_CHANNEL_CLOSE ? "close" :
        v->op == XR_LIR_CHANNEL_CAPACITY ? "capacity" : "is_closed");
    c_value(c, v->operands[0]);
    c_format(c, ", %" PRIu32 ");\n", source);
}

/* The runtime starts the stream's pumps and stores its receiver in the
 * result's home; the sources stay borrowed. */
static void c_channel_stream(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirValueHome *home = c->homes ? &c->homes->values[v->result] : NULL;
    if (!home || home->owner_count != 1 || home->first_owner == SIZE_MAX) {
        c_error(c, XR_LIR_C_INVALID_LIR, "a stream requires one managed receiver home");
        return;
    }
    c_values_ensure(c, source);
    c_text(c, "    {\n");
    if (v->op == XR_LIR_CHANNEL_PRODUCE) {
        const XrLirType message = xr_lir_channel_element(c->request->module, v->type, false);
        c_format(c, "      XrtManagedHeader *xrl_receiver = xrt_native_channel_%s(",
            c_channel_owner_form(message) ? "owner_produce" : "produce");
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_text(c, ", ");
        if (!c_channel_messages(c, message, v->type)) return;
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
    } else {
        c_text(c, "      XrtManagedHeader *const xrl_sources[] = {");
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            if (a) c_text(c, ", ");
            c_value(c, v->operands[a]);
        }
        c_format(c, "};\n      XrtManagedHeader *xrl_receiver = xrt_native_channel_merge(xrl_sources, UINT32_C(%" PRIu32
            "), UINT32_C(%" PRIu32 "));\n", v->operand_count, source);
    }
    c_frame_home_store(c, home->first_owner);
    c_text(c, "xrl_receiver);\n");
    c_text(c, "    }\n");
}

static void c_atomic_f64_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    bool create = v->op == XR_LIR_ATOMIC_NEW, compare = v->op == XR_LIR_ATOMIC_COMPARE_EXCHANGE;
    bool read = v->op == XR_LIR_ATOMIC_LOAD, store = v->op == XR_LIR_ATOMIC_STORE;
    if (create) c_values_ensure(c,source);
    c_text(c,"    { ");
    if (!read) {
        c_text(c,"uint64_t input; memcpy(&input, &");
        c_value(c,v->operands[create ? 0 : 1]);
        c_text(c,", sizeof(input)); ");
    }
    if (create) {
        c_format(c,"XrtManagedHeader *cell = xrt_native_atomic_f64_new(input, %u);\n",source);
        c_frame_home_store(c,c->homes->values[v->result].first_owner);
        c_text(c, "cell); }\n");
        return;
    }
    if (compare) {
        c_text(c,"uint64_t desired; memcpy(&desired, &");
        c_value(c,v->operands[2]);
        c_text(c,", sizeof(desired)); bool ok = xrt_native_atomic_compare_exchange(");
        c_value(c,v->operands[0]);
        c_format(c,", XRT_VALUE_ATOMIC_F64, &input, desired, %u, %u); ",(uint32_t)v->bits,source);
        c_format(c,"memcpy(&v%u.f0, &input, sizeof(input)); v%u.f1 = ok; }\n",v->result,v->result);
        return;
    }
    if (v->op == XR_LIR_ATOMIC_FETCH_ADD) {
        c_text(c,"uint64_t observed = xrt_native_atomic_f64_load(");
        c_value(c,v->operands[0]);
        c_format(c,", 0, %u); while (!xrt_native_atomic_f64_attempt(",source);
        c_value(c,v->operands[0]);
        c_format(c,", &observed, input, %u, %u)) {\n",(uint32_t)v->bits,source);
        c_text(c, "    } ");
        if (v->result) c_format(c,"memcpy(&v%u, &observed, sizeof(observed)); ",v->result);
        c_text(c,"}\n");
        return;
    }
    if (v->result) c_text(c,"uint64_t observed = ");
    const char *name = read ? "load" : store ? "store" : "swap";
    c_format(c,"xrt_native_atomic_f64_%s(",name);
    c_value(c,v->operands[0]);
    if (!read) c_text(c,", input");
    c_format(c,", %u, %u); ",(uint32_t)v->bits,source);
    if (v->result) c_format(c,"memcpy(&v%u, &observed, sizeof(observed)); ",v->result);
    c_text(c,"}\n");
}

static void c_atomic_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    XrLirType handle = v->op == XR_LIR_ATOMIC_NEW ? v->type : c_value_type(c, v->operands[0]);
    if (handle == XR_LIR_ATOMIC_F64) { c_atomic_f64_instruction(c,v,source); return; }
    bool flag = handle == XR_LIR_ATOMIC_BOOL;
    const char *element = flag ? "bool" : "i64";
    if (v->op == XR_LIR_ATOMIC_COMPARE_EXCHANGE) {
        c_text(c, "    { uint64_t observed = (uint64_t)");
        c_value(c, v->operands[1]);
        c_text(c, "; bool success = xrt_native_atomic_compare_exchange(");
        c_value(c, v->operands[0]);
        c_format(c, ", XRT_VALUE_ATOMIC_%s, &observed, (uint64_t)", flag ? "BOOL" : "I64");
        c_value(c, v->operands[2]);
        c_format(c, ", %u, %u); ", (uint32_t)v->bits, source);
        if (flag) c_format(c, "v%u.f0 = observed != 0; ", v->result);
        else c_format(c, "memcpy(&v%u.f0, &observed, sizeof(observed)); ", v->result);
        c_format(c, "v%u.f1 = success; }\n", v->result);
        return;
    }
    if (v->op == XR_LIR_ATOMIC_NEW) {
        c_values_ensure(c, source);
        c_format(c, "    { XrtManagedHeader *cell = xrt_native_atomic_%s_new(", element);
    } else if (v->op == XR_LIR_ATOMIC_LOAD) {
        c_format(c, "    v%u = xrt_native_atomic_%s_load(", v->result, element);
    } else if (v->op == XR_LIR_ATOMIC_STORE) {
        c_format(c, "    xrt_native_atomic_%s_store(", element);
    } else {
        if (v->result) c_format(c, "    v%u = ", v->result);
        else c_text(c, "    (void)");
        c_text(c, !flag ? "xrt_native_atomic_i64_rmw(" :
            v->op == XR_LIR_ATOMIC_TOGGLE ? "xrt_native_atomic_bool_toggle(" : "xrt_native_atomic_bool_swap(");
    }
    c_value(c, v->operands[0]);
    if (v->operand_count == 2) {
        c_text(c, ", ");
        c_value(c, v->operands[1]);
    }
    if (!flag && v->op >= XR_LIR_ATOMIC_FETCH_ADD)
        c_text(c, v->op == XR_LIR_ATOMIC_FETCH_ADD ? ", XRT_ATOMIC_I64_ADD" : ", XRT_ATOMIC_I64_EXCHANGE");
    if (v->op != XR_LIR_ATOMIC_NEW) c_format(c, ", %u", (uint32_t)v->bits);
    c_format(c, ", %u);\n", source);
    if (v->op == XR_LIR_ATOMIC_NEW) {
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "cell); }\n");
    }
}

#include "xlir_c_step_calls.inc.c"

/* Every lane has retired when the call returns. */
static void c_parallel_batch(LirC *c, const XrLirInstructionView *v) {
    const uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    const bool fill = v->op == XR_LIR_PARALLEL_FILL;
    const uint32_t words = xr_lir_batch_callback(v->op), callback = v->operands[words];
    c_text(c, "    ");
    if (fill) {
        const char *kind = c_array_kind(
            c->request->module->functions[c->function.id - 1].values[v->operands[words + 1] - 1].array_element);
        c_text(c, "xrt_native_parallel_fill(&");
        c_value(c, v->operands[words + 1]);
        c_format(c, ", %s, ", kind ? kind : "XRT_BACKING_ARRAY_COUNT");
    } else {
        c_value(c, v->result);
        c_text(c, " = xrt_native_parallel_range(");
    }
    for (uint32_t p = 0; p < words; ++p) {
        c_value(c, v->operands[p]);
        c_text(c, ", ");
    }
    c_value(c, callback);
    c_format(c, ", xrl_batch_lane_%" PRIu32 ", UINT32_C(%" PRIu32 "));\n", c_value_type(c, callback), source);
}

/* V has just taken a reference to every container in its result. The result now
 * gives up those that something else holds too. */
static void c_separate(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrLirValueHome *home = &c->homes->values[v->result];
    if (v->op != XR_LIR_VALUE_RETAIN || xr_lir_hash_type(c->request->module, v->type)) {
        c_text(c, "    xrt_native_owner_separate("); c_frame_owner(c, home->first_owner);
    } else {
        XR_CHECK(home->type, "a value with containers has a home that names its type");
        c_format(c, "    xrt_native_value_separate(&xrl_value_image, UINT32_C(%" PRIu32 "), "
            "(unsigned char *)xrl_payload + %zu", home->type, home->offset);
    }
    c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
}
static void c_instruction(LirC *c, const XrLirInstructionView *v) {
    c->leave_edge = xr_lir_internal_suspends(v) ? c_failure_status(c) : 0;
    if (!c_request_poll(c))
        return;
    if (v->op == XR_LIR_PARALLEL_LANES) {
        c_text(c, "    ");
        c_value(c, v->result);
        c_text(c, " = xrt_native_parallel_lanes(");
        c_value(c, v->operands[0]);
        c_text(c, ");\n");
        return;
    }
    if (xr_lir_parallel_batch(v->op)) { c_parallel_batch(c, v); return; }
    if (xr_lir_atomic_op(v->op)) { c_atomic_instruction(c, v); return; }
    if (v->op >= XR_LIR_CHANNEL_NEW && v->op <= XR_LIR_CHANNEL_CLOSE) { c_channel_instruction(c, v); return; }
    if (xr_lir_channel_stream(v->op)) { c_channel_stream(c, v); return; }
    if (c_task_points(v)) {
        const bool moved = c_consumed_arguments_begin(c, v);
        c_task_instruction(c, v);
        c_consumed_arguments_end(c, moved);
        return;
    }
    if (xr_lir_generator_op(v->op)) {
        const bool moved = c_consumed_arguments_begin(c, v);
        c_generator_instruction(c, v);
        c_consumed_arguments_end(c, moved);
        return;
    }
    if (c_task_call_site(c, v)) {
        const bool moved = c_consumed_arguments_begin(c, v);
        if (v->op == XR_LIR_INVOKE_INDIRECT) c_task_invoke_value(c, v);
        else if (v->op == XR_LIR_INVOKE && !c_direct_step_result_call(c, v)) c_task_invoke(c, v);
        else c_task_call(c, v);
        c_consumed_arguments_end(c, moved);
        return;
    }
    /* A step that may fail and returns an owned value reports through its
     * task result, not the out-parameter ABI, yet keeps that return's location. */
    uint32_t step_return = (v->op == XR_LIR_RET || v->op == XR_LIR_RETURN_ERROR) && c_task_step(c, c->function.id) &&
        c_string_point(c, v) && c_located(&v->source) ? ++c->location_cursor : 0;
    /* A step reports its fieldless business error as an error result whose
     * value is the variant ordinal; its caller or observer rebuilds E. */
    if (v->op == XR_LIR_RETURN_ERROR && c_task_step(c, c->function.id)) {
        if (c_direct_payload_error_step(c, c->function.id)) {
            const bool started = c_started_step(c, c->function.id);
            if (started) c_text(c, "    if (xrl_result_out) {\n");
            c_direct_error_return(c, v->operands[0]);
            if (!started) return;
            c_text(c, "    }\n");
        }
        /* A spawned step has no caller to land a payload in. Its task takes a
         * copy, as it does from a worker that never waits. */
        const uint32_t literal = c->view.task_error_literal;
        if (literal) {
            c_format(c, "    (void)xrt_native_worker_error_take(%s, &xrl_value_image, "
                "xrl_error_metadata%u, sizeof(xrl_error_metadata%u), &", c_exec(c), literal, literal);
            c_value(c, v->operands[0]);
            c_text(c, ", sizeof(");
            c_value(c, v->operands[0]);
            c_text(c, "));\n");
            c_values_leave(c, 0);
            c_text(c, "    return (XrtTaskStep){.failed=true};\n");
            return;
        }
        uint32_t variants = 0;
        if (!xr_lir_fieldless_error(c->request->module, c->view.error, &variants)) {
            c_error(c, XR_LIR_C_INVALID_LIR, "step error lost its fieldless error");
            return;
        }
        if (variants > 1) {
            c_text(c, "    { int64_t xrl_error_ordinal = (int64_t)");
            c_value(c, v->operands[0]);
            c_text(c, ".tag;\n");
        } else c_text(c, "    { int64_t xrl_error_ordinal = 0;\n");
        c_values_leave(c, 0);
        c_text(c, "      return (XrtTaskStep){.result={.kind=XRT_TASK_ERROR,.value=xrl_error_ordinal}}; }\n");
        return;
    }
    if (v->op == XR_LIR_RET && c_task_step(c, c->function.id)) {
        if (c->seen[c->function.id - 1] & LIR_C_TASK_FORWARD) return;
        if (c_direct_step_result_target(c, c->function.id)) {
            const bool started = c_started_step(c, c->function.id);
            if (started) c_text(c, "    if (xrl_result_out) {\n");
            c_step_storage_return(c, v);
            if (!started) return;
            c_text(c, "    }\n");
        }
        const char *owner_kind = c_step_owner_kind(c, c->view.result);
        if (owner_kind) {
            const bool nullable = xr_lir_nullable_bytes(c->request->module, c->view.result);
            c_text(c, "    { XrtManagedHeader *value = ");
            if (nullable) {
                c_value(c, v->operands[0]);
                c_text(c, ".tag ? ");
            }
            c_value(c, v->operands[0]);
            if (nullable) c_text(c, ".payload : NULL");
            c_format(c, ";\n      if (%s!xrt_managed_retain(value))", nullable ? "value && " : "");
            c_managed_leave(c, "XRT_MANAGED_REFCOUNT", step_return);
            c_values_leave(c, 0);
            c_format(c, "      return (XrtTaskStep){.result={.kind=%s,.managed=value}}; }\n", owner_kind);
            return;
        }
        c_values_leave(c, 0);
        if (c_compact_task(c, c->function.id)) {
            c_text(c, "    return ");
            c_value(c, v->operands[0]);
            c_text(c, ";\n");
            return;
        }
        c_text(c, "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE");
        if (v->operand_count) {
            c_text(c, ", .value=");
            c_word(c, c->view.result, v->operands[0]);
        }
        c_text(c, "}};\n"); return;
    }
    if (v->op == XR_LIR_PART) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_part_instruction(c, v, source);
        return;
    }
    if (!c_kept_map_read(c, v)) c_held_text_reads(c, v);
    if (c_cell_point(c,v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_cell_instruction(c,v,source); return;
    }
    if (c_callable_point(c,v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        if (v->op == XR_LIR_INVOKE_INDIRECT) c_invoke(c,v,source);
        else c_callable_instruction(c,v,source);
        return;
    }
    if (v->op >= XR_LIR_NULLABLE_NONE && v->op <= XR_LIR_NULLABLE_UNWRAP) {
        c_nullable_instruction(c, v);
        return;
    }
    if (c_record_point(c, v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_record_instruction(c, v, source);
        if (xr_lir_internal_separates(v)) c_separate(c, v, source);
        return;
    }
    if (c_sum_point(v)) {
        uint32_t source = c_sum_location_point(c, v) && c_located(&v->source) ? ++c->location_cursor : 0;
        c_sum_instruction(c, v, source);
        return;
    }
    if (v->op == XR_LIR_FIXED_ARRAY_NEW || v->op == XR_LIR_FIXED_ARRAY_GET || v->op == XR_LIR_FIXED_ARRAY_UPDATE) {
        c_fixed_instruction(c, v);
        return;
    }
    if (c_view_point(c, v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_view_instruction(c, v, source);
        return;
    }
    if (c_array_point(c, v) || v->op == XR_LIR_ARRAY_DROP || v->op == XR_LIR_ARRAY_CELL_DROP) {
        uint32_t source = c_array_point(c, v) && c_located(&v->source) ? ++c->location_cursor : 0;
        c_array_instruction(c, v, source);
        if (xr_lir_internal_separates(v)) c_separate(c, v, source);
        return;
    }
    if (c_map_point(c, v) || v->op == XR_LIR_MAP_DROP || v->op == XR_LIR_MAP_CELL_DROP) {
        uint32_t source = c_map_point(c, v) && c_located(&v->source) ? ++c->location_cursor : 0;
        c_map_instruction(c, v, source);
        if (xr_lir_internal_separates(v)) c_separate(c, v, source);
        return;
    }
    if (c_value_ref_point(c, v)) {
        c_value_ref_instruction(c, v, c_located(&v->source) ? ++c->location_cursor : 0);
        return;
    }
    uint32_t value_source = (c_string_point(c, v) || xr_lir_buffer_pointer_op(v->op)) &&
        c_located(&v->source) ? ++c->location_cursor : 0;
    if (c_string_binding_point(c, v)) {
        c_string_binding_instruction(c, v, value_source);
        return;
    }
    if (c_values_instruction(c, v, value_source)) return;
    if (c_state_point(v)) {
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_state_instruction(c, v, source);
        return;
    }
    if (xr_lir_range_point(c->request->module, v)) {
        if (v->operand_count == 2) c_format(c, "    xrt_require_range_index(%s, ", c_exec(c));
        else c_text(c, "    xrt_require_range(");
        for (uint32_t p = 0; p < v->operand_count; ++p) {
            if (p) c_text(c, ", ");
            c_value(c, v->operands[p]);
        }
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", value_source);
        return;
    }
    if (xr_lir_string_role(c->request->module, v)) {
        c_string_library(c, v, value_source);
        return;
    }
    if (c_display_point(c, v)) {
        c_display_instruction(c, v, value_source);
        return;
    }
    switch (v->op) {
        case XR_LIR_CONST:
            if (v->type == XR_LIR_RUNE)
                c_format(c, "    v%" PRIu32 " = UINT32_C(%" PRIu64 ");\n", v->result, v->bits);
            else if (v->type == XR_LIR_PTR)
                c_format(c, "    v%" PRIu32 " = 0;\n", v->result);
            else if (v->type == XR_LIR_F64 || v->type == XR_LIR_F32) {
                /* Floats reconstruct from their exact bits. Never route them
                 * through the integer mask: f32 is not an integer width. */
                c_format(c, "    v%" PRIu32 " = UINT64_C(%" PRIu64 ");\n", c->scratch, v->bits);
                c_format(c, "    memcpy(&v%" PRIu32 ", &v%" PRIu32 ", sizeof(v%" PRIu32 "));\n",
                         v->result, c->scratch, v->result);
            } else
                c_integer(c, v);
            break;
        case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL:
        case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR:
        case XR_LIR_NEG: case XR_LIR_INTCAST:
            c_integer(c, v);
            break;
        case XR_LIR_SHL: case XR_LIR_SHR:
            c_shift(c, v);
            break;
        case XR_LIR_DIV: case XR_LIR_REM:
            c_division(c, v);
            break;
        case XR_LIR_FNEG:
            c_fneg(c, v);
            break;
        case XR_LIR_ITOF: case XR_LIR_FTOI: case XR_LIR_FCAST:
            c_float_conversion(c, v);
            break;
        case XR_LIR_RUNE_ORDINAL:
            c_format(c, "    v%" PRIu32 " = (%s)", v->result,
                v->type == XR_LIR_U32 ? "uint32_t" : "int64_t");
            c_value(c, v->operands[0]);
            c_text(c, ";\n");
            break;
        case XR_LIR_OWNER_EMPTY:
            /* The home of a value holds nothing until the value is made, but
             * the release behind this way finds it in the frame. */
            if (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) {
                c_text(c, "    "); c_value(c, v->result); c_text(c, " = NULL;\n");
            } else c_values_ensure(c, 0);
            break;
        case XR_LIR_RUNE_IS:
        case XR_LIR_RUNE_FROM_I64: {
            static const char *const properties[] = {
                [XR_LIR_RUNE_LETTER]="is_letter", [XR_LIR_RUNE_NUMBER]="is_number",
                [XR_LIR_RUNE_ALPHANUMERIC]="is_alphanumeric", [XR_LIR_RUNE_WHITESPACE]="is_whitespace"};
            uint32_t location = c_located(&v->source) ? ++c->location_cursor : 0;
            c_text(c, "    ");
            c_value(c, v->result);
            c_format(c, " = xrt_native_rune_%s(%s, ", v->op == XR_LIR_RUNE_IS ? properties[v->bits] : "from_i64",
                c_exec(c));
            c_value(c, v->operands[0]);
            c_format(c, ", UINT32_C(%" PRIu32 "));\n", location);
            break;
        }
        case XR_LIR_FADD: case XR_LIR_FSUB: case XR_LIR_FMUL: case XR_LIR_FDIV: case XR_LIR_FCMP:
            c_float_operation(c,v);
            break;
        case XR_LIR_ICMP:
            if (c_fused(c, v->result)) break;
            c_format(c, "    v%" PRIu32 " = ", v->result);
            c_comparison(c, v);
            c_text(c, ";\n");
            break;
        case XR_LIR_CALL: {
            XrLirFunctionView callee;
            xr_lir_function_view(c->request->module, (XrLirFunction){c->request->module, v->callee}, &callee);
            const bool moved = c_consumed_arguments_begin(c, v);
            c_text(c, "    ");
            if (v->result)
                c_format(c, "v%" PRIu32 " = ", v->result);
            const bool library = callee.kind == XR_LIR_FUNCTION_EXTERNAL &&
                callee.extern_kind == XR_LIR_EXTERN_LIBRARY_F64_TERNARY;
            const bool runtime = callee.kind == XR_LIR_FUNCTION_EXTERNAL && !library;
            const bool package = callee.kind == XR_LIR_FUNCTION_EXTERNAL &&
                callee.extern_kind == XR_LIR_EXTERN_PACKAGE_C_I64;
            if (package) c_text(c, callee.package_blocks ? "xrt_package_call_blocking_i64" : "xrt_package_call_i64");
            else if (library) c_text(c, callee.name);
            else if (runtime) {
                /* A runtime entry also receives the source-location number. */
                c_text(c, callee.extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION ? "xrt_assert_check" : callee.name);
            } else c_function_name(c, v->callee);
            c_text(c, "(");
            if (runtime && callee.extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION) c_format(c, "%s, ", c_exec(c));
            if (package) c_format(c, "xrp_call_%" PRIu32 ", ", v->callee);
            for (uint32_t a = 0; a < v->operand_count && c->status == XR_LIR_C_OK; ++a) {
                if (a)
                    c_text(c, ", ");
                if (callee.extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION && a == 1)
                    c_text(c, "(const XrtStringBacking *)");
                c_passed_argument(c, v, callee.parameter_types[a], a);
            }
            if (runtime) {
                uint32_t id = c_located(&v->source) ? ++c->location_cursor : 0;
                c_format(c, "%sUINT32_C(%" PRIu32 ")", v->operand_count ? ", " : "", id);
            }
            c_text(c, ");\n");
            c_consumed_arguments_end(c, moved);
            if (c_call_may_cancel(c, v)) {
                if (callee.kind == XR_LIR_FUNCTION_DEFINITION && c_root_driver(c, c->function.id) &&
                    c_root_driver(c, v->callee)) c_root_driven(c, "    ");
                else if (!c_failure_status(c)) c_status_leave(c, "    ");
            }
            break;
        }
        case XR_LIR_BR:
            c_edge(c, &v->edges[0], 1, value_source, 0);
            break;
        case XR_LIR_INVOKE:
            c_invoke(c,v,value_source);
            break;
        case XR_LIR_STRING_DECODE:
            c_string_decode(c, v, value_source);
            break;
        case XR_LIR_REPLACED_ERROR_LEAVE:
            c_text(c,"    xrt_replaced_error_leave();\n");
            break;
        /* Cleanup code runs with its cancellation set aside. While one is, a
         * fault in a deferred body is a double fault. */
        case XR_LIR_UNWIND_BEGIN:
            c_format(c, "    (void)xrt_unwind_begin(%s);\n", c_exec(c));
            break;
        case XR_LIR_UNWIND_CONTINUE:
            c_format(c, "    xrt_unwind_continue(%s);\n", c_exec(c));
            break;
        case XR_LIR_UNWIND_END:
            c_format(c, "    xrt_unwind_end(%s);\n", c_exec(c));
            break;
        case XR_LIR_EDIT_MARK:
            c_text(c, v->bits ? "    xrt_native_edit_begin();\n" : "    xrt_native_edit_end();\n");
            break;
        case XR_LIR_CANCEL_MASK:
            c_format(c, "    v%" PRIu32 " = xrt_native_task_mask_cleanup();\n", v->result);
            break;
        case XR_LIR_CANCEL_UNMASK:
            c_text(c, "    xrt_native_task_restore_cleanup_mask(");
            c_value(c, v->operands[0]);
            c_text(c, ");\n");
            break;
        case XR_LIR_PANIC_ERROR: case XR_LIR_UNCAUGHT_ERROR: case XR_LIR_REPLACED_ERROR_ENTER: {
            if (!v->operand_count) {
                c_format(c, "    xrt_fatal_typed(%s, UINT32_C(%u), UINT32_C(%" PRIu32 "));\n", c_exec(c),
                    (unsigned)XR_ERR_MATCH_FAILURE, ++c->location_cursor);
                break;
            }
            bool erased = !v->bits;
            if (v->op == XR_LIR_REPLACED_ERROR_ENTER)
                c_text(c, erased ? "    xrt_native_erased_replaced_enter(" : "    xrt_replaced_error_enter(");
            else if (v->op == XR_LIR_PANIC_ERROR)
                c_format(c, "    %s(%s, ", erased ? "xrt_native_erased_try_assert" : "xrt_fatal_try_assert", c_exec(c));
            else c_format(c, "    (void)%s(%s, ", erased ? "xrt_native_erased_uncaught" : "xrt_fail_uncaught_error", c_exec(c));
            if (!erased) c_format(c,"&xrl_value_image, xrl_error_metadata%" PRIu64 ", sizeof(xrl_error_metadata%" PRIu64
                "), &",v->bits,v->bits);
            c_value(c,v->operands[0]);
            if (!erased) {
                c_text(c,", sizeof(");
                c_value(c,v->operands[0]);
                c_text(c,")");
            }
            if (v->op==XR_LIR_PANIC_ERROR)
                c_format(c,", UINT32_C(%" PRIu32 ")",++c->location_cursor);
            c_text(c,");\n");
            if (v->op == XR_LIR_UNCAUGHT_ERROR) c_pending_return(c);
            break;
        }
        case XR_LIR_RETURN_ERROR:
            c_text(c,"    *xrl_error = ");
            c_value(c,v->operands[0]);
            c_text(c, ";\n");
            c_text(c, "    return UINT8_C(1);\n");
            break;
        case XR_LIR_CONDBR:
            c_conditional(c, v);
            break;
        case XR_LIR_RET:
            if (c->view.error) {
                if (v->operand_count) {
                    c_text(c,"    *xrl_success = ");
                    c_value(c,v->operands[0]);
                    c_text(c,";\n");
                }
                c_text(c,"    return UINT8_C(0);\n");
                break;
            }
            c_text(c, "    return");
            if (v->operand_count) {
                c_text(c, " ");
                c_value(c, v->operands[0]);
            }
            c_text(c, ";\n");
            break;
        case XR_LIR_FAIL_STATUS:
            /* An Invoke's declared error lives in its output slot. A nonzero
             * execution status on this edge denotes cancellation. An i64
             * channel wait has already stored it from its answer. */
            if (c->instruction > 1 && !c_compact_task(c, c->function.id) && c_channel_i64_answer(c,
                    &c->request->module->functions[c->function.id - 1].blocks[c->block - 1].instructions[c->instruction - 2].view))
                break;
            c_format(c, "    v%" PRIu32 " = %s->status;\n", v->result, c_exec(c));
            break;
        case XR_LIR_FAIL_BR:
            c_failure_branch(c, v);
            break;
        case XR_LIR_FAIL_RETURN:
            /* A first step can fail before it parks. Return that failure to
             * the calling step so its cancellation edge runs, just as on resume. */
            if (c_task_step(c, c->function.id) || c_compact_task(c, c->function.id))
                c_leave_pending(c, "    ");
            else {
                c_values_leave(c, 0);
                c_pending_return(c);
            }
            break;
        default:
            XR_CHECK(false, "C instruction passed admission");
    }
}
