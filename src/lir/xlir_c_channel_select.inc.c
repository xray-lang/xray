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
    bool managed = c->homes && c->homes->values[v->result].owner_count;
    if (managed) c_values_ensure(c, site);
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
        bool text = kind >= XR_LIR_SELECT_STRING_RECEIVE;
        bool receive = kind == XR_LIR_SELECT_RECEIVE || kind == XR_LIR_SELECT_STRING_RECEIVE;
        bool send = kind == XR_LIR_SELECT_SEND || kind == XR_LIR_SELECT_STRING_SEND;
        c_format(c, "      arms[%" PRIu32 "] = (XrtChannelI64SelectArm){.kind=XRT_SELECT_%s_%s, .endpoint=", a,
            text ? "STRING" : "I64", receive ? "RECEIVE" : send ? "SEND" : "CLOSED");
        c_value(c, operand);
        if (!receive) c_text(c, ".f0");
        if (send) {
            c_text(c, text ? ", .text=" : ", .value=");
            c_value(c, operand);
            c_text(c, ".f1");
        }
        c_text(c, "};\n");
    }
    /* A select with a failure edge reads its failure from the status. */
    c->leave_edge = c_failure_status(c);
    bool status = c->leave_edge != 0;
    c_format(c, "      answer = xrt_native_channel_i64_select_%s%s(arms, %" PRIu32 ", %s, ",
        heap_arms ? "begin_owned" : "begin", status ? "_status" : "", arms,
        v->bits == XR_LIR_SELECT_AFTER ? "XRT_SELECT_I64_AFTER" :
        v->bits == XR_LIR_SELECT_DEFAULT ? "XRT_SELECT_I64_DEFAULT" : "XRT_SELECT_I64_WAIT");
    if (v->bits == XR_LIR_SELECT_AFTER) c_value(c, v->operands[arms]);
    else c_text(c, "0");
    c_format(c, ", &pending, %" PRIu32 ");\n", site);
    if (status) c_status_leave(c, "      ");
    c_format(c, "      if (!pending.ready) goto xrl_select_ready%" PRIu32 ";\n"
        "      if (!frame) frame = xrt_native_channel_i64_select_spill(sizeof(*frame), &pending, %" PRIu32 ");\n"
        "      frame->selection = pending;\nxrl_select_park%" PRIu32 ": ;\n", c->task_pc, site, c->task_pc);
    if (managed) c_task_save_frame(c, site);
    else c_task_save(c, site);
    c_format(c, "      return (XrtTaskStep){.wait_for=frame->selection.ready, .resume=%s%" PRIu32
        ", .frame=frame, .drop_frame=xrl_task_drop%" PRIu32 ", .cancel_masked=xrt_native_task_cancel_masked(),"
        " .wait_source=%" PRIu32 "};\n", c->view.parameter_count ? "xrl_restore" : "xrl_f", c->function.id,
        c->function.id, site);
    if (managed) c_task_restore_frame(c, site);
    else c_task_restore(c, site);
    c_format(c, "      answer = xrt_native_channel_i64_select_resume(&frame->selection, %" PRIu32 ");\n", site);
    c_status_leave(c, "      ");
    c_format(c, "      if (frame->selection.ready) goto xrl_select_park%" PRIu32 ";\nxrl_select_ready%" PRIu32 ": ;\n"
        "      ", c->task_pc, c->task_pc);
    c_value(c, v->result);
    c_format(c, " = (%s){0};\n      ", c_type(c, v->type)); c_value(c, v->result);
    c_text(c, ".f0 = answer.arm;\n");
    for (uint32_t a = 0; a < arms && c_request_poll(c); ++a) {
        XrLirType receiver = c_value_type(c, v->operands[a]);
        if (receiver != XR_LIR_RECEIVER_I64 && receiver != XR_LIR_RECEIVER_STRING) continue;
        c_format(c, "      if (answer.received && answer.arm == %" PRIu32 ") { ", a);
        c_value(c, v->result); c_format(c, ".f%" PRIu32 ".tag = 1; ", a + 1);
        c_value(c, v->result); c_format(c, ".f%" PRIu32 ".payload = answer.%s; }\n", a + 1,
            receiver == XR_LIR_RECEIVER_STRING ? "text" : "value");
    }
    c_text(c, "    }\n");
}
