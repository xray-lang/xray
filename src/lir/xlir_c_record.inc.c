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
static bool c_class_ref_point(LirC *c, const XrLirInstructionView *v) {
    return v->op == XR_LIR_CLASS_REF_STATE || v->op == XR_LIR_CLASS_CELL_DROP ||
        (v->op == XR_LIR_CELL_NEW && xr_lir_class_ref_payload(c->request->module, v->type)) || ((v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE) &&
        xr_lir_class_ref_payload(c->request->module, c_value_type(c, v->operands[0])));
}

static void c_class_ref_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    bool create = v->op == XR_LIR_CELL_NEW;
    uint32_t binding = create || v->op == XR_LIR_CLASS_REF_STATE ? v->result : v->operands[0];
    const XrLirHomeBinding *home = &c->homes->bindings[binding];
    if (v->op == XR_LIR_CLASS_REF_STATE) {
        if (home->kind != XR_LIR_HOME_BINDING_STATE_BORROW || home->source != v->operands[0]) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Class reference lost its actual State slot");
            return;
        }
        c_state_begin(c, c_failure_status(c));
        c_state_place_borrow(c, binding, home->source, source);
        c_state_end(c);
        return;
    }
    if (v->op == XR_LIR_CLASS_CELL_DROP) {
        if (home->kind != XR_LIR_HOME_BINDING_LOCAL) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Class Cell release lost its owning frame");
            return;
        }
        c_frame_owner_clear(c, "    ", home->first_owner);
        return;
    }
    bool read = v->op == XR_LIR_CELL_READ;
    const XrLirValueHome *value = &c->homes->values[read ? v->result : v->operands[create ? 0 : 1]];
    if (home->type != value->type || value->owner_count != 1 || value->parameter) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Class reference lost its exact owned operand");
        return;
    }
    c_values_ensure(c, source);
    c_state_begin(c, c_failure_status(c));
    c_text(c, "    { XrtManagedStatus status = xrt_place_copy_replace(");
    if (read) c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}, ", value->first_owner);
    if (create) c_format(c, "(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}", home->first_owner);
    else c_value(c, binding);
    if (!read) c_format(c, ", (XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NONNULL}", value->first_owner);
    c_text(c, ", NULL);\n"); c_binding_require(c, source); c_text(c, "    }\n");
    c_state_end(c);
}

