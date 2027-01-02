/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_part.inc.c - Parts of values as pointers to where they lie
 *
 * KEY CONCEPT:
 *   A part is a C local that points into the value it is a part of. Its
 *   readers name what the pointer names, so they read fields, tags and items
 *   with the same expressions as they do from a value of their own. Forming a
 *   part makes the checks that copying it made, at the same place. A fixed
 *   part of a handful of words is a copy of them: nothing can change the field.
 */
static bool c_part(const LirC *c, uint32_t id) {
    const XrLirInstructionView *v =
        xr_lir_internal_value_definition(&c->request->module->functions[c->function.id - 1], id);
    return v && v->op == XR_LIR_PART && xr_lir_internal_part_inline(c->request->module, v->type);
}
static void c_part_admit(LirC *c, const XrLirInstructionView *v) {
    const XrLirType whole = c_value_type(c, v->operands[0]);
    c->runtime = true;
    c->state |= whole == XR_LIR_STATE_REF;
    c->sum_projection |= v->bits && c_sum_spec(c, v->operands[0]);
    if (!c_located(&v->source)) return;
    if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
    else ++c->location_count;
}
static void c_part_open(LirC *c, const XrLirInstructionView *v) {
    c_format(c, "    v%" PRIu32 " = (const %s *)", v->result, c_type(c, v->type));
}
static void c_part_field(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const uint32_t whole = v->operands[0];
    if (xr_lir_field_host(c->request->module, c_value_type(c, whole))) {
        XrLirInstructionView field = *v;
        --field.bits;
        if (c_part(c, v->result)) c_part_open(c, v);
        else c_format(c, "    v%" PRIu32 " = *(%s const *)", v->result, c_type(c, v->type));
        c_text(c, "(const void *)(");
        c_field_address(c, &field);
        c_text(c, ");\n");
        return;
    }
    const XrtValuePlanSpec *spec = c_sum_spec(c, whole);
    size_t variant = 0;
    if (spec) {
        variant = c_sum_variant(spec, v->bits - 1);
        if (variant == spec->sum.variant_count) {
            c_error(c, XR_LIR_C_INVALID_LIR, "tagged sum projection lost its variant field");
            return;
        }
        c_sum_check(c, v, spec, variant, source);
    }
    c_part_open(c, v);
    c_text(c, "&");
    c_value(c, whole);
    if (spec) c_format(c, ".payload.variant%zu", variant);
    c_format(c, ".f%" PRIu64 ";\n", v->bits - 1);
}
static void c_part_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const uint32_t whole = v->operands[0];
    const XrLirType type = c_value_type(c, whole);
    if (v->bits) { c_part_field(c, v, source); return; }
    if (v->operand_count == 2) {
        XrtValuePlanSpec rows = {0};
        if (c_value_array_rows(c, c->homes->values[whole].type, &rows)) {
            c_array_index(c, whole, v->operands[1], source);
            c_part_open(c, v);
            c_format(c, "(const void *)(xrt_array_elements(array) + (size_t)index * %zu);\n    }\n", rows.size);
            return;
        }
        c_part_open(c, v);
        c_text(c, "xrt_native_array_inline_at(");
        c_value(c, whole);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), ", c->homes->values[whole].type);
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        return;
    }
    if (type == XR_LIR_STATE_REF) {
        c_state_check_access(c, whole, source);
        c_part_open(c, v);
        c_format(c, "(const void *)xrl_access%" PRIu32 ".payload;\n", whole);
        return;
    }
    if (xr_lir_inline_ref_payload(c->request->module, type)) {
        c_part_open(c, v);
        c_value(c, whole);
        c_text(c, ";\n");
        return;
    }
    c_nullable_check(c, whole, source);
    c_part_open(c, v);
    c_text(c, "&");
    c_value(c, whole);
    c_text(c, ".payload;\n");
}
