/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_sum.inc.c - Tagged sums as ordinary inline C values
 *
 * KEY CONCEPT:
 *   The common receiving plan owns the tag width, the shared payload offset
 *   and each variant's field range. Construction moves owner operands into the
 *   payload and publishes it into the result's frame value home; projection
 *   reads a field in place, and an owner field read is a borrow.
 */
static bool c_sum_point(const XrLirInstructionView *v) {
    return v->op == XR_LIR_SUM_NEW || v->op == XR_LIR_SUM_TAG || v->op == XR_LIR_SUM_GET ||
        v->op == XR_LIR_SUM_WIDEN;
}
static const XrtValuePlanSpec *c_sum_spec(LirC *c, uint32_t value) {
    if (!c->homes || !c->homes->values || !value || value > c->homes->value_count ||
        !c->homes->values[value].type || !c->value_types) return NULL;
    uint32_t type = c->homes->values[value].type;
    if (type > c->value_types->count) return NULL;
    const XrtValuePlanSpec *spec = &c->value_types->rows[type - 1].spec;
    return spec->kind == XRT_VALUE_SUM ? spec : NULL;
}
/* Whether the Header leaf at `offset` lies inside a Nullable payload of this
 * value, where an absent value leaves the leaf NULL. Records and tuples are
 * searched through the field holding the offset; any other value holds its
 * leaves unconditionally. */
static bool c_leaf_optional(LirC *c, const XrtValuePlanSpec *spec, size_t offset, uint32_t depth) {
    if (!spec || depth >= 64) return false;
    if (spec->kind == XRT_VALUE_NULLABLE) return offset >= spec->nullable.payload_offset;
    if (spec->kind != XRT_VALUE_RECORD && spec->kind != XRT_VALUE_TUPLE) return false;
    for (size_t i = 0; i < spec->field_count; ++i) {
        const XrtValueSlotSpec *field = &spec->fields[i];
        size_t row = c_value_type_row(c->value_types, field->type);
        if (row == SIZE_MAX) return false;
        const XrtValuePlanSpec *inner = &c->value_types->rows[row].spec;
        if (offset >= field->offset && offset - field->offset < inner->size)
            return c_leaf_optional(c, inner, offset - field->offset, depth + 1);
    }
    return false;
}
/* The built input leaves through the result. In a frame value home the
 * payload took each owner operand's reference: clear the operand's own home,
 * then publish into the result's empty home. This closes the input's scope. */
static void c_sum_publish(LirC *c, const XrLirInstructionView *v) {
    const XrLirValueHome *home = &c->homes->values[v->result];
    if (!home->value_home) {
        c_format(c, "      v%" PRIu32 " = input;\n    }\n", v->result);
        return;
    }
    for (uint32_t f = 0; f < v->operand_count && c_request_poll(c); ++f) {
        const XrLirValueHome *operand = &c->homes->values[v->operands[f]];
        if (!xr_lir_block_owner_type(c->request->module, c_value_type(c, v->operands[f]))) continue;
        if (operand->value_home)
            c_format(c, "      memset((unsigned char *)xrl_payload + %zu, 0, %zu);\n", operand->offset, operand->size);
        else if (operand->owner_count && !operand->parameter && !operand->literal_borrow && operand->first_owner != SIZE_MAX) {
            const XrtValuePlanSpec *shape = operand->type && operand->type <= c->value_types->count ?
                &c->value_types->rows[operand->type - 1].spec : NULL;
            for (size_t leaf = 0; leaf < operand->owner_count && c_request_poll(c); ++leaf) {
                /* A leaf inside an absent Optional is NULL and owns nothing to
                 * take; every other leaf must hold the owner it moves. */
                if (shape && leaf < shape->owned_count && c_leaf_optional(c, shape, shape->owned_offsets[leaf], 0)) {
                    c_text(c, "      if (*(XrtManagedHeader * const *)((const unsigned char *)&(");
                    c_value(c, v->operands[f]);
                    c_format(c, ") + %zu))\n", shape->owned_offsets[leaf]);
                }
                c_format(c, "      { XrtManagedHeader *moved = NULL; XrtManagedStatus status = xrt_managed_slot_take(xrl_frame, %zu, &moved);\n"
                    "        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, 0); }\n", operand->first_owner + leaf);
            }
        } else {
            c_error(c, XR_LIR_C_INVALID_LIR, "sum payload moved an owner without its own home"); return;
        }
    }
    c_format(c, "      memcpy((unsigned char *)xrl_payload + %zu, &input, sizeof(input));\n    }\n", home->offset);
}
/* A member enters its own variant. A smaller error union switches on its tag
 * and moves the carried member into the variant that the compile-time map
 * names, so execution never consults types. */
