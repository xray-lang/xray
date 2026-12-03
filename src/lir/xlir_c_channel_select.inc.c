/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Each watch resumes the original selection, including its first deadline.
 * A fresh wait after a losing wake reuses the same continuation frame.
 */
static void c_channel_select_instruction(LirC *c, const XrLirInstructionView *v, uint32_t site) {
    uint32_t arms = v->operand_count - (v->bits == XR_LIR_SELECT_AFTER);
    ++c->task_pc;
    bool heap_arms = arms > 8;
    if (heap_arms)
        c_text(c, "    { XrtChannelI64SelectArm *arms;\n");
    else
        c_format(c, "    { XrtChannelI64SelectArm arms[%" PRIu32 "];\n", arms);
    c_text(c, "      XrtChannelI64Select pending; XrtChannelI64SelectResult answer;\n"
        "      pending = (XrtChannelI64Select){0};\n");
    if (heap_arms)
        c_format(c, "      arms = xrt_native_channel_i64_select_arms_new(%" PRIu32 ", %" PRIu32 ");\n", arms, site);
    for (uint32_t a = 0; a < arms && c_request_poll(c); ++a) {
        uint32_t operand = v->operands[a];
        XrLirChannelArm kind = xr_lir_channel_select_arm(c->request->module, c_value_type(c, operand));
        c_format(c, "      arms[%" PRIu32 "] = (XrtChannelI64SelectArm){%s, ", a,
            kind == XR_LIR_SELECT_RECEIVE ? "XRT_SELECT_I64_RECEIVE" :
            kind == XR_LIR_SELECT_SEND ? "XRT_SELECT_I64_SEND" : "XRT_SELECT_I64_CLOSED");
        c_value(c, operand);
        if (kind != XR_LIR_SELECT_RECEIVE) c_text(c, ".f0");
        c_text(c, ", ");
        if (kind == XR_LIR_SELECT_SEND) { c_value(c, operand); c_text(c, ".f1"); }
        else c_text(c, "0");
        c_text(c, "};\n");
    }
    c_format(c, "      answer = xrt_native_channel_i64_select_%s(arms, %" PRIu32 ", %s, ",
        heap_arms ? "begin_owned" : "begin", arms,
        v->bits == XR_LIR_SELECT_AFTER ? "XRT_SELECT_I64_AFTER" :
        v->bits == XR_LIR_SELECT_DEFAULT ? "XRT_SELECT_I64_DEFAULT" : "XRT_SELECT_I64_WAIT");
    if (v->bits == XR_LIR_SELECT_AFTER) c_value(c, v->operands[arms]);
    else c_text(c, "0");
    c_format(c, ", &pending, %" PRIu32 ");\n      if (!pending.ready) goto xrl_select_ready%" PRIu32 ";\n"
        "      if (!frame) frame = xrt_native_channel_i64_select_spill(sizeof(*frame), &pending, %" PRIu32 ");\n"
        "      frame->selection = pending;\nxrl_select_park%" PRIu32 ": ;\n", site, c->task_pc, site, c->task_pc);
    c_task_save(c, site);
    c_format(c, "      return (XrtTaskStep){.wait_for=frame->selection.ready, .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 ", .cancel_masked=xrt_native_task_cancel_masked()};\n",
        c->view.parameter_count ? "xrl_restore" : "xrl_f", c->function.id, c->function.id);
    c_task_restore(c, site);
    c_format(c, "      answer = xrt_native_channel_i64_select_resume(&frame->selection, %" PRIu32 ");\n"
        "      if (frame->selection.ready) goto xrl_select_park%" PRIu32 ";\nxrl_select_ready%" PRIu32 ": ;\n"
        "      v%" PRIu32 " = (%s){0};\n      v%" PRIu32 ".f0 = answer.arm;\n", site, c->task_pc,
        c->task_pc, v->result, c_type(c, v->type), v->result);
    for (uint32_t a = 0; a < arms && c_request_poll(c); ++a) {
        if (c_value_type(c, v->operands[a]) == XR_LIR_RECEIVER_I64)
            c_format(c, "      if (answer.received && answer.arm == %" PRIu32 ") { v%" PRIu32 ".f%" PRIu32
                ".tag = 1; v%" PRIu32 ".f%" PRIu32 ".payload = answer.value; }\n", a, v->result, a + 1, v->result, a + 1);
    }
    c_text(c, "    }\n");
}
