/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_step_calls.inc.c - Emit calls and results across resumable task entries
 *
 * KEY CONCEPT:
 *   A pending step keeps the caller alive. Placed results and errors
 *   return through storage reserved by that caller.
 */

/* The arguments of a direct call into a step body, in its scheduler ABI. */
static void c_step_call_arguments(LirC *c, const XrLirInstructionView *v, bool separate_result) {
    if (!v->operand_count && !separate_result) return;
    c_text(c, ", ");
    const XrLirFunctionData *callee = &c->request->module->functions[v->callee - 1];
    XrLirInstructionView user = *v;
    user.operand_count = xr_lir_worker_arguments(callee->parameter_count, callee->parameter_types);
    if (c_step_struct_arguments(c, v->callee)) {
        c_format(c, "&(XrlStepArgs%" PRIu32 "){", v->callee);
        for (uint32_t p = 0; p < user.operand_count; ++p) {
            if (p) c_text(c, ", ");
            c_passed_argument(c, v, callee->parameter_types[p], p);
        }
        if (separate_result) {
            if (user.operand_count) c_text(c, ", ");
            c_text(c, ".result_out=&xrl_immediate, .result_pending=&xrl_pending");
        }
        c_text(c, "}");
    } else if (xr_lir_task_mixed_parameters(c->request->module, user.operand_count, callee->parameter_types))
        c_task_mixed_arguments(c, v, 0, user.operand_count, callee->parameter_types);
    else if (user.operand_count) c_task_arguments(c, &user);
    if (user.operand_count != v->operand_count) {
        if (user.operand_count || separate_result) c_text(c, ", ");
        c_value(c, v->operands[user.operand_count]);
    }
}

/* A new caller owns no captures until the last fallible acquisition has
 * succeeded. Keep the old frame available to roll back an unpublished call. */
static void c_adopt_step_caller(LirC *c) {
    c_format(c, "        XrlTaskFrame%u *previous = frame; (void)previous;\n        frame = next;\n", c->function.id);
}

/* Link the existing caller chain before spilling any live captures. */
static void c_spill_step_caller(LirC *c, uint32_t site) {
    c_text(c, "        void *next = NULL;\n");
    c_format(c, "        child = xrt_native_task_spill_caller(child, sizeof(*frame), %s%" PRIu32
        ", xrl_task_drop%" PRIu32 ", &next, %" PRIu32 ");\n",
        c_step_resume_symbol(c), c->function.id, c->function.id, site);
    c_child_failed(c);
    c_adopt_step_caller(c);
}

