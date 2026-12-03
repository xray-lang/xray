/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * A ready await stays in the current C activation. Only a pending probe
 * moves live scalar locals and owned task references into a continuation.
 */

static bool c_task_step(const LirC *c, uint32_t id) {
    return (c->seen[id - 1] & (LIR_C_TASK_BODY | LIR_C_TASK_FORWARD)) != 0;
}

static bool c_task_points(XrLirOp op) {
    return op == XR_LIR_GO || op == XR_LIR_TASK_AWAIT || op == XR_LIR_TASK_RELEASE;
}

static bool c_task_tail_call(const XrLirBlockData *block, uint32_t i) {
    if (i + 2 != block->instruction_count) return false;
    const XrLirInstructionView *call = &block->instructions[i].view;
    const XrLirInstructionView *ret = &block->instructions[i + 1].view;
    return ret->op == XR_LIR_RET && (call->result ?
        ret->operand_count == 1 && ret->operands[0] == call->result : ret->operand_count == 0);
}

/* Root adapters may drive an unfinished step. A synchronous helper with a
 * terminal call can pass that step back unchanged. Other synchronous call
 * sites need a separate continuation of their own. */
static void c_task_calls(LirC *c) {
    if (!c->tasks) return;
    if (c->test_action_count) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "task scheduling in native test sessions");
        return;
    }
    bool changed;
    do {
        changed = false;
        for (uint32_t n = 0; n < c->closure_count && c_request_poll(c); ++n) {
            uint32_t id = c->closure[n];
            const XrLirFunctionData *f = &c->request->module->functions[id - 1];
            for (uint32_t b = 0; b < f->block_count; ++b) {
                const XrLirBlockData *block = &f->blocks[b];
                for (uint32_t i = 0; i < block->instruction_count; ++i) {
                    const XrLirInstructionView *v = &block->instructions[i].view;
                    if (!v->callee || !c_task_step(c, v->callee)) continue;
                    if (v->op == XR_LIR_GO && v->bits == XR_LIR_GO_MAY_SUSPEND) continue;
                    if (v->op != XR_LIR_CALL) {
                        c_error(c, XR_LIR_C_UNSUPPORTED, "suspending callable requires ordinary direct step transport");
                        return;
                    }
                    if (id == c->request->entry.id && !(c->seen[id - 1] & LIR_C_TASK_BODY)) continue;
                    if (!c_task_step(c, id)) {
                        bool forward = !f->parameter_count && f->block_count == 1 &&
                            block->instruction_count == 2 && c_task_tail_call(block, i);
                        c->seen[id - 1] |= forward ? LIR_C_TASK_FORWARD : LIR_C_TASK_BODY;
                        changed = true;
                    }
                    if (c->seen[id - 1] & LIR_C_TASK_BODY) c->seen[id - 1] |= LIR_C_TASK_CALLER;
                }
            }
        }
    } while (changed && c->status == XR_LIR_C_OK);
    /* Call locations depend on the transitive step convention, which is
     * known only after visiting the entire selected call graph. */
    for (uint32_t n = 0; n < c->closure_count && c_request_poll(c); ++n) {
        const XrLirFunctionData *f = &c->request->module->functions[c->closure[n] - 1];
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if (v->op != XR_LIR_CALL || !c_task_step(c, v->callee) || !c_located(&v->source)) continue;
                if (c->location_count == UINT32_MAX) {
                    c_error(c, XR_LIR_C_UNSUPPORTED, "task call source map overflow");
                    return;
                }
                ++c->location_count;
            }
        }
    }
}

static bool c_task_call_site(const LirC *c, const XrLirInstructionView *v) {
    return v->op == XR_LIR_CALL && c_task_step(c, v->callee);
}

static bool c_task_boundary(const LirC *c, const XrLirInstructionView *v) {
    return v->op == XR_LIR_TASK_AWAIT || c_task_call_site(c, v);
}

