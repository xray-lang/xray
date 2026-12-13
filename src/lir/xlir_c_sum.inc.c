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
 *   reads a field in place, and an owner field read is a borrow. A take moves
 *   a String field's reference into the result's owner slot and empties the
 *   field, so the sum's later release skips it. A callable has a lexical owner,
 *   so construction and projection each retain the environment independently.
 */
static bool c_sum_point(const XrLirInstructionView *v) {
    return v->op == XR_LIR_SUM_NEW || v->op == XR_LIR_SUM_TAG || v->op == XR_LIR_SUM_GET ||
        v->op == XR_LIR_SUM_TAKE || v->op == XR_LIR_SUM_WIDEN;
}
static bool c_sum_location_point(LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_SUM_GET) return v->type == XR_LIR_RUNE || c_callable_type(c,v->type,NULL);
    if (v->op == XR_LIR_SUM_NEW)
        for (uint32_t f = 0; f < v->operand_count; ++f) {
            XrLirType type = c_value_type(c, v->operands[f]);
            if (type == XR_LIR_RUNE || c_callable_type(c,type,NULL)) return true;
        }
    return false;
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
        const XrtValuePlanSpec *shape = operand->type && operand->type <= c->value_types->count ?
            &c->value_types->rows[operand->type - 1].spec : NULL;
        /* Ordinary records use logical owner operations even when every field
         * is plain bytes. The copied row has no physical owner to retire. */
        if (shape && xrt_value_spec_owner_free(shape)) continue;
        if (operand->value_home)
            c_format(c, "      memset((unsigned char *)xrl_payload + %zu, 0, %zu);\n", operand->offset, operand->size);
        else if (operand->owner_count && !operand->parameter && !operand->literal_borrow && operand->first_owner != SIZE_MAX) {
            for (size_t leaf = 0; leaf < operand->owner_count && c_request_poll(c); ++leaf) {
                /* A leaf inside an absent Optional is NULL and owns nothing to
                 * take; every other leaf must hold the owner it moves. */
                if (shape && leaf < shape->owned_count && c_leaf_optional(c, shape, shape->owned_offsets[leaf], 0)) {
                    c_text(c, "      if (*(XrtManagedHeader * const *)((const unsigned char *)&(");
                    c_value(c, v->operands[f]);
                    c_format(c, ") + %zu))\n", shape->owned_offsets[leaf]);
                }
                c_text(c, "        *"); c_frame_owner(c, operand->first_owner + leaf); c_text(c, " = NULL;\n");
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
/* A sum whose owners follow its tag lives in a frame value home, so the
 * field is cleared in place; the result's slot takes the reference without
 * a retain. A failed publication releases the reference it was handed. */
static void c_sum_take(LirC *c, const XrLirInstructionView *v, size_t variant) {
    const XrLirValueHome *sum = &c->homes->values[v->operands[0]], *home = &c->homes->values[v->result];
    if (!sum->value_home || home->owner_count != 1 || home->first_owner == SIZE_MAX || home->value_home ||
        home->parameter || home->borrow_source || home->literal_borrow) {
        c_error(c, XR_LIR_C_INVALID_LIR, "field take lost its sum value home or its result owner slot");
        return;
    }
    if (c->owner_local && c->owner_local[v->result]) {
        c_format(c, "    v%" PRIu32 " = ", v->result);
        c_value(c, v->operands[0]);
        c_format(c, ".payload.variant%zu.f%" PRIu64 ";\n    ", variant, v->bits);
        c_value(c, v->operands[0]);
        c_format(c, ".payload.variant%zu.f%" PRIu64 " = NULL;\n", variant, v->bits);
        return;
    }
    c_values_ensure(c, 0);
    c_text(c, "    { XrtManagedHeader *owner = ");
    c_value(c, v->operands[0]);
    c_format(c, ".payload.variant%zu.f%" PRIu64 ";\n      ", variant, v->bits);
    c_value(c, v->operands[0]);
    c_format(c, ".payload.variant%zu.f%" PRIu64 " = NULL;\n", variant, v->bits);
    c_text(c, "      xrt_managed_home_store("); c_frame_owner(c, home->first_owner); c_text(c, ", owner);\n    }\n");
}
/* Validate full-width lanes before publishing the tag or moving any owner. */
static void c_sum_rune(LirC *c, uint32_t value, uint32_t source, uint32_t status) {
    if (status) c_format(c, "    if (v%" PRIu32 " == XRT_STATUS_OK) v%" PRIu32 " = ", status, status);
    else c_text(c, "    if (");
    c_format(c, "xrt_native_rune_validate(%s, ", c_exec(c));
    c_value(c, value);
    c_format(c, ", UINT32_C(%" PRIu32 "))", source);
    if (status) c_text(c, ";\n");
    else {
        c_text(c, " != XRT_STATUS_OK) {\n");
        c_leave_pending(c, "        ");
        c_text(c, "    }\n");
    }
}

static void c_sum_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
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
    if (v->op == XR_LIR_SUM_GET || v->op == XR_LIR_SUM_TAKE) {
        uint64_t at = v->bits;
        for (size_t variant = 0; variant < spec->sum.variant_count; ++variant) {
            XrtValueSumVariantSpec row = spec->sum.variants[variant];
            if (at < row.field_begin || at >= row.field_begin + row.field_count) continue;
            bool rune = v->op == XR_LIR_SUM_GET && v->type == XR_LIR_RUNE;
            XrLirCallableType signature;
            bool callable = xr_lir_callable_type_view(c->request->module, v->type, &signature) == XR_LIR_OK;
            bool checked_field = rune || callable || xr_lir_invoke_string_array_enum(c->request->module,
                c_value_type(c, v->operands[0]));
            if ((checked_field && spec->sum.tag_size) || spec->json_scalar || xrt_value_plan_scalar_union(spec) ||
                xrt_value_plan_collection_union(spec) ||
                xr_lir_invoke_record_union(c->request->module, c_value_type(c, v->operands[0]))) {
                c_text(c, "    if (");
                c_value(c, v->operands[0]);
                c_format(c, ".tag != UINT%u_C(%zu))", (unsigned)(spec->sum.tag_size * 8), variant);
                c_managed_leave(c, "XRT_MANAGED_ARGUMENT", source);
            }
            if (v->op == XR_LIR_SUM_TAKE) { c_sum_take(c, v, variant); return; }
            if (callable) {
                c_values_replace_begin(c, v->result, source);
                c_text(c, "&(");
                c_value(c, v->operands[0]);
                c_format(c, ".payload.variant%zu.f%" PRIu64 ")", variant, at);
                c_values_replace_end(c, source);
                return;
            }
            c_format(c, "    v%" PRIu32 " = ", v->result);
            c_value(c, v->operands[0]);
            c_format(c, ".payload.variant%zu.f%" PRIu64 ";\n", variant, at);
            if (rune) c_sum_rune(c, v->result, source, 0);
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
    uint32_t status = c_failure_status(c);
    if (status) c_format(c, "    v%" PRIu32 " = XRT_STATUS_OK;\n", status);
    for (uint32_t f = 0; f < v->operand_count && c_request_poll(c); ++f)
        if (c_value_type(c, v->operands[f]) == XR_LIR_RUNE)
            c_sum_rune(c, v->operands[f], source, status);
    if (status) c_format(c, "    if (v%" PRIu32 " == XRT_STATUS_OK) {\n", status);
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
    XrLirCallableType signature;
    if (variant.field_count == 1 &&
        xr_lir_callable_type_view(c->request->module, c_value_type(c, v->operands[0]), &signature) == XR_LIR_OK) {
        c_format(c, "      XrtManagedHeader *lease = input.payload.variant%" PRIu64 ".f%u.owner;\n",
            v->bits, (unsigned)variant.field_begin);
        /* A verified callback has an owner. Retain it before the tag becomes
         * visible. This variant has no other fields to roll back. */
        if (c_value_paranoid()) c_text(c, "      if (!lease) abort();\n");
        c_text(c, "      if (!xrt_managed_retain(lease))");
        c_managed_leave(c, "XRT_MANAGED_REFCOUNT", source);
    }
    c_sum_publish(c, v);
    if (status) c_text(c, "    }\n");
}

/* Operations that may sit between a C-local owner's definition and its
 * release: none of them can fail, suspend or reach the owner's Frame. The
 * scalar ones are the closed set a leaf export admits, without its calls
 * and control transfers. */
static bool c_owner_local_quiet(LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_STRING_LEN || v->op == XR_LIR_STRING_BYTE_LEN) return true;
    if (c_export_instruction(v->op))
        return v->op != XR_LIR_CALL && v->op != XR_LIR_BR && v->op != XR_LIR_CONDBR && v->op != XR_LIR_RET;
    return v->op == XR_LIR_VALUE_DROP && v->operand_count == 1 && c->homes->values[v->operands[0]].value_home;
}
static uint32_t c_owner_local_root(const LirC *c, uint32_t id) {
    return c->aliases && c->aliases[id] ? c->aliases[id] : id;
}
/* A String taken out of a dying sum lives in a C local when the rest of its
 * life is one stretch of its own block: only quiet operations run until its
 * release, and nothing else names it. No failure exit or suspension point
 * can then observe it, so it never needs a Frame slot to be found and
 * released by. */
static bool c_owner_locals(LirC *c) {
    xr_compile_resources_free(c->owner_local); c->owner_local = NULL;
    if (!c->homes || !c->homes->values) return true;
    size_t count = (size_t)c->view.value_count + 1;
    void *uses = NULL, *local = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(uint32_t), &uses)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, count, 1, &local))) {
        xr_compile_resources_free(uses); xr_compile_resources_free(local);
        return false;
    }
    uint32_t *seen = uses;
    for (uint32_t b = 0; b < c->view.block_count && c_request_poll(c); ++b) {
        XrLirBlock block; XrLirBlockView view;
        xr_lir_block_at(c->request->module, c->function, b, &block);
        xr_lir_block_view(c->request->module, block, &view);
        for (uint32_t i = 0; i < view.instruction_count; ++i) {
            XrLirInstructionView v;
            xr_lir_instruction_view(c->request->module, block, i, &v);
            for (uint32_t a = 0; a < v.operand_count; ++a)
                if (v.operands[a] <= c->view.value_count) ++seen[c_owner_local_root(c, v.operands[a])];
            for (uint32_t e = 0; e < v.edge_count; ++e)
                for (uint32_t a = 0; a < v.edges[e].argument_count; ++a)
                    if (v.edges[e].arguments[a] <= c->view.value_count)
                        ++seen[c_owner_local_root(c, v.edges[e].arguments[a])];
        }
    }
    uint8_t *owner = local;
    for (uint32_t b = 0; b < c->view.block_count && c_request_poll(c); ++b) {
        XrLirBlock block; XrLirBlockView view;
        xr_lir_block_at(c->request->module, c->function, b, &block);
        xr_lir_block_view(c->request->module, block, &view);
        for (uint32_t i = 0; i < view.instruction_count; ++i) {
            XrLirInstructionView take;
            xr_lir_instruction_view(c->request->module, block, i, &take);
            if (take.op != XR_LIR_SUM_TAKE) continue;
            uint32_t r = take.result;
            const XrLirValueHome *home = &c->homes->values[r];
            if (home->owner_count != 1 || home->value_home || home->parameter || home->landing ||
                home->borrow_source || home->literal_borrow || c_owner_local_root(c, r) != r ||
                (c->homes->bindings && c->homes->bindings[r].kind != XR_LIR_HOME_BINDING_NONE)) continue;
            uint32_t named = 0;
            bool released = false;
            for (uint32_t j = i + 1; j < view.instruction_count && !released; ++j) {
                XrLirInstructionView v;
                xr_lir_instruction_view(c->request->module, block, j, &v);
                uint32_t here = 0;
                for (uint32_t a = 0; a < v.operand_count; ++a) here += c_owner_local_root(c, v.operands[a]) == r;
                if (v.edge_count || (!c_owner_local_quiet(c, &v) && !(v.op == XR_LIR_STRING_DROP && here == 1)))
                    break;
                named += here;
                released = v.op == XR_LIR_STRING_DROP;
            }
            owner[r] = released && named == seen[r];
        }
    }
    xr_compile_resources_free(uses);
    if (c->status != XR_LIR_C_OK) { xr_compile_resources_free(local); return false; }
    c->owner_local = owner;
    return true;
}