static void c_unit_step_call(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    XrLirType type = c_value_type(c, v->operands[0]);
    ++c->task_pc;
    c_text(c, "    { XrtFunction xrl_unit = ");
    c_value(c, v->operands[0]);
    c_text(c, ";\n      const XrlFnEntry *xrl_target = xrl_unit.entry;\n");
    c_format(c, "      if (xrl_target->s%" PRIu32 ") { xrl_target->s%" PRIu32 "(xrl_unit.environment); goto xrl_ready%"
        PRIu32 "; }\n", type, type, c->task_pc);
    c_format(c, "      XrlFirstUnitCall xrl_call = {xrl_target->k%" PRIu32 ", xrl_unit.environment};\n"
        "      void *next = NULL;\n      XrtTaskStep child = xrt_native_task_start_caller(xrl_first_unit_call"
        ", &xrl_call, sizeof(*frame), %s%" PRIu32 ", xrl_task_drop%" PRIu32 ", &next, %" PRIu32 ");\n",
        type, c_step_resume_symbol(c), c->function.id, c->function.id, site);
    c_child_failed(c);
    c_text(c, "      if (child.wait_for) {\n");
    c_adopt_step_caller(c);
    c_task_save_values(c, site, "previous");
    c_task_park_caller(c);
    c_text(c, c_compact_task(c, c->function.id) ? "        out->step = child;\n        out->slow = true;\n        return 0;\n"
        : "        return child;\n");
    c_text(c, "      }\n      dependency = child.result;\n    }\n");
    c_result_check(c, "    ", "dependency.kind != XRT_TASK_VALUE || dependency.failure", "dependency", site);
    c_format(c, "    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
    c_task_restore(c, site);
    c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
}

/* A typed direct call into a step body. A pending child spills this caller as
 * an ordinary step call does. The finished result either rebuilds the
 * fieldless error for the error edge or publishes the value on the success edge. */
static void c_task_invoke(LirC *c, const XrLirInstructionView *v) {
    bool dispatch = c_status_handler(c, v->edges[1].target);
    uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    XrLirBlockView normal;
    xr_lir_block_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, v->edges[0].target}, &normal);
    const char *result = c->task_live ? "dependency" : "xrl_invoked";
    const bool nullable_bytes = xr_lir_nullable_array_element(c->request->module, v->type) == XR_LIR_U8;
    if (nullable_bytes) c_values_ensure(c, site);
    if (c->task_live) {
        ++c->task_pc;
        if (nullable_bytes) c_format(c, "    bool xrl_borrowed_invoke%" PRIu32 " = false;\n", c->task_pc);
        c_text(c, "    { XrtTaskStep child = "); c_fresh_step_call(c, v->callee);
        c_step_call_arguments(c, v, false);
        c_text(c, ");\n");
        if (dispatch) c_format(c, "      if (child.failed) goto xrl_ready%" PRIu32 ";\n", c->task_pc);
        else c_child_failed(c);
        c_text(c, "      if (child.wait_for) {\n");
        c_spill_step_caller(c, site);
        c_task_save_values(c, site, "previous");
        c_task_park_caller(c);
        c_text(c, "        return child;\n      }\n      dependency = child.result;\n    }\n");
        if (dispatch) c_format(c, "    (void)xrt_native_task_result_status(dependency, %" PRIu32 ");\n", site);
        else if (!nullable_bytes)
            c_result_check(c, "    ", "dependency.kind != XRT_TASK_ERROR && "
                "(dependency.kind != XRT_TASK_VALUE || dependency.failure)", "dependency", site);
        c_format(c, "    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
        c_task_restore_as(c, site, "dependency", dispatch);
        if (nullable_bytes) {
            c->array_frame_block = 0;
            c_values_ensure(c, site);
            c_format(c, "    xrl_borrowed_invoke%" PRIu32 " = true;\n", c->task_pc);
        }
        c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
    } else {
        c_text(c, "    { XrtTaskStep child = "); c_fresh_step_call(c, v->callee);
        c_step_call_arguments(c, v, false);
        c_text(c, ");\n");
        c_step_end(c, "XrtTaskResult xrl_invoked = ", "child", site);
        if (!dispatch) c_step_ended(c, "      ");
    }
    uint32_t produced = xr_lir_edge_parameter_offset(v, 0);
    if (nullable_bytes) {
        /* Only the successful result carries a managed byte array. */
        c_text(c, "    if (");
        if (dispatch) c_format(c, "%s->status == XRT_STATUS_OK && ", c_exec(c));
        c_format(c, "(%s.kind != XRT_TASK_ERROR || %s.failure)) {\n", result, result);
        c_format(c, "    XrtManagedHeader *xrl_made = xrt_native_task_receive_nullable_bytes(%s, ", result);
        if (c->task_live) c_format(c, "xrl_borrowed_invoke%" PRIu32, c->task_pc);
        else c_text(c, "false");
        c_format(c, ", %u);\n", site);
        if (dispatch) c_format(c, "    if (%s->status == XRT_STATUS_OK) {\n", c_exec(c));
        else c_status_leave(c, "    ");
        c_value(c, normal.parameters[0]);
        c_text(c, ".tag = xrl_made != NULL;\n");
        c_frame_home_replace(c, c->homes->values[normal.parameters[0]].first_owner);
        c_text(c, "xrl_made);\n");
    } else {
        c_task_error_edge(c, &v->edges[1], result, site);
        if (produced) {
            c_text(c, "    ");
            c_value(c, normal.parameters[0]);
            c_text(c, " = ");
            char word[32];
            snprintf(word, sizeof(word), "%s.value", result);
            c_from_word(c, c_value_type(c, normal.parameters[0]), word);
            c_text(c, ";\n");
        }
    }
    c_edge(c, &v->edges[0], 1, site, produced);
    if (nullable_bytes) {
        if (dispatch) c_text(c, "    }\n");
        c_text(c, "    }\n");
        c_task_error_edge(c, &v->edges[1], result, site);
    }
    if (!c->task_live) c_text(c, "    }\n");
}

