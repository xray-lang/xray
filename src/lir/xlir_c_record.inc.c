/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_record.inc.c - Natural Record values over stable inline owner homes
 *
 * KEY CONCEPT:
 *   Typed local snapshots borrow their operand owners only through the Core
 *   call. All owned results publish through their real Frame leaf slots.
 */
static bool c_value_ref_point(LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_VALUE_REF_STATE || v->op == XR_LIR_VALUE_CELL_DROP) return true;
    if (v->op != XR_LIR_CELL_NEW && !xr_lir_cell_load(v->op) && v->op != XR_LIR_CELL_WRITE) return false;
    XrLirType type = v->op == XR_LIR_CELL_NEW ? v->type : c_value_type(c, v->operands[0]);
    return xr_lir_value_ref_payload(c->request->module, type) && !xr_lir_hash_ref_payload(c->request->module, type);
}

static void c_value_ref_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    bool create = v->op == XR_LIR_CELL_NEW;
    uint32_t binding = create || v->op == XR_LIR_VALUE_REF_STATE ? v->result : v->operands[0];
    if (xr_lir_inline_ref_payload(c->request->module, c_value_type(c, binding))) {
        c_inline_ref_instruction(c, v, source);
        return;
    }
    if (c_carried(c, v)) return;
    const XrLirHomeBinding *home = &c->homes->bindings[binding];
    if (v->op == XR_LIR_VALUE_REF_STATE) {
        if (home->kind != XR_LIR_HOME_BINDING_STATE_BORROW || home->source != v->operands[0]) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Class reference lost its actual State slot");
            return;
        }
        c_state_place_borrow(c, binding, home->source, source);
        return;
    }
    if (v->op == XR_LIR_VALUE_CELL_DROP) {
        if (home->kind != XR_LIR_HOME_BINDING_LOCAL) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Class Cell release lost its owning frame");
            return;
        }
        c_frame_owner_clear(c, "    ", home->first_owner);
        return;
    }
    if (v->op == XR_LIR_CELL_TAKE) { c_cell_take(c, v, source); return; }
    bool read = v->op == XR_LIR_CELL_READ;
    const XrLirValueHome *value = &c->homes->values[read ? v->result : v->operands[create ? 0 : 1]];
    if (home->type != value->type || value->owner_count != 1 || value->parameter) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Class reference lost its exact owned operand");
        return;
    }
    c_values_ensure(c, source);
    c_text(c, "    { XrtManagedStatus status = xrt_place_copy_replace(");
    if (read) c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}, ", value->first_owner);
    if (create) c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}", home->first_owner);
    else if (read) c_value(c, binding);
    else c_binding_target(c, binding, v->operands[1]);
    if (!read) { c_text(c, ", "); c_binding_source(c, v->operands[create ? 0 : 1]); }
    c_text(c, ", NULL);\n"); c_binding_require(c, source); c_text(c, "    }\n");
}

static bool c_record_point(const LirC *c, const XrLirInstructionView *v) {
    return v->op == XR_LIR_CALL_NATIVE || v->op == XR_LIR_RECORD_NEW || v->op == XR_LIR_RECORD_FIELD ||
        (v->op == XR_LIR_FIXED_ARRAY_NEW && xr_lir_fixed_record_array(c->request->module, v->type)) ||
        v->op == XR_LIR_CLASS_NEW || v->op == XR_LIR_PROTECTED_SLOT_NEW || v->op == XR_LIR_PROTECTED_SLOT_READ ||
        v->op == XR_LIR_CLASS_FIELD || v->op == XR_LIR_CLASS_TAKE || v->op == XR_LIR_CLASS_WRITE ||
        v->op == XR_LIR_CLASS_ADOPT || v->op == XR_LIR_VALUE_RETAIN || v->op == XR_LIR_VALUE_DROP;
}

/* A replaced value home is released first; its source is a distinct value. */
static void c_record_value_copy_begin(LirC *c, const XrLirValueHome *home) {
    c_value_drop_home(c, home->type, "xrl_payload", home->offset);
    c_value_copy_open(c, home->type);
}
static void c_record_value_copy_end(LirC *c, const XrLirValueHome *home, uint32_t source) {
    c_format(c, ", (unsigned char *)xrl_payload + %zu", home->offset);
    c_value_copy_close(c, source);
}

/* Publish the borrowed snapshot named input as an independent SSA result. */
static void c_record_publish(LirC *c, uint32_t destination, uint32_t source) {
    const XrLirValueHome *home = c->homes ? &c->homes->values[destination] : NULL;
    if (home && home->value_home) {
        c_values_ensure(c, source);
        c_record_value_copy_begin(c, home);
        c_text(c, "&input");
        c_record_value_copy_end(c, home, source);
    } else if (home && home->owner_count) {
        c_values_replace_begin(c, destination, source);
        c_text(c, "&input");
        c_values_replace_end(c, source);
    } else c_format(c, "    v%" PRIu32 " = input;\n", destination);
}

