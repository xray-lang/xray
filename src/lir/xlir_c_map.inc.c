/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_map.inc.c - Map and Set receivers over common owner homes
 *
 * KEY CONCEPT:
 *   Actual bindings supply Places; snapshots and results use stable frame
 *   owners. The i64 Map has a lookup of its own that is inlined. Every other
 *   Map or Set goes through one table: a key is one word and a lookup answers
 *   where the value lies, from which the generated code copies it.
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
    const XrLirType element = xr_lir_map_value_type(c->request->module, v->type);
    const XrLirType key = xr_lir_hash_key_type(c->request->module, v->type);
    if (!element || !v->result || (v->operand_count && !v->operands) ||
        !c_map_literal_view(c, v->bits, &literal)) {
        if (c->status == XR_LIR_C_OK) c_error(c, XR_LIR_C_INVALID_LIR, "Map literal requires its fixed Map result");
        return false;
    }
    uint32_t operand = 0;
    for (uint32_t n = 0; n < literal.count && c_request_poll(c); ++n) {
        XrLirMapLiteralOrigin origin = literal.items[n];
        uint32_t width = origin.kind ? 1u : 2u;
        XrLirType key_type = origin.kind ? v->type : key;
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
    return xr_lir_internal_map_role(c->request->module, v);
}
/* The storage of a Map or Set, as opposed to that of a class or an inline value. */
static bool c_map_cell(const LirC *c, XrLirType type) {
    return type == XR_LIR_MAP_STRING_I64_CELL || xr_lir_hash_ref_payload(c->request->module, type);
}
static bool c_map_point(LirC *c, const XrLirInstructionView *v) {
    return c_map_role(c, v) || v->op == XR_LIR_MAP_LITERAL_NEW || v->op == XR_LIR_MAP_RETAIN || v->op == XR_LIR_MAP_BORROW ||
        v->op == XR_LIR_MAP_REF_READ || v->op == XR_LIR_MAP_REF_WRITE ||
        (v->op == XR_LIR_CELL_NEW && c_map_cell(c, v->type)) ||
        (xr_lir_cell_load(v->op) && xr_lir_hash_type(c->request->module, v->type)) ||
        (v->op == XR_LIR_CELL_WRITE && c_map_cell(c, c_value_type(c, v->operands[0])));
}
/* Whether a value is an enum with one variant, which stores no tag. */
static bool c_hash_key_untagged(LirC *c, uint32_t value) {
    const XrtValuePlanSpec *spec = c_sum_spec(c, value);
    return spec && !spec->sum.tag_size;
}
/* Prints a key as the one word that the table takes. */
static void c_hash_key(LirC *c, uint32_t value) {
    const XrLirType type = c_value_type(c, value);
    if (c_hash_key_untagged(c, value)) { c_text(c, "UINT64_C(0)"); return; }
    c_text(c, type == XR_LIR_STRING ? "(uint64_t)(uintptr_t)" : type == XR_LIR_F64 ? "xrt_hash_key_from_f64(" :
        type == XR_LIR_F32 ? "xrt_hash_key_from_f32(" : "(uint64_t)");
    c_value(c, value);
    if (type == XR_LIR_F64 || type == XR_LIR_F32) c_text(c, ")");
    else if (type >= XR_LIR_TYPE_COUNT) c_text(c, ".tag");
}
/* Copies what the C expression ADDRESS points to into the home of VALUE, which
 * then has owners of its own. */