static void c_direct_class_step_return(LirC *c, uint32_t value) {
    bool nullable = xr_lir_optional_class_reference(c->request->module, c->view.result);
    c_text(c, "    { ");
    c_text(c, c_type(c, c->view.result)); c_text(c, " result = ");
    c_value(c, value); c_text(c, ";\n");
    c_text(c, nullable ? "      XrtManagedHeader *owner = result.payload; bool present = result.tag != 0;\n" :
        "      XrtManagedHeader *owner = result; bool present = true;\n");
    c_text(c, "      if (!xrl_result_out || xrl_result_out->owner || present != (owner != NULL))");
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
    c_text(c,
        "      if (xrl_result_out->landing) {\n"
        "          XrtManagedStatus status = xrt_inline_value_replace(xrl_result_out->landing->home, "
        "xrl_result_out->landing->spec, &result);\n"
        "          if (status != XRT_MANAGED_OK)");
    c_managed_leave(c, "status", 0);
    c_text(c,
        "      } else if (!xrl_result_out->discard && owner) {\n"
        "          if (!xrt_managed_retain(owner))");
    c_managed_leave(c, "XRT_MANAGED_REFCOUNT", 0);
    c_text(c,
        "          xrl_result_out->owner = owner;\n"
        "      }\n"
        "      xrl_result_out->present = present; xrl_result_out->ready = true;\n");
    c_values_leave(c, 0);
    c_text(c, "      return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}}; }\n");
}

/* Copies an outcome into the storage of the caller's call site. A parked
 * caller keeps that storage in its frame, which drops an unread outcome. */
static void c_step_stage(LirC *c, uint32_t row) {
    c_text(c, "        if (!xrl_result_out->staged || xrl_result_out->staged_drop)");
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
    if (!row) {
        c_text(c, "        memcpy(xrl_result_out->staged, &incoming, sizeof(incoming));\n");
        return;
    }
    c_value_copy_open(c, row);
    c_text(c, "&incoming, xrl_result_out->staged");
    c_value_copy_close(c, 0);
    if (c_value_helper_use(c, row, LIR_C_VALUE_DROP))
        c_format(c, "        xrl_result_out->staged_drop = xrl_drop_%" PRIu32 ";\n", row);
}

/* A step that no task runs always has storage of its call. */
static void c_step_storage_check(LirC *c) {
    if (c_started_step(c, c->function.id)) return;
    c_text(c, "    if (!xrl_result_out)");
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", 0);
}

/* An immediate completed value goes directly to the caller's real home. */
static void c_step_staged_return(LirC *c, uint32_t value) {
    const uint32_t row = c_step_owning_row(c, value);
    c_format(c, "    { %s incoming = ", c_type(c, c->view.result));
    c_value(c,value);
    c_text(c, ";\n");
    c_step_storage_check(c);
    if (row) {
        c_text(c,
            "      if (xrl_result_out->landing) {\n"
            "        XrtManagedStatus status = xrt_inline_value_replace(xrl_result_out->landing->home, xrl_result_out->landing->spec, &incoming);\n"
            "        if (status != XRT_MANAGED_OK)");
        c_managed_leave(c, "status", 0);
        c_text(c, "      } else ");
    } else c_text(c, "      ");
    c_text(c, "if (!xrl_result_out->discard) {\n");
    c_step_stage(c, row);
    c_text(c,"      }\n      xrl_result_out->ready = true;\n");
    c_values_leave(c,0);
    c_text(c, "      return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}}; }\n");
}

/* Leaves the result in the storage of the call. */
static void c_step_storage_return(LirC *c, const XrLirInstructionView *v) {
    if (c->view.result == XR_LIR_UNIT) {
        c_step_storage_check(c);
        c_text(c, "    xrl_result_out->ready = true;\n");
        c_values_leave(c, 0);
        c_text(c, "    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}};\n");
        return;
    }
    const uint32_t value = v->operands[0];
    if (c_step_stages_result(c, c->function.id)) {
        c_step_staged_return(c, value);
        return;
    }
    if (c_direct_class_result(c->request->module, c->view.result)) {
        c_direct_class_step_return(c, value);
        return;
    }
    c_text(c, "    { XrlDirectStepResult xrl_returned = {.value=");
    c_value(c, value);
    if (c_step_i64_pair(c->request->module, c->view.result)) {
        c_text(c, ".f0, .second=");
        c_value(c, value);
        c_text(c, ".f1");
    } else {
        const bool tuple = c_direct_step_tuple(c->request->module, c->view.result);
        const char *prefix = tuple ? ".f0" : "";
        c_format(c, "%s.payload, .present=", prefix);
        c_value(c, value);
        c_format(c, "%s.tag", prefix);
        if (tuple) {
            c_text(c, ", .ok=");
            c_value(c, value);
            c_text(c, ".f1");
        }
    }
    c_text(c, ", .ready=true};\n");
    c_step_storage_check(c);
    c_values_leave(c, 0);
    c_text(c, "      *xrl_result_out = xrl_returned;\n"
        "      return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}}; }\n");
}

/* Moves a staged outcome into the value that receives it. The slot is empty
 * afterwards, so its frame has nothing left to drop. */
