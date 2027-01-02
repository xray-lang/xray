/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_array.inc.c - Consume owned Array roles through the common runtime
 */
static bool c_array_intrinsic(LirC *c, const XrLirInstructionView *v, XrLirArrayIntrinsic *shape) {
    return v->op == XR_LIR_CALL_INTRINSIC &&
        xr_lir_array_intrinsic_view(c->request->module, v->intrinsic, shape) == XR_LIR_OK && shape->id;
}
static bool c_array_element_supported(const LirC *c, XrLirType element) {
    return xr_lir_internal_array_element(c->request->module, element);
}
static void c_array_admit_shapes(LirC *c) {
    XrLirArrayShape shape = {0};
    if (c->view.result == XR_LIR_ARRAY) {
        if (xr_lir_array_result_view(c->request->module, c->function, &shape) != XR_LIR_OK ||
            !c_array_element_supported(c, shape.element))
            c_error(c, XR_LIR_C_UNSUPPORTED, "Array result has no native element implementation");
    }
    for (uint32_t id = 1; id <= c->view.value_count && c->status == XR_LIR_C_OK; ++id) {
        XrLirValue value = {c->request->module, c->function.id, id};
        XrLirType type = c_value_type(c, id);
        if (type == XR_LIR_ARRAY || type == XR_LIR_ARRAY_CELL || type == XR_LIR_ARRAY_REF) {
            if (xr_lir_array_shape_view(c->request->module, value, &shape) != XR_LIR_OK ||
                !c_array_element_supported(c, shape.element))
                c_error(c, XR_LIR_C_UNSUPPORTED, "Array value has no native element implementation");
        } else if (type == XR_LIR_STATE_REF) {
            XrLirStateReference reference = {0};
            if (xr_lir_state_reference_view(c->request->module, value, &reference) != XR_LIR_OK ||
                (reference.payload == XR_LIR_ARRAY && !c_array_element_supported(c, reference.array_element)))
                c_error(c, XR_LIR_C_UNSUPPORTED, "module reference has no native element implementation");
        }
    }
}
/* Every Cell of this activation is one frame slot, and so is the taken
 * owner's home: the same words move an owner of any kind. */
static void c_cell_take(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (c_carried(c, v)) return;
    c_values_ensure_block(c, source);
    if (c_value_type(c, v->operands[0]) == XR_LIR_ARRAY_REF) {
        c_format(c, "    { XrtManagedStatus status=xrt_place_move_replace("
            "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}, ", c->homes->values[v->result].first_owner);
        c_value(c, v->operands[0]);
        c_text(c, ", NULL);\n"); c_binding_require(c, source); c_text(c, "    }\n");
        return;
    }
    c_frame_home_store(c, c->homes->values[v->result].first_owner);
    c_text(c, "xrt_managed_home_take(");
    c_frame_owner(c, c->homes->bindings[v->operands[0]].first_owner);
    c_text(c, "));\n");
}
static bool c_array_point(LirC *c, const XrLirInstructionView *v) {
    if (xr_lir_held_chain_op(v->op)) return true;
    XrLirArrayIntrinsic shape = {0};
    return c_array_intrinsic(c, v, &shape) || v->op == XR_LIR_ARRAY_RETAIN || v->op == XR_LIR_PARAMETER_ADOPT ||
        v->op == XR_LIR_ARRAY_BORROW || v->op == XR_LIR_ARRAY_REF_READ || v->op == XR_LIR_ARRAY_REF_WRITE ||
        v->op == XR_LIR_ARRAY_CUT || (v->op == XR_LIR_CELL_NEW && v->type == XR_LIR_ARRAY_CELL) ||
        (xr_lir_cell_load(v->op) && v->type == XR_LIR_ARRAY) ||
        (v->op == XR_LIR_CELL_WRITE && c_value_type(c, v->operands[0]) == XR_LIR_ARRAY_CELL);
}
static const char *c_array_kind(XrLirType element) {
    switch (element) {
    case XR_LIR_I64: return "XRT_BACKING_ARRAY_I64";
    case XR_LIR_STRING: return "XRT_BACKING_ARRAY_STRING";
    case XR_LIR_U8: return "XRT_BACKING_ARRAY_U8";
    case XR_LIR_U32: return "XRT_BACKING_ARRAY_U32";
    case XR_LIR_U64: return "XRT_BACKING_ARRAY_U64";
    case XR_LIR_F64: return "XRT_BACKING_ARRAY_F64";
    case XR_LIR_I1: return "XRT_BACKING_ARRAY_BOOL";
    case XR_LIR_RUNE: return "XRT_BACKING_ARRAY_RUNE";
    case XR_LIR_I8: return "XRT_BACKING_ARRAY_I8";
    case XR_LIR_I16: return "XRT_BACKING_ARRAY_I16";
    case XR_LIR_U16: return "XRT_BACKING_ARRAY_U16";
    case XR_LIR_I32: return "XRT_BACKING_ARRAY_I32";
    case XR_LIR_F32: return "XRT_BACKING_ARRAY_F32";
    default: return NULL;
    }
}
static const char *c_array_member(XrLirType element) {
    switch (element) {
    case XR_LIR_STRING: return "string";
    case XR_LIR_I1: case XR_LIR_U8: return "u8";
    case XR_LIR_U32: return "u32";
    case XR_LIR_U64: return "u64";
    case XR_LIR_F64: return "f64";
    case XR_LIR_RUNE: return "rune";
    case XR_LIR_I8: return "i8";
    case XR_LIR_I16: return "i16";
    case XR_LIR_U16: return "u16";
    case XR_LIR_I32: return "i32";
    case XR_LIR_F32: return "f32";
    default: return "i64";
    }
}
static void c_array_require(LirC *c, uint32_t source) {
    c_text(c, "    if (status != XRT_MANAGED_OK)");
    c_managed_leave(c, "status", source);
}
/* A verified local MOVE needs no external guard or callback. Empty the
 * source before the store can retire an earlier destination owner. */