static bool c_task_spilled(const LirC *c, uint32_t id, uint32_t pc) {
    return c->task_live[id].birth < pc && pc <= c->task_live[id].last;
}

static void c_task_use(LirC *c, uint32_t value, uint32_t epoch) {
    c->task_live[value].last = epoch;
}

static bool c_task_managed_leaf(XrLirType type) {
    return type == XR_LIR_STRING || xr_lir_channel_endpoint(type);
}

static bool c_task_owned_leaf(const LirC *c, uint32_t id) {
    return c->homes && c->homes->values[id].owner_count == 1 &&
        !c->homes->values[id].literal_borrow &&
        c_task_managed_leaf(c->request->module->functions[c->function.id - 1].values[id - 1].type);
}

static void c_task_frame(LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    if (!(c->seen[c->function.id - 1] & LIR_C_TASK_BODY)) return;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (f->parameter_types[p] != XR_LIR_I64 &&
            !(f->parameter_count == 1 && f->parameter_types[p] == XR_LIR_STATE)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation parameter type"); return;
        }
    if (f->error || (f->result != XR_LIR_UNIT && f->result != XR_LIR_I64)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation signature");
        return;
    }
    void *memory = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)f->value_count + 1,
        sizeof(*c->task_live), &memory))) return;
    c->task_live = memory;
    /* The initial local-owner family uses an acyclic chain. Derive live ranges
     * from definitions and uses, including explicit owner releases. */
    uint32_t epoch = 0;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t p = 0; p < block->parameter_count; ++p)
            c->task_live[block->parameters[p]].birth = epoch;
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            for (uint32_t a = 0; a < v->operand_count; ++a) c_task_use(c, v->operands[a], epoch);
            if (c_task_boundary(c, v)) ++epoch;
            if (v->result) c->task_live[v->result].birth = epoch;
            for (uint32_t e = 0; e < v->edge_count; ++e) {
                if (v->edge_count != 1 || v->edges[e].target != b + 2) {
                    c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation with branching control flow");
                    return;
                }
                for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                    c_task_use(c, v->edges[e].arguments[a], epoch);
            }
        }
    }
    c_text(c, "typedef struct { ");
    if (c->seen[c->function.id - 1] & LIR_C_TASK_CALLER) c_text(c, "XrtTaskCaller caller; ");
    c_text(c, "uint32_t pc;\n");
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        c->task_live[id].spilled = c->task_live[id].birth < c->task_live[id].last;
        XrLirType type = f->values[id - 1].type;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
        bool local_only = !c->task_live[id].spilled && definition &&
            (type == XR_LIR_ARRAY || type == XR_LIR_ARRAY_CELL || type == XR_LIR_STATE_REF ||
             xr_lir_channel_pair(c->request->module, type) ||
             definition->op == XR_LIR_LITERAL_ADDR || (definition->op == XR_LIR_FUNCTION_REF && !definition->operand_count));
        bool managed_leaf = c_task_managed_leaf(type) && (!c->task_live[id].spilled ||
            c_task_owned_leaf(c, id) || (c->homes && c->homes->values[id].literal_borrow));
        /* The standalone driver owns module state through the complete root
         * step. GO signatures cannot transfer this execution capability. */
        bool state = type == XR_LIR_STATE && f->parameter_count == 1 && id == f->parameters[0];
        if (!local_only && !state && !managed_leaf && type != XR_LIR_TASK_I64 && !(type >= XR_LIR_I1 && type <= XR_LIR_F64)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation with managed or borrowed local storage");
            return;
        }
        if (c->task_live[id].spilled)
            c_format(c, "    %s v%" PRIu32 ";\n", c_type(c, type), id);
    }
    c_format(c, "} XrlTaskFrame%" PRIu32 ";\nstatic void xrl_task_drop%" PRIu32 "(void *saved) {\n"
        "    XrlTaskFrame%" PRIu32 " *frame = saved;\n", c->function.id, c->function.id, c->function.id);
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        if (!c->task_live[id].spilled) continue;
        if (c_task_owned_leaf(c, id))
            c_format(c, "    if (frame->v%" PRIu32 ") xrt_managed_drop(frame->v%" PRIu32 ");\n", id, id);
        else if (f->values[id - 1].type == XR_LIR_TASK_I64)
            c_format(c, "    if (frame->v%" PRIu32 ") xrt_native_task_release(frame->v%" PRIu32 ", 0);\n", id, id);
    }
    c_text(c, "    xrt_native_task_frame_free(frame);\n}\n");
}