static void c_step_staged_take(LirC *c, uint32_t value, const char *slot, uint32_t source) {
    const uint32_t row = c_step_owning_row(c, value);
    if (!row) {
        c_format(c, "        if (!%s.staged || %s.staged_drop)", slot, slot);
        c_managed_leave(c, "XRT_MANAGED_ARGUMENT", source);
        c_format(c, "        memcpy(&v%" PRIu32 ", %s.staged, sizeof(v%" PRIu32 "));\n", value, slot, value);
        return;
    }
    const XrLirValueHome *home = &c->homes->values[value];
    if (!c_value_helper_use(c, row, LIR_C_VALUE_DROP)) return;
    c_format(c, "        if (!%s.staged || %s.staged_drop != xrl_drop_%" PRIu32 ")", slot, slot, row);
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", source);
    if (home->value_home) {
        c_value_drop_home(c, row, "xrl_payload", home->offset);
        c_format(c, "        memcpy((unsigned char *)xrl_payload + %zu, %s.staged, %zu);\n"
            "        memset(%s.staged, 0, %zu); %s.staged_drop = NULL;\n",
            home->offset, slot, home->size, slot, home->size, slot);
        return;
    }
    c_text(c, "        { XrtManagedStatus status = xrt_inline_value_replace(");
    c_values_replace_arguments(c, value);
    c_format(c,"%s.staged);\n          %s.staged_drop(%s.staged); %s.staged_drop = NULL;\n",slot,slot,slot,slot);
    c_text(c, "          if (status != XRT_MANAGED_OK)");
    c_managed_leave(c, "status", source);
    c_text(c, "        }\n");
}

static void c_direct_step_result_receive(LirC *c, uint32_t value, bool staged, const char *slot, uint32_t source) {
    c_format(c, "        if (!%s.ready)", slot);
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", source);
    if (!value) return;
    if (staged) {
        if (c_step_owning_row(c, value)) c_format(c,"        if (!%s.landing) {\n",slot);
        else c_text(c, "        {\n");
        c_step_staged_take(c, value, slot, source);
        c_text(c, "        }\n");
        return;
    }
    if (c_direct_class_result(c->request->module, c_value_type(c, value))) {
        /* Immediate calls write to the caller's real home. A parked result
         * holds one owner until its caller has restored its activation. */
        c_format(c, "    if (!%s.landing) { ", slot);
        c_text(c, c_type(c, c_value_type(c, value)));
        if (xr_lir_optional_class_reference(c->request->module, c_value_type(c, value)))
            c_format(c, " incoming = {.tag=%s.present,.payload=%s.owner};\n", slot, slot);
        else c_format(c, " incoming = %s.owner;\n", slot);
        c_text(c, "      XrtManagedStatus status = xrt_inline_value_replace(");
        c_values_replace_arguments(c, value);
        c_text(c, "&incoming);\n");
        c_format(c, "      XrtManagedHeader *owner = %s.owner; %s.owner = NULL; xrt_managed_drop(owner);\n", slot, slot);
        c_text(c, "      if (status != XRT_MANAGED_OK)");
        c_managed_leave(c, "status", source);
        c_text(c, "    }\n");
        return;
    }
    if (c_step_i64_pair(c->request->module,c_value_type(c,value))) {
        c_text(c,"        "); c_value(c,value); c_format(c,".f0 = %s.value;\n        ",slot);
        c_value(c,value); c_format(c,".f1 = %s.second;\n",slot);
        return;
    }
    bool tuple = c_direct_step_tuple(c->request->module, c_value_type(c, value));
    const char *prefix = tuple ? ".f0" : "";
    c_text(c, "        "); c_value(c, value);
    c_format(c, "%s.payload = %s.value;\n        ", prefix, slot);
    c_value(c, value); c_format(c, "%s.tag = %s.present;\n", prefix, slot);
    if (tuple) {
        c_text(c, "        "); c_value(c, value);
        c_format(c, ".f1 = %s.ok;\n", slot);
    }
}

/* The scheduler learns the variant ordinal, if the type has one. The whole
 * error value waits in the storage of the call until the error edge takes it
 * or a cancelled continuation drops its frame. */