static void c_frame_move_owner(LirC *c, size_t destination, size_t source) {
    if (destination == source) return;
    c_frame_home_store(c, destination);
    c_text(c, "xrt_managed_home_take(");
    c_frame_owner(c, source);
    c_text(c, "));\n");
}
/* A borrowed input remains protected by its caller or source home. */
static void c_array_copy_end(LirC *c, uint32_t value, uint32_t source) {
    const XrLirValueHome *home=&c->homes->values[value];
    c_text(c, ";\n");
    c_text(c, "    if (!xrt_managed_retain(owner))");
    c_managed_leave(c, "XRT_MANAGED_REFCOUNT", source);
    c_text(c, "    xrt_managed_home_store("); c_frame_owner(c, home->first_owner); c_text(c, ", owner); }\n");
}
static void c_array_item(LirC *c, XrLirType element, uint32_t operand) {
    const char *kind = c_array_kind(element);
    if (!kind) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "Array element has no target receiver");
        return;
    }
    c_format(c, "{%s, {. %s = ", kind, c_array_member(element));
    if (element==XR_LIR_STRING) c_text(c,"(XrtStringBacking *)");
    c_value(c,operand); c_text(c,"}}");
}
/* A scalar element has no owner to retain, so its bytes are copied here. One
 * unsigned comparison rejects negative and oversized indices together, and
 * stating that the failure does not return lets the C compiler drop or move
 * repeated checks. */
static void c_array_scalar_get(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c_text(c,"    { const XrtArrayBacking *array = (const XrtArrayBacking *)");
    c_value(c,v->operands[0]); c_text(c,";\n    const int64_t index = ");
    c_value(c,v->operands[1]); c_text(c,";\n");
    if (!xr_lir_held_fact(&c->held_facts, c->block, c->instruction - 1, XR_LIR_HELD_IN_BOUNDS))
        c_format(c,"    if ((uint64_t)index >= array->length) xrt_fatal_index(%s, UINT32_C(%" PRIu32 "), index, array->length);\n",
            c_exec(c),source);
    if (v->type == XR_LIR_I1)
        c_format(c,"    v%" PRIu32 " = xrt_array_elements(array)[index] != 0;\n    }\n",v->result);
    else c_format(c,"    memcpy(&v%" PRIu32 ", xrt_array_elements(array) + (size_t)index * sizeof(v%" PRIu32 "), sizeof(v%" PRIu32 "));\n    }\n",
        v->result,v->result,v->result);
}
static void c_array_copy_close(LirC *c, uint32_t source) {
    c_format(c, ");\n      if (xrl_copy_status != XRT_MANAGED_OK) xrt_fatal_managed(%s, "
        "xrl_copy_status, UINT32_C(%" PRIu32 ")); }\n", c_exec(c), source);
}
/* An edit writes where the binding is. The frame matters only when this
 * activation owns something there; a lent place belongs to a caller. */
static void c_array_edit_frame(LirC *c, uint32_t source) {
    if (c->homes->owned_frame_needed) c_values_ensure_block(c, source);
}
/* Whether V only carries the value of a field through its edits: the field
 * keeps it, so nothing moves. */
static bool c_in_field(const LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_CLASS_WRITE) return c_field_take(c, v->operands[1]) != NULL;
    if (v->op == XR_LIR_ARRAY_DROP || v->op == XR_LIR_ARRAY_CELL_DROP) return c_field_take(c, v->operands[0]) != NULL;
    return v->result && c_field_take(c, v->result);
}
/* Whether this function can name the owner field of the Array that VALUE
 * binds: a slot of its own frame, or a field. */