/* A lent field can be its own source. Acquire every new owner before
 * releasing any owner at xrl_field, including on a refused retain. */
static void c_record_store(LirC *c, XrLirType type, uint32_t value, uint32_t source) {
    const bool owns = xr_lir_block_owner_type(c->request->module, type);
    c_format(c, "      const %s input = ", c_type(c, type));
    c_value(c, value);
    c_text(c, ";\n");
    if (owns) {
        c_format(c, "      %s next;\n      memset(&next, 0, sizeof(next));\n", c_type(c, type));
        const uint32_t stored = c->homes->values[value].type;
        c_value_copy_open(c, stored);
        c_text(c, "&input, &next");
        c_value_copy_close(c, source);
        c_value_drop_home(c, stored, "xrl_field", 0);
    }
    c_format(c, "      memcpy(xrl_field, &%s, sizeof(input));\n", owns ? "next" : "input");
}

/* Calls the C function of a native operation. The second call of one that
 * WAITs passes no argument again. */
static void c_native_entry(LirC *c, const XrLirInstructionView *v, const char *wait, bool again, uint32_t source) {
    const XrNativeEntry *entry = xr_native_entry((uint32_t)v->bits);
    c->program_arguments = true;
    c_format(c, "%s(", entry->symbol);
    if (wait) c_format(c, "%s, ", wait);
    if (xr_native_value_storage(entry->result)) {
        const uint32_t type = c->homes->values[v->result].type;
        c_format(c, "xrt_native_bound_class(&xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")), ",
            entry->nullable ? xr_lir_value_image_view(c->value_image)->types[type - 1].nullable_element : type, source);
    }
    for (uint32_t p = 0; p < v->operand_count; ++p) {
        if (again) c_text(c, "0");
        else {
            if (entry->parameters[p] == XR_NATIVE_VALUE_STRING) c_text(c, "(const XrtStringBacking *)");
            c_value(c, v->operands[p]);
        }
        c_text(c, ", ");
    }
    c_format(c, "UINT32_C(%" PRIu32 "))", source);
}
static void c_native_call(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrNativeEntry *entry = xr_native_entry((uint32_t)v->bits);
    const bool owned = entry->result >= XR_NATIVE_VALUE_STRING;
    if (owned) c_values_ensure(c, source);
    if (entry->nullable) c_nullable_home_open(c);
    else if (owned) c_frame_home_store(c, c->homes->values[v->result].first_owner);
    else if (entry->result == XR_NATIVE_VALUE_UNIT) c_text(c, "    ");
    else c_format(c, "    v%" PRIu32 " = ", v->result);
    c_native_entry(c, v, NULL, false, source);
    c_text(c, owned && !entry->nullable ? ");\n" : ";\n");
    if (entry->nullable) c_nullable_home_close(c, v->result);
}

/* One pointer that owns what it names. */
static bool c_owner_pointer(const LirC *c, XrLirType type) {
    return c_managed_leaf(c, type) || xr_lir_class_payload(c->request->module, type, NULL);
}

/* Where every instance of a class keeps its field row, or zero when one of its
 * subclasses pads the header further for a more aligned field. */
static size_t c_class_row_offset(const LirC *c, uint32_t type) {
    if (!c->padded_class_rows) return sizeof(XrtManagedHeader);
    const XrtValueImage *image = xr_lir_value_image_view(c->value_image);
    const size_t offset = xrt_class_payload_offset(image->types[image->types[type - 1].element - 1].alignment);
    for (uint32_t id = type + 1; id <= image->type_count; ++id) {
        const XrtValueImageType *row = &image->types[id - 1];
        if (row->kind != XRT_VALUE_CLASS || !row->class_parent ||
            xrt_class_payload_offset(image->types[row->element - 1].alignment) == offset) continue;
        uint32_t ancestor = row->class_parent;
        while (ancestor > type) ancestor = image->types[ancestor - 1].class_parent;
        if (ancestor == type) return 0;
    }
    return offset;
}

/* The address of the field that V names. */
static void c_field_address(LirC *c, const XrLirInstructionView *v) {
    const XrLirHomeBinding *lent = c_inline_binding(c, v->operands[0]);
    if (lent) {
        c_text(c, "(unsigned char *)");
        c_value(c, v->operands[0]);
        c_format(c, " + offsetof(XrlValue_%" PRIu32 ", f%" PRIu64 ")", lent->type, v->bits);
        return;
    }
    const XrtValueImage *image = xr_lir_value_image_view(c->value_image);
    const uint32_t class_type = c->homes->values[v->operands[0]].type;
    const XrtValueImageType *row = &image->types[image->types[class_type - 1].element - 1];
    const size_t row_offset = c_class_row_offset(c, class_type);
    c_text(c, row_offset ? "(unsigned char *)(void *)" : "xrt_native_class_fields(");
    c_value(c, v->operands[0]);
    c_format(c, "%s + %zu", row_offset ? "" : ")", row_offset + image->slots[row->first_field + v->bits].offset);
}