static void c_sum_widen(LirC *c, const XrLirInstructionView *v, const XrtValuePlanSpec *spec) {
    const XrLirModule *m = c->request->module;
    XrLirType from = c_value_type(c, v->operands[0]);
    if (c->homes->values[v->result].value_home) c_values_ensure(c, 0);
    c_format(c, "    { %s input;\n      memset(&input, 0, sizeof(input));\n", c_type(c, v->type));
    if (!xr_lir_error_union(m, from)) {
        uint32_t to = 0;
        if (!xr_lir_sum_widen_variant(m, from, v->type, 0, &to) || to >= spec->sum.variant_count) {
            c_error(c, XR_LIR_C_INVALID_LIR, "error widening lost its member variant"); return;
        }
        if (spec->sum.tag_size)
            c_format(c, "      input.tag = UINT%u_C(%" PRIu32 ");\n", (unsigned)(spec->sum.tag_size * 8), to);
        c_format(c, "      input.payload.variant%" PRIu32 ".f%zu = ", to, spec->sum.variants[to].field_begin);
        c_value(c, v->operands[0]);
        c_text(c, ";\n");
    } else {
        const XrtValuePlanSpec *source = c_sum_spec(c, v->operands[0]);
        if (!source || !source->sum.tag_size) {
            c_error(c, XR_LIR_C_INVALID_LIR, "error widening lost its source union"); return;
        }
        c_text(c, "      switch (");
        c_value(c, v->operands[0]);
        c_text(c, ".tag) {\n");
        for (uint32_t s = 0; s < source->sum.variant_count && c_request_poll(c); ++s) {
            uint32_t to = 0;
            if (!xr_lir_sum_widen_variant(m, from, v->type, s, &to) || to >= spec->sum.variant_count) {
                c_error(c, XR_LIR_C_INVALID_LIR, "error widening lost a source variant"); return;
            }
            c_format(c, "      case %" PRIu32 ": input.tag = UINT%u_C(%" PRIu32 "); input.payload.variant%" PRIu32 ".f%zu = ",
                s, (unsigned)(spec->sum.tag_size * 8), to, to, spec->sum.variants[to].field_begin);
            c_value(c, v->operands[0]);
            c_format(c, ".payload.variant%" PRIu32 ".f%zu; break;\n", s, source->sum.variants[s].field_begin);
        }
        c_text(c, "      default: break;\n      }\n");
    }
    c_sum_publish(c, v);
}
static void c_sum_instruction(LirC *c, const XrLirInstructionView *v) {
    uint32_t subject = v->op == XR_LIR_SUM_NEW || v->op == XR_LIR_SUM_WIDEN ? v->result : v->operands[0];
    const XrtValuePlanSpec *spec = c_sum_spec(c, subject);
    if (!spec) {
        c_error(c, XR_LIR_C_INVALID_LIR, "tagged sum operation lost its receiving plan");
        return;
    }
    if (v->op == XR_LIR_SUM_WIDEN) {
        c_sum_widen(c, v, spec);
        return;
    }
    if (v->op == XR_LIR_SUM_TAG) {
        if (!spec->sum.tag_size) c_format(c, "    v%" PRIu32 " = INT64_C(0);\n", v->result);
        else {
            c_format(c, "    v%" PRIu32 " = (int64_t)", v->result);
            c_value(c, v->operands[0]);
            c_text(c, ".tag;\n");
        }
        return;
    }
    if (v->op == XR_LIR_SUM_GET) {
        uint64_t at = v->bits;
        for (size_t variant = 0; variant < spec->sum.variant_count; ++variant) {
            XrtValueSumVariantSpec row = spec->sum.variants[variant];
            if (at < row.field_begin || at >= row.field_begin + row.field_count) continue;
            c_format(c, "    v%" PRIu32 " = ", v->result);
            c_value(c, v->operands[0]);
            c_format(c, ".payload.variant%zu.f%" PRIu64 ";\n", variant, at);
            return;
        }
        c_error(c, XR_LIR_C_INVALID_LIR, "tagged sum projection lost its variant field");
        return;
    }
    if (v->bits >= spec->sum.variant_count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "tagged sum construction lost its variant");
        return;
    }
    XrtValueSumVariantSpec variant = spec->sum.variants[v->bits];
    if (variant.field_count != v->operand_count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "tagged sum construction lost its payload fields");
        return;
    }
    if (c->homes->values[v->result].value_home) c_values_ensure(c, 0);
    c_format(c, "    { const %s input = {", c_type(c, v->type));
    bool wrote = false;
    if (spec->sum.tag_size) {
        c_format(c, ".tag = UINT%u_C(%" PRIu64 ")", (unsigned)(spec->sum.tag_size * 8), v->bits);
        wrote = true;
    }
    if (variant.field_count) {
        if (wrote) c_text(c, ", ");
        c_format(c, ".payload = {.variant%" PRIu64 " = {", v->bits);
        for (uint32_t f = 0; f < v->operand_count && c_request_poll(c); ++f) {
            if (f) c_text(c, ", ");
            c_value(c, v->operands[f]);
        }
        c_text(c, "}}");
        wrote = true;
    }
    if (!wrote) c_text(c, "0");
    c_text(c, "};\n");
    c_sum_publish(c, v);
}