static bool c_array_field_known(const LirC *c, uint32_t value) {
    const XrLirHomeBinding *binding = c->homes && c->homes->bindings ? &c->homes->bindings[value] : NULL;
    return c_field_take(c, value) || (binding && binding->kind == XR_LIR_HOME_BINDING_LOCAL &&
        !binding->inline_value && binding->first_owner < c->homes->frame.slot_count);
}
static void c_array_field(LirC *c, uint32_t value) {
    const XrLirInstructionView *take = c_field_take(c, value);
    if (!take) { c_frame_owner(c, c->homes->bindings[value].first_owner); return; }
    c_text(c, "(XrtManagedHeader **)(void *)(");
    c_field_address(c, take);
    c_text(c, ")");
}
/* How an edit puts one row where the Array is. */
typedef enum LirCRowEdit {
    LIR_C_ROW_RUNTIME, LIR_C_ROW_REFERENCE, LIR_C_ROW_PLAIN, LIR_C_ROW_GIVEN
} LirCRowEdit;
typedef struct LirCRow {
    LirCRowEdit edit;
    bool setting, reference;
    size_t size;
} LirCRow;
/* The row that V pushes or sets, and whether RELEASE, the next instruction
 * that does anything, releases the value that it comes from. */
static LirCRow c_array_row(LirC *c, const XrLirInstructionView *v, const XrLirInstructionView *release) {
    LirCRow row = {0};
    XrLirArrayIntrinsic shape = {0};
    if (!c_array_intrinsic(c, v, &shape) ||
        (shape.operation != XR_LIR_ARRAY_OP_PUSH && shape.operation != XR_LIR_ARRAY_OP_SET) ||
        !c_array_field_known(c, v->operands[0])) return row;
    const XrLirModule *module = c->request->module;
    const XrLirType element = xr_lir_array_intrinsic_element(&shape);
    XrtValuePlanSpec spec = {.size = sizeof(XrtManagedHeader *)};
    row.setting = shape.operation == XR_LIR_ARRAY_OP_SET;
    if (element == XR_LIR_STRING) row.reference = true;
    else if (!xr_lir_inline_array_ordinal(module, element) || xr_lir_json_scalar_type(module, element) ||
        !c_value_array_rows(c, c->homes->bindings[v->operands[0]].type, &spec)) return row;
    else row.reference = c_value_reference(&spec);
    row.size = spec.size;
    const uint32_t item = v->operands[v->operand_count - 1];
    const XrLirValueHome *home = &c->homes->values[item];
    /* The value leaves its own home, which the release would have emptied. */
    const bool owned = (home->owner_count || home->value_home) && !home->parameter && !home->borrow_source &&
        !home->literal_borrow && !home->landing && !home->module_array_slot && !home->vacant &&
        !(c->owner_local && c->owner_local[item]) && (!row.reference || home->first_owner < c->homes->frame.slot_count);
    if (release && owned && (xr_lir_home_release(release->op) || release->op == XR_LIR_STRING_DROP) &&
        release->operands[0] == item && !xr_lir_task_handle(module, c_value_type(c, item)))
        row.edit = LIR_C_ROW_GIVEN;
    else if (row.reference) row.edit = LIR_C_ROW_REFERENCE;
    else if (xrt_value_spec_owner_free(&spec)) row.edit = LIR_C_ROW_PLAIN;
    return row;
}
/* Whether nothing is emitted for the instruction at INDEX of this block, since
 * it only hands the edited Array to or from the place that keeps it. */
static bool c_array_silent(LirC *c, uint32_t index) {
    const XrLirBlock block = {c->request->module, c->function.id, c->block};
    XrLirInstructionView v = {0}, previous = {0};
    if (xr_lir_instruction_view(c->request->module, block, index, &v) != XR_LIR_OK) return false;
    const bool follows = index && xr_lir_instruction_view(c->request->module, block, index - 1, &previous) == XR_LIR_OK;
    return xr_lir_home_carries(c->homes, &v, follows ? &previous : NULL) ||
        ((v.op == XR_LIR_CLASS_WRITE || v.op == XR_LIR_CELL_NEW || xr_lir_cell_load(v.op) || v.op == XR_LIR_ARRAY_DROP ||
            v.op == XR_LIR_ARRAY_CELL_DROP) && c_in_field(c, &v));
}
/* Whether the current instruction releases a value that a push has taken
 * along, so that nothing is left to do. What a set replaces is in the home
 * that the new row came from, and is released from there. */
static bool c_array_row_given(LirC *c, const XrLirInstructionView *release) {
    if ((!xr_lir_home_release(release->op) && release->op != XR_LIR_STRING_DROP) || c->instruction < 2) return false;
    uint32_t index = c->instruction - 2;
    while (index && c_array_silent(c, index)) --index;
    XrLirInstructionView write = {0};
    if (xr_lir_instruction_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, c->block},
        index, &write) != XR_LIR_OK) return false;
    const LirCRow row = c_array_row(c, &write, release);
    return row.edit == LIR_C_ROW_GIVEN && !row.setting;
}
/* Edits the Array where it is, and opens the branch for what the runtime has
 * to settle. */