static bool c_record_point(const XrLirInstructionView *v) {
    if (v->op == XR_LIR_CLASS_I64_REF_CALL) return true;
    return v->op == XR_LIR_RECORD_NEW || v->op == XR_LIR_RECORD_FIELD ||
        v->op == XR_LIR_CLASS_NEW || v->op == XR_LIR_PROTECTED_SLOT_NEW || v->op == XR_LIR_PROTECTED_SLOT_READ ||
        v->op == XR_LIR_GUARDED_CLASS_SLOT_READ || v->op == XR_LIR_CLASS_FIELD ||
        v->op == XR_LIR_CLASS_ADOPT ||
        v->op == XR_LIR_HOST_FILE_OPEN_WRITE || v->op == XR_LIR_HOST_FILE_CLOSE || v->op == XR_LIR_HOST_FILE_WRITE ||
        v->op == XR_LIR_HOST_FILE_STANDARD || v->op == XR_LIR_HOST_FILE_FLUSH ||
        v->op == XR_LIR_HOST_PATH_CLASS || v->op == XR_LIR_HOST_FILE_READ || v->op == XR_LIR_HOST_OPTIONAL_STRING_QUERY ||
        v->op == XR_LIR_HOST_TEXT_RESULT || v->op == XR_LIR_HOST_LOAD_AVERAGE || v->op == XR_LIR_HOST_DIRECTORY ||
        v->op == XR_LIR_HOST_PROCESS_SIGNAL || v->op == XR_LIR_HOST_EXEC_SHELL_SPAWN ||
        v->op == XR_LIR_HOST_PROCESS_SPAWN ||
        v->op == XR_LIR_HOST_ENVIRONMENT_EDIT ||
        v->op == XR_LIR_HOST_ENVIRONMENT_SNAPSHOT || v->op == XR_LIR_HOST_CHDIR || v->op == XR_LIR_HOST_CHMOD ||
        v->op == XR_LIR_HOST_PIPE_OPEN || v->op == XR_LIR_CHECKED_PIPE_OPEN || v->op == XR_LIR_CHECKED_EXEC_PIPE_OPEN ||
        v->op == XR_LIR_HOST_PIPE_CLOSE ||
        v->op == XR_LIR_HOST_PIPE_CLEANUP_CLOSE || v->op == XR_LIR_HOST_PIPE_CLEANUP_FINISH ||
        v->op == XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE || v->op == XR_LIR_HOST_DIRECTORY_CLEANUP_POLL ||
        (v->op >= XR_LIR_HOST_DIRECTORY_FRAME && v->op <= XR_LIR_HOST_DIRECTORY_FAIL) ||
        v->op == XR_LIR_CLASS_REFERENCE_CLEAR || v->op == XR_LIR_CLASS_SCALAR_WRITE || v->op == XR_LIR_CLASS_STRING_WRITE ||
        v->op == XR_LIR_CLASS_ARRAY_SHIFT_I64 || v->op == XR_LIR_CLASS_ARRAY_WRITE || v->op == XR_LIR_CLASS_ARRAY_PUSH ||
        v->op == XR_LIR_CLASS_ARRAY_REPEAT_BYTES || v->op == XR_LIR_CLASS_ARRAY_SET ||
        v->op == XR_LIR_CHECKED_CLASS_ARRAY_PUSH || v->op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64 ||
        v->op == XR_LIR_CLASS_ARRAY_PUSH_STATUS ||
        v->op == XR_LIR_CLEANUP_CLASS_BOOL_CLEAR || v->op == XR_LIR_CLEANUP_CLASS_READ_RELEASE || v->op == XR_LIR_CLASS_ATOMIC_I64_RMW ||
        v->op == XR_LIR_VALUE_RETAIN || v->op == XR_LIR_VALUE_DROP;
}
static void c_host_file_read_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    /* Both numbered Path calls use the existing unary nullable class ABI. */
    bool path_class = v->op == XR_LIR_HOST_PATH_CLASS;
    const XrLirValueHome *home = &c->homes->values[v->result];
    const XrtValueImage *image = xr_lir_value_image_view(c->value_image);
    const XrtValueImageType *optional = &image->types[home->type - 1];
    XR_CHECK(optional->kind == XRT_VALUE_NULLABLE, "verified file result is a Nullable");
    uint32_t class_type = path_class ? optional->nullable_element : c->homes->values[v->operands[0]].type;
    c_values_ensure(c, source);
    c_nullable_home_open(c);
    c_format(c, "xrt_native_host_file_%s(UINT32_C(%" PRIu64 "), &(XrtNativeFile%s){"
        ".image=&xrl_value_image, .type=UINT32_C(%" PRIu32 "), .result_type=UINT32_C(%" PRIu32 "), "
        ".%s=(const XrtManagedHeader *)", path_class ? "open_read" : "read", v->bits, path_class ? "OpenRead" : "Read",
        class_type, home->type, path_class ? "path" : "file");
    c_value(c, v->operands[0]);
    if (!path_class) {
        c_text(c, ", .max_bytes=");
        c_value(c, v->operands[1]);
    }
    c_format(c, "}, UINT32_C(%" PRIu32 "));\n", source);
    c_status_leave(c, "    ");
    c_nullable_home_close(c, v->result);
}
static void c_checked_owner_open(LirC *);
static void c_checked_owner_close(LirC *, size_t);
static void c_host_file_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c->leave_edge = c_failure_status(c);
    if (v->op == XR_LIR_HOST_PATH_CLASS || v->op == XR_LIR_HOST_FILE_READ) {
        c_host_file_read_instruction(c, v, source);
        return;
    }
    if (v->op == XR_LIR_HOST_FILE_WRITE) {
        uint32_t type = c->homes->values[v->operands[0]].type;
        c_format(c, "    v%" PRIu32 " = xrt_native_host_file_write(UINT32_C(%" PRIu64
            "), &(XrtNativeFileWrite){.image=&xrl_value_image, .type=UINT32_C(%" PRIu32 "), .file=",
            v->result, v->bits, type);
        c_value(c, v->operands[0]);
        c_text(c, ", .data=(const XrtManagedHeader *)");
        c_value(c, v->operands[1]);
        c_text(c, ", .offset=");
        c_value(c, v->operands[2]);
        c_format(c, "}, UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_FILE_CLOSE || v->op == XR_LIR_HOST_FILE_FLUSH) {
        uint32_t type = c->homes->values[v->operands[0]].type;
        c_format(c, "    v%" PRIu32 " = xrt_native_host_file_%s(UINT32_C(%" PRIu64
            "), &xrl_value_image, UINT32_C(%" PRIu32 "), ", v->result,
            v->op == XR_LIR_HOST_FILE_CLOSE ? "close" : "flush", v->bits, type);
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    c_values_ensure(c, source);
    const XrLirValueHome *home = &c->homes->values[v->result];
    if (v->op == XR_LIR_HOST_FILE_STANDARD) {
        c_checked_owner_open(c);
        c_format(c, "xrt_native_host_file_standard(UINT32_C(%" PRIu64
            "), &xrl_value_image, UINT32_C(%" PRIu32 "), ", v->bits, home->type);
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_checked_owner_close(c, home->first_owner);
        return;
    }
    const XrtValueImage *image = xr_lir_value_image_view(c->value_image);
    const XrtValueImageType *nullable = &image->types[home->type - 1];
    c_nullable_home_open(c);
    c_format(c, "xrt_native_host_file_open_write(UINT32_C(%" PRIu64 "), &(XrtNativeFileOpen){"
        ".image=&xrl_value_image, .type=UINT32_C(%" PRIu32 "), .path=(const XrtStringBacking *)",
        v->bits, nullable->nullable_element);
    c_value(c, v->operands[0]);
    c_text(c, ", .append="); c_value(c, v->operands[1]);
    c_format(c, "}, UINT32_C(%" PRIu32 "));\n", source);
    c_status_leave(c, "    ");
    c_nullable_home_close(c, v->result);
}
/* A failed producer publishes no owner, even to an empty result home. */
static void c_checked_owner_open(LirC *c) {
    c_text(c, "    { XrtManagedHeader *xrl_made = ");
}
static void c_checked_owner_close(LirC *c, size_t slot) {
    c_status_leave(c, "      ");
    c_frame_home_store(c, slot);
    c_text(c, "xrl_made);\n    }\n");
}
static void c_class_array_field(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    bool read = v->op == XR_LIR_CLASS_FIELD;
    bool checked = v->op == XR_LIR_CHECKED_CLASS_ARRAY_PUSH || v->op == XR_LIR_CLASS_ARRAY_PUSH_STATUS;
    bool push = v->op == XR_LIR_CLASS_ARRAY_PUSH || checked;
    bool repeat = v->op == XR_LIR_CLASS_ARRAY_REPEAT_BYTES;
    bool set = v->op == XR_LIR_CLASS_ARRAY_SET;
    bool edit = push || repeat || set;
    const XrLirValueHome *object = &c->homes->values[v->operands[0]];
    if (read || (edit && !checked && c->homes->owned_frame_needed)) c_values_ensure(c, source);
    const char *operation = "replace";
    if (read) operation = "copy";
    uint32_t item = repeat || set ? 2u : 1u;
    XrLirType item_type = edit ? c_value_type(c, v->operands[item]) : XR_LIR_TYPE_INVALID;
    bool string_item = item_type == XR_LIR_STRING;
    bool value_row = (push && xr_lir_recursive_array_sum_type(c->request->module, item_type)) ||
        ((push || set) && xr_lir_class_record_array_element(c->request->module, item_type));
    bool row_item = push && (value_row || item_type == XR_LIR_ARRAY || xr_lir_class_payload(c->request->module, item_type, NULL));
    if (push) operation = string_item ? "push_string" : row_item ? "push_row" : "push";
    if (repeat) operation = "repeat_bytes";
    if (set) operation = value_row ? "set_record" : string_item ? "set_string" : "set_i64";
    if (item_type == XR_LIR_F64 && (push || set)) operation = set ? "set_f64" : "push_f64";
    if (read) c_checked_owner_open(c);
    else if (checked) c_text(c, "        xrl_checked_status = ");
    else c_text(c, "    ");
    c_format(c, "xrt_native_class_array_field_%s(&(XrtNativeClassField){", checked ? "push_checked" : operation);
    c_value(c,v->operands[0]);
    c_format(c,", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu64 ")}", object->type, v->bits);
    if (repeat || set) {
        c_text(c, ", ");
        c_value(c, v->operands[1]);
    }
    if (!read) {
        c_text(c, string_item ? ", (const XrtStringBacking *)" :
            value_row ? ", &" : row_item ? ", (const XrtManagedHeader *[]){(const XrtManagedHeader *)" : ", ");
        c_value(c, v->operands[item]);
        if (row_item && !value_row) c_text(c, "}");
    }
    if (checked) c_text(c, ");\n");
    else c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
    if (read) c_checked_owner_close(c, c->homes->values[v->result].first_owner);
}
static void c_class_owner_field(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    bool read = v->op == XR_LIR_CLASS_FIELD;
    XrLirType type = read ? v->type : c_value_type(c, v->operands[1]);
    bool nullable = type != XR_LIR_STRING;
    const XrLirValueHome *object = &c->homes->values[v->operands[0]];
    const XrLirValueHome *home = read ? &c->homes->values[v->result] : NULL;
    bool reference = read && xr_lir_optional_class_reference(c->request->module, type);
    if (read) {
        c_values_ensure(c, source);
        XR_CHECK(home->owner_count == 1 && home->offset != SIZE_MAX,
            reference ? "verified reference field snapshot has one stable inline owner" :
            "verified String field snapshot has one stable inline owner");
        if (reference) c_nullable_home_open(c);
        else if (nullable) c_text(c, "    { uint8_t xrl_present = 0;\n      XrtManagedHeader *xrl_made = ");
        else c_checked_owner_open(c);
    } else c_text(c, "    ");
    c_format(c, "xrt_native_class_%s(&(XrtNativeClassField){", reference ? "optional_reference_copy" :
        read ? "string_field_copy" : "string_field_replace");
    c_value(c, v->operands[0]);
    c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu64 ")}", object->type, v->bits);
    if (read) {
        if (!reference) c_text(c, nullable ? ", &xrl_present" : ", NULL");
    } else {
        c_text(c, ", (const XrtManagedHeader *)");
        c_value(c, v->operands[1]);
        if (nullable) {
            c_text(c, ".payload, ");
            c_value(c, v->operands[1]);
            c_text(c, ".tag, true");
        } else c_text(c, ", UINT8_C(1), false");
    }
    c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
    if (!read) return;
    if (!nullable) {
        c_checked_owner_close(c, home->first_owner);
        return;
    }
    c_status_leave(c, "    ");
    if (reference) { c_nullable_home_close(c, v->result); return; }
    c_text(c, "      "); c_value(c, v->result);
    c_text(c, ".tag = xrl_present;\n");
    c_frame_home_replace(c, home->first_owner);
    c_text(c, "xrl_made);\n    }\n");
}
static void c_host_optional_string_query(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrLirValueHome *home = &c->homes->values[v->result];
    const XrtValueImage *image = xr_lir_value_image_view(c->value_image);
    XR_CHECK(image->types[home->type - 1].kind == XRT_VALUE_NULLABLE && home->owner_count == 1,
        "verified host String result has one Nullable owner");
    c_values_ensure(c, source);
    c_nullable_home_open(c);
    c_format(c, "xrt_native_host_optional_string_query(UINT32_C(%" PRIu64 "), &(XrtNativeHostStringLookup){"
        ".image=&xrl_value_image, .result_type=UINT32_C(%" PRIu32 "), .name=(const XrtManagedHeader *)",
        v->bits, home->type);
    if (v->operand_count) c_value(c, v->operands[0]);
    else c_text(c, "NULL");
    c_format(c, "}, UINT32_C(%" PRIu32 "));\n", source);
    /* A failed lookup produced no optional, even when absence would
     * have been represented by the same null owner. */
    uint32_t status = c_failure_status(c);
    if (status) c_format(c, "      v%u = %s->status;\n      if (!v%u) {\n", status, c_exec(c), status);
    else c_status_leave(c, "      ");
    c_nullable_home_close(c, v->result);
    if (status) c_text(c, "    }\n");
}
static void c_host_load_average(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c->leave_edge = c_failure_status(c);
    const XrLirValueHome *home = &c->homes->values[v->result];
    const XrtValueImage *image = xr_lir_value_image_view(c->value_image);
    const XrtValueImageType *optional = &image->types[home->type - 1];
    XR_CHECK(optional->kind == XRT_VALUE_NULLABLE, "verified load average result is nullable");
    c_values_ensure(c, source);
    c_nullable_home_open(c);
    c_format(c, "xrt_native_os_loadavg(&xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "));\n",
        home->type, source);
    c_status_leave(c, "    ");
    c_nullable_home_close(c, v->result);
}
static void c_host_text_result(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c->leave_edge = c_failure_status(c);
    const XrLirValueHome *home = &c->homes->values[v->result];
    const XrtValueImage *image = xr_lir_value_image_view(c->value_image);
    XR_CHECK(image->types[home->type - 1].kind == XRT_VALUE_NULLABLE && home->owner_count == 1,
        "verified text result has one Nullable owner");
    c->host_text_result = true;
    c_values_ensure(c, source);
    c_nullable_home_open(c);
    c_format(c, "xrt_native_host_text_result(UINT32_C(%" PRIu64 "), &(XrtNativeHostTextResult){"
        ".image=&xrl_value_image, .result_type=UINT32_C(%" PRIu32 "), .operand=(const XrtManagedHeader *)",
        v->bits, home->type);
    c_value(c, v->operands[0]);
    c_format(c, "}, UINT32_C(%" PRIu32 "));\n", source);
    c_status_leave(c, "      ");
    c_nullable_home_close(c, v->result);
}
static void c_host_directory_destination(LirC *c, uint32_t destination, uint32_t token, uint32_t source) {
    const XrLirValueHome *home = &c->homes->values[destination];
    const XrtValueImage *image = xr_lir_value_image_view(c->value_image);
    XR_CHECK(image->types[home->type - 1].kind == XRT_VALUE_NULLABLE, "verified directory next yields a Nullable");
    c_format(c, "&(XrtNativeDirectoryNext){.image=&xrl_value_image, .result_type=UINT32_C(%" PRIu32 "), .token=",
        home->type);
    c_value(c, token);
    c_format(c, "}, UINT32_C(%" PRIu32 ")", source);
}

