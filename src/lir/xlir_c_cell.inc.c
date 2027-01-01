/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_cell.inc.c - Variables that heap environments share
 *
 * KEY CONCEPT:
 *   Such a Cell is one counted object. Every scope and every environment that
 *   names it holds one reference, released like any other owner; only the
 *   access to its payload is special.
 */
static const XrLirValueHome *c_cell_home(LirC *c, uint32_t value) {
    const XrLirValueHome *home = c->homes ? &c->homes->values[value] : NULL;
    if (!home || !home->type || !home->cell_payload_type || home->cell_payload_type > c->value_types->count) {
        c_error(c,XR_LIR_C_INVALID_LIR,"Cell value has no payload layout"); return NULL;
    }
    return home;
}
static void c_cell_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const uint32_t value = v->op == XR_LIR_CELL_NEW ? v->result : v->operands[0];
    const XrLirValueHome *cell = c_cell_home(c,value);
    if (!cell) return;
    XrtValueKind payload = c->value_types->rows[cell->cell_payload_type - 1].spec.kind;
    if (v->op == XR_LIR_CELL_NEW) {
        c_values_ensure_block(c,source);
        c_text(c,"    { XrtNativeCellInput input = {.image=&xrl_value_image, .state=");
        if (c->view.parameter_count && c->view.parameter_types[c->view.parameter_count - 1] == XR_LIR_STATE)
            c_format(c,"p%" PRIu32,c->view.parameter_count - 1);
        else c_text(c,"NULL");
        c_format(c,", .type=UINT32_C(%" PRIu32 "), .initial.%s=",cell->type,payload == XRT_VALUE_I64 ? "i64" : "map");
        c_value(c,v->operands[0]); c_text(c,"};\n");
        c_frame_home_store(c,cell->first_owner);
        c_format(c,"xrt_native_cell_create(&input, UINT32_C(%" PRIu32 ")));\n    }\n",source);
    } else if (v->op == XR_LIR_CELL_READ && payload == XRT_VALUE_I64) {
        c_format(c,"    v%" PRIu32 " = xrt_native_cell_i64_read(",v->result); c_value(c,value);
        c_format(c,", UINT32_C(%" PRIu32 "));\n",source);
    } else if (v->op == XR_LIR_CELL_READ) {
        c_values_ensure_block(c,source);
        c_frame_home_store(c,c->homes->values[v->result].first_owner);
        c_text(c,"xrt_native_cell_map_read_copy("); c_value(c,value);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
    } else if (v->op == XR_LIR_CELL_WRITE) {
        c_text(c,payload == XRT_VALUE_I64 ? "    xrt_native_cell_i64_write(" : "    xrt_native_cell_map_write(");
        c_value(c,value); c_text(c,", "); c_value(c,v->operands[1]); c_format(c,", UINT32_C(%" PRIu32 "));\n",source);
    } else if (v->op == XR_LIR_MAP_BORROW && payload == XRT_VALUE_MAP_STRING_I64) {
        const XrLirHomeBinding *binding = &c->homes->bindings[v->result];
        if (binding->kind != XR_LIR_HOME_BINDING_CELL_PAYLOAD_BORROW || binding->source != value || binding->type != cell->cell_payload_type) {
            c_error(c,XR_LIR_C_INVALID_LIR,"Map reference lost its actual Cell payload source"); return;
        }
        c_format(c,"    xrl_array_binding%" PRIu32 " = xrt_native_cell_map_binding(",v->result); c_value(c,value);
        c_format(c,", UINT32_C(%" PRIu32 "));\n",source);
        c_format(c,"    v%" PRIu32 " = (XrtPlace){.external=&xrl_array_binding%" PRIu32 ",.nulls=XRT_PLACE_NONNULL};\n",v->result,v->result);
    } else c_error(c,XR_LIR_C_INVALID_LIR,"Cell operation disagrees with its admitted payload");
}
