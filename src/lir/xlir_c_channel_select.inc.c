/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Each watch resumes the original selection, including its first deadline.
 * A fresh wait after a losing wake reuses the same continuation frame.
 */
static void c_channel_select_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    const uint32_t arms = c_select_arms(v);
    ++c->task_pc;
    bool managed = c->homes && c->homes->values[v->result].owner_count;
    if (managed) c_values_ensure_block(c, site);
    const bool heap_arms = arms > C_SELECT_ARMS;
    const char *slots = heap_arms ? "arms" : "xrl_select_arms";
    c_format(c, "    { %sxrl_select_pending = (XrtChannelI64Select){0};\n",
        heap_arms ? "XrtChannelI64SelectArm *arms; " : "");
    if (heap_arms) {
        c_format(c, "      arms = xrt_native_channel_i64_select_arms_new(%" PRIu32 ", %" PRIu32 ");\n", arms, site);
        c_status_leave(c, "      ");
    }
    for (uint32_t a = 0; a < arms && c_request_poll(c); ++a) {
        uint32_t operand = v->operands[a];
        const XrLirSelectArm arm = xr_lir_channel_select_arm(c->request->module, c_value_type(c, operand));
        const bool scalar = xr_lir_channel_scalar(arm.message);
        c_format(c, "      %s[%" PRIu32 "] = (XrtChannelI64SelectArm){.kind=XRT_SELECT_%s_%s, .endpoint=", slots, a,
            scalar ? "I64" : "OWNER", arm.kind == XR_LIR_SELECT_RECEIVE ? "RECEIVE" :
            arm.kind == XR_LIR_SELECT_SEND ? "SEND" : "CLOSED");
        c_value(c, operand);
        if (arm.kind != XR_LIR_SELECT_RECEIVE) c_text(c, ".f0");
        if (arm.kind == XR_LIR_SELECT_SEND) {
            c_text(c, scalar ? ", .value=" : ", .owner=");
            if (scalar) c_word_open(c, arm.message);
            c_value(c, operand);
            c_text(c, scalar ? ".f1)" : ".f1");
        }
        c_text(c, "};\n");
    }
    c_format(c, "      xrl_select_answer = xrt_native_channel_i64_select_%s_status(%s, %" PRIu32 ", %s, ",
        heap_arms ? "begin_owned" : "begin", slots, arms,
        v->bits == XR_LIR_SELECT_AFTER ? "XRT_SELECT_I64_AFTER" :
        v->bits == XR_LIR_SELECT_DEFAULT ? "XRT_SELECT_I64_DEFAULT" : "XRT_SELECT_I64_WAIT");
    if (v->bits == XR_LIR_SELECT_AFTER) c_value(c, v->operands[arms]);
    else c_text(c, "0");
    c_format(c, ", &xrl_select_pending, %" PRIu32 ");\n", site);
    c_status_leave(c, "      ");
    c_format(c, "      if (!xrl_select_pending.ready) goto xrl_select_ready%" PRIu32 ";\n"
        "      if (!frame) { frame = xrt_native_channel_i64_select_spill(sizeof(*frame), &xrl_select_pending, %" PRIu32 ");\n",
        c->task_pc, site);
    c_status_leave(c, "        ");
    c_format(c, "      }\n      frame->selection = xrl_select_pending;\nxrl_select_park%" PRIu32 ": ;\n", c->task_pc);
    if (managed) c_task_save_frame(c, site);
    else c_task_save(c, site);
    c_task_park(c, "      ", "xrt_native_task_cancel_masked()");
    c_format(c, ".wait_for=frame->selection.ready, .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 ", .wait_source=%" PRIu32 "};\n", c_step_resume_symbol(c), c->function.id,
        c->function.id, site);
    c_task_restore_wait(c, site, managed, "xrt_native_channel_i64_select_drop(&frame->selection);");
    c_format(c, "      xrl_select_answer = xrt_native_channel_i64_select_resume(&frame->selection, %" PRIu32 ");\n", site);
    c_status_leave(c, "      ");
    c_format(c, "      if (frame->selection.ready) goto xrl_select_park%" PRIu32 ";\nxrl_select_ready%" PRIu32 ": ;\n"
        "      ", c->task_pc, c->task_pc);
    c_value(c, v->result);
    c_format(c, " = (%s){0};\n      ", c_type(c, v->type)); c_value(c, v->result);
    c_text(c, ".f0 = xrl_select_answer.arm;\n");
    for (uint32_t a = 0; a < arms && c_request_poll(c); ++a) {
        const XrLirSelectArm arm = xr_lir_channel_select_arm(c->request->module, c_value_type(c, v->operands[a]));
        if (arm.kind != XR_LIR_SELECT_RECEIVE) continue;
        c_format(c, "      if (xrl_select_answer.received && xrl_select_answer.arm == %" PRIu32 ") { ", a);
        c_value(c, v->result); c_format(c, ".f%" PRIu32 ".tag = 1; ", a + 1);
        c_value(c, v->result); c_format(c, ".f%" PRIu32 ".payload = ", a + 1);
        if (xr_lir_channel_scalar(arm.message)) c_from_word(c, arm.message, "xrl_select_answer.value");
        else c_text(c, "xrl_select_answer.owner");
        c_text(c, "; }\n");
    }
    c_text(c, "    }\n");
}