static void c_hash_copy(LirC *c, uint32_t value, const char *address, uint32_t source) {
    const XrLirValueHome *home = &c->homes->values[value];
    if (home->value_home) {
        c_record_value_copy_begin(c, home);
        c_text(c, address);
        c_record_value_copy_end(c, home, source);
    } else if (home->owner_count && c_managed_leaf(c, c_value_type(c, value))) {
        c_format(c, "    { XrtManagedHeader *owner = *(XrtManagedHeader *const *)%s;\n"
            "      XrtManagedStatus status = xrt_managed_retain(owner) ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;\n", address);
        c_binding_require(c, source);
        c_frame_home_store(c, home->first_owner);
        c_text(c, "owner); }\n");
    } else if (home->owner_count) {
        c_values_replace_begin(c, value, source); c_text(c, address); c_values_replace_end(c, source);
    } else {
        c_text(c, "    memcpy(&"); c_value(c, value);
        c_format(c, ", %s, sizeof(", address);
        c_value(c, value); c_text(c, "));\n");
    }
}
static void c_hash_type(LirC *c, uint32_t type) {
    c_format(c, "&xrl_value_image, UINT32_C(%" PRIu32 "), ", type);
}
static void c_hash_change(LirC *c, const XrLirInstructionView *v, uint32_t role, uint32_t source) {
    const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
    const bool item = v->operand_count == 3;
    if (!binding->type) { c_error(c, XR_LIR_C_INVALID_LIR, "a Map or Set change lost the type of its binding"); return; }
    if (c->homes->owned_frame_needed) c_values_ensure_block(c, source);
    c_text(c, "    { ");
    if (item) {
        c_format(c, "const %s xrl_item = ", c_type(c, c_value_type(c, v->operands[2])));
        c_value(c, v->operands[2]); c_text(c, ";\n      ");
    }
    if (v->result) c_format(c, "v%" PRIu32 " = ", v->result);
    c_text(c, "xrt_native_hash_update_place("); c_value(c, v->operands[0]); c_text(c, ", ");
    c_hash_type(c, binding->type);
    c_format(c, "&(const XrtHashUpdate){%s, ", role == XR_LIR_MAP_OP_SET ? "XRT_MAP_UPDATE_SET" :
        role == XR_LIR_MAP_OP_VACATE ? "XRT_MAP_UPDATE_VACATE" : role == XR_LIR_MAP_OP_REMOVE ? "XRT_MAP_UPDATE_REMOVE" : "XRT_MAP_UPDATE_CLEAR");
    if (v->operand_count > 1) c_hash_key(c, v->operands[1]); else c_text(c, "0");
    c_format(c, ", %s}, UINT32_C(%" PRIu32 ")); }\n", item ? "&xrl_item" : "NULL", source);
}
static void c_hash_key_at(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrLirValueHome *home = &c->homes->values[v->result];
    if (v->type == XR_LIR_STRING) c_values_ensure_block(c, source);
    c_text(c, "    { uint64_t xrl_key;\n    (void)xrt_native_hash_at(");
    c_value(c, v->operands[0]); c_text(c, ", "); c_value(c, v->operands[1]);
    c_format(c, ", &xrl_key, UINT32_C(%" PRIu32 "));\n", source);
    if (v->type == XR_LIR_STRING) {
        c_text(c, "      XrtManagedHeader *owner = (XrtManagedHeader *)(uintptr_t)xrl_key;\n"
            "      XrtManagedStatus status = xrt_managed_retain(owner) ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;\n");
        c_binding_require(c, source);
        c_frame_home_store(c, home->first_owner);
        c_text(c, "owner);\n");
    } else if (v->type == XR_LIR_F64 || v->type == XR_LIR_F32) {
        c_text(c, "    "); c_value(c, v->result);
        c_format(c, " = xrt_hash_key_to_%s(xrl_key);\n", v->type == XR_LIR_F64 ? "f64" : "f32");
    } else if (v->type >= XR_LIR_TYPE_COUNT) {
        c_format(c, "    memset(&v%" PRIu32 ", 0, sizeof(v%" PRIu32 "));\n", v->result, v->result);
        if (c_hash_key_untagged(c, v->result)) c_text(c, "    (void)xrl_key;\n");
        else c_format(c, "    v%" PRIu32 ".tag = (uint%zu_t)xrl_key;\n", v->result,
            c_sum_spec(c, v->result)->sum.tag_size * 8);
    } else {
        c_text(c, "    "); c_value(c, v->result);
        c_format(c, " = (%s)xrl_key;\n", c_type(c, v->type));
    }
    c_text(c, "    }\n");
}
/* A read copies a value of the table into its result, so both have one type. */
static bool c_hash_answers(LirC *c, const XrLirInstructionView *v, uint32_t role) {
    const XrLirModule *module = c->request->module;
    const XrLirType answer = c_value_type(c, v->result);
    XrLirType stored = answer;
    XrLirTypeView shape;
    if (role == XR_LIR_MAP_OP_GET) stored = xr_lir_type_view(module, answer, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_NULLABLE ? shape.element : XR_LIR_TYPE_INVALID;
    if (answer == v->type && stored && stored == xr_lir_map_value_type(module, c_value_type(c, v->operands[0]))) return true;
    c_error(c, XR_LIR_C_INVALID_LIR, "a Map read lost the type of its value");
    return false;
}
/* An operation on a Map or Set of a constructed type. */
static void c_hash_call(LirC *c, const XrLirInstructionView *v, uint32_t role, uint32_t source) {
    if (xr_lir_map_changes(role)) { c_hash_change(c, v, role, source); return; }
    const XrLirValueHome *result = &c->homes->values[v->result];
    if (result->owner_count || result->value_home) c_values_ensure_block(c, source);
    switch (role) {
    case XR_LIR_MAP_OP_NEW:
        c_frame_home_store(c, result->first_owner);
        c_text(c, "xrt_native_hash_literal_create(");
        c_hash_type(c, result->type);
        c_format(c, "&(const XrtMapLiteral){0}, NULL, UINT32_C(%" PRIu32 ")));\n", source);
        return;
    case XR_LIR_MAP_OP_LEN:
        c_format(c, "    v%" PRIu32 " = (int64_t)((const XrtHashBacking *)", v->result);
        c_value(c, v->operands[0]); c_text(c, ")->length;\n");
        return;
    case XR_LIR_MAP_OP_KEYS: case XR_LIR_MAP_OP_VALUES:
        c_frame_home_store(c, result->first_owner);
        c_text(c, "xrt_native_hash_column(");
        c_hash_type(c, result->type);
        c_value(c, v->operands[0]);
        c_text(c, role == XR_LIR_MAP_OP_KEYS ? ", true" : ", false");
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", source);
        return;
    case XR_LIR_MAP_OP_CONTAINS:
        c_format(c, "    v%" PRIu32 " = xrt_native_hash_find(", v->result);
        c_value(c, v->operands[0]); c_text(c, ", "); c_hash_key(c, v->operands[1]);
        c_text(c, ") != NULL;\n");
        return;
    case XR_LIR_MAP_OP_KEY_AT: c_hash_key_at(c, v, source); return;
    case XR_LIR_MAP_OP_GET:
        if (!c_hash_answers(c, v, role)) return;
        c_text(c, "    { const void *xrl_found = xrt_native_hash_find(");
        c_value(c, v->operands[0]); c_text(c, ", "); c_hash_key(c, v->operands[1]);
        c_format(c, ");\n      %s xrl_answer = {0};\n      if (xrl_found) { xrl_answer.tag = 1; "
            "memcpy(&xrl_answer.payload, xrl_found, sizeof(xrl_answer.payload)); }\n", c_type(c, v->type));
        c_hash_copy(c, v->result, "&xrl_answer", source);
        c_text(c, "    }\n");
        return;
    default: break;
    }
    /* INDEX and VALUE_AT read a value that is there. */
    if (!c_hash_answers(c, v, role)) return;
    c_text(c, role == XR_LIR_MAP_OP_INDEX ? "    { const void *xrl_found = xrt_native_hash_index(" :
        "    { const void *xrl_found = xrt_native_hash_at(");
    c_value(c, v->operands[0]); c_text(c, ", ");
    if (role == XR_LIR_MAP_OP_INDEX) c_hash_key(c, v->operands[1]);
    else { c_value(c, v->operands[1]); c_text(c, ", NULL"); }
    c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
    c_hash_copy(c, v->result, "xrl_found", source);
    c_text(c, "    }\n");
}
/* Values that have a home are read there. The others wait in one array. */
static bool c_hash_literal_kept(LirC *c, uint32_t value) {
    return c->homes->values[value].type && c_value_type(c, value) >= XR_LIR_TYPE_COUNT;
}
static void c_hash_literal(LirC *c, const XrLirInstructionView *v, XrLirMapLiteral literal, uint32_t source) {
    const XrLirValueHome *home = &c->homes->values[v->result];
    const XrLirType value = xr_lir_map_value_type(c->request->module, v->type);
    uint32_t operand = 0, items = 0;
    c_text(c, "    {\n");
    for (uint32_t n = 0; n < literal.count && c_request_poll(c); ++n) {
        if (literal.items[n].kind) { ++operand; continue; }
        const uint32_t item = v->operands[operand + 1];
        operand += 2;
        if (c_hash_literal_kept(c, item)) continue;
        if (!items++) c_format(c, "    const %s xrl_items[] = {", c_type(c, value));
        else c_text(c, ", ");
        c_value(c, item);
    }
    if (items) c_text(c, "};\n");
    if (literal.count) c_text(c, "    const XrtHashLiteralInput xrl_inputs[] = {");
    operand = items = 0;
    for (uint32_t n = 0; n < literal.count && c_request_poll(c); ++n) {
        if (n) c_text(c, ", ");
        if (literal.items[n].kind) {
            c_text(c, "{.source={.spread="); c_value(c, v->operands[operand++]); c_text(c, "}}");
            continue;
        }
        c_text(c, "{.source={.key="); c_hash_key(c, v->operands[operand]); c_text(c, "}, .value=&");
        const uint32_t item = v->operands[operand + 1];
        operand += 2;
        if (c_hash_literal_kept(c, item)) c_value(c, item);
        else c_format(c, "xrl_items[%" PRIu32 "]", items++);
        c_text(c, "}");
    }
    if (literal.count) c_text(c, "};\n");
    c_frame_home_store(c, home->first_owner);
    c_text(c, "xrt_native_hash_literal_create(");
    c_hash_type(c, home->type);
    c_format(c, "&xrl_map_literal_%" PRIu64 ", %s, UINT32_C(%" PRIu32 ")));\n    }\n", v->bits,
        literal.count ? "xrl_inputs" : "NULL", source);
}
static void c_map_missing(LirC *c, uint32_t source) {
    c_format(c, " xrt_fatal_typed(%s, 431, UINT32_C(%" PRIu32 "));\n", c_exec(c), source);
}
static void c_map_call(LirC *c, const XrLirInstructionView *v, uint32_t role, uint32_t source) {
    if (role == XR_LIR_MAP_OP_NEW ? v->type != XR_LIR_MAP_STRING_I64 :
            xr_lir_hash_table_type(c->request->module, c_value_type(c, v->operands[0])) ||
            xr_lir_hash_ref_payload(c->request->module, c_value_type(c, v->operands[0]))) {
        c_hash_call(c, v, role, source);
        return;
    }
    if (role == XR_LIR_MAP_OP_NEW) {
        c_values_ensure_block(c, source);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrt_native_map_create(&(XrtMapInput){");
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
        c_format(c, "%" PRIu32 "}, UINT32_C(%" PRIu32 ")));\n", v->operand_count / 2, source);
        return;
    }
    if (role == XR_LIR_MAP_OP_LEN) {
        c_format(c, "    v%" PRIu32 " = (int64_t)((const XrtMapBacking *)", v->result);
        c_value(c, v->operands[0]); c_text(c, ")->length;\n"); return;
    }
    if (role == XR_LIR_MAP_OP_KEY_AT) {
        c_values_ensure_block(c, source);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrt_native_map_key_at("); c_value(c, v->operands[0]); c_text(c, ", "); c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", source);
        return;
    }
    if (role == XR_LIR_MAP_OP_VALUE_AT) {
        c_format(c, "    v%" PRIu32 " = xrt_native_map_value_at(", v->result);
        c_value(c, v->operands[0]); c_text(c, ", "); c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        return;
    }
    if (role == XR_LIR_MAP_OP_DISPLAY || xr_lir_map_is_snapshot(role)) {
        c_values_ensure_block(c, source);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrt_native_map_project(");
        c_value(c, v->operands[0]);
        c_format(c, ", %s, UINT32_C(%" PRIu32 ")));\n",
            role == XR_LIR_MAP_OP_DISPLAY ? "XRT_MAP_DISPLAY" :
            role == XR_LIR_MAP_OP_KEYS ? "XRT_MAP_KEYS" : "XRT_MAP_VALUES", source);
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
        c_format(c, ", &v%" PRIu32 "))", v->result);
        c_map_missing(c, source);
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
        else {
            c_format(c, ", &v%" PRIu32 "))", v->result);
            c_map_missing(c, source);
        }
        return;
    }
    const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
    if (!binding->type) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Map mutation lost its binding type"); return;
    }
    /* A landing Map changes in the caller's landing. The update builds its
     * replacement in its own pending backing, so it needs this activation's
     * Frame only when the binding lives there. */
    bool landing = binding->kind == XR_LIR_HOME_BINDING_LANDING;
    const char *operation = role == XR_LIR_MAP_OP_SET ? "XRT_MAP_UPDATE_SET" :
        role == XR_LIR_MAP_OP_REMOVE ? "XRT_MAP_UPDATE_REMOVE" : "XRT_MAP_UPDATE_CLEAR";
    if (!landing && c->homes->owned_frame_needed) c_values_ensure_block(c, source);
    c_text(c, "    { bool removed = false;\n    ");
    if (binding->kind == XR_LIR_HOME_BINDING_CELL_PAYLOAD_BORROW) {
        c_text(c,"xrt_native_cell_map_update("); c_value(c,binding->source);
    } else { c_text(c,"xrt_native_map_update_place("); c_value(c,v->operands[0]); }
    c_format(c, ", &(XrtMapUpdate){%s, ", operation);
    if (role == XR_LIR_MAP_OP_CLEAR) c_text(c, "NULL");
    else { c_text(c, "(const XrtStringBacking *)"); c_value(c, v->operands[1]); }
    c_text(c, ", ");
    if (role == XR_LIR_MAP_OP_SET) c_value(c, v->operands[2]); else c_text(c, "0");
    c_format(c, "}, &removed, UINT32_C(%" PRIu32 "));\n", source);
    if (v->type != XR_LIR_UNIT) c_format(c, "    v%" PRIu32 " = removed;\n", v->result);
    c_text(c, "    }\n");
}
static void c_collection_binding_copy(LirC *c,uint32_t receiver,uint32_t input,uint32_t source) {
    const XrLirHomeBinding *binding=&c->homes->bindings[receiver];
    const XrLirValueHome *home=&c->homes->values[input];
    const XrLirHomeEvent *event=NULL;
    XrLirType type=c_value_type(c,input);
    bool array=type==XR_LIR_ARRAY;
    XrLirArrayShape shape={0};
    if (array && xr_lir_array_shape_view(c->request->module,
        (XrLirValue){c->request->module,c->function.id,input},&shape)!=XR_LIR_OK) {
        c_error(c,XR_LIR_C_INVALID_LIR,"Array binding copy lost its formal element type"); return;
    }
    const XrtValuePlan *plan=NULL;
    uint32_t value_type=0;
    size_t *event_cursor=array ? &c->array_copy_event_cursor : &c->map_copy_event_cursor;
    if ((!xr_lir_hash_type(c->request->module,type) && !array) ||
        xr_lir_value_layouts_lookup(c->value_layouts,(XrLirValueLayoutKey){type,shape.element,0},&plan,&value_type)!=
            XR_LIR_VALUE_LAYOUT_OK || binding->type!=value_type || home->type!=binding->type ||
        !home->parameter || home->parameter>c->view.parameter_count || c->view.parameters[home->parameter-1]!=input ||
        home->offset!=SIZE_MAX || home->first_owner!=SIZE_MAX) {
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
    if (!event) {
        c_error(c,XR_LIR_C_INVALID_LIR,"collection binding copy lost its exact producer event"); return;
    }
    if (c->homes->owned_frame_needed) c_values_ensure_block(c,source);
    if (c_value_type(c,receiver)==XR_LIR_STATE_REF) {
        c_state_check_value(c,receiver,source);
        c_text(c,"    { XrtManagedStatus status = xrt_module_external_owner("); c_value(c,receiver);
        c_format(c,", 0, &xrl_array_binding%" PRIu32 ");\n",receiver); c_binding_require(c,source); c_text(c,"    }\n");
    }
    c_text(c,"    { XrtManagedStatus status = xrt_place_copy_borrowed(");
    if (c_value_type(c,receiver)==XR_LIR_STATE_REF)
        c_format(c,"(XrtPlace){.external=&xrl_array_binding%" PRIu32 ",.nulls=XRT_PLACE_NONNULL}",receiver);
    else c_value(c,receiver);
    c_text(c,", "); c_value(c,input); c_text(c,");\n");
    c_binding_require(c,source); c_text(c,"    }\n");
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
    return (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_TAKE) && v->type == XR_LIR_MAP_STRING_I64 &&
        c_landing(c, v->result);
}
static void c_collection_state_borrow(LirC *c, const XrLirInstructionView *v,
    const XrLirHomeBinding *binding, uint32_t source) {
    /* Forming a reference caches a location. The place guard
     * checks initialization when a read or mutation takes place. */
    c_text(c, "    { XrtManagedStatus status = xrt_module_external_owner(");
    c_value(c, binding->source);
    c_format(c, ", 0, &xrl_array_binding%" PRIu32 ");\n", v->result);
    c_binding_require(c, source);
    c_format(c, "    v%" PRIu32 " = (XrtPlace){.external=&xrl_array_binding%" PRIu32
        ", .nulls=XRT_PLACE_NONNULL}; }\n", v->result, v->result);
}
static void c_collection_retain(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c_text(c, "    { XrtManagedHeader *owner = "); c_value(c, v->operands[0]);
    c_text(c, ";\n      XrtManagedStatus status = xrt_managed_retain(owner) ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;\n");
    c_binding_require(c, source);
    c_frame_home_store(c, c->homes->values[v->result].first_owner);
    c_text(c, "owner); }\n");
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
        const bool table = v->type != XR_LIR_MAP_STRING_I64;
        bool typed = xr_lir_value_layouts_lookup(c->value_layouts,
            (XrLirValueLayoutKey){v->type,0,0},&plan,&type_id) == XR_LIR_VALUE_LAYOUT_OK &&
            xrt_value_plan_view(plan,&shape) == XRT_MANAGED_OK &&
            shape.kind == (table ? XRT_VALUE_MAP : XRT_VALUE_MAP_STRING_I64);
        const XrtManagedFrameSpec *frame = &c->homes->frame;
        if (!typed || !home->type || type_id != home->type ||
            home->parameter || home->owner_count != 1 || home->size != sizeof(XrtManagedHeader *) ||
            !frame->owned_offsets || home->first_owner >= frame->slot_count ||
            frame->owned_offsets[home->first_owner] != home->offset) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Map literal lost its common receiving home"); return;
        }
        c_values_ensure_block(c, source);
        if (table) { c_hash_literal(c, v, literal, source); return; }
        c_frame_home_store(c, home->first_owner);
        c_format(c, "xrt_native_map_literal_create(&xrl_map_literal_%" PRIu64 ", ", v->bits);
        if (!literal.count) c_text(c, "NULL");
        else {
            c_text(c, "(const XrtMapLiteralInput[]){");
            uint32_t operand = 0;
            for (uint32_t n = 0; n < literal.count && c_request_poll(c); ++n) {
                bool spread = literal.items[n].kind != 0;
                c_format(c, "%s{.source={.%s=(const %s *)", n ? ", " : "", spread ? "spread" : "key",
                    spread ? "XrtMapBacking" : "XrtStringBacking");
                c_value(c, v->operands[operand++]); c_text(c, "}, .value=");
                if (spread) c_text(c, "INT64_C(0)");
                else c_value(c, v->operands[operand++]);
                c_text(c, "}");
            }
            c_text(c, "}");
        }
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", source);
        return;
    }
    if (v->op == XR_LIR_CELL_TAKE) { c_cell_take(c, v, source); return; }
    uint32_t role = c_map_role(c, v);
    if (role) { c_map_call(c, v, role, source); return; }
    bool binding_copy=v->op==XR_LIR_MAP_REF_WRITE ||
        (v->op==XR_LIR_CELL_NEW && c_map_cell(c, v->type)) ||
        (v->op==XR_LIR_CELL_WRITE && c_map_cell(c, c_value_type(c, v->operands[0])));
    if (binding_copy && c->homes->values[v->operands[v->operand_count-1]].parameter) {
        c_collection_binding_copy(c,v->op==XR_LIR_CELL_NEW ? v->result : v->operands[0],
            v->operands[v->operand_count-1],source); return;
    }
    if (v->op == XR_LIR_MAP_REF_WRITE && c->homes->bindings[v->operands[0]].kind == XR_LIR_HOME_BINDING_CELL_PAYLOAD_BORROW) {
        const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
        c_text(c,"    xrt_native_cell_map_write("); c_value(c,binding->source); c_text(c,", ");
        c_value(c,v->operands[1]); c_format(c,", UINT32_C(%" PRIu32 "));\n",source);
        return;
    }
    if (c_carried(c,v)) return;
    bool forwarded_drop=(v->op==XR_LIR_MAP_DROP || v->op==XR_LIR_MAP_CELL_DROP) && c_binding_forward_drop(c,v);
    if (!forwarded_drop && v->op != XR_LIR_MAP_DROP && v->op != XR_LIR_MAP_BORROW) c_values_ensure_block(c, source);
    if (v->op == XR_LIR_MAP_BORROW) {
        const XrLirHomeBinding *binding = &c->homes->bindings[v->result];
        if (binding->kind == XR_LIR_HOME_BINDING_STATE_BORROW) {
            c_collection_state_borrow(c, v, binding, source);
        } else { c_format(c, "    v%" PRIu32 " = ", v->result); c_value(c, binding->source); c_text(c, ";\n"); }
    } else if (v->op == XR_LIR_MAP_RETAIN) {
        c_collection_retain(c, v, source);
    } else if (v->op == XR_LIR_MAP_DROP || v->op == XR_LIR_MAP_CELL_DROP) {
        size_t slot = v->op == XR_LIR_MAP_DROP ? c->homes->values[v->operands[0]].first_owner : c->homes->bindings[v->operands[0]].first_owner;
        c_frame_owner_clear(c, "    ", slot);
    } else {
        bool read = v->op == XR_LIR_CELL_READ || v->op == XR_LIR_MAP_REF_READ;
        const XrLirValueHome *home = &c->homes->values[read ? v->result : v->operands[v->operand_count - 1]];
        if (!read && (!home->owner_count || home->parameter)) { c_error(c, XR_LIR_C_UNSUPPORTED, "Map assignment requires its final owned source home"); return; }
        bool forwarded_copy=c_binding_forward_begin(c,v);
        c_text(c, "    { XrtManagedStatus status = xrt_place_copy_replace(");
        if (read) c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}", home->first_owner);
        else c_binding_target(c, v->op == XR_LIR_CELL_NEW ? v->result : v->operands[0], v->operands[v->operand_count - 1]);
        c_text(c, ", ");
        if (read) c_value(c, v->operands[0]);
        else c_binding_source(c, v->operands[v->operand_count - 1]);
        c_text(c, ", NULL);\n"); c_binding_require(c, source); c_text(c, "    }\n");
        if (forwarded_copy) c_text(c,"    }\n");
    }
    if (forwarded_drop) c_text(c,"    }\n");
}