static void c_task_dispatch(LirC *c) {
    if (!c->task_live) return;
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c_format(c, "    XrlTaskFrame%" PRIu32 " *frame = saved;\n    if (frame) {\n", c->function.id);
    uint32_t pc = 0;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            if (!c_task_boundary(c, &block->instructions[i].view)) continue;
            ++pc;
            c_format(c, "        if (frame->pc == %" PRIu32 ") {\n", pc);
            for (uint32_t id = 1; id <= f->value_count; ++id)
                if (c_task_spilled(c, id, pc) && !c_task_managed_leaf(f->values[id - 1].type)) {
                    c_text(c, "            ");
                    c_value(c, id);
                    c_format(c, " = frame->v%" PRIu32 ";\n", id);
                }
            c_format(c, "            goto xrl_resume%" PRIu32 ";\n        }\n", pc);
        }
    }
    c->task_pc = 0;
    c_text(c, "    }\n");
}

static void c_task_worker(LirC *c, bool may_suspend) {
    if (c->view.parameter_count == 1 && (c->view.parameter_types[0] == XR_LIR_ARRAY ||
        xr_lir_channel_endpoint(c->view.parameter_types[0]))) {
        c_format(c, "static void xrl_drop_arg%" PRIu32 "(void *context) { xrt_managed_drop(context); }\n"
            "static XrtTaskStep xrl_owned_start%" PRIu32 "(void *context) {\n"
            "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE, .value=",
            c->function.id, c->function.id);
        c_function_name(c, c->function.id);
        c_text(c, "(context)}};\n}\n");
        return;
    }
    c_format(c, "static %s %s%" PRIu32 "(const int64_t *args, uint32_t count) {\n"
        "    (void)args; (void)count;\n    return ", may_suspend ? "XrtTaskStep" : "XrtTaskResult",
        may_suspend ? "xrl_start" : "xrl_worker", c->function.id);
    if (c_task_step(c, c->function.id)) {
        c_format(c, "xrl_f%" PRIu32 "(NULL, (XrtTaskResult){0}%s);\n}\n",
            c->function.id, c->view.parameter_count ? ", args" : "");
        return;
    }
    c_text(c, may_suspend ? "(XrtTaskStep){.result={.kind=XRT_TASK_VALUE, .value=" :
        "(XrtTaskResult){.kind=XRT_TASK_VALUE, .value=");
    c_function_name(c, c->function.id);
    c_text(c, "(");
    for (uint32_t a = 0; a < c->view.parameter_count; ++a) {
        if (a) c_text(c, ", ");
        c_format(c, "args[%" PRIu32 "]", a);
    }
    c_text(c, may_suspend ? ")}};\n}\n" : ")};\n}\n");
}

static void c_task_arguments(LirC *c, const XrLirInstructionView *v) {
    if (!v->operand_count) { c_text(c, "NULL"); return; }
    c_text(c, "(const int64_t[]){");
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        if (a) c_text(c, ", ");
        c_value(c, v->operands[a]);
    }
    c_text(c, "}");
}

static void c_task_save(LirC *c, uint32_t site) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c_format(c, "        frame->pc = %" PRIu32 ";\n", c->task_pc);
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        if (!c_task_spilled(c, id, c->task_pc)) continue;
        if (c_task_owned_leaf(c, id)) {
            c_format(c, "        { XrtManagedStatus status = xrt_managed_slot_take(xrl_frame, %zu, &frame->v%" PRIu32 ");\n"
                "          if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, %" PRIu32 "); }\n",
                c->homes->values[id].first_owner, id, site);
        } else {
            c_format(c, "        frame->v%" PRIu32 " = ", id);
            c_value(c, id);
            c_text(c, ";\n");
        }
    }
    c_values_leave(c, site);
}