static LirCRow c_array_row_open(LirC *c, const XrLirInstructionView *v, XrLirInstructionView *release) {
    uint32_t index = c->instruction;
    while (c_array_silent(c, index)) ++index;
    const bool follows = xr_lir_instruction_view(c->request->module,
        (XrLirBlock){c->request->module, c->function.id, c->block}, index, release) == XR_LIR_OK;
    const LirCRow row = c_array_row(c, v, follows ? release : NULL);
    if (row.edit == LIR_C_ROW_RUNTIME) return row;
    const uint32_t item = v->operands[v->operand_count - 1];
    const bool given = row.edit == LIR_C_ROW_GIVEN;
    c_format(c, "    if (!xrt_array_%s(", row.edit == LIR_C_ROW_REFERENCE ? row.setting ? "reference_set" : "reference_push" :
        given ? row.setting ? "row_swap" : "row_give" : row.setting ? "row_set" : "row_push");
    c_array_field(c, v->operands[0]);
    c_text(c, ", ");
    if (row.setting) { c_value(c, v->operands[1]); c_text(c, ", "); }
    if (row.edit == LIR_C_ROW_REFERENCE) { c_text(c, "(XrtManagedHeader *)"); c_value(c, item); }
    else if (row.reference) c_frame_owner(c, c->homes->values[item].first_owner);
    else { c_text(c, "&"); c_value(c, item); }
    if (given && row.setting) c_format(c, ", &(%s){0}", c_type(c, c_value_type(c, item)));
    if (row.edit != LIR_C_ROW_REFERENCE) c_format(c, ", %zu", row.size);
    c_text(c, ")) {\n");
    return row;
}
static void c_array_row_close(LirC *c, const LirCRow *row, const XrLirInstructionView *release, uint32_t source) {
    if (row->edit == LIR_C_ROW_RUNTIME) return;
    if (row->edit == LIR_C_ROW_GIVEN && !row->setting) {
        if (release->op == XR_LIR_VALUE_DROP) c_record_instruction(c, release, source);
        else c_frame_owner_clear(c, "    ", c->homes->values[release->operands[0]].first_owner);
    }
    c_text(c, "    }\n");
}
/* Names an Array and a checked index into it. */
static void c_array_index(LirC *c, uint32_t array, uint32_t index, uint32_t source) {
    c_text(c, "    { const XrtArrayBacking *array = (const XrtArrayBacking *)"); c_value(c, array);
    c_text(c, ";\n    const int64_t index = "); c_value(c, index);
    c_format(c, ";\n    if ((uint64_t)index >= array->length) xrt_fatal_index(%s, UINT32_C(%" PRIu32 "), index, array->length);\n",
        c_exec(c), source);
}
static void c_array_inline(LirC *c, const XrLirInstructionView *v, const XrLirArrayIntrinsic *shape,
    XrLirType element, uint32_t source) {
    if (shape->operation == XR_LIR_ARRAY_OP_CAPACITY) {
        /* Literals take a uint32_t count; inline growth is capped at INT64_MAX. */
        c_format(c,"    v%" PRIu32 " = (int64_t)((const XrtArrayBacking *)",v->result);
        c_value(c,v->operands[0]); c_text(c,")->capacity;\n"); return;
    }
    if (shape->operation == XR_LIR_ARRAY_OP_NEW) {
        c_values_ensure_block(c,source);
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_frame_home_store(c,home->first_owner);
        c_format(c,"xrt_native_array_inline_create(&xrl_value_image, UINT32_C(%" PRIu32 "), ",home->type);
        if (!v->operand_count) c_text(c,"NULL");
        else {
            XrLirType item = xr_lir_array_item_type(c->request->module, element);
            c_format(c,"(const %s[]){",c_type(c,item));
            for (uint32_t i=0;i<v->operand_count;++i) {
                if (i) c_text(c,", ");
                c_value(c,v->operands[i]);
            }
            c_text(c,"}");
        }
        c_format(c,", UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")));\n",v->operand_count,source);
        return;
    }
    if (shape->operation == XR_LIR_ARRAY_OP_REPEAT || shape->operation == XR_LIR_ARRAY_OP_WITH_CAPACITY ||
        shape->operation == XR_LIR_ARRAY_OP_RESERVE) {
        const bool repeat = shape->operation == XR_LIR_ARRAY_OP_REPEAT;
        c_values_ensure_block(c, source);
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_frame_home_store(c, home->first_owner);
        c_format(c, "xrt_native_array_inline_%s(&xrl_value_image, UINT32_C(%" PRIu32 "), ", repeat ? "repeat" :
            shape->operation == XR_LIR_ARRAY_OP_RESERVE ? "reserve" : "with_capacity", home->type);
        if (repeat) {
            c_format(c, "(const %s[]){", c_type(c, xr_lir_array_item_type(c->request->module, element)));
            c_value(c, v->operands[1]);
            c_text(c, "}, ");
            c_value(c, v->operands[0]);
        } else for (uint32_t i = 0; i < v->operand_count; ++i) {
            if (i) c_text(c, ", ");
            c_value(c, v->operands[i]);
        }
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", source);
        return;
    }
    if (shape->operation == XR_LIR_ARRAY_OP_PUSH || shape->operation == XR_LIR_ARRAY_OP_SET) {
        bool setting = shape->operation == XR_LIR_ARRAY_OP_SET;
        bool json = xr_lir_json_scalar_type(c->request->module, element);
        bool aggregate = xr_lir_inline_array_row_append(c->request->module, element);
        c_array_edit_frame(c, source);
        const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
        bool row_set = setting && xr_lir_inline_array_row_set(c->request->module, element);
        XrLirInstructionView release = {0};
        const LirCRow row = c_array_row_open(c, v, &release);
        if (setting)
            c_text(c, json ? "    xrt_native_array_json_set(" :
                row_set ? "    xrt_native_array_inline_aggregate_set(" : "    xrt_native_array_inline_nested_set(");
        else
            c_text(c, json ? "    xrt_native_array_json_append(" :
                aggregate ? "    xrt_native_array_inline_aggregate_append(" : "    xrt_native_array_inline_class_append(");
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), ", binding->type);
        if (setting) {
            c_value(c, v->operands[1]);
            c_text(c, ", ");
        }
        c_text(c, json || row_set || (!setting && aggregate) ? "&" : "(XrtManagedHeader *)");
        c_value(c, v->operands[v->operand_count - 1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_array_row_close(c, &row, &release, source);
        return;
    }
    if (shape->operation != XR_LIR_ARRAY_OP_GET) {
        c_error(c,XR_LIR_C_UNSUPPORTED,"inline Array operation has no target receiver"); return;
    }
    const XrLirValueHome *result = &c->homes->values[v->result];
    if (result->owner_count || result->value_home) c_values_ensure_block(c,source);
    const XrLirValueHome *array = &c->homes->values[v->operands[0]];
    XrtValuePlanSpec rows = {0};
    if (c_value_array_rows(c, array->type, &rows)) {
        c_array_index(c, v->operands[0], v->operands[1], source);
        c_format(c, "    const void *row = xrt_array_elements(array) + (size_t)index * %zu;\n", rows.size);
    } else {
        c_text(c,"    { const void *row = xrt_native_array_inline_at("); c_value(c,v->operands[0]);
        c_format(c,", &xrl_value_image, UINT32_C(%" PRIu32 "), ",array->type);
        c_value(c,v->operands[1]);
        c_format(c,", UINT32_C(%" PRIu32 "));\n",source);
    }
    if (result->value_home) {
        c_value_drop_home(c, result->type, "xrl_payload", result->offset);
        c_value_copy_open(c, result->type);
        c_format(c, "row, (unsigned char *)xrl_payload + %zu", result->offset);
        c_array_copy_close(c, source);
    } else if (result->owner_count) {
        c_values_replace_begin(c,v->result,source); c_text(c,"row"); c_array_copy_close(c,source);
    } else {
        c_text(c,"    memcpy(&"); c_value(c,v->result); c_text(c,", row, sizeof(");
        c_value(c,v->result); c_text(c,"));\n");
    }
    c_text(c,"    }\n");
}
/* One element written to the Array where the field holds it. */
static void c_field_edit(LirC *c, const XrLirInstructionView *v, const XrLirInstructionView *take,
    XrLirType element, bool setting, uint32_t source) {
    const bool scalar = xr_lir_array_holdable(element);
    c_text(c, scalar ? setting ? "    xrt_array_field_set(" : "    xrt_array_field_push(" :
        "    xrt_native_array_update_field(");
    c_field_address(c, take);
    if (scalar) {
        if (setting) { c_text(c, ", "); c_value(c, v->operands[1]); }
        c_text(c, ", (XrtArrayItem)");
    } else {
        c_text(c, setting ? ", &(XrtArrayUpdate){XRT_ARRAY_UPDATE_SET, " : ", &(XrtArrayUpdate){XRT_ARRAY_UPDATE_PUSH, ");
        if (setting) c_value(c, v->operands[1]); else c_text(c, "0");
        c_text(c, ", ");
    }
    c_array_item(c, element, v->operands[v->operand_count - 1]);
    c_format(c, "%s, UINT32_C(%" PRIu32 "));\n", scalar ? "" : "}", source);
}
static void c_array_vacate(LirC *c, const XrLirInstructionView *v, XrLirType element, uint32_t source) {
    c_array_edit_frame(c, source);
    c_text(c, "    xrt_native_array_vacate("); c_value(c, v->operands[0]);
    if (element == XR_LIR_STRING) c_text(c, ", NULL, 0, ");
    else c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), ", c->homes->bindings[v->operands[0]].type);
    c_value(c, v->operands[1]); c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
}
static void c_array_cut(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
    const char *kind = c_array_kind(
        c->request->module->functions[c->function.id - 1].values[v->operands[0] - 1].array_element);
    c_array_edit_frame(c, source);
    c_text(c, "    xrt_native_array_cut("); c_value(c, v->operands[0]);
    if (kind) c_format(c, ", %s, NULL, 0, ", kind);
    else c_format(c, ", XRT_BACKING_ARRAY_COUNT, &xrl_value_image, UINT32_C(%" PRIu32 "), ", binding->type);
    c_value(c, v->operands[1]); c_text(c, ", ");
    c_value(c, v->operands[2]); c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
}
static void c_array_call(LirC *c, const XrLirInstructionView *v,
    const XrLirArrayIntrinsic *shape, uint32_t source) {
    XrLirType element = xr_lir_array_intrinsic_element(shape);
    if (shape->operation == XR_LIR_ARRAY_OP_LEN) {
        c_format(c,"    v%" PRIu32 " = (int64_t)((const XrtArrayBacking *)",v->result);
        c_value(c,v->operands[0]); c_text(c,")->length;\n"); return;
    }
    if (shape->operation == XR_LIR_ARRAY_OP_VACATE) { c_array_vacate(c, v, element, source); return; }
    if (xr_lir_inline_array_ordinal(c->request->module,element)) {
        c_array_inline(c,v,shape,element,source); return;
    }
    const char *kind=c_array_kind(element);
    if (!kind) { c_error(c,XR_LIR_C_UNSUPPORTED,"Array element has no target receiver"); return; }
    if (shape->operation == XR_LIR_ARRAY_OP_CAPACITY) {
        c_format(c,"    v%" PRIu32 " = xrt_native_array_capacity(",v->result); c_value(c,v->operands[0]);
        c_format(c,", %s, UINT32_C(%" PRIu32 "));\n",kind,source);
        return;
    }
    const XrLirValueHome *home=v->result ? &c->homes->values[v->result] : NULL;
    /* A binding update builds its replacement in its own pending backing and
     * needs the Frame only when its binding lives there. */
    if ((shape->operation != XR_LIR_ARRAY_OP_GET || element == XR_LIR_STRING) &&
        ((home && home->owner_count) || c->homes->owned_frame_needed)) {
        c_values_ensure_block(c, source);
        /* This guard runs before the operation on every path through the
         * block. A resumed task can start after it. */
        if (!c->leave_edge && !c_task_step(c, c->function.id)) c->frame_ready = true;
    }
    if (shape->operation == XR_LIR_ARRAY_OP_WITH_CAPACITY) {
        c_frame_home_store(c,home->first_owner);
        c_format(c,"xrt_native_array_with_capacity(%s, ",kind);
        c_value(c,v->operands[0]);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        return;
    }
    switch (shape->operation) {
    case XR_LIR_ARRAY_OP_NEW:
        c_frame_home_store(c,home->first_owner);
        c_format(c,"xrt_native_array_create(&(XrtArrayInput){%s, ",kind);
        if (!v->operand_count) c_text(c,"NULL");
        else {
            c_format(c,"(%s[]){",element==XR_LIR_STRING ? "XrtStringBacking *" :
                element==XR_LIR_I1 ? "uint8_t" : c_type(c,element));
            for (uint32_t i=0;i<v->operand_count;++i) {
                if (i) c_text(c,", ");
                if (element==XR_LIR_STRING) c_text(c,"(XrtStringBacking *)");
                c_value(c,v->operands[i]);
            }
            c_text(c,"}");
        }
        c_format(c,", %" PRIu32 "}, UINT32_C(%" PRIu32 ")));\n",v->operand_count,source);
        return;
    case XR_LIR_ARRAY_OP_GET:
        if (element != XR_LIR_STRING) { c_array_scalar_get(c,v,source); return; }
        c_array_index(c, v->operands[0], v->operands[1], source);
        c_text(c, "    const XrtManagedStatus status = xrt_managed_home_copy(");
        c_frame_owner(c, c->homes->values[v->result].first_owner);
        c_text(c, ", xrt_array_elements(array) + (size_t)index * sizeof(XrtManagedHeader *));\n");
        c_array_require(c, source);
        c_text(c, "    }\n");
        return;
    case XR_LIR_ARRAY_OP_SET: case XR_LIR_ARRAY_OP_PUSH: {
        const XrLirHomeBinding *binding=&c->homes->bindings[v->operands[0]];
        if (!binding->type) {
            c_error(c,XR_LIR_C_INVALID_LIR,"Array mutation lost its exact binding type"); return;
        }
        bool setting = shape->operation == XR_LIR_ARRAY_OP_SET;
        const XrLirInstructionView *field = c_field_take(c, v->operands[0]);
        XrLirInstructionView release = {0};
        const LirCRow row = c_array_row_open(c, v, &release);
        if (field) {
            c_field_edit(c, v, field, element, setting, source);
            c_array_row_close(c, &row, &release, source);
            return;
        }
        if (c->homes->values[v->operands[0]].stationary_owner) {
            /* Only this activation reaches an owner that a Cell carries. */
            c_text(c, "    { XrtManagedHeader **xrl_carried = "); c_frame_owner(c, binding->first_owner);
            c_format(c, ";\n      XrtManagedStatus status = xrt_native_array_held_update_owner(xrl_carried, %s, "
                "&(XrtArrayUpdate){%s, ", kind, setting ? "XRT_ARRAY_UPDATE_SET" : "XRT_ARRAY_UPDATE_PUSH");
            if (setting) c_value(c, v->operands[1]); else c_text(c, "0");
            c_text(c, ", "); c_array_item(c, element, v->operands[v->operand_count - 1]);
            c_format(c, "}, UINT32_C(%" PRIu32 "));\n", source);
            if (setting) {
                c_format(c, "      if (status == XRT_MANAGED_BOUNDS) xrt_fatal_index(%s, UINT32_C(%" PRIu32 "), ",
                    c_exec(c), source);
                c_value(c, v->operands[1]);
                c_text(c, ", ((const XrtArrayBacking *)*xrl_carried)->length);\n");
            }
            c_text(c, "      if (status != XRT_MANAGED_OK)"); c_managed_leave(c, "status", source);
            c_text(c, "    }\n");
            c_array_row_close(c, &row, &release, source);
            return;
        }
        c_text(c,"    xrt_native_array_update_place("); c_value(c,v->operands[0]);
        c_format(c,", %s, &(XrtArrayUpdate){%s, ",kind,
            setting ? "XRT_ARRAY_UPDATE_SET" : "XRT_ARRAY_UPDATE_PUSH");
        if (setting) c_value(c,v->operands[1]); else c_text(c,"0");
        c_text(c,", "); c_array_item(c,element,v->operands[v->operand_count-1]);
        c_format(c,"}, UINT32_C(%" PRIu32 "));\n",source);
        c_array_row_close(c, &row, &release, source);
        return;
    }
    case XR_LIR_ARRAY_OP_REPEAT:
        c_frame_home_store(c,home->first_owner);
        c_text(c,"xrt_native_array_repeat(&(XrtArrayItem)");
        c_array_item(c,element,v->operands[1]); c_text(c,", "); c_value(c,v->operands[0]);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        return;
    case XR_LIR_ARRAY_OP_RESERVE:
        c_frame_home_store(c,home->first_owner); c_text(c,"xrt_native_array_reserve(");
        c_value(c,v->operands[0]); c_format(c,", %s, ",kind); c_value(c,v->operands[1]);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        return;
    case XR_LIR_ARRAY_OP_APPEND_BYTES: case XR_LIR_ARRAY_OP_REPEAT_BYTES: {
        const bool append = shape->operation == XR_LIR_ARRAY_OP_APPEND_BYTES;
        if (element != XR_LIR_U8 || !c->homes->bindings[v->operands[0]].type) {
            c_error(c, XR_LIR_C_INVALID_LIR, "a byte edit lost its exact Array binding");
            return;
        }
        c_text(c, "    xrt_native_array_update_place(");
        c_value(c, v->operands[0]);
        c_format(c, ", XRT_BACKING_ARRAY_U8, &(XrtArrayUpdate){.operation=%s,",
            append ? "XRT_ARRAY_UPDATE_APPEND_BYTES" : "XRT_ARRAY_UPDATE_REPEAT_BYTES");
        if (!append) {
            c_text(c, ".index=");
            c_value(c, v->operands[1]);
            c_text(c, ",");
        }
        c_format(c, ".item={.kind=XRT_BACKING_ARRAY_U8,.value.%s=", append ? "bytes" : "i64");
        c_value(c, v->operands[append ? 1 : 2]);
        c_format(c, "}}, UINT32_C(%" PRIu32 "));\n", source);
        return;
    }
    case XR_LIR_ARRAY_OP_COPY_STRING_BYTES:
        c_frame_home_store(c,home->first_owner); c_text(c,"xrt_native_string_copy_bytes((const XrtStringBacking *)");
        c_value(c,v->operands[0]); c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        return;
    case XR_LIR_ARRAY_OP_DISPLAY:
        c_frame_home_store(c,home->first_owner); c_text(c,"xrt_native_array_display("); c_value(c,v->operands[0]);
        c_format(c,", %s, UINT32_C(%" PRIu32 ")));\n",kind,source);
        return;
    default: c_error(c,XR_LIR_C_UNSUPPORTED,"Array operation has no target receiver"); return;
    }
}

