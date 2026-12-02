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
                    if (v->op != XR_LIR_CALL) {
                        c_error(c, XR_LIR_C_UNSUPPORTED, "suspending callable requires ordinary direct step transport");
                        return;
                    }
                    if (id == c->request->entry.id && !(c->seen[id - 1] & LIR_C_TASK_BODY)) continue;
                    if (f->parameter_count || f->block_count != 1 || block->instruction_count != 2 ||
                        !c_task_tail_call(block, i)) {
                        c_error(c, XR_LIR_C_UNSUPPORTED, "suspending direct call requires a caller continuation");
                        return;
                    }
                    if (!c_task_step(c, id)) {
                        c->seen[id - 1] |= LIR_C_TASK_FORWARD;
                        changed = true;
                    }
                }
            }
        }
    } while (changed && c->status == XR_LIR_C_OK);
}

static bool c_task_spilled(const LirC *c, uint32_t id, uint32_t block) {
    return c->task_live[id].first <= block && block < c->task_live[id].last;
}

static void c_task_frame(LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    if (!(c->seen[c->function.id - 1] & LIR_C_TASK_BODY)) return;
    if (f->parameter_count || f->error || (f->result != XR_LIR_UNIT && f->result != XR_LIR_I64)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation signature");
        return;
    }
    void *memory = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)f->value_count + 1,
        sizeof(*c->task_live), &memory))) return;
    c->task_live = memory;
    /* The initial local-owner family uses an acyclic chain. Derive live ranges
     * from definitions and uses, including explicit owner releases. */
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t p = 0; p < block->parameter_count; ++p) c->task_live[block->parameters[p]].first = b + 1;
        for (uint32_t i = 0; i < block->instruction_count; ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            if (v->result) c->task_live[v->result].first = b + 1;
            for (uint32_t a = 0; a < v->operand_count; ++a) c->task_live[v->operands[a]].last = b + 1;
            for (uint32_t e = 0; e < v->edge_count; ++e) {
                if (v->edge_count != 1 || v->edges[e].target != b + 2 || v->edges[e].argument_count) {
                    c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation with a branching or forwarded local");
                    return;
                }
            }
        }
    }
    c_text(c, "typedef struct { uint32_t pc;\n");
    for (uint32_t id = 1; id <= f->value_count; ++id) {
        XrLirType type = f->values[id - 1].type;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
        bool literal = type == XR_LIR_PTR && definition && definition->op == XR_LIR_LITERAL_ADDR &&
            c->task_live[id].last <= c->task_live[id].first;
        if (!literal && type != XR_LIR_TASK_I64 && !(type >= XR_LIR_I1 && type <= XR_LIR_F64)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "task continuation with managed or borrowed local storage");
            return;
        }
        if (c->task_live[id].last > c->task_live[id].first)
            c_format(c, "    %s v%" PRIu32 ";\n", c_type(c, type), id);
    }
    c_format(c, "} XrlTaskFrame%" PRIu32 ";\nstatic void xrl_task_drop%" PRIu32 "(void *saved) {\n"
        "    XrlTaskFrame%" PRIu32 " *frame = saved;\n", c->function.id, c->function.id, c->function.id);
    for (uint32_t id = 1; id <= f->value_count; ++id)
        if (f->values[id - 1].type == XR_LIR_TASK_I64 && c->task_live[id].last > c->task_live[id].first)
            c_format(c, "    if (frame->v%" PRIu32 ") xrt_native_task_release(frame->v%" PRIu32 ", 0);\n", id, id);
    c_text(c, "    xrt_native_task_frame_free(frame);\n}\n");
}

static void c_task_dispatch(LirC *c) {
    if (!c->task_live) return;
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c_format(c, "    XrlTaskFrame%" PRIu32 " *frame = saved;\n    if (frame) {\n", c->function.id);
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        const XrLirInstructionView *v = &block->instructions[block->instruction_count - 1].view;
        if (v->op != XR_LIR_TASK_AWAIT) continue;
        c_format(c, "        if (frame->pc == %" PRIu32 ") {\n", b + 1);
        for (uint32_t id = 1; id <= f->value_count; ++id)
            if (c_task_spilled(c, id, b + 1)) c_format(c, "            v%" PRIu32 " = frame->v%" PRIu32 ";\n", id, id);
        c_format(c, "            goto xrl_resume%" PRIu32 ";\n        }\n", b + 1);
    }
    c_text(c, "    }\n");
}

static void c_task_worker(LirC *c) {
    c_format(c, "static XrtTaskResult xrl_worker%" PRIu32 "(const int64_t *args, uint32_t count) {\n"
        "    (void)args; (void)count;\n    return (XrtTaskResult){.kind=XRT_TASK_VALUE, .value=", c->function.id);
    c_function_name(c, c->function.id);
    c_text(c, "(");
    for (uint32_t a = 0; a < c->view.parameter_count; ++a) {
        if (a) c_text(c, ", ");
        c_format(c, "args[%" PRIu32 "]", a);
    }
    c_text(c, ")};\n}\n");
}

static void c_task_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    if (v->op == XR_LIR_GO) {
        c_format(c, "    v%" PRIu32 " = xrt_native_task_spawn(xrl_worker%" PRIu32 ", ", v->result, v->callee);
        if (!v->operand_count) c_text(c, "NULL");
        else {
            c_text(c, "(const int64_t[]){");
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                if (a) c_text(c, ", ");
                c_value(c, v->operands[a]);
            }
            c_text(c, "}");
        }
        c_format(c, ", %" PRIu32 ", %" PRIu32 ");\n", v->operand_count, site);
        return;
    }
    uint32_t arg = v->operands[0];
    if (v->op == XR_LIR_TASK_RELEASE) {
        if (c->task_live && c->task_live[arg].last > c->task_live[arg].first)
            c_format(c, "    if (frame) frame->v%" PRIu32 " = 0;\n", arg);
        c_format(c, "    xrt_native_task_release(v%" PRIu32 ", %" PRIu32 ");\n", arg, site);
        return;
    }
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    c_format(c, "    if (!xrt_native_task_try_ready(v%" PRIu32 ", &dependency, %" PRIu32 ")) {\n"
        "        if (!frame) frame = xrt_native_task_frame_allocate(sizeof(*frame), %" PRIu32 ");\n"
        "        frame->pc = %" PRIu32 ";\n", arg, site, site, c->block);
    for (uint32_t id = 1; id <= f->value_count; ++id)
        if (c_task_spilled(c, id, c->block)) c_format(c, "        frame->v%" PRIu32 " = v%" PRIu32 ";\n", id, id);
    c_format(c, "        return (XrtTaskStep){.wait_for=v%" PRIu32 ", .resume=xrl_f%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 "};\n    }\nxrl_resume%" PRIu32 ": ;\n"
        "    xrt_native_task_check_result(dependency, %" PRIu32 ");\n", arg, c->function.id, c->function.id, c->block, site);
    uint32_t target = v->edges[0].target;
    c_format(c, "    v%" PRIu32 " = dependency.value;\n    goto bb%" PRIu32 ";\n", f->blocks[target - 1].parameters[0], target);
}