static void c_direct_error_return(LirC *c, uint32_t value) {
    const XrLirType type = c->view.error;
    c_format(c, "    { %s incoming = ", c_type(c, type));
    c_value(c, value);
    const bool tagged = type >= XR_LIR_TYPE_COUNT &&
        c->request->module->types[type - XR_LIR_TYPE_COUNT].variant_count > 1;
    c_text(c, tagged ? "; uint32_t ordinal = incoming.tag;\n" : "; uint32_t ordinal = 0;\n");
    c_step_storage_check(c);
    c_step_stage(c, c_step_owning_row(c, value));
    c_text(c, "      xrl_result_out->ready = true;\n");
    c_values_leave(c, 0);
    c_text(c, "      return (XrtTaskStep){.result={.kind=XRT_TASK_ERROR,.value=ordinal}}; }\n");
}

static void c_direct_error_edge(LirC *c, const XrLirInstructionView *v, const char *result,
        const char *slot, uint32_t site) {
    if (v->op == XR_LIR_INVOKE && !c_direct_payload_error_step(c, v->callee)) {
        c_task_error_edge(c, &v->edges[1], result, site);
        return;
    }
    XrLirBlockView failed;
    xr_lir_block_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, v->edges[1].target}, &failed);
    bool dispatch = c_status_handler(c, v->edges[1].target);
    c_text(c, "    if (");
    if (dispatch) c_format(c, "%s->status != XRT_STATUS_OK || ", c_exec(c));
    c_format(c, "(%s.kind == XRT_TASK_ERROR && !%s.failure)) {\n", result, result);
    /* A failed step produced no error value. The handler tests the status
     * before it reads one, but MSVC refuses a local that only some paths set. */
    if (dispatch) c_format(c, "      if (%s->status == XRT_STATUS_OK) {\n", c_exec(c));
    c_format(c, "      if (!%s.ready)", slot);
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", site);
    const uint32_t error = failed.parameters[0];
    c_step_staged_take(c, error, slot, site);
    if (dispatch) {
        c_text(c, "      }");
        if (!c_step_owning_row(c, error))
            c_format(c, " else memset(&v%" PRIu32 ", 0, sizeof(v%" PRIu32 "));", error, error);
        c_text(c, "\n");
    }
    c_edge(c, &v->edges[1], 2, site, 1);
    c_text(c, "    }\n");
}

