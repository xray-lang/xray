/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_map.inc.c - Fixed String/I64 Map receivers over common owner homes
 *
 * KEY CONCEPT:
 *   Actual bindings supply Places; snapshots and results use stable frame
 *   owners. GET transports its scalar presence through the ordinary POD type.
 */
static void c_path(LirC *, const XrLirSource *);
static bool c_map_literal_view(LirC *c, uint64_t ordinal, XrLirMapLiteral *literal) {
    if (!ordinal || ordinal > UINT32_MAX || ordinal > xr_lir_map_literal_count(c->request->module) ||
        xr_lir_map_literal_view(c->request->module, (uint32_t)ordinal, literal) != XR_LIR_OK ||
        (literal->path_length != 0) != (literal->path != NULL) ||
        (literal->count != 0) != (literal->items != NULL) || literal->count > 65536) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Map literal lost its exact module provenance ordinal"); return false;
    }
    return true;
}
static bool c_map_literal_admit(LirC *c, const XrLirInstructionView *v) {
    XrLirMapLiteral literal = {0};
    XrLirType element = xr_lir_map_value_type(c->request->module, v->type);
    if (!element || !v->result || (v->operand_count && !v->operands) ||
        !c_map_literal_view(c, v->bits, &literal)) {
        if (c->status == XR_LIR_C_OK) c_error(c, XR_LIR_C_INVALID_LIR, "Map literal requires its fixed Map result");
        return false;
    }
    uint32_t operand = 0;
    for (uint32_t n = 0; n < literal.count && c_request_poll(c); ++n) {
        XrLirMapLiteralOrigin origin = literal.items[n];
        uint32_t width = origin.kind ? 1u : 2u;
        XrLirType key_type = origin.kind ? v->type : XR_LIR_STRING;
        if (origin.kind > 1 || !origin.line || !origin.column || operand > v->operand_count ||
            width > v->operand_count - operand ||
            c_value_type(c, v->operands[operand]) != key_type ||
            (!origin.kind && c_value_type(c, v->operands[operand + 1]) != element)) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Map literal inputs differ from their fixed provenance rows"); return false;
        }
        operand += width;
    }
    if (!c_request_poll(c)) return false;
    if (operand != v->operand_count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Map literal operand span has unmatched values"); return false;
    }
    if (!c->used_map_literals) {
        void *used = NULL;
        if (!c_resource(c, xr_compile_resources_calloc(c->request->resources,
            xr_lir_map_literal_count(c->request->module), 1, &used))) return false;
        c->used_map_literals = used;
    }
    c->used_map_literals[(uint32_t)v->bits - 1] = 1;
    return true;
}
static void c_map_literals(LirC *c) {
    if (!c->used_map_literals) return;
    uint32_t count = xr_lir_map_literal_count(c->request->module);
    for (uint32_t index = 0; index < count && c_request_poll(c); ++index) {
        if (!c->used_map_literals[index]) continue;
        uint32_t ordinal = index + 1;
        XrLirMapLiteral literal = {0};
        if (!c_map_literal_view(c, ordinal, &literal)) return;
        if (literal.count) {
            c_format(c, "static const XrtMapLiteralOrigin xrl_map_items_%" PRIu32 "[] = {", ordinal);
            for (uint32_t n = 0; n < literal.count && c_request_poll(c); ++n) {
                XrLirMapLiteralOrigin origin = literal.items[n];
                c_format(c, "%s{UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")}",
                    n ? ", " : "", origin.kind, origin.line, origin.column);
            }
            c_text(c, "};\n");
        }
        c_format(c, "static const XrtMapLiteral xrl_map_literal_%" PRIu32 " = {", ordinal);
        if (literal.path_length) c_path(c, &(XrLirSource){.path=literal.path, .path_length=literal.path_length});
        else c_text(c, "NULL");
        c_format(c, ", (size_t)UINT32_C(%" PRIu32 "), ", literal.path_length);
        if (literal.count) c_format(c, "xrl_map_items_%" PRIu32, ordinal); else c_text(c, "NULL");
        c_format(c, ", (size_t)UINT32_C(%" PRIu32 ")};\n", literal.count);
    }
}
static uint32_t c_map_role(LirC *c, const XrLirInstructionView *v);
/* The loop read ordinal + 1 of an i64 Map index whose first result is kept. */
static uint32_t c_kept_map_read(LirC *c, const XrLirInstructionView *v) {
    if (!c->loop_reads.count || v->op != XR_LIR_CALL_INTRINSIC || c_map_role(c, v) != XR_LIR_MAP_OP_INDEX) return 0;
    uint32_t read = xr_lir_loop_read(&c->loop_reads, c->block, c->instruction - 1);
    return read && c->loop_reads.kind[read - 1] == XR_LIR_LOOP_READ_MAP_INDEX ? read : 0;
}
static uint32_t c_map_role(LirC *c, const XrLirInstructionView *v) {
    XrLirIntrinsic entry;
    return v->op == XR_LIR_CALL_INTRINSIC &&
        xr_lir_intrinsic_view(c->request->module, v->intrinsic, &entry) == XR_LIR_OK &&
        xr_lir_map_intrinsic_valid(c->request->module, &entry) ? entry.operation : 0;
}
static bool c_map_point(LirC *c, const XrLirInstructionView *v) {
    return c_map_role(c, v) || v->op == XR_LIR_MAP_LITERAL_NEW || v->op == XR_LIR_MAP_RETAIN || v->op == XR_LIR_MAP_BORROW ||
        v->op == XR_LIR_MAP_REF_READ || v->op == XR_LIR_MAP_REF_WRITE ||
        (v->op == XR_LIR_CELL_NEW && xr_lir_map_local_cell(c->request->module, v->type)) ||
        (v->op == XR_LIR_CELL_READ && (v->type == XR_LIR_MAP_STRING_I64 || v->type == XR_LIR_MAP_STRING_STRING ||
            v->type == XR_LIR_MAP_STRING_BOOL || v->type == XR_LIR_MAP_STRING_F64 ||
            xr_lir_json_map_element(c->request->module, v->type) ||
            xr_lir_record_map_element(c->request->module, v->type))) ||
        (v->op == XR_LIR_CELL_WRITE && xr_lir_map_local_cell(c->request->module, c_value_type(c, v->operands[0])));
}
static void c_map_call(LirC *c, const XrLirInstructionView *v, uint32_t role, uint32_t source) {
    if (role == XR_LIR_MAP_OP_NEW && xr_lir_json_map_element(c->request->module,v->type)) {
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_values_ensure(c,source);
        c_format(c, "    xrt_native_map_json_literal_create(xrl_frame, %zu, &xrl_value_image, UINT32_C(%" PRIu32
            "), &(const XrtMapLiteral){0}, NULL, UINT32_C(%" PRIu32 "));\n",
            home->temporary_first_owner, home->type, source);
        c_values_publish_leaf(c,v->result,source);
        return;
    }
    if (role == XR_LIR_MAP_OP_NEW && (v->type == XR_LIR_MAP_STRING_STRING || v->type == XR_LIR_MAP_STRING_BOOL ||
        v->type == XR_LIR_MAP_STRING_F64)) {
        c_values_ensure(c, source);
        const char *family = v->type == XR_LIR_MAP_STRING_BOOL ? "bool" : v->type == XR_LIR_MAP_STRING_F64 ? "f64" : "string";
        c_format(c, "    xrt_native_map_%s_from_arrays(xrl_frame, %zu, ",
            family, c->homes->values[v->result].temporary_first_owner);
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_values_publish_leaf(c, v->result, source);
        return;
    }
    if (role == XR_LIR_MAP_OP_NEW) {
        c_values_ensure(c, source);
        c_format(c, "    xrt_native_map_create(xrl_frame, %zu, &(XrtMapInput){", c->homes->values[v->result].temporary_first_owner);
        for (uint32_t field = 0; field < 2; ++field) {
            if (!v->operand_count) c_text(c, "NULL");
            else {
                c_text(c, field ? "(const int64_t[]){" : "(XrtStringBacking *const[]){");
                for (uint32_t n = field; n < v->operand_count; n += 2) {
                    if (n > field) c_text(c, ", ");
                    if (!field) c_text(c, "(XrtStringBacking *)");
                    c_value(c, v->operands[n]);
                }
                c_text(c, "}");
            }
            c_text(c, ", ");
        }
        c_format(c, "%" PRIu32 "}, UINT32_C(%" PRIu32 "));\n", v->operand_count / 2, source);
        c_values_publish_leaf(c, v->result, source);
        return;
    }
    if (role == XR_LIR_MAP_OP_LEN) {
        c_format(c, "    v%" PRIu32 " = (int64_t)((const XrtMapBacking *)", v->result);
        c_value(c, v->operands[0]); c_text(c, ")->length;\n"); return;
    }
    if (xr_lir_map_reads_position(role)) {
        const XrLirValueHome *result = &c->homes->values[v->result];
        uint32_t receiver = c->homes->values[v->operands[0]].type;
        bool key = role == XR_LIR_MAP_OP_KEY_AT;
        if (key || result->value_home) c_values_ensure(c, source);
        if (key) {
            c_format(c, "    xrt_native_map_json_key_at(xrl_frame, %zu, ", result->temporary_first_owner);
        } else {
            if (result->value_home) c_value_drop_home(c, result->type, "xrl_payload", result->offset);
            c_text(c, "    xrt_native_map_json_value_at(");
        }
        c_format(c, "&xrl_value_image, UINT32_C(%" PRIu32 "), ", receiver);
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        if (!key) {
            c_text(c, ", &");
            c_value(c, v->result);
        }
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        if (key) c_values_publish_leaf(c, v->result, source);
        return;
    }
    if (role == XR_LIR_MAP_OP_VALUES &&
        xr_lir_json_map_element(c->request->module,c_value_type(c,v->operands[0]))) {
        c_values_ensure(c,source);
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_format(c,"    xrt_native_map_json_values(xrl_frame, %zu, &xrl_value_image, UINT32_C(%" PRIu32 "), ",
            home->temporary_first_owner,home->type);
        c_value(c,v->operands[0]);
        c_format(c,", UINT32_C(%" PRIu32 "));\n",source);
        c_values_publish_leaf(c,v->result,source);
        return;
    }
    if (role == XR_LIR_MAP_OP_DISPLAY || xr_lir_map_is_snapshot(role)) {
        c_values_ensure(c, source);
        c_format(c, "    xrt_native_map_project(xrl_frame, %zu, ",
            c->homes->values[v->result].temporary_first_owner);
        c_value(c, v->operands[0]);
        c_format(c, ", %s, UINT32_C(%" PRIu32 "));\n",
            role == XR_LIR_MAP_OP_DISPLAY ? "XRT_MAP_DISPLAY" :
            role == XR_LIR_MAP_OP_KEYS ? "XRT_MAP_KEYS" : "XRT_MAP_VALUES", source);
        c_values_publish_leaf(c, v->result, source);
        return;
    }
    if (role == XR_LIR_MAP_OP_GET && c_value_type(c, v->operands[0]) == XR_LIR_MAP_STRING_STRING) {
        const XrLirValueHome *home = &c->homes->values[v->result];
        const XrtValuePlan *plan = NULL;
        XrtValuePlanSpec optional = {0}, payload = {0};
        uint32_t type_id = 0;
        if (xr_lir_value_layouts_lookup(c->value_layouts, (XrLirValueLayoutKey){v->type,0,0},
                &plan, &type_id) != XR_LIR_VALUE_LAYOUT_OK ||
            xrt_value_plan_view(plan, &optional) != XRT_MANAGED_OK || optional.kind != XRT_VALUE_NULLABLE ||
            xrt_value_plan_view(optional.nullable.element, &payload) != XRT_MANAGED_OK ||
            payload.kind != XRT_VALUE_STRING || home->type != type_id || home->owner_count != 1 ||
            home->temporary_offset == SIZE_MAX || optional.nullable.payload_offset > SIZE_MAX - home->temporary_offset) {
            c_error(c, XR_LIR_C_INVALID_LIR, "String Map lookup lost its exact nullable owner layout"); return;
        }
        c_values_ensure(c, source);
        c_format(c, "    xrt_native_map_string_get(&(XrtNativeMapStringGet){"
            ".frame=xrl_frame, .destination=%zu, .temporary=%zu, .offset=%zu, .temporary_owner_offset=%zu, .map=",
            home->first_owner, home->temporary_first_owner, home->offset,
            home->temporary_offset + optional.nullable.payload_offset);
        c_value(c, v->operands[0]);
        c_text(c, ", .key=(const XrtStringBacking *)"); c_value(c, v->operands[1]);
        c_format(c, "}, UINT32_C(%" PRIu32 "));\n", source);
        return;
    }
    if (role == XR_LIR_MAP_OP_INDEX && c_value_type(c, v->operands[0]) == XR_LIR_MAP_STRING_STRING) {
        c_values_ensure(c, source);
        c_format(c, "    xrt_native_map_string_index(xrl_frame, %zu, ",
            c->homes->values[v->result].temporary_first_owner);
        c_value(c, v->operands[0]);
        c_text(c, ", (const XrtStringBacking *)"); c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_values_publish_leaf(c, v->result, source);
        return;
    }
    if (role == XR_LIR_MAP_OP_INDEX &&
        xr_lir_record_map_element(c->request->module, c_value_type(c, v->operands[0]))) {
        const XrLirValueHome *result = &c->homes->values[v->result];
        if (result->owner_count) c_values_ensure(c, source);
        c_format(c, "    { const void *row = xrt_native_map_record_index(&xrl_value_image, UINT32_C(%" PRIu32 "), ",
            c->homes->values[v->operands[0]].type);
        c_value(c, v->operands[0]); c_text(c, ", (const XrtStringBacking *)");
        c_value(c, v->operands[1]); c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        if (result->owner_count) {
            c_values_replace_begin(c, v->result, source); c_text(c, "row"); c_values_replace_end(c, source);
        } else {
            c_text(c, "    memcpy(&"); c_value(c, v->result); c_text(c, ", row, sizeof(");
            c_value(c, v->result); c_text(c, "));\n");
        }
        c_text(c, "    }\n");
        return;
    }
    if (xr_lir_map_reads_key(role) &&
        xr_lir_json_map_element(c->request->module,c_value_type(c,v->operands[0]))) {
        const XrLirValueHome *result = &c->homes->values[v->result];
        if (result->value_home) {
            c_values_ensure(c, source);
            c_value_drop_home(c, result->type, "xrl_payload", result->offset);
        }
        if (role == XR_LIR_MAP_OP_INDEX) c_text(c,"    if (!");
        else {
            c_text(c,"    "); c_value(c,v->result);
            if (role == XR_LIR_MAP_OP_GET) {
                c_format(c," = (%s){0};\n    ",c_type(c,v->type));
                c_value(c,v->result); c_text(c,".tag");
            }
            c_text(c," = ");
        }
        c_format(c,"xrt_native_map_json_lookup(&xrl_value_image, UINT32_C(%" PRIu32 "), ",
            c->homes->values[v->operands[0]].type);
        c_value(c,v->operands[0]); c_text(c,", (const XrtStringBacking *)"); c_value(c,v->operands[1]);
        c_text(c,", ");
        if (role == XR_LIR_MAP_OP_CONTAINS) c_text(c,"NULL");
        else {
            c_text(c,"&"); c_value(c,v->result);
            if (role == XR_LIR_MAP_OP_GET) c_text(c,".payload");
        }
        c_format(c,", UINT32_C(%" PRIu32 "))",source);
        if (role == XR_LIR_MAP_OP_INDEX)
            c_format(c,") xrt_typed_panic(431, UINT32_C(%" PRIu32 "))",source);
        c_text(c,";\n");
        return;
    }
    XrLirType receiver = v->operand_count ? c_value_type(c, v->operands[0]) : XR_LIR_TYPE_INVALID;
    if (xr_lir_map_reads_key(role) && (receiver == XR_LIR_MAP_STRING_BOOL || receiver == XR_LIR_MAP_STRING_F64)) {
        bool floating = receiver == XR_LIR_MAP_STRING_F64;
        if (role == XR_LIR_MAP_OP_GET)
            c_format(c, "    v%" PRIu32 " = (%s){0};\n    v%" PRIu32 ".tag = ", v->result, c_type(c, v->type), v->result);
        else if (role == XR_LIR_MAP_OP_CONTAINS)
            c_format(c, "    { %s ignored;\n    v%" PRIu32 " = ", floating ? "double" : "bool", v->result);
        else c_text(c, "    if (!");
        c_text(c, floating ? "xrt_native_map_f64_get(" : "xrt_native_map_bool_get(");
        c_value(c, v->operands[0]); c_text(c, ", (const XrtStringBacking *)"); c_value(c, v->operands[1]);
        if (role == XR_LIR_MAP_OP_GET)
            c_format(c, ", &v%" PRIu32 ".payload, UINT32_C(%" PRIu32 "));\n", v->result, source);
        else if (role == XR_LIR_MAP_OP_CONTAINS)
            c_format(c, ", &ignored, UINT32_C(%" PRIu32 "));\n    }\n", source);
        else c_format(c, ", &v%" PRIu32 ", UINT32_C(%" PRIu32 "))) xrt_typed_panic(431, UINT32_C(%" PRIu32 "));\n",
            v->result, source, source);
        return;
    }
    uint32_t memo = c_kept_map_read(c, v);
    if (memo) {
        /* Only the first read of an entry into the loop needs the key's
         * fields written back or its literal created. */
        c_format(c, "    if (xrl_mm%" PRIu32 ") v%" PRIu32 " = xrl_mv%" PRIu32 ";\n    else {\n", memo - 1, v->result, memo - 1);
        c_held_text_reads(c, v);
        const XrLirInstructionView *key = xr_lir_internal_value_definition(
            &c->request->module->functions[c->function.id - 1], v->operands[1]);
        if (key && key->op == XR_LIR_STRING_LITERAL) c_values_literal_keeper(c, key, source);
        c_text(c, "    if (!xrt_map_lookup_i64(");
        c_value(c, v->operands[0]); c_text(c, ", (const XrtStringBacking *)"); c_value(c, v->operands[1]);
        c_format(c, ", &v%" PRIu32 ")) xrt_typed_panic(431, UINT32_C(%" PRIu32 "));\n", v->result, source);
        c_format(c, "    xrl_mv%" PRIu32 " = v%" PRIu32 "; xrl_mm%" PRIu32 " = true;\n    }\n", memo - 1, v->result, memo - 1);
        return;
    }
    if (role == XR_LIR_MAP_OP_GET || role == XR_LIR_MAP_OP_INDEX || role == XR_LIR_MAP_OP_CONTAINS) {
        /* The probe is inline so the C compiler sees an ordinary loop. */
        if (role == XR_LIR_MAP_OP_GET)
            c_format(c, "    v%" PRIu32 " = (%s){0};\n    v%" PRIu32 ".tag = ", v->result, c_type(c, v->type), v->result);
        else if (role == XR_LIR_MAP_OP_CONTAINS)
            c_format(c, "    { int64_t ignored;\n    v%" PRIu32 " = ", v->result);
        else c_text(c, "    if (!");
        c_text(c, "xrt_map_lookup_i64(");
        c_value(c, v->operands[0]); c_text(c, ", (const XrtStringBacking *)"); c_value(c, v->operands[1]);
        if (role == XR_LIR_MAP_OP_GET) c_format(c, ", &v%" PRIu32 ".payload);\n", v->result);
        else if (role == XR_LIR_MAP_OP_CONTAINS) c_text(c, ", &ignored);\n    }\n");
        else c_format(c, ", &v%" PRIu32 ")) xrt_typed_panic(431, UINT32_C(%" PRIu32 "));\n", v->result, source);
        return;
    }
    const XrLirHomeWorkspace *workspace = NULL;
    for (size_t i = 0; i < c->homes->workspace_count; ++i)
        if (c->homes->workspaces[i].block == c->block && c->homes->workspaces[i].instruction == c->instruction)
            workspace = &c->homes->workspaces[i];
    const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
    if (!workspace || !binding->type || workspace->type != binding->type) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Map mutation lost its common binding workspace"); return;
    }
    /* A landing Cell changes in the caller's landing and stages in its temporary. */
    bool landing = binding->kind == XR_LIR_HOME_BINDING_LANDING;
    if (landing != (workspace->kind == XR_LIR_HOME_WORKSPACE_LANDING)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Map mutation lost its landing workspace"); return;
    }
    bool state = c_value_type(c,v->operands[0]) == XR_LIR_STATE_REF;
    if (state && (binding->kind != XR_LIR_HOME_BINDING_STATE_BORROW || binding->source != v->operands[0])) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Map mutation lost its actual State binding"); return;
    }
    const char *operation = role == XR_LIR_MAP_OP_SET ? "XRT_MAP_UPDATE_SET" :
        role == XR_LIR_MAP_OP_REMOVE ? "XRT_MAP_UPDATE_REMOVE" : "XRT_MAP_UPDATE_CLEAR";
    if (!landing) c_values_ensure(c, source);
    XrLirType local_map = xr_lir_local_map_binding_payload(c->request->module, c_value_type(c, v->operands[0]));
    if (local_map) {
        if (role != XR_LIR_MAP_OP_SET || binding->kind != XR_LIR_HOME_BINDING_LOCAL ||
            workspace->kind != XR_LIR_HOME_WORKSPACE_VALUE || workspace->value != v->operands[0] ||
            workspace->first_owner == binding->first_owner || workspace->offset == binding->offset ||
            workspace->temporary_offset != SIZE_MAX || workspace->temporary_first_owner != SIZE_MAX ||
            workspace->first_owner >= c->homes->frame.slot_count) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Map set lost its local binding workspace"); return;
        }
        if (local_map == XR_LIR_MAP_STRING_STRING) {
            c_text(c, "    xrt_native_map_string_set_local("); c_value(c, v->operands[0]);
            c_format(c, ", xrl_frame, %zu, (const XrtStringBacking *)", workspace->first_owner);
            c_value(c, v->operands[1]); c_text(c, ", (const XrtStringBacking *)");
            c_value(c, v->operands[2]);
            c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
            return;
        }
        if (local_map == XR_LIR_MAP_STRING_BOOL || local_map == XR_LIR_MAP_STRING_F64) {
            bool floating = local_map == XR_LIR_MAP_STRING_F64;
            c_text(c, floating ? "    xrt_native_map_f64_set_local(" : "    xrt_native_map_bool_set_local(");
            c_value(c, v->operands[0]);
            c_format(c, ", xrl_frame, %zu, (const XrtStringBacking *)", workspace->first_owner);
            c_value(c, v->operands[1]); c_text(c, ", ");
            if (floating) c_text(c, "xrt_map_f64_literal_bits(");
            c_value(c, v->operands[2]);
            if (floating) c_text(c, ")");
            c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
            return;
        }
        c_text(c, "    xrt_native_map_record_set("); c_value(c, v->operands[0]);
        c_format(c, ", xrl_frame, %zu, &xrl_value_image, UINT32_C(%" PRIu32 "), ",
            workspace->first_owner, binding->type);
        c_text(c, "(const XrtStringBacking *)"); c_value(c, v->operands[1]);
        c_text(c, ", &"); c_value(c, v->operands[2]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        return;
    }
    c_text(c, "    { bool removed = false;\n    ");
    if (state || c_value_type(c, v->operands[0]) == XR_LIR_MAP_JSON_CELL) {
        if (state) {
            c_text(c, "XrtExternalOwner binding;\n    XrtManagedStatus status = xrt_module_external_owner(");
            c_value(c,v->operands[0]);
            c_text(c, ", 0, &binding);\n");
            c_array_require(c,source);
        }
        c_text(c, "    xrt_native_map_json_update_place(");
        if (state) c_text(c, "(XrtPlace){.external=&binding, .nulls=XRT_PLACE_NONNULL}");
        else c_value(c, v->operands[0]);
        c_format(c, ", xrl_frame, %zu, &(XrtNativeMapJsonUpdate){.image=&xrl_value_image, .type=UINT32_C(%" PRIu32
            "), .operation=%s", workspace->first_owner, binding->type, operation);
        if (role != XR_LIR_MAP_OP_CLEAR) {
            c_text(c, ", .key=(const XrtStringBacking *)");
            c_value(c,v->operands[1]);
        }
        if (role == XR_LIR_MAP_OP_SET) {
            c_text(c, ", .scalar=&");
            c_value(c,v->operands[2]);
        }
        c_format(c, "}, &removed, UINT32_C(%" PRIu32 "));\n",source);
        if (v->type != XR_LIR_UNIT) c_format(c, "    v%" PRIu32 " = removed;\n",v->result);
        c_text(c, "    }\n");
        return;
    }
    if (binding->kind == XR_LIR_HOME_BINDING_CELL_PAYLOAD_BORROW) {
        c_text(c,"xrt_native_cell_map_update("); c_value(c,binding->source);
    } else { c_text(c,"xrt_native_map_update_place("); c_value(c,v->operands[0]); }
    if (landing) c_text(c, ", xrl_result.frame, xrl_result.temporary_first_owner");
    else c_format(c, ", xrl_frame, %zu", workspace->first_owner);
    c_format(c, ", &(XrtMapUpdate){%s, ", operation);
    if (role == XR_LIR_MAP_OP_CLEAR) c_text(c, "NULL");
    else { c_text(c, "(const XrtStringBacking *)"); c_value(c, v->operands[1]); }
    c_text(c, ", ");
    if (role == XR_LIR_MAP_OP_SET) c_value(c, v->operands[2]); else c_text(c, "0");
    c_format(c, "}, &removed, UINT32_C(%" PRIu32 "));\n", source);
    if (v->type != XR_LIR_UNIT) c_format(c, "    v%" PRIu32 " = removed;\n", v->result);
    c_text(c, "    }\n");
}
static void c_collection_binding_stage_copy(LirC *c,uint32_t receiver,uint32_t input,uint32_t source) {
    const XrLirHomeBinding *binding=&c->homes->bindings[receiver];
    const XrLirValueHome *home=&c->homes->values[input];
    const XrLirHomeEvent *event=NULL; const XrLirHomeWorkspace *stage=NULL;
    XrLirType type=c_value_type(c,input);
    bool set=type==XR_LIR_SET_I64, array=type==XR_LIR_ARRAY;
    XrLirArrayShape shape={0};
    if (array && xr_lir_array_shape_view(c->request->module,
        (XrLirValue){c->request->module,c->function.id,input},&shape)!=XR_LIR_OK) {
        c_error(c,XR_LIR_C_INVALID_LIR,"Array binding copy lost its formal element type"); return;
    }
    const XrtValuePlan *plan=NULL;
    uint32_t value_type=0;
    size_t *event_cursor=set?&c->set_stage_event_cursor:&c->map_stage_event_cursor;
    size_t *workspace_cursor=set?&c->set_stage_workspace_cursor:&c->map_stage_workspace_cursor;
    if (array) {
        event_cursor=&c->array_stage_event_cursor;
        workspace_cursor=&c->array_stage_workspace_cursor;
    }
    if ((type != XR_LIR_MAP_STRING_I64 && !xr_lir_json_map_element(c->request->module,type) && !set && !array) ||
        xr_lir_value_layouts_lookup(c->value_layouts,(XrLirValueLayoutKey){type,shape.element,0},&plan,&value_type)!=
            XR_LIR_VALUE_LAYOUT_OK || binding->type!=value_type || home->type!=binding->type ||
        !home->parameter || home->offset!=SIZE_MAX || home->first_owner!=SIZE_MAX) {
        c_error(c,XR_LIR_C_INVALID_LIR,"collection binding copy lost its genuine borrowed formal"); return;
    }
    while (*event_cursor<c->homes->event_count && c_request_poll(c)) {
        const XrLirHomeEvent *candidate=&c->homes->events[(*event_cursor)++];
        if ((candidate->kind!=XR_LIR_OWNERSHIP_BINDING_NEW && candidate->kind!=XR_LIR_OWNERSHIP_BINDING_WRITE) ||
            !candidate->target || !c->homes->values[candidate->target].parameter ||
            c_value_type(c,candidate->target)!=type) continue;
        if (candidate->block==c->block && candidate->instruction==c->instruction &&
            candidate->source==receiver && candidate->target==input && !candidate->operation &&
            candidate->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_NONE) event=candidate;
        break;
    }
    while (event && *workspace_cursor<c->homes->workspace_count && c_request_poll(c)) {
        const XrLirHomeWorkspace *candidate=&c->homes->workspaces[(*workspace_cursor)++];
        if (candidate->kind!=XR_LIR_HOME_WORKSPACE_VALUE || !candidate->value || candidate->type!=value_type) continue;
        if (candidate->block==c->block && candidate->instruction==c->instruction &&
            candidate->value==receiver && candidate->type==binding->type) stage=candidate;
        break;
    }
    const XrtManagedFrameSpec *frame=&c->homes->frame;
    if (!stage || !c->homes->owned_frame_needed || !frame->owned_offsets ||
        stage->temporary_offset!=SIZE_MAX || stage->temporary_first_owner!=SIZE_MAX ||
        stage->first_owner>=frame->slot_count || stage->offset%_Alignof(XrtManagedHeader *) ||
        stage->offset>frame->payload_size || sizeof(XrtManagedHeader *)>frame->payload_size-stage->offset ||
        frame->owned_offsets[stage->first_owner]!=stage->offset || stage->first_owner==binding->first_owner) {
        c_error(c,XR_LIR_C_INVALID_LIR,"collection binding copy lost its exact common pending workspace"); return;
    }
    c_values_ensure(c,source);
    if (c_value_type(c,receiver)==XR_LIR_STATE_REF) {
        c_text(c,"    { XrtManagedStatus status = xrt_module_external_owner("); c_value(c,receiver);
        c_format(c,", 0, &xrl_array_binding%" PRIu32 ");\n",receiver); c_array_require(c,source); c_text(c,"    }\n");
    }
    c_text(c,"    { XrtManagedHeader *owner = "); c_value(c,input); c_text(c,";\n");
    c_format(c,"      if (!xrt_managed_retain(owner)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, UINT32_C(%" PRIu32 "));\n",source);
    c_format(c,"      XrtManagedStatus status = xrt_managed_slot_adopt(xrl_frame, %zu, &owner);\n",stage->first_owner);
    c_text(c,"      if (status != XRT_MANAGED_OK) { xrt_managed_drop(owner);\n"); c_array_require(c,source); c_text(c,"      }\n");
    c_text(c,"      status = xrt_place_move_replace(");
    if (c_value_type(c,receiver)==XR_LIR_STATE_REF)
        c_format(c,"(XrtPlace){.external=&xrl_array_binding%" PRIu32 ",.nulls=XRT_PLACE_NONNULL}",receiver);
    else c_value(c,receiver);
    c_format(c,", (XrtPlace){.frame=xrl_frame,.slot=%zu,.nulls=XRT_PLACE_NONNULL}, NULL);\n",stage->first_owner);
    c_format(c,"      XrtManagedStatus cleanup = xrt_managed_slot_drop(xrl_frame, %zu);\n",stage->first_owner);
    c_text(c,"      if (status == XRT_MANAGED_OK) status = cleanup;\n"); c_array_require(c,source); c_text(c,"    }\n");
}
/* A landing Map's Cell is the caller's landing: binding the adopted owner,
 * releasing it, reading the Cell for the return and releasing the Cell all
 * leave the one owner where it already is. */