static void c_array_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (c_in_field(c, v)) return;
    if (v->op == XR_LIR_CELL_TAKE) { c_cell_take(c, v, source); return; }
    if (v->op == XR_LIR_ARRAY_CUT) { c_array_cut(c, v, source); return; }
    if (xr_lir_held_chain_op(v->op)) {
        c_held_instruction(c, v, source);
        return;
    }
    XrLirArrayIntrinsic shape={0};
    if (c_array_intrinsic(c,v,&shape)) { c_array_call(c,v,&shape,source); return; }
    bool binding_copy=v->op==XR_LIR_CELL_NEW || v->op==XR_LIR_CELL_WRITE || v->op==XR_LIR_ARRAY_REF_WRITE;
    if (binding_copy && c->homes->values[v->operands[v->operand_count-1]].parameter) {
        c_collection_binding_copy(c,v->op==XR_LIR_CELL_NEW ? v->result : v->operands[0],
            v->operands[v->operand_count-1],source); return;
    }
    /* The landing formal is already where its chain lives. */
    if (v->op==XR_LIR_PARAMETER_ADOPT && c_landing(c,v->result)) return;
    if (v->op == XR_LIR_ARRAY_DROP && c->homes->values[v->operands[0]].module_array_slot) return;
    if (c_carried(c,v)) return;
    bool forwarded_drop=(v->op==XR_LIR_ARRAY_DROP || v->op==XR_LIR_ARRAY_CELL_DROP) && c_binding_forward_drop(c,v);
    if (!forwarded_drop && v->op != XR_LIR_ARRAY_DROP && v->op != XR_LIR_ARRAY_BORROW) c_values_ensure_block(c,source);
    if (v->op==XR_LIR_ARRAY_BORROW) {
        const XrLirHomeBinding *binding=&c->homes->bindings[v->result];
        if (binding->kind==XR_LIR_HOME_BINDING_STATE_BORROW) {
            c_state_check_value(c,binding->source,source);
            c_text(c,"    { XrtManagedStatus status=xrt_module_external_owner("); c_value(c,binding->source);
            c_format(c,", 0, &xrl_array_binding%" PRIu32 ");\n",v->result); c_array_require(c,source); c_text(c,"    }\n");
            c_format(c,"    v%" PRIu32 " = (XrtPlace){.external=&xrl_array_binding%" PRIu32 ", .nulls=XRT_PLACE_NONNULL};\n",v->result,v->result);
        } else { c_format(c,"    v%" PRIu32 " = ",v->result); c_value(c,binding->source); c_text(c,";\n"); }
    } else if (v->op==XR_LIR_ARRAY_RETAIN) {
        c_text(c,"    { XrtManagedHeader *owner = "); c_value(c,v->operands[0]); c_array_copy_end(c,v->result,source);
    } else if (v->op==XR_LIR_PARAMETER_ADOPT && !c_managed_leaf(c, v->type)) {
        if (!c_task_step(c, c->function.id)) c->frame_ready = true;
        c_text(c, "    "); c_value(c, v->result); c_text(c, " = "); c_value(c, v->operands[0]);
        c_text(c, ";\n    memset(&"); c_value(c, v->operands[0]);
        c_text(c, ", 0, sizeof("); c_value(c, v->operands[0]); c_text(c, "));\n");
    } else if (v->op==XR_LIR_PARAMETER_ADOPT) {
        /* Adopts lead the entry block. The first acquisition dominates
         * the remaining adopts, and each take empties one C parameter. */
        size_t slot = c->homes->values[v->result].first_owner;
        if (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) {
            c_text(c, "    "); c_local_owner_name(c, slot); c_text(c, " = ");
        } else {
            c_text(c, "    *"); c_frame_owner(c, slot); c_text(c, " = ");
            if (!c_task_step(c, c->function.id)) c->frame_ready = true;
        }
        c_text(c, "xrt_managed_home_take(&"); c_value(c, v->operands[0]); c_text(c, ");\n");
    } else if (v->op==XR_LIR_ARRAY_DROP || v->op==XR_LIR_ARRAY_CELL_DROP) {
        size_t slot=v->op==XR_LIR_ARRAY_DROP ? c->homes->values[v->operands[0]].first_owner : c->homes->bindings[v->operands[0]].first_owner;
        c_frame_owner_clear(c,"    ",slot);
    } else {
        bool read=v->op==XR_LIR_CELL_READ || v->op==XR_LIR_ARRAY_REF_READ;
        const XrLirValueHome *home=&c->homes->values[read ? v->result : v->operands[v->operand_count-1]];
        if (!read && !home->owner_count) { c_error(c,XR_LIR_C_UNSUPPORTED,"Array assignment requires its final owned source home"); return; }
        bool forwarded_copy=c_binding_forward_begin(c,v);
        c_format(c,"    { XrtManagedStatus status=xrt_place_%s_replace(",c_given(c,v) ? "move" : "copy");
        if (read) c_format(c,"(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}",home->first_owner);
        else c_binding_target(c,v->op==XR_LIR_CELL_NEW ? v->result : v->operands[0],v->operands[v->operand_count-1]);
        c_text(c,", ");
        if (read) c_value(c,v->operands[0]);
        else c_binding_source(c,v->operands[v->operand_count-1]);
        c_text(c,", NULL);\n");
        c_binding_require(c, source);
        c_text(c,"    }\n");
        if (forwarded_copy) c_text(c,"    }\n");
    }
    if (forwarded_drop) c_text(c,"    }\n");
}