static void c_direct_step_result_call_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const XrLirModule *module = c->request->module;
    bool invoke = xr_lir_typed_invoke(v->op), indirect = !v->callee;
    bool dispatch = invoke && c_status_handler(c, v->edges[1].target);
    bool payload_error = invoke && (indirect || c_direct_payload_error_step(c, v->callee));
    uint32_t produced = invoke ? xr_lir_edge_parameter_offset(v, 0) : 0;
    uint32_t value = v->result, error = 0;
    if (invoke) {
        XrLirBlockView normal;
        xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &normal);
        value = produced ? normal.parameters[0] : 0;
        if (payload_error) {
            XrLirBlockView failed;
            xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failed);
            if (!failed.parameter_count || c_value_type(c, failed.parameters[0]) != c_invoked_error(c, v)) {
                c_error(c, XR_LIR_C_INVALID_LIR, "direct error step lost its nominal receiver");
                return;
            }
            error = failed.parameters[0];
            if (c_step_owning_row(c, error)) {
                const XrLirValueHome *home = &c->homes->values[error];
                if (home->parameter || home->offset == SIZE_MAX) {
                    c_error(c, XR_LIR_C_INVALID_LIR, "a direct step error has no writable home");
                    return;
                }
                c_values_ensure(c, site);
            }
        }
    }
    bool staged = !indirect ? c_step_stages_result(c, v->callee) :
        invoke ? v->type != XR_LIR_UNIT && !c_direct_class_result(module, v->type) :
        c_step_staged_call(c, &module->functions[c->function.id - 1], v);
    bool managed = staged || c_direct_class_result(module, indirect ? v->type : module->functions[v->callee - 1].result);
    const uint32_t row = staged && value ? c_step_owning_row(c, value) : 0;
    /* An owned result lands in its real home. Any other outcome waits in
     * storage that one call site shares between its result and its error. */
    const bool landing = managed && value && (!staged || (row && !c->homes->values[value].value_home));
    const bool stages = payload_error || (staged && value && !landing);
    if (landing || row) c_values_ensure(c, site);
    c_text(c, "    { ");
    if (stages) {
        c_text(c, "union { ");
        if (staged && value) c_format(c, "%s value; ", c_type(c, c_value_type(c, value)));
        if (payload_error) c_format(c, "%s error; ", c_type(c, c_value_type(c, error)));
        c_text(c, "} xrl_staged; memset(&xrl_staged, 0, sizeof(xrl_staged)); ");
    }
    c_text(c, "XrlDirectStepResult xrl_immediate = {");
    if (stages) c_text(c, ".staged=&xrl_staged, ");
    if (landing) {
        const XrLirValueHome *home = &c->homes->values[value];
        if ((staged ? !home->owner_count : home->owner_count != 1) || home->parameter || home->offset == SIZE_MAX) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "direct managed step result needs writable owners");
            return;
        }
        c_text(c, ".landing=&(XrlResultHome){");
        c_values_replace_arguments(c, value);
        c_text(c, "}, ");
    }
    c_format(c, ".discard=%s}; ", managed && !value ? "true" : "false");
    bool prepared = !indirect && c->task_live && c_typed_pair_step(c,v->callee);
    c_text(c, "XrlDirectStepResult **xrl_pending = NULL;\n");
    if (prepared) {
        c_format(c, "      XrlStepArgs%u xrl_call = {",v->callee);
        c_value(c,v->operands[0]); c_text(c, ", "); c_value(c,v->operands[1]);
        c_text(c, ", .result_out=&xrl_immediate, .result_pending=&xrl_pending};\n      void *next = NULL;\n");
        c_format(c, "      XrtTaskStep child = xrt_native_task_start_caller(xrl_start_pair%u, &xrl_call, sizeof(*frame), %s%u,"
            " xrl_task_drop%u, &next, %u",v->callee,c_step_resume_symbol(c),
            c->function.id,c->function.id,site);
    } else {
        c_text(c,"      XrtTaskStep child = ");
        if (indirect) c_callable_invocation(c, v, site, true);
        else {
            c_fresh_step_call(c, v->callee);
            c_step_call_arguments(c, v, true);
        }
    }
    c_text(c, ");\n");
    if (c->task_live && !dispatch) c_child_failed(c);
    c_text(c, "      if (child.wait_for) {\n"
        "        if (!xrl_pending) { if (child.drop_frame) child.drop_frame(child.frame);");
    c_managed_leave(c, "XRT_MANAGED_ARGUMENT", site);
    c_text(c, "        }\n");
    if (!c->task_live) {
        c_text(c, "        *xrl_pending = &xrl_immediate;\n      }\n");
        c_step_end(c, invoke ? "XrtTaskResult xrl_outcome = " : "(void)", "child", site);
        if (!dispatch) c_step_ended(c, "      ");
        if (invoke) c_direct_error_edge(c, v, "xrl_outcome", "xrl_immediate", site);
        c_direct_step_result_receive(c, value, staged, "xrl_immediate", site);
        c_text(c, "    }\n");
        if (invoke) c_edge(c, &v->edges[0], 1, site, produced);
        return;
    }
    ++c->task_pc;
    if (prepared) c_adopt_step_caller(c);
    else c_spill_step_caller(c, site);
    c_task_save_values(c, site, "previous");
    if (managed || payload_error) c_format(c, "        frame->step_result = (XrlDirectStepResult){.discard=%s};\n",
        value ? "false" : "true");
    if (staged || payload_error) c_text(c,"        frame->step_result.staged = &frame->staged_result;\n");
    c_text(c, "        *xrl_pending = &frame->step_result;\n");
    c_task_park_caller(c);
    c_text(c, "        return child;\n      }\n");
    if (dispatch) c_format(c, "      if (!child.failed) (void)xrt_native_task_result_status(child.result, %" PRIu32 ");\n", site);
    else c_result_check(c, "      ", NULL, "child.result", site);
    if (invoke) c_direct_error_edge(c, v, "child.result", "xrl_immediate", site);
    c_direct_step_result_receive(c, value, staged, "xrl_immediate", site);
    c_format(c, "    }\n    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
    c_task_restore_as(c, site, "dependency", dispatch);
    if (landing || row || (payload_error && c_step_owning_row(c, error))) {
        c->array_frame_block = 0;
        c_values_ensure(c, site);
    }
    if (invoke) c_direct_error_edge(c, v, "dependency", "frame->step_result", site);
    c_direct_step_result_receive(c, value, staged, "frame->step_result", site);
    c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
    if (invoke) c_edge(c, &v->edges[0], 1, site, produced);
}

/* Reads the scalar result of a step call from its word. */
static void c_word_result(LirC *c, const XrLirInstructionView *v, const char *word) {
    if (v->result) {
        c_format(c, "v%" PRIu32 " = ", v->result);
        c_from_word(c, v->type, word);
    } else c_format(c, "(void)%s", word);
    c_text(c, ";");
}

/* Ends the ready path of a scalar call at the normal transfer of the failure
 * edge that reads STATUS. */