static void c_task_restore(LirC *c, uint32_t site) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c_format(c, "xrl_resume%" PRIu32 ": ;\n    xrt_native_task_check_result(dependency, %" PRIu32 ");\n",
        c->task_pc, site);
    bool restored_frame = false;
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        if (!c_task_spilled(c, id, c->task_pc) || !c_task_managed_leaf(f->values[id - 1].type)) continue;
        if (c_task_owned_leaf(c, id)) {
            if (!restored_frame) {
                c->array_frame_block = 0;
                c_values_ensure(c, site);
                restored_frame = true;
            }
            c_format(c, "    { XrtManagedStatus status = xrt_managed_slot_adopt(xrl_frame, %zu, &frame->v%" PRIu32 ");\n"
                "      if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, %" PRIu32 "); }\n",
                c->homes->values[id].first_owner, id, site);
        } else {
            c_text(c, "    ");
            c_value(c, id);
            c_format(c, " = frame->v%" PRIu32 ";\n", id);
        }
    }
}

static void c_task_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    if (v->op == XR_LIR_GO) {
        if (v->operand_count == 1 && (c_value_type(c, v->operands[0]) == XR_LIR_ARRAY ||
            xr_lir_channel_endpoint(c_value_type(c, v->operands[0])))) {
            c_text(c, "    { XrtManagedHeader *argument = ");
            c_value(c, v->operands[0]);
            c_format(c, ";\n      if (!xrt_managed_retain(argument)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, %" PRIu32 ");\n"
                "      v%" PRIu32 " = xrt_native_task_spawn_owned(xrl_owned_start%" PRIu32
                ", argument, xrl_drop_arg%" PRIu32 ", %" PRIu32 "); }\n", site, v->result, v->callee, v->callee, site);
            return;
        }
        bool step = v->bits == XR_LIR_GO_MAY_SUSPEND;
        c_format(c, "    v%" PRIu32 " = %s(%s%" PRIu32 ", ", v->result,
            step ? "xrt_native_task_spawn_step" : "xrt_native_task_spawn", step ? "xrl_start" : "xrl_worker", v->callee);
        c_task_arguments(c, v);
        c_format(c, ", %" PRIu32 ", %" PRIu32 ");\n", v->operand_count, site);
        return;
    }
    uint32_t arg = v->operands[0];
    if (v->op == XR_LIR_TASK_RELEASE) {
        if (c->task_live && c->task_live[arg].spilled)
            c_format(c, "    if (frame) frame->v%" PRIu32 " = 0;\n", arg);
        c_format(c, "    xrt_native_task_release(v%" PRIu32 ", %" PRIu32 ");\n", arg, site);
        return;
    }
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    ++c->task_pc;
    c_format(c, "    if (!xrt_native_task_try_ready(v%" PRIu32 ", &dependency, %" PRIu32 ")) {\n"
        "        if (!frame) frame = xrt_native_task_frame_allocate(sizeof(*frame), %" PRIu32 ");\n", arg, site, site);
    c_task_save(c, site);
    c_format(c, "        return (XrtTaskStep){.wait_for=v%" PRIu32 ", .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 "};\n    }\n    goto xrl_ready%" PRIu32 ";\n",
        arg, c->view.parameter_count ? "xrl_restore" : "xrl_f", c->function.id, c->function.id, c->task_pc);
    c_task_restore(c, site);
    uint32_t target = v->edges[0].target;
    c_format(c, "xrl_ready%" PRIu32 ": ;\n    v%" PRIu32 " = dependency.value;\n",
        c->task_pc, f->blocks[target - 1].parameters[0]);
    c_edge(c, &v->edges[0], 1, site, 1);
}
