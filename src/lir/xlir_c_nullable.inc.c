/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_nullable.inc.c - Inline typed presence and payload operations
 */
static bool c_nullable_managed_point(LirC *c, const XrLirInstructionView *v) {
    return v->op == XR_LIR_CHECKED_NULLABLE_I64_UNWRAP || v->op == XR_LIR_HOST_IDENTITY_QUERY ||
        v->op == XR_LIR_HOST_PROCESS_TRY_WAIT ||
        ((v->op == XR_LIR_NULLABLE_NONE || v->op == XR_LIR_NULLABLE_SOME) &&
         xr_lir_boxed_type(c->request->module, v->type));
}
static void c_nullable_instruction(LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_HOST_IDENTITY_QUERY) {
        c->leave_edge = c_failure_status(c);
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_format(c, "    v%" PRIu32 ".tag = xrt_os_identity(UINT32_C(%" PRIu64 "), UINT32_C(%" PRIu32
            "), &v%" PRIu32 ".payload);\n", v->result, v->bits, source, v->result);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_PROCESS_TRY_WAIT) {
        c->leave_edge = c_failure_status(c);
        uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
        c_format(c, "    v%" PRIu32 " = (%s){0};\n", v->result, c_type(c, v->type));
        c_format(c, "    v%" PRIu32 ".tag = xrt_native_process_try_wait(", v->result);
        c_value(c, v->operands[0]);
        c_format(c, ", &v%" PRIu32 ".payload, UINT32_C(%" PRIu32 "));\n", v->result, source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_NULLABLE_NONE || v->op == XR_LIR_NULLABLE_SOME) {
        uint32_t source = c_nullable_managed_point(c, v) && c_located(&v->source) ? ++c->location_cursor : 0;
        const XrLirValueHome *home = c->homes ? &c->homes->values[v->result] : NULL;
        if (home && home->value_home) {
            c_values_ensure(c, source);
            if (v->op == XR_LIR_NULLABLE_NONE) {
                c_value_drop_home(c, home->type, "xrl_payload", home->offset);
            } else {
                c_format(c, "    { const %s input = {.tag=1, .payload=", c_type(c, v->type));
                c_value(c, v->operands[0]);
                c_text(c, "};\n");
                c_value_copy_open(c, home->type);
                c_format(c, "&input, (unsigned char *)xrl_payload + %zu", home->offset);
                c_value_copy_close(c, source);
                c_text(c, "    }\n");
            }
            return;
        }
        if (home && home->owner_count) {
            if (v->op == XR_LIR_NULLABLE_NONE) {
                c_values_replace_begin(c, v->result, source); c_text(c, "NULL"); c_values_replace_end(c, source);
            } else {
                c_format(c, "    { const %s input = {.tag=1, .payload=", c_type(c, v->type));
                c_value(c, v->operands[0]); c_text(c, "};\n");
                c_values_replace_begin(c, v->result, source); c_text(c, "&input"); c_values_replace_end(c, source);
                c_text(c, "    }\n");
            }
            return;
        }
        c_format(c, "    v%" PRIu32 " = (%s){0};\n", v->result, c_type(c, v->type));
        if (v->op == XR_LIR_NULLABLE_SOME) {
            if (v->operand_count) {
                c_format(c, "    v%" PRIu32 ".payload = ", v->result);
                c_value(c, v->operands[0]);
                c_text(c, ";\n");
            }
            c_format(c, "    v%" PRIu32 ".tag = 1;\n", v->result);
        }
        return;
    }
    if (v->op == XR_LIR_NULLABLE_IS_SOME) {
        c_format(c, "    v%" PRIu32 " = ", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ".tag != 0;\n");
        return;
    }
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    /* With a failure edge an absent value records its failure and skips
     * the payload, which exists only on the normal edge. */
    uint32_t status = c_failure_status(c);
    if (status) c_format(c, "    v%" PRIu32 " = 0;\n", status);
    c_text(c, "    { uint8_t xrl_tag = ");
    c_value(c, v->operands[0]);
    if (status)
        c_format(c, ".tag;\n    if (!xrl_tag) { v%" PRIu32 " = (uint8_t)xrt_fail_null_unwrap(xrt_exec_current(), UINT32_C(%"
            PRIu32 ")); goto xrl_unwrap_failed%" PRIu32 "; }\n", status, source, status);
    else {
        c_format(c, ".tag;\n    if (!xrl_tag) { volatile uint8_t xrl_rejected = xrl_tag;\n"
            "        if (!xrl_rejected) { (void)xrt_fail_null_unwrap(%s, UINT32_C(%" PRIu32 "));\n", c_exec(c), source);
        c_leave_pending(c, "            ");
        c_text(c, "        }\n    }\n");
    }
    if (v->type != XR_LIR_UNIT) {
        const XrLirValueHome *home = c->homes ? &c->homes->values[v->result] : NULL;
        if (home && home->value_home) {
            c_values_ensure(c, source);
            c_value_copy_open(c, home->type);
            c_text(c, "&");
            c_value(c, v->operands[0]);
            c_format(c, ".payload, (unsigned char *)xrl_payload + %zu", home->offset);
            c_value_copy_close(c, source);
            c_text(c, "    }\n");
            return;
        }
        bool owned = home && home->owner_count;
        if (owned) { c_values_replace_begin(c, v->result, source); c_text(c, "&"); }
        else c_format(c, "    v%" PRIu32 " = ", v->result);
        c_value(c, v->operands[0]); c_text(c, ".payload");
        if (owned) c_values_replace_end(c, source); else c_text(c, ";\n");
    }
    c_text(c, "    }\n");
}