static void c_ready_success(LirC *c, uint32_t status) {
    XR_CHECK(!c->ready_success, "one ready path per call");
    c->ready_success = status;
    c_format(c, " goto xrl_ready_success%" PRIu32 "; }\n", status);
}

/* A call of a step body, direct or through a function value, whose outcome
 * needs no error edge of its own. */
static void c_task_call(LirC *c, const XrLirInstructionView *v) {
    /* A step's call of a step, direct or through a function value, with
     * a failure edge takes it where the call would otherwise leave. */
    if (c->task_live) c->leave_edge = c_failure_status(c);
    bool forward = (c->seen[c->function.id - 1] & LIR_C_TASK_FORWARD) != 0;
    uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    const XrLirFunctionData *caller = &c->request->module->functions[c->function.id - 1];
    bool indirect = v->op == XR_LIR_CALL_INDIRECT;
    /* A function value whose result is no scalar has either a synchronous
     * entry or one that returns a step. */
    const bool entries = indirect && c_callable_step_result(c, v->type) != LIR_C_STEP_WORD;
    if (entries) {
        if (c_values_owned_type(c, v->type)) c_values_ensure(c, site);
        c_text(c, "    if (((const XrlFnEntry *)"); c_value(c,v->operands[0]);
        c_format(c, ".entry)->s%" PRIu32 ") {\n", c_value_type(c,v->operands[0]));
        c_callable_direct_call(c, v, site);
        c_format(c, "        goto xrl_called%" PRIu32 ";\n    }\n", v->result);
    }
    if (c_direct_step_result_call(c, v) || c_indirect_placed_step(c, caller, v)) {
        c_direct_step_result_call_instruction(c, v, site);
        if (entries) c_format(c, "xrl_called%" PRIu32 ": ;\n", v->result);
        return;
    }
    if (c->task_live && c_unit_step_site(c, caller, v)) {
        c_unit_step_call(c, v, site);
        return;
    }
    const char *owner_kind = forward ? NULL : c_step_owner_kind(c, v->type);
    const bool nullable_bytes = xr_lir_nullable_bytes(c->request->module, v->type);
    if (owner_kind) c_values_ensure(c, site);
    bool compact = c_compact_task(c, c->function.id);
    bool compact_child = !indirect && compact && v->callee == c->function.id;
    const char *scalar_done = indirect ? "xrl_indirect_done" : "xrl_compact_done";
    /* A value that is ready comes without a pending failure: the entry checked.
     * It goes past the read of the status, straight to its normal transfer. */
    const uint32_t ready = c_failure_status(c);
    if ((indirect && !entries) || compact_child) {
        if (c->task_live) ++c->task_pc;
        /* A stored callable reports a pending step beside its value. */
        const char *slow = indirect ? "XRL_STEP_SLOW(got, cold)" : "cold.slow";
        c_text(c, indirect ? "    { XrlColdStep cold; XRL_STEP_ARM(cold);\n      XrlStepValue got = " :
            "    { XrlColdStep cold; cold.slow = false;\n      int64_t value = ");
        if (indirect) c_callable_invocation(c, v, site, true);
        else {
            c_format(c, c_compact_ready_leaf(c, v->callee) ? "xrl_fresh%" PRIu32 "(&cold" :
                "xrl_compact%" PRIu32 "(NULL, NULL, &cold", v->callee);
            for (uint32_t p = 0; p < v->operand_count; ++p) {
                c_text(c, ", ");
                c_value(c, v->operands[p]);
            }
        }
        c_text(c, indirect ? ");\n      int64_t value = XRL_STEP_VALUE(got);\n" : ");\n");
        if (!c->task_live) {
            if (forward) c_format(c, "      if (%s) return xrt_task_pending_step(&cold.step);\n"
                "      return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE, .value=value}};\n", slow);
            else {
                if (ready) {
                    c_format(c, "      if (XRL_STEP_EXPECT(!%s, 1)) { ", slow);
                    c_word_result(c, v, "value");
                    c_ready_success(c, ready);
                } else c_format(c, "      if (%s) {\n", slow);
                c_step_end(c, "XrtTaskResult xrl_ended = ", "xrt_task_pending_step(&cold.step)", site);
                c_step_ended(c, "        ");
                c_text(c, "        value = xrl_ended.value;\n");
                if (!ready) c_text(c, "      }\n");
                c_text(c, "      ");
                c_word_result(c, v, "value");
                c_text(c, "\n");
            }
            c_text(c, "    }\n");
            return;
        }
        c_format(c, indirect ? "      if (XRL_STEP_EXPECT(!%s, 1)) { " : "      if (!%s) { ", slow);
        c_word_result(c, v, "value");
        if (ready) c_ready_success(c, ready);
        else c_format(c, " goto %s%" PRIu32 "; }\n", scalar_done, c->task_pc);
        c_text(c, "      XrtTaskStep child = xrt_task_pending_step(&cold.step);\n");
    } else {
        bool driven = !c->task_live && !forward;
        if (c->task_live || driven) c_text(c, "    { ");
        if (c->task_live) {
            ++c->task_pc;
            c_text(c, "XrtTaskStep child = ");
        } else if (forward) {
            c_text(c, "    return ");
        } else {
            c_text(c, "XrtTaskStep child = ");
        }
        if (entries) c_callable_invocation(c, v, site, true);
        else {
            c_fresh_step_call(c, v->callee);
            c_step_call_arguments(c, v, false);
        }
        if (!c->task_live) {
            if (forward) {
                c_text(c, ");\n");
                return;
            }
            /* The drive's result is read once no failure is pending. */
            c_text(c, ");\n");
            c_step_end(c, "XrtTaskResult xrl_driven = ", "child", site);
            c_step_ended(c, "      ");
            if (nullable_bytes) {
                c_task_nullable_receive(c, "xrl_driven", false, site);
                c_status_leave(c, "      ");
                c_nullable_home_close(c, v->result);
            } else if (owner_kind) {
                c_frame_home_store(c, c->homes->values[v->result].first_owner);
                c_format(c, "xrt_native_task_take_managed(xrl_driven, %s, %u));\n", owner_kind, site);
            } else {
                c_text(c, "    ");
                c_word_result(c, v, "xrl_driven.value");
                c_text(c, "\n");
            }
            c_text(c, "    }\n");
            if (entries) c_format(c, "xrl_called%" PRIu32 ": ;\n", v->result);
            return;
        }
        c_text(c, ");\n");
    }
    c_child_failed(c);
    c_text(c, "      if (child.wait_for) {\n");
    c_spill_step_caller(c, site);
    c_task_save_values(c, site, "previous");
    c_task_park_caller(c);
    c_text(c, compact ? "        out->step = child;\n        out->slow = true;\n        return 0;\n" :
        "        return child;\n");
    c_text(c, "      }\n      dependency = child.result;\n    }\n");
    /* A completed direct call normally carries only a value. Avoid passing
     * the full result to the runtime unless it may propagate a failure. */
    if (!nullable_bytes) {
        char guard[96];
        snprintf(guard, sizeof(guard), "dependency.kind != %s || dependency.failure",
            owner_kind ? owner_kind : "XRT_TASK_VALUE");
        c_result_check(c, "    ", guard, "dependency", site);
    }
    if (nullable_bytes) {
        c_task_nullable_receive(c, "dependency", false, site);
        c_status_leave(c, "      ");
        c_nullable_home_close(c, v->result);
    } else if (owner_kind) {
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_format(c, "xrt_native_task_take_managed(dependency, %s, %u));\n", owner_kind, site);
    }
    c_format(c, "    goto xrl_ready%" PRIu32 ";\n", c->task_pc);
    c_task_restore(c, site);
    if (owner_kind) {
        c->array_frame_block = 0;
        c_values_ensure(c, site);
        if (nullable_bytes) {
            c_task_nullable_receive(c, "dependency", true, site);
            c_status_leave(c, "      ");
            c_nullable_home_close(c, v->result);
        } else {
            c_task_copy_result(c, v->result, owner_kind, site);
        }
    }
    c_format(c, "xrl_ready%" PRIu32 ": ;\n", c->task_pc);
    if (v->result && !owner_kind) {
        c_text(c, "    ");
        c_word_result(c, v, "dependency.value");
        c_text(c, "\n");
    }
    if (entries) c_format(c, "xrl_called%" PRIu32 ": ;\n", v->result);
    else if ((indirect || compact_child) && !ready)
        c_format(c, "%s%" PRIu32 ": ;\n", scalar_done, c->task_pc);
}

/* A function value has a synchronous entry or one that returns a step. */
static void c_task_invoke_value(LirC *c, const XrLirInstructionView *v) {
    if (c->task_live) c->leave_edge = c_failure_status(c);
    const uint32_t site = c_located(&v->source) ? ++c->location_cursor : 0;
    c_text(c, "    if (((const XrlFnEntry *)"); c_value(c, v->operands[0]);
    c_format(c, ".entry)->s%" PRIu32 ") {\n", c_value_type(c, v->operands[0]));
    c_invoke_direct(c, v, site);
    c_text(c, "    }\n");
    c_direct_step_result_call_instruction(c, v, site);
}