/* Reads, empties or replaces one field of an instance or of a lent record. The
 * checker keeps every other way to the field out while it is empty. */
static void c_class_field(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (c_in_field(c, v)) return;
    const bool write = v->op == XR_LIR_CLASS_WRITE;
    XrLirType type = write ? c_value_type(c, v->operands[1]) : v->type;
    const bool owns = xr_lir_block_owner_type(c->request->module, type), pointer = c_owner_pointer(c, type);
    const XrLirValueHome *home = write ? NULL : &c->homes->values[v->result];
    if (!write && owns) c_values_ensure(c, source);
    c_text(c, "    { unsigned char *xrl_field = ");
    c_field_address(c, v);
    c_text(c, ";\n");
    if (write && pointer && c_given(c, v)) {
        c_text(c, "      xrt_managed_home_store((XrtManagedHeader **)(void *)xrl_field, xrt_managed_home_take(");
        c_frame_owner(c, c->homes->values[v->operands[1]].first_owner);
        c_text(c, "));\n    }\n");
    } else if (write && pointer) {
        c_text(c, "      XrtManagedHeader *owner = (XrtManagedHeader *)");
        c_value(c, v->operands[1]);
        c_text(c, ";\n      if (!xrt_managed_retain(owner))");
        c_managed_leave(c, "XRT_MANAGED_REFCOUNT", source);
        c_text(c, "      xrt_managed_home_store((XrtManagedHeader **)(void *)xrl_field, owner);\n    }\n");
    } else if (write) {
        c_record_store(c, type, v->operands[1], source);
        c_text(c, "    }\n");
    } else if (!owns) {
        c_format(c, "      memcpy(&v%" PRIu32 ", xrl_field, sizeof(v%" PRIu32 "));\n    }\n", v->result, v->result);
    } else if (v->op == XR_LIR_CLASS_TAKE && pointer) {
        c_frame_home_store(c, home->first_owner);
        c_text(c, "xrt_managed_home_take((XrtManagedHeader **)(void *)xrl_field));\n    }\n");
    } else if (v->op == XR_LIR_CLASS_TAKE) {
        c_value_drop_home(c, home->type, "xrl_payload", home->offset);
        c_format(c, "      memcpy((unsigned char *)xrl_payload + %zu, xrl_field, sizeof(XrlValue_%" PRIu32 "));\n"
            "      memset(xrl_field, 0, sizeof(XrlValue_%" PRIu32 "));\n    }\n", home->offset, home->type, home->type);
    } else if (pointer) {
        c_text(c, "      XrtManagedHeader *owner = *(XrtManagedHeader **)(void *)xrl_field;\n"
            "      if (!xrt_managed_retain(owner))");
        c_managed_leave(c, "XRT_MANAGED_REFCOUNT", source);
        c_frame_home_store(c, home->first_owner);
        c_text(c, "owner);\n    }\n");
    } else {
        if (home->value_home) {
            c_record_value_copy_begin(c, home);
            c_text(c, "xrl_field");
            c_record_value_copy_end(c, home, source);
        } else {
            c_values_replace_begin(c, v->result, source);
            c_text(c, "xrl_field");
            c_values_replace_end(c, source);
        }
        c_text(c, "    }\n");
    }
}