static void c_host_directory(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c->leave_edge = c_failure_status(c);
    if (v->bits == XR_NATIVE_CALLABLE_IO_DIR_OPEN) {
        c_format(c, "    v%" PRIu32 " = xrt_native_host_directory_open((const XrtManagedHeader *)", v->result);
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->bits == XR_NATIVE_CALLABLE_IO_DIR_CLOSE) {
        c_format(c, "    v%" PRIu32 " = xrt_native_host_directory_close(", v->result);
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    XR_CHECK(v->bits == XR_NATIVE_CALLABLE_IO_DIR_NEXT, "verified directory operation has a known callable");
    c_values_ensure(c, source);
    c_nullable_home_open(c);
    c_text(c, "xrt_native_host_directory_next(");
    c_host_directory_destination(c, v->result, v->operands[0], source);
    c_text(c, ");\n");
    c_status_leave(c, "      ");
    c_nullable_home_close(c, v->result);
}

static void c_checked_directory(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    switch (v->op) {
    case XR_LIR_HOST_DIRECTORY_FRAME:
        c_values_ensure(c, source);
        return;
    case XR_LIR_HOST_DIRECTORY_NEXT_CHECKED: {
        const XrLirModule *m = c->request->module;
        XrLirBlockView normal, failure;
        xr_lir_block_view(m, (XrLirBlock){m, c->function.id, v->edges[0].target}, &normal);
        xr_lir_block_view(m, (XrLirBlock){m, c->function.id, v->edges[1].target}, &failure);
        /* Only success stores the name, or None at the end, in the home. */
        c_format(c, "    { XrtManagedHeader *xrl_made = NULL;\n    v%" PRIu32 " = xrt_native_host_directory_next_checked(",
            failure.parameters[0]);
        c_host_directory_destination(c, normal.parameters[0], v->operands[0], source);
        c_format(c, ", &xrl_made);\n    if (!v%" PRIu32 ") {\n", failure.parameters[0]);
        c_nullable_home_close(c, normal.parameters[0]);
        c_format(c, "    }\n    if (v%" PRIu32 ") goto bb%" PRIu32 ";\n    goto bb%" PRIu32 ";\n",
            failure.parameters[0], v->edges[1].target, v->edges[0].target);
        return;
    }
    case XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED:
        c_format(c, "    v%" PRIu32 " = ", v->result);
        if (v->operand_count == 2) {
            c_value(c, v->operands[1]);
            c_text(c, " ? ");
            c_value(c, v->operands[1]);
            c_text(c, " : ");
        }
        c_text(c, "xrt_native_host_directory_cleanup_close_checked(");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        return;
    case XR_LIR_HOST_DIRECTORY_RETURN_GUARD:
        c_text(c, "    { XrtNativeDirectoryStatus xrl_directory_status = ");
        c_value(c, v->operands[v->operand_count - 1]);
        c_format(c, ";\n        if (!xrl_directory_status) xrl_directory_status = "
            "xrt_native_host_directory_cleanup_poll_checked(UINT32_C(%" PRIu32 "));\n"
            "        if (xrl_directory_status) {\n", source);
        if (v->operand_count == 2 && c->homes->bindings &&
            c->homes->bindings[v->operands[0]].kind == XR_LIR_HOME_BINDING_LOCAL) {
            size_t owner = c->homes->bindings[v->operands[0]].first_owner;
            c_frame_owner_clear(c, "            ", owner);
        } else if (v->operand_count == 2) {
            c_values_replace_begin(c, v->operands[0], source);
            c_text(c, "NULL");
            c_values_replace_end(c, source);
        }
        c_format(c, "            (void)xrt_fail_directory(%s, xrl_directory_status, 0);\n", c_exec(c));
        c_leave_pending(c, "            ");
        c_text(c, "        }\n    }\n");
        return;
    case XR_LIR_HOST_DIRECTORY_FAIL:
        c_format(c, "    (void)xrt_fail_directory(%s, ", c_exec(c));
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_text(c, ");\n");
        c_leave_pending(c, "    ");
        return;
    default:
        XR_CHECK(false, "a checked directory step has a known operation");
    }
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

static void c_checked_pipe_open(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module, c->function.id, v->edges[1].target}, &failure);
    uint32_t result = normal.parameters[0], fault = failure.parameters[0];
    c_format(c, "    { bool xrl_opened;\n      v%" PRIu32 " = (%s){0};\n"
        "      v%" PRIu32 " = %s(&v%" PRIu32 ".payload.f0, &v%" PRIu32 ".payload.f1, "
        "&xrl_opened, UINT32_C(%" PRIu32 "));\n      if (!v%" PRIu32 ") { v%" PRIu32 ".tag = xrl_opened;\n",
        result, c_type(c, v->type), fault, v->op == XR_LIR_CHECKED_EXEC_PIPE_OPEN ?
            "xrt_native_exec_pipe_open_checked" : "xrt_native_pipe_open_checked", result, result, source, fault, result);
    c_edge(c, &v->edges[0], 1, source, 1);
    c_text(c, "      } else {\n");
    if (v->op == XR_LIR_CHECKED_EXEC_PIPE_OPEN) c_status_leave(c, "        ");
    c_edge(c, &v->edges[1], 2, source, 1);
    c_text(c, "      }\n    }\n");
}