static bool c_map_landing_round_trip(const LirC *c, const XrLirInstructionView *v) {
    const XrLirHomeBinding *bindings = c->homes ? c->homes->bindings : NULL;
    if (v->op == XR_LIR_CELL_NEW && v->type == XR_LIR_MAP_STRING_I64_CELL)
        return bindings && bindings[v->result].kind == XR_LIR_HOME_BINDING_LANDING;
    if (v->op == XR_LIR_MAP_CELL_DROP)
        return bindings && bindings[v->operands[0]].kind == XR_LIR_HOME_BINDING_LANDING;
    if (v->op == XR_LIR_MAP_DROP) return c_landing(c, v->operands[0]);
    return v->op == XR_LIR_CELL_READ && v->type == XR_LIR_MAP_STRING_I64 && c_landing(c, v->result);
}
static void c_json_map_literal_inputs(LirC *c, const XrLirInstructionView *v, XrLirMapLiteral literal) {
    c_format(c,"    XrtMapJsonValueInput xrl_map_inputs%" PRIu32 "[%" PRIu32 "] = {0};\n",v->result,literal.count);
    uint32_t operand = 0;
    for (uint32_t n = 0; n < literal.count && c_request_poll(c); ++n) {
        bool spread = literal.items[n].kind != 0;
        c_format(c,"    xrl_map_inputs%" PRIu32 "[%" PRIu32 "].source.%s = (const %s *)",
            v->result,n,spread ? "spread" : "key",spread ? "XrtMapBacking" : "XrtStringBacking");
        c_value(c,v->operands[operand++]); c_text(c,";\n");
        if (!spread) {
            c_format(c,"    memcpy(xrl_map_inputs%" PRIu32 "[%" PRIu32 "].value, &",v->result,n);
            c_value(c,v->operands[operand++]);
            c_format(c,", sizeof(xrl_map_inputs%" PRIu32 "[%" PRIu32 "].value));\n",v->result,n);
        }
    }
}
static void c_map_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (c->status != XR_LIR_C_OK) return;
    if (c_map_landing_round_trip(c, v)) return;
    if (v->op == XR_LIR_MAP_LITERAL_NEW) {
        XrLirMapLiteral literal = {0};
        if (!c_map_literal_view(c, v->bits, &literal)) return;
        const XrLirValueHome *home = &c->homes->values[v->result];
        const XrtValuePlan *plan = NULL;
        XrtValuePlanSpec shape = {0};
        uint32_t type_id = 0;
        bool strings = v->type == XR_LIR_MAP_STRING_STRING;
        bool boolean = v->type == XR_LIR_MAP_STRING_BOOL;
        bool floating = v->type == XR_LIR_MAP_STRING_F64;
        bool json = xr_lir_json_map_element(c->request->module, v->type) != XR_LIR_TYPE_INVALID;
        bool records = xr_lir_record_map_element(c->request->module, v->type) != XR_LIR_TYPE_INVALID;
        bool typed = xr_lir_value_layouts_lookup(c->value_layouts,
            (XrLirValueLayoutKey){v->type,0,0},&plan,&type_id) == XR_LIR_VALUE_LAYOUT_OK &&
            xrt_value_plan_view(plan,&shape) == XRT_MANAGED_OK &&
            shape.kind == (records ? XRT_VALUE_MAP_STRING_RECORD : json ? XRT_VALUE_MAP_STRING_JSON_SCALAR :
                strings ? XRT_VALUE_MAP_STRING_STRING : boolean ? XRT_VALUE_MAP_STRING_BOOL :
                floating ? XRT_VALUE_MAP_STRING_F64 : XRT_VALUE_MAP_STRING_I64);
        const XrtManagedFrameSpec *frame = &c->homes->frame;
        if (!typed || !home->type || type_id != home->type ||
            home->parameter || home->owner_count != 1 || home->size != sizeof(XrtManagedHeader *) ||
            !frame->owned_offsets || home->first_owner >= frame->slot_count ||
            home->temporary_first_owner >= frame->slot_count || home->first_owner == home->temporary_first_owner ||
            frame->owned_offsets[home->first_owner] != home->offset ||
            frame->owned_offsets[home->temporary_first_owner] != home->temporary_offset) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Map literal lost its distinct common receiving temporary"); return;
        }
        c_values_ensure(c, source);
        if (json && literal.count) c_json_map_literal_inputs(c,v,literal);
        c_format(c, "    xrt_native_map_%sliteral_create(xrl_frame, %zu, ",
            records ? "record_" : json ? "json_" : strings ? "string_" : boolean ? "bool_" :
            floating ? "f64_" : "", home->temporary_first_owner);
        if (json || records) c_format(c, "&xrl_value_image, UINT32_C(%" PRIu32 "), ", type_id);
        c_format(c, "&xrl_map_literal_%" PRIu64 ", ", v->bits);
        if (!literal.count) c_text(c, "NULL");
        else if (json) c_format(c,"xrl_map_inputs%" PRIu32,v->result);
        else {
            c_text(c, records ? "(const XrtMapRecordValueInput[]){" :
                strings ? "(const XrtMapStringLiteralInput[]){" : "(const XrtMapLiteralInput[]){");
            uint32_t operand = 0;
            for (uint32_t n = 0; n < literal.count && c_request_poll(c); ++n) {
                bool spread = literal.items[n].kind != 0;
                c_format(c, "%s{.source={.%s=(const %s *)", n ? ", " : "", spread ? "spread" : "key",
                    spread ? "XrtMapBacking" : "XrtStringBacking");
                c_value(c, v->operands[operand++]); c_text(c, records ? "}, .row=" : "}, .value=");
                if (spread) c_text(c, strings || records ? "NULL" : "INT64_C(0)");
                else {
                    if (records) c_text(c, "&");
                    if (strings) c_text(c, "(XrtStringBacking *)");
                    if (floating) c_text(c, "xrt_map_f64_literal_bits(");
                    c_value(c, v->operands[operand++]);
                    if (floating) c_text(c, ")");
                }
                c_text(c, "}");
            }
            c_text(c, "}");
        }
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_values_publish_leaf(c, v->result, source); return;
    }
    uint32_t role = c_map_role(c, v);
    if (role) { c_map_call(c, v, role, source); return; }
    bool binding_copy=v->op==XR_LIR_MAP_REF_WRITE ||
        (v->op==XR_LIR_CELL_NEW && xr_lir_map_local_cell(c->request->module, v->type)) ||
        (v->op==XR_LIR_CELL_WRITE && xr_lir_map_local_cell(c->request->module, c_value_type(c,v->operands[0])));
    if (binding_copy && c->homes->values[v->operands[v->operand_count-1]].parameter) {
        c_collection_binding_stage_copy(c,v->op==XR_LIR_CELL_NEW ? v->result : v->operands[0],
            v->operands[v->operand_count-1],source); return;
    }
    if (v->op == XR_LIR_MAP_REF_WRITE && c->homes->bindings[v->operands[0]].kind == XR_LIR_HOME_BINDING_CELL_PAYLOAD_BORROW) {
        const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
        c_text(c,"    xrt_native_cell_map_write("); c_value(c,binding->source); c_text(c,", ");
        c_value(c,v->operands[1]); c_format(c,", UINT32_C(%" PRIu32 "));\n",source); return;
    }
    bool forwarded_drop=(v->op==XR_LIR_MAP_DROP || v->op==XR_LIR_MAP_CELL_DROP) && c_binding_forward_drop(c,v);
    if (!forwarded_drop && v->op!=XR_LIR_MAP_BORROW) c_values_ensure(c, source);
    if (v->op == XR_LIR_MAP_BORROW) {
        const XrLirHomeBinding *binding = &c->homes->bindings[v->result];
        if (binding->kind == XR_LIR_HOME_BINDING_STATE_BORROW) {
            c_text(c, "    { XrtManagedStatus status = xrt_module_external_owner("); c_value(c, binding->source);
            c_format(c, ", 0, &xrl_array_binding%" PRIu32 ");\n", v->result); c_array_require(c, source); c_text(c, "    }\n");
            c_format(c, "    v%" PRIu32 " = (XrtPlace){.external=&xrl_array_binding%" PRIu32 ", .nulls=XRT_PLACE_NONNULL};\n", v->result, v->result);
        } else { c_format(c, "    v%" PRIu32 " = ", v->result); c_value(c, binding->source); c_text(c, ";\n"); }
    } else if (v->op == XR_LIR_MAP_RETAIN) {
        c_text(c, "    { XrtManagedHeader *owner = "); c_value(c, v->operands[0]); c_array_copy_end(c, v->result, source);
    } else if (v->op == XR_LIR_MAP_DROP || v->op == XR_LIR_MAP_CELL_DROP) {
        size_t slot = v->op == XR_LIR_MAP_DROP ? c->homes->values[v->operands[0]].first_owner : c->homes->bindings[v->operands[0]].first_owner;
        c_format(c, "    { XrtManagedStatus status = xrt_managed_slot_drop(xrl_frame, %zu);\n", slot); c_array_require(c, source); c_text(c, "    }\n");
    } else {
        bool read = v->op == XR_LIR_CELL_READ || v->op == XR_LIR_MAP_REF_READ;
        const XrLirValueHome *home = &c->homes->values[read ? v->result : v->operands[v->operand_count - 1]];
        if (!read && (!home->owner_count || home->parameter)) { c_error(c, XR_LIR_C_UNSUPPORTED, "Map assignment requires its final owned source home"); return; }
        bool forwarded_copy=c_binding_forward_begin(c,v);
        c_text(c, "    { XrtManagedStatus status = xrt_place_copy_replace(");
        if (read) c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}", home->first_owner);
        else c_value(c, v->op == XR_LIR_CELL_NEW ? v->result : v->operands[0]);
        c_text(c, ", ");
        if (read) c_value(c, v->operands[0]);
        else c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NONNULL}", home->first_owner);
        c_text(c, ", NULL);\n"); c_array_require(c, source); c_text(c, "    }\n");
        if (forwarded_copy) c_text(c,"    }\n");
    }
    if (forwarded_drop) c_text(c,"    }\n");
}