static void c_record_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (v->op == XR_LIR_CLASS_FIELD || v->op == XR_LIR_CLASS_TAKE || v->op == XR_LIR_CLASS_WRITE) {
        c_class_field(c, v, source);
        return;
    }
    if (v->op == XR_LIR_CALL_NATIVE) {
        c_native_call(c, v, source);
        return;
    }
    if (v->op == XR_LIR_VALUE_DROP && c_carried(c, v)) return;
    /* A Map, a Set or the handle of a task is one owner, like a Map<string, i64>. */
    if (v->op == XR_LIR_VALUE_RETAIN && (xr_lir_hash_type(c->request->module, v->type) ||
            xr_lir_task_handle(c->request->module, v->type))) {
        c_values_ensure(c, source);
        c_collection_retain(c, v, source);
        return;
    }
    if (v->op == XR_LIR_VALUE_DROP && xr_lir_hash_type(c->request->module, c_value_type(c, v->operands[0]))) {
        c_frame_owner_clear(c, "    ", c->homes->values[v->operands[0]].first_owner);
        return;
    }
    if (v->op == XR_LIR_VALUE_DROP && xr_lir_task_handle(c->request->module, c_value_type(c, v->operands[0]))) {
        c_text(c, "    { XrtTaskHandle released = xrt_managed_home_take(");
        c_frame_owner(c, c->homes->values[v->operands[0]].first_owner);
        c_format(c, ");\n      if (released) xrt_native_task_release%s(released, UINT32_C(%" PRIu32 ")); }\n",
            v->bits == XR_LIR_RELEASE_DELIVERED ? "_delivered" : "", source);
        return;
    }
    uint32_t destination = v->op == XR_LIR_VALUE_DROP ? v->operands[0] : v->result;
    const XrLirValueHome *result_home = c->homes ? &c->homes->values[destination] : NULL;
    bool dynamic = result_home && result_home->value_home;
    if (dynamic && (v->op == XR_LIR_VALUE_DROP || v->op == XR_LIR_VALUE_RETAIN)) {
        const XrLirValueHome *home = result_home;
        if (v->op == XR_LIR_VALUE_DROP) {
            c_value_drop_home(c, home->type, "xrl_payload", home->offset);
            return;
        }
        c_values_ensure(c, source);
        c_value_copy_open(c, home->type);
        c_text(c, "&");
        c_value(c, v->operands[0]);
        c_record_value_copy_end(c, home, source);
        return;
    }
    bool owned = c->homes && c->homes->values[destination].owner_count;
    if (v->op == XR_LIR_VALUE_DROP) {
        /* DROP consumes an existing owner. With one leaf there is no
         * replacement to prepare and no retain that could fail. */
        if (owned && result_home->owner_count == 1)
            c_value_drop_home(c, result_home->type, "xrl_payload", result_home->offset);
        else if (owned) {
            c_values_replace_begin(c, destination, source);
            c_text(c, "NULL");
            c_values_replace_end(c, source);
        }
        return;
    }
    if (v->op == XR_LIR_PROTECTED_SLOT_READ || v->op == XR_LIR_PROTECTED_SLOT_NEW) {
        bool create = v->op == XR_LIR_PROTECTED_SLOT_NEW;
        XrLirType payload = create ? c_value_type(c, v->operands[0]) : v->type;
        const char *kind = payload == XR_LIR_STRING ? "XRT_VALUE_STRING" : "XRT_VALUE_ARRAY_I64";
        if (!create && payload == XR_LIR_I64) {
            c_format(c, "    v%" PRIu32 " = xrt_native_protected_i64_read(", v->result);
            c_value(c, v->operands[0]);
            c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
            return;
        }
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_values_ensure(c, source);
        c_frame_home_store(c, home->first_owner);
        if (create) {
            c_format(c, "xrt_native_protected_%s_create(&xrl_value_image, UINT32_C(%" PRIu32 "), ",
                payload == XR_LIR_I64 ? "i64" : "owner", home->type);
            if (payload != XR_LIR_I64) c_format(c, "%s, (XrtManagedHeader *)", kind);
        } else {
            c_text(c, "xrt_native_protected_owner_read(");
        }
        c_value(c, v->operands[0]);
        if (!create) c_format(c, ", %s", kind);
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", source);
        return;
    }
    bool class_new = v->op == XR_LIR_CLASS_NEW;
    if (class_new || v->op == XR_LIR_RECORD_NEW || v->op == XR_LIR_FIXED_ARRAY_NEW) {
        XrLirType row = v->type;
        if (class_new) XR_CHECK(xr_lir_class_payload(c->request->module, v->type, &row),
            "verified class creation has a complete nominal payload");
        c_format(c, "    { const %s input = {", c_type(c, row));
        if (!v->operand_count) c_text(c, "0");
        for (uint32_t a = 0; a < v->operand_count && c_request_poll(c); ++a) {
            if (a) c_text(c, ", ");
            c_value(c, v->operands[a]);
        }
        c_text(c, "};\n");
        if (class_new) {
            c_values_ensure(c, source);
            const XrLirValueHome *home = &c->homes->values[destination];
            c_frame_home_store(c, home->first_owner);
            c_format(c, "xrt_native_class_create(&xrl_value_image, UINT32_C(%" PRIu32
                "), &input, UINT32_C(%" PRIu32 ")));\n", home->type, source);
        } else c_record_publish(c, destination, source);
        c_text(c, "    }\n"); return;
    }
    if (dynamic) {
        c_values_ensure(c, source);
        c_record_value_copy_begin(c, result_home);
        c_text(c, "&");
    } else if (owned) { c_values_replace_begin(c, destination, source); c_text(c, "&"); }
    else c_format(c, "    v%" PRIu32 " = ", destination);
    c_value(c, v->operands[0]);
    if (v->op == XR_LIR_RECORD_FIELD) c_format(c, ".f%" PRIu64, v->bits);
    if (dynamic) c_record_value_copy_end(c, result_home, source);
    else if (owned) c_values_replace_end(c, source); else c_text(c, ";\n");
}