static void c_process_spawn(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c_text(c, "    {\n");
    for (uint32_t p = 2; p < 8; ++p) {
        c_format(c, "      const %s xrl_process_opt%" PRIu32 " = ",
            c_type(c, c_value_type(c, v->operands[p])), p);
        c_value(c, v->operands[p]);
        c_text(c, ";\n");
    }
    c_text(c, "      const XrtNativeProcessArguments xrl_process = {.program=(const struct XrtManagedHeader *)");
    c_value(c, v->operands[0]);
    c_text(c, ", .arguments=(const struct XrtManagedHeader *)");
    c_value(c, v->operands[1]);
    c_text(c, ",\n        .cwd=xrl_process_opt2.tag ? (const struct XrtManagedHeader *)xrl_process_opt2.payload : NULL,\n"
        "        .environment_keys=xrl_process_opt3.tag ? (const struct XrtManagedHeader *)xrl_process_opt3.payload : NULL,\n"
        "        .environment_values=xrl_process_opt4.tag ? (const struct XrtManagedHeader *)xrl_process_opt4.payload : NULL,\n"
        "        .tokens={xrl_process_opt5.tag ? xrl_process_opt5.payload : 0,\n"
        "          xrl_process_opt6.tag ? xrl_process_opt6.payload : 0, xrl_process_opt7.tag ? xrl_process_opt7.payload : 0},\n"
        "        .redirected={xrl_process_opt5.tag != 0, xrl_process_opt6.tag != 0, xrl_process_opt7.tag != 0}, .detached=");
    c_value(c, v->operands[8]);
    c_format(c, "};\n      v%" PRIu32 " = xrt_native_process_spawn(&xrl_process, UINT32_C(%" PRIu32 "));\n    }\n",
        v->result, source);
}

