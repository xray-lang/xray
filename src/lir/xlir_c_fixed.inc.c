/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_fixed.inc.c - Exact fixed aggregates with ordinary C value transport
 *
 * KEY CONCEPT:
 *   Each physical type has one struct definition. Calls, returns and selected
 *   edges copy that value. Reads and writes check bounds before computing
 *   any offset, and owned records use the same copy rules as record fields.
 */
static const char *c_type(const LirC *c, XrLirType type) {
    if (type < XR_LIR_TYPE_COUNT) return c_builtin_type(type);
    if (xr_lir_inline_ref_payload(c->request->module, type)) return "void *";
    if (xr_lir_value_ref_payload(c->request->module, type)) return "XrtPlace";
    uint32_t index = type - XR_LIR_TYPE_COUNT;
    return index < c->constructed_count ? c->constructed_types[index].name : NULL;
}

static void c_prepare_types(LirC *c) {
    const XrLirModule *module = c->request->module;
    if (!xr_lir_module_is_readable(module)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "C emission requires a finished physical type pool");
        return;
    }
    uint32_t count = xr_lir_constructed_type_count(module);
    if (!count) return;
    if (sizeof(*c->constructed_types) > SIZE_MAX / count) {
        c_error(c, XR_LIR_C_OVERFLOW, "C physical type inventory exceeds machine capacity");
        return;
    }
    void *memory = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources,
        count, sizeof(*c->constructed_types), &memory))) return;
    c->constructed_types = memory;
    c->constructed_count = count;
    for (uint32_t n = 0; n < count && c_request_poll(c); ++n) {
        XrLirType type = XR_LIR_TYPE_COUNT + n;
        LirCConstructedType *owned = &c->constructed_types[n];
        owned->pod_index = UINT32_MAX;
        if (xr_lir_type_view(module, type, &owned->shape) != XR_LIR_OK) {
            c_error(c, XR_LIR_C_INVALID_LIR, "constructed type has no receiving shape");
            return;
        }
        /* Names admit the selected closure before its receiving projection.
         * The common producer alone supplies every emitted physical layout. */
        snprintf(owned->name, sizeof(owned->name), "XrlType_%" PRIu32, type);
    }
}

static void c_constructed_types(LirC *c) {
    c_values_emit_types(c);
}

/* The sealed plan gives an array of rows one field per element. Address
 * the bytes of the whole object, never index across distinct C members. */
static void c_fixed_record_element(LirC *c, const XrLirInstructionView *v,
    XrLirType element, bool lent, uint32_t source) {
    if (v->op == XR_LIR_FIXED_ARRAY_GET) {
        c_format(c, "    %s input;\n    memcpy(&input, (const unsigned char *)", c_type(c, element));
        if (!lent) c_text(c, "&");
        c_value(c, v->operands[0]);
        c_text(c, " + (size_t)xrl_index * sizeof(input), sizeof(input));\n");
    } else if (lent) {
        c_text(c, "    unsigned char *xrl_field = (unsigned char *)");
        c_value(c, v->operands[0]);
        c_format(c, " + (size_t)xrl_index * sizeof(%s);\n", c_type(c, element));
        c_record_store(c, element, v->operands[2], source);
        return;
    } else {
        /* Both inputs are borrowed. The overwritten snapshot field has
         * no owner to retire until the complete result is published. */
        c_format(c, "    %s input = ", c_type(c, v->type));
        c_value(c, v->operands[0]);
        c_format(c, ";\n    const %s xrl_element = ", c_type(c, element));
        c_value(c, v->operands[2]);
        c_text(c, ";\n    memcpy((unsigned char *)&input + (size_t)xrl_index * sizeof(xrl_element), "
            "&xrl_element, sizeof(xrl_element));\n");
    }
    c_record_publish(c, v->result, source);
}

static void c_fixed_instruction(LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_FIXED_ARRAY_NEW) {
        c_format(c, "    v%" PRIu32 " = (%s){{", v->result, c_type(c, v->type));
        for (uint32_t n = 0; n < v->operand_count && c_request_poll(c); ++n) {
            if (n) c_text(c, ", ");
            c_value(c, v->operands[n]);
        }
        c_text(c, "}};\n");
        return;
    }
    XrLirType type = c_value_type(c, v->operands[0]), lent = xr_lir_inline_ref_payload(c->request->module, type);
    if (lent) type = lent;
    const LirCConstructedType *fixed = &c->constructed_types[type - XR_LIR_TYPE_COUNT];
    uint32_t source = c_located(&v->source) ? ++c->location_cursor : 0;
    c_text(c, "    {\n    int64_t xrl_index = ");
    c_value(c, v->operands[1]);
    /* A proven constant failure must not let the host discard later
     * guest blocks. Keep the volatile capture on the rejected path. */
    c_format(c, ";\n    if ((uint64_t)xrl_index >= UINT64_C(%" PRIu32 ")) {\n"
        "        volatile int64_t xrl_guard = xrl_index;\n        xrl_index = xrl_guard;\n    }\n"
        "    if ((uint64_t)xrl_index >= UINT64_C(%" PRIu32 ")) {\n",
        fixed->shape.count, fixed->shape.count);
    c_format(c, "        xrt_fatal_index(%s, UINT32_C(%" PRIu32 "), xrl_index, UINT64_C(%" PRIu32 "));\n",
        c_exec(c), source, fixed->shape.count);
    c_text(c, "    }\n");
    if (xr_lir_fixed_record_array(c->request->module, type)) {
        c_fixed_record_element(c, v, fixed->shape.element, lent != 0, source);
        c_text(c, "    }\n");
        return;
    }
    if (lent) {
        const char *element = c_type(c, fixed->shape.element);
        const bool update = v->op == XR_LIR_FIXED_ARRAY_UPDATE;
        if (update) {
            c_format(c, "    const %s xrl_element = ", element); c_value(c, v->operands[2]); c_text(c, ";\n");
        }
        c_text(c, update ? "    memcpy((unsigned char *)" : "    memcpy(&");
        c_value(c, update ? v->operands[0] : v->result);
        c_format(c, update ? " + (size_t)xrl_index * sizeof(%s), &" : ", (const unsigned char *)", element);
        if (update) c_text(c, "xrl_element"); else c_value(c, v->operands[0]);
        if (!update) c_format(c, " + (size_t)xrl_index * sizeof(%s)", element);
        c_format(c, ", sizeof(%s));\n    }\n", element);
        return;
    }
    c_format(c, "    v%" PRIu32 " = ", v->result);
    c_value(c, v->operands[0]);
    if (v->op == XR_LIR_FIXED_ARRAY_UPDATE) {
        c_format(c, ";\n    v%" PRIu32 ".bytes[xrl_index] = ", v->result);
        c_value(c, v->operands[2]);
    } else c_text(c, ".bytes[xrl_index]");
    c_text(c, ";\n    }\n");
}