static void c_record_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (v->op == XR_LIR_CLASS_I64_REF_CALL) {
        const XrLirValueHome *object = &c->homes->values[v->operands[0]];
        if (v->type == XR_LIR_UNIT) c_text(c, "    (void)");
        else c_format(c, "    v%" PRIu32 " = ", v->result);
        c_text(c, "xrt_native_call_i64_field(&(XrtNativeClassField){");
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu64 ")}, ", object->type, v->bits);
        if (v->type == XR_LIR_UNIT) c_format(c, "xrl_field_unit%" PRIu32, v->callee);
        else c_function_name(c, v->callee);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        uint32_t status = c_failure_status(c);
        if (status) c_format(c, "    v%u = %s->status;\n", status, c_exec(c));
        else c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_CHECKED_PIPE_OPEN || v->op == XR_LIR_CHECKED_EXEC_PIPE_OPEN) {
        c_checked_pipe_open(c, v, source);
        return;
    }
    if (v->op == XR_LIR_HOST_PIPE_OPEN) {
        c->leave_edge = c_failure_status(c);
        c_text(c, "    ");
        c_value(c, v->result);
        c_format(c, " = (%s){0};\n    ", c_type(c, v->type));
        c_value(c, v->result);
        c_text(c, ".tag = xrt_native_pipe_open(&");
        c_value(c, v->result);
        c_text(c, ".payload.f0, &");
        c_value(c, v->result);
        c_format(c, ".payload.f1, UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_PIPE_CLOSE) {
        c->leave_edge = c_failure_status(c);
        bool exec = v->bits == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE;
        c_text(c, "    ");
        c_value(c, v->result);
        if (exec) c_text(c, " = xrt_native_exec_pipe_close(");
        else if (v->bits == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE_WRITE)
            c_text(c, " = xrt_native_exec_pipe_close_write(");
        else c_text(c, " = xrt_native_pipe_close(");
        c_value(c, v->operands[0]);
        if (exec) {
            c_text(c, ", ");
            c_value(c, v->operands[1]);
        }
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_PIPE_CLEANUP_CLOSE) {
        c_text(c, "    xrt_native_exec_pipe_cleanup_close(");
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_PIPE_CLEANUP_FINISH) {
        c_text(c, "    xrt_native_exec_pipe_cleanup_finish();\n");
        c_status_leave(c, "    ");
        return;
    }
    if (v->op >= XR_LIR_HOST_DIRECTORY_FRAME && v->op <= XR_LIR_HOST_DIRECTORY_FAIL) {
        c_checked_directory(c, v, source);
        return;
    }
    if (v->op == XR_LIR_HOST_DIRECTORY) {
        c_host_directory(c, v, source);
        return;
    }
    if (v->op == XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE) {
        c->leave_edge = c_failure_status(c);
        c_text(c, "    xrt_native_host_directory_cleanup_close(");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_DIRECTORY_CLEANUP_POLL) {
        c->leave_edge = c_failure_status(c);
        c_format(c, "    xrt_native_host_directory_cleanup_poll(UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_OPTIONAL_STRING_QUERY) {
        c_host_optional_string_query(c, v, source);
        return;
    }
    if (v->op == XR_LIR_HOST_CHDIR || v->op == XR_LIR_HOST_CHMOD) {
        c->leave_edge = c_failure_status(c);
        const bool chmod = v->op == XR_LIR_HOST_CHMOD;
        const XrLirValueHome *object = &c->homes->values[v->operands[0]];
        c_values_ensure(c, source);
        c_format(c, "    v%" PRIu32 " = %s(", v->result, chmod ? "xrt_native_host_chmod" : "xrt_native_host_chdir");
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 ")", object->type);
        if (chmod) {
            c_text(c, ", ");
            c_value(c, v->operands[1]);
        }
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_ENVIRONMENT_SNAPSHOT) {
        c->leave_edge = c_failure_status(c);
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_format(c, "    { XrtManagedHeader *xrl_made = xrt_native_host_environment_snapshot(UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "      ");
        c_frame_home_store(c, home->first_owner);
        c_text(c, "xrl_made); }\n");
        return;
    }
    if (v->op == XR_LIR_HOST_ENVIRONMENT_EDIT) {
        c->leave_edge = c_failure_status(c);
        c_format(c, "    v%" PRIu32 " = xrt_native_host_environment_edit(UINT32_C(%" PRIu64 "), ",
            v->result, v->bits);
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        if (v->operand_count == 2) c_value(c, v->operands[1]);
        else c_text(c, "NULL");
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_PROCESS_SIGNAL) {
        c->leave_edge = c_failure_status(c);
        c_format(c, "    v%" PRIu32 " = xrt_os_kill(", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_EXEC_SHELL_SPAWN) {
        c->leave_edge = c_failure_status(c);
        c_format(c, "    v%" PRIu32 " = xrt_native_exec_shell_spawn(", v->result);
        for (uint32_t operand = 0; operand < 3; ++operand) {
            c_value(c, v->operands[operand]);
            c_text(c, ", ");
        }
        c_format(c, "UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_PROCESS_SPAWN) {
        c->leave_edge = c_failure_status(c);
        c_process_spawn(c, v, source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_HOST_LOAD_AVERAGE) {
        c_host_load_average(c, v, source);
        return;
    }
    if (v->op == XR_LIR_HOST_TEXT_RESULT) {
        c_host_text_result(c, v, source);
        return;
    }
    if (v->op == XR_LIR_HOST_FILE_OPEN_WRITE || v->op == XR_LIR_HOST_FILE_CLOSE || v->op == XR_LIR_HOST_FILE_WRITE ||
        v->op == XR_LIR_HOST_FILE_STANDARD || v->op == XR_LIR_HOST_FILE_FLUSH ||
        v->op == XR_LIR_HOST_PATH_CLASS || v->op == XR_LIR_HOST_FILE_READ) {
        c_host_file_instruction(c, v, source);
        return;
    }
    if (v->op == XR_LIR_CLASS_ATOMIC_I64_RMW) {
        const XrLirValueHome *home = &c->homes->values[v->operands[0]];
        c_text(c, "    "); c_value(c, v->result);
        c_text(c, " = xrt_native_class_atomic_i64_rmw(&(XrtNativeClassField){");
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")}, ",
            home->type, (uint32_t)(v->bits >> 32));
        c_value(c, v->operands[1]);
        c_format(c, ", %s, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "));\n",
            xr_lir_class_rmw_subtract(v->bits) ? "true" : "false", xr_lir_class_rmw_order(v->bits), source);
        return;
    }
    if (v->op == XR_LIR_CLEANUP_CLASS_BOOL_CLEAR || v->op == XR_LIR_CLEANUP_CLASS_READ_RELEASE) {
        const XrLirValueHome *home = &c->homes->values[v->operands[0]];
        c_text(c, v->op == XR_LIR_CLEANUP_CLASS_READ_RELEASE ? "    xrt_native_cleanup_class_read_release("
            : "    xrt_native_cleanup_class_bool_clear(");
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32
            "), UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "));\n",
            home->type, (uint32_t)(v->bits >> 32), (uint32_t)v->bits, source);
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_CLASS_ARRAY_SHIFT_I64) {
        const XrLirValueHome *object = &c->homes->values[v->operands[0]];
        c_text(c, "    { XrtArrayI64Shift shift = {0};\n"
            "      XrtManagedStatus status = xrt_native_class_array_field_shift_i64_checked(&(XrtNativeClassField){");
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu64
            ")}, &shift, UINT32_C(%" PRIu32 "));\n", object->type, v->bits, source);
        c_format(c, "      if (status != XRT_MANAGED_OK || shift.cancelled) {\n"
            "        if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(%s, status, UINT32_C(%u));\n"
            "        else xrt_native_task_cancel_fail(UINT32_C(%u));\n", c_exec(c), source, source);
        c->leave_edge = c_failure_status(c);
        c_leave_pending(c, "        ");
        c_text(c, "      }\n      ");
        c_value(c, v->result);
        c_text(c, ".tag = shift.present; ");
        c_value(c, v->result);
        c_text(c, ".payload = shift.value;\n    }\n");
        return;
    }
    if (v->op == XR_LIR_CLASS_ARRAY_WRITE || v->op == XR_LIR_CLASS_ARRAY_PUSH ||
        v->op == XR_LIR_CLASS_ARRAY_REPEAT_BYTES || v->op == XR_LIR_CLASS_ARRAY_SET) {
        c_class_array_field(c,v,source);
        return;
    }
    if (v->op == XR_LIR_CLASS_REFERENCE_CLEAR) {
        const XrLirValueHome *object = &c->homes->values[v->operands[0]];
        c_text(c, "    xrt_native_class_reference_field_clear(&(XrtNativeClassField){");
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu64 ")}, UINT32_C(%" PRIu32 "));\n",
            object->type, v->bits, source);
        return;
    }
    if (v->op == XR_LIR_CLASS_STRING_WRITE) {
        c_class_owner_field(c, v, source);
        return;
    }
    if (v->op == XR_LIR_CLASS_SCALAR_WRITE) {
        const XrLirValueHome *object = &c->homes->values[v->operands[0]];
        c_format(c, "    { const %s input = ", c_type(c,c_value_type(c,v->operands[1])));
        c_value(c,v->operands[1]);
        c_text(c, ";\n        xrt_native_class_scalar_field_write(&(XrtNativeClassField){");
        c_value(c,v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu64 ")}, &input, sizeof(input), UINT32_C(%" PRIu32 "));\n    }\n",
            object->type,v->bits,source);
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
    if (v->op == XR_LIR_GUARDED_CLASS_SLOT_READ) {
        c->leave_edge = c_failure_status(c);
        XrLirInstructionView cleanup;
        if (!xr_lir_class_guard_cleanup(c->request->module, v->callee, true, &cleanup)) {
            c_error(c, XR_LIR_C_INVALID_LIR, "guarded slot lost its registered release");
            return;
        }
        const XrLirValueHome *home = &c->homes->values[v->operands[0]];
        if (v->type == XR_LIR_I64) {
            c_format(c, "    v%" PRIu32 " = xrt_native_guarded_slot_read(&(XrtNativeClassField){", v->result);
        } else {
            const XrLirValueHome *result = &c->homes->values[v->result];
            c_values_ensure(c, source);
            c_frame_home_store(c, result->first_owner);
            c_format(c, "xrt_native_guarded_slot_owner_read(%s, &(XrtNativeClassField){",
                v->type == XR_LIR_STRING ? "XRT_VALUE_STRING" : "XRT_VALUE_ARRAY_I64");
        }
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")}, UINT32_C(%" PRIu32
            "), UINT32_C(%" PRIu32 "), %s, UINT32_C(%" PRIu32 "))%s;\n", home->type, (uint32_t)v->bits,
            (uint32_t)cleanup.bits, (uint32_t)(cleanup.bits >> 32),
            cleanup.op == XR_LIR_CLEANUP_CLASS_READ_RELEASE ? "true" : "false", source,
            v->type == XR_LIR_I64 ? "" : ")");
        c_status_leave(c, "    ");
        return;
    }
    if (v->op == XR_LIR_PROTECTED_SLOT_READ || v->op == XR_LIR_PROTECTED_SLOT_NEW) {
        c->leave_edge = c_failure_status(c);
        bool create = v->op == XR_LIR_PROTECTED_SLOT_NEW;
        XrLirType payload = create ? c_value_type(c, v->operands[0]) : v->type;
        const char *kind = payload == XR_LIR_STRING ? "XRT_VALUE_STRING" : "XRT_VALUE_ARRAY_I64";
        if (!create && payload == XR_LIR_I64) {
            c_format(c, "    v%" PRIu32 " = xrt_native_protected_i64_read(", v->result);
            c_value(c, v->operands[0]);
            c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
            c_status_leave(c, "    ");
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
        c_status_leave(c, "    ");
        return;
    }
    bool class_new = v->op == XR_LIR_CLASS_NEW;
    if (class_new || v->op == XR_LIR_RECORD_NEW) {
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
            c_checked_owner_open(c);
            c_format(c, "xrt_native_class_create(&xrl_value_image, UINT32_C(%" PRIu32
                "), &input, UINT32_C(%" PRIu32 "));\n", home->type, source);
            c_checked_owner_close(c, home->first_owner);
        } else if (dynamic) {
            c_values_ensure(c, source);
            c_record_value_copy_begin(c, result_home);
            c_text(c, "&input");
            c_record_value_copy_end(c, result_home, source);
        } else if (owned) {
            c_values_replace_begin(c, destination, source); c_text(c, "&input"); c_values_replace_end(c, source);
        } else c_format(c, "    v%" PRIu32 " = input;\n", destination);
        c_text(c, "    }\n"); return;
    }
    if (v->op == XR_LIR_CLASS_FIELD) {
        const XrLirValueHome *object = &c->homes->values[v->operands[0]];
        const XrtValueImage *image = xr_lir_value_image_view(c->value_image);
        const XrtValueImageType *class_type = &image->types[object->type-1];
        const XrtValueImageType *row = &image->types[class_type->element-1];
        if (image->slots[row->first_field + v->bits].flags & XRT_VALUE_FIELD_MUTABLE) {
            if (xr_lir_class_reference_field_type(c->request->module, v->type)) {
                c_values_ensure(c, source);
                c_checked_owner_open(c);
                c_text(c, "xrt_native_class_reference_field_copy(&(XrtNativeClassField){");
                c_value(c, v->operands[0]);
                c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu64 ")}"
                    ", UINT32_C(%" PRIu32 "));\n", object->type, v->bits, source);
                c_checked_owner_close(c, result_home->first_owner);
                return;
            }
            if (v->type == XR_LIR_ARRAY) {
                c_class_array_field(c, v, source);
                return;
            }
            if (xr_lir_class_string_field_supported(c->request->module, v->type) ||
                xr_lir_optional_class_reference(c->request->module, v->type)) {
                c_class_owner_field(c, v, source);
                return;
            }
        }
        if (owned || dynamic) c_values_ensure(c, source);
        c_text(c, "    { const void *field = xrt_native_class_field("); c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu64 "), UINT32_C(%" PRIu32 "));\n",
            object->type, v->bits, source);
        c_status_leave(c, "      ");
        if (dynamic) {
            c_record_value_copy_begin(c, result_home);
            c_text(c, "field");
            c_record_value_copy_end(c, result_home, source);
        } else if (owned) {
            c_values_replace_begin(c, destination, source); c_text(c, "field"); c_values_replace_end(c, source);
        } else c_format(c, "    memcpy(&v%" PRIu32 ", field, sizeof(v%" PRIu32 "));\n", destination, destination);
        c_text(c, "    }\n");
        return;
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
