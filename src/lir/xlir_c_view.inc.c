/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_view.inc.c - Natural readonly Slices with separate stable keepers
 */
static bool c_view_intrinsic(LirC *c, const XrLirInstructionView *v, XrLirSliceIntrinsic *shape) {
    return v->op == XR_LIR_CALL_INTRINSIC &&
        xr_lir_slice_intrinsic_view(c->request->module, v->intrinsic, shape) == XR_LIR_OK && shape->id;
}
static bool c_view_point(LirC *c, const XrLirInstructionView *v) {
    XrLirSliceIntrinsic shape = {0};
    return v->op == XR_LIR_SLICE_CLEANUP || c_view_intrinsic(c, v, &shape);
}
/* These are positions in the same common Frame, never ownership inferred from
 * the natural Slice plan. The runtime checks each actual slot again when the
 * transaction acquires the Root's guard. */
static const XrLirHomeWorkspace *c_view_workspace(LirC *c, const XrLirValueHomes *homes, uint32_t ordinal) {
    if (!ordinal || ordinal > homes->workspace_count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice has no common keeper workspace"); return NULL;
    }
    const XrLirHomeWorkspace *workspace = &homes->workspaces[ordinal - 1];
    if (workspace->kind != XR_LIR_HOME_WORKSPACE_VIEW_HOLD || !homes->owned_frame_needed ||
        workspace->first_owner >= homes->frame.slot_count ||
        workspace->offset > homes->frame.payload_size ||
        sizeof(XrtReadonlyWindowBundle) > homes->frame.payload_size - workspace->offset ||
        homes->frame.owned_offsets[workspace->first_owner] != workspace->offset + offsetof(XrtReadonlyWindowBundle, hold)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice keeper lost its exact bundle slot"); return NULL;
    }
    return workspace;
}
static const XrLirHomeWorkspace *c_view_value_workspace(LirC *c, const XrLirValueHomes *homes, uint32_t value) {
    if (!value || value > homes->value_count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice has no common value home"); return NULL;
    }
    const XrLirValueHome *home = &homes->values[value];
    const XrLirHomeWorkspace *workspace = c_view_workspace(c, homes, home->view_workspace);
    if (workspace && (home->parameter || home->owner_count || home->first_owner != SIZE_MAX ||
        workspace->type != home->type || home->size != sizeof(XrtReadonlyWindow) ||
        home->first_bytes >= homes->byte_count || home->byte_count != 1 ||
        homes->bytes[home->first_bytes].offset != 0 || homes->bytes[home->first_bytes].size != home->size ||
        home->offset != workspace->offset + offsetof(XrtReadonlyWindowBundle, value))) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice natural bytes disagree with their common keeper projection"); return NULL;
    }
    return workspace;
}
static bool c_view_value_valid(LirC *c, const XrLirValueHomes *homes, uint32_t value) {
    if (!value || value > homes->value_count || !homes->values) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice has no receiving value identity"); return false;
    }
    const XrLirValueHome *home = &homes->values[value];
    if (home->view_storage != XR_LIR_SLICE_STORAGE_BORROWED_FORMAL)
        return home->view_storage == XR_LIR_SLICE_STORAGE_LOCAL_KEEPER &&
            c_view_value_workspace(c, homes, value);
    if (!home->type || !home->parameter || home->view_parameter != home->parameter - 1 ||
        home->view_workspace || home->owner_count || home->first_owner != SIZE_MAX ||
        home->offset != SIZE_MAX || home->size != sizeof(XrtReadonlyWindow) ||
        !homes->bytes || home->byte_count != 1 || home->first_bytes >= homes->byte_count ||
        homes->bytes[home->first_bytes].offset || homes->bytes[home->first_bytes].size != home->size) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice formal lost its complete slotless borrowed representation"); return false;
    }
    return true;
}
static const XrLirHomeWorkspace *c_view_borrow_stage(LirC *c, const XrLirValueHomes *homes,
    XrLirHomeTransfer transfer, const XrLirHomeEdge *edge) {
    const XrLirValueHome *source = &homes->values[transfer.source], *target = &homes->values[transfer.target];
    if (transfer.borrowed_owner_workspace >= homes->workspace_count || source->type != target->type ||
        transfer.source_storage != XR_LIR_SLICE_STORAGE_BORROWED_FORMAL ||
        source->view_storage != XR_LIR_SLICE_STORAGE_BORROWED_FORMAL ||
        target->view_storage != XR_LIR_SLICE_STORAGE_LOCAL_KEEPER ||
        transfer.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_BORROW ||
        transfer.hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY ||
        !c_view_value_valid(c, homes, transfer.source)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice edge lost its borrowed source and COPY hold"); return NULL;
    }
    const XrLirHomeWorkspace *target_workspace = c_view_value_workspace(c, homes, transfer.target);
    const XrLirHomeWorkspace *stage = &homes->workspaces[transfer.borrowed_owner_workspace];
    if (!target_workspace || stage->kind != XR_LIR_HOME_WORKSPACE_VIEW_BORROW_STAGE ||
        stage->type != target->type || stage->value != transfer.source || stage->block != edge->block ||
        !stage->instruction || stage->first_owner >= homes->frame.slot_count ||
        stage->first_owner == target_workspace->first_owner ||
        stage->offset % _Alignof(XrtManagedHeader *) || stage->offset > homes->frame.payload_size ||
        sizeof(XrtManagedHeader *) > homes->frame.payload_size - stage->offset ||
        homes->frame.owned_offsets[stage->first_owner] != stage->offset) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice edge stage is not an independent Header owner"); return NULL;
    }
    return stage;
}
static void c_view_home_parts(LirC *c, const XrLirHomeWorkspace *workspace) {
    c_format(c, "xrl_frame, (unsigned char *)xrl_payload + %zu, %zu", workspace->offset, workspace->first_owner);
}
static void c_view_home(LirC *c, const XrLirHomeWorkspace *workspace) {
    c_text(c,"&(XrtInlineValueHome){"); c_view_home_parts(c,workspace); c_text(c,"}");
}
static const XrLirHomeEvent *c_view_event(LirC *c, const XrLirInstructionView *v, XrLirSliceOperation operation,
    uint32_t value, uint32_t workspace, uint32_t target) {
    (void)v;
    bool ending = operation == XR_LIR_SLICE_OP_CLEANUP;
    while (c->view_event_cursor < c->homes->event_count && c_request_poll(c)) {
        const XrLirHomeEvent *event = &c->homes->events[c->view_event_cursor];
        /* Callable and Cell passes can precede earlier ordinary operations.
         * Only the Slice substream has the instruction order used below. */
        if (event->kind != XR_LIR_OWNERSHIP_VIEW_VALUE && event->kind != XR_LIR_OWNERSHIP_VIEW_END) {
            ++c->view_event_cursor; continue;
        }
        if (event->block > c->block || (event->block == c->block && event->instruction > c->instruction)) break;
        ++c->view_event_cursor;
        if (event->block != c->block || event->instruction != c->instruction ||
            event->kind != (uint32_t)(ending ? XR_LIR_OWNERSHIP_VIEW_END : XR_LIR_OWNERSHIP_VIEW_VALUE)) continue;
        if (event->source == value && event->view_operation == (uint32_t)operation &&
            event->view_workspace == workspace &&
            event->view_storage == c->homes->values[value].view_storage &&
            (event->view_storage != XR_LIR_SLICE_STORAGE_BORROWED_FORMAL ||
                event->view_parameter == c->homes->values[value].view_parameter) &&
            event->transfer_mode == (ending ? XR_LIR_OWNERSHIP_TRANSFER_NONE : XR_LIR_OWNERSHIP_TRANSFER_BORROW) &&
            event->hold_transfer_mode == (ending ? XR_LIR_OWNERSHIP_TRANSFER_NONE : XR_LIR_OWNERSHIP_TRANSFER_COPY) &&
            event->target == target) {
            if ((uint32_t)event->view_cleanup>XR_LIR_SLICE_CLEANUP_EMPTY ||
                (event->view_cleanup && operation!=XR_LIR_SLICE_OP_CLEANUP)) break;
            return event;
        }
    }
    c_error(c, XR_LIR_C_INVALID_LIR, "Slice operation has no matching final loan event"); return NULL;
}
static void c_view_cleanup(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (!c->homes || v->type != XR_LIR_UNIT || v->result || v->operand_count ||
        !v->bits || v->bits > c->homes->value_count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice cleanup has no exact local resource target"); return;
    }
    uint32_t target = (uint32_t)v->bits;
    const XrLirValueHome *home = &c->homes->values[target];
    if (home->view_storage == XR_LIR_SLICE_STORAGE_BORROWED_FORMAL) {
        if (!c_view_value_valid(c, c->homes, target) ||
            !c_view_event(c, v, XR_LIR_SLICE_OP_CLEANUP, target, 0, 0))
            c_error(c, XR_LIR_C_INVALID_LIR, "Slice formal cleanup lost its physical no-op event");
        return;
    }
    const XrLirHomeWorkspace *workspace = c_view_workspace(c, c->homes, home->view_workspace);
    if (!workspace) return;
    if (home->parameter || home->owner_count || home->first_owner != SIZE_MAX ||
        workspace->type != home->type || !c_slice_type(c, c_value_type(c, target))) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice cleanup target disagrees with its keeper workspace"); return;
    }
    const XrLirHomeEvent *event=c_view_event(c, v, XR_LIR_SLICE_OP_CLEANUP, target, home->view_workspace, 0);
    if (!event || event->view_cleanup==XR_LIR_SLICE_CLEANUP_EMPTY) return;
    /* A keeper can still be empty on one of the paths that lead here. Inspect
     * only the common storage metadata; do not evaluate its natural Slice bytes
     * or allocate a Frame solely to retire a keeper that was never published. */
    c_text(c, "    if (xrl_frame) {\n    XrtManagedStatus status = xrt_array_slice_clear(");
    c_view_home_parts(c, workspace); c_text(c, ");\n"); c_array_require(c, source); c_text(c, "    }\n");
}
/* Reject a failed view operation before publishing any result. */
static void c_view_require(LirC *c, uint32_t source) {
    c_text(c, "    if (status != XRT_MANAGED_OK) {\n        xrt_fatal_managed(");
    c_text(c, c_exec(c));
    c_text(c, ", status, ");
    c_owned_source(c, source);
    c_text(c, ");\n");
    c_text(c, "    }\n");
}
static void c_view_index_require(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c_format(c, "    if (status == XRT_MANAGED_BOUNDS) xrt_fatal_index(%s, UINT32_C(%" PRIu32 "), ", c_exec(c), source);
    c_value(c, v->operands[1]);
    c_text(c, ", (");
    c_value(c, v->operands[0]);
    c_text(c, ").count);\n");
    c_view_require(c, source);
}
static uint32_t c_view_image_row(LirC *c, XrLirType type) {
    const XrtValuePlan *plan = NULL;
    uint32_t row = 0;
    if (!c->value_image || xr_lir_value_layouts_lookup(c->value_layouts, (XrLirValueLayoutKey){type, 0, 0},
            &plan, &row) != XR_LIR_VALUE_LAYOUT_OK)
        c_error(c, XR_LIR_C_INVALID_LIR, "a fixed window lost its physical type in the value image");
    return row;
}
/* A local or formal reference is already an address. State lends its actual
 * payload only after the slot becomes readable. A value snapshot cannot
 * supply the storage of a window. */
static void c_view_fixed_bind(LirC *c, const XrLirInstructionView *v,
    const XrLirSliceIntrinsic *shape, const XrLirHomeWorkspace *workspace, uint32_t source) {
    const XrLirModule *module = c->request->module;
    const uint32_t binding = v->operands[0];
    XrLirType fixed = xr_lir_inline_ref_payload(module, shape->binding_type);
    if (shape->state_fixed) {
        XrLirStateReference reference = {0};
        if (shape->binding_type != XR_LIR_STATE_REF ||
            xr_lir_state_reference_view(module, (XrLirValue){module, c->function.id, binding}, &reference) != XR_LIR_OK ||
            reference.array_element) {
            c_error(c, XR_LIR_C_INVALID_LIR, "a fixed window requires its exact State slot"); return;
        }
        fixed = reference.payload;
    }
    XrLirTypeView array;
    if (v->operand_count != 3 || xr_lir_type_view(module, fixed, &array) != XR_LIR_OK ||
        array.kind != XR_LIR_TYPE_FIXED_ARRAY || array.element != shape->element) {
        c_error(c, XR_LIR_C_INVALID_LIR, "a fixed window requires an array of its own element type"); return;
    }
    const uint32_t row = c_view_image_row(c, fixed);
    if (!row) return;
    if (!shape->state_fixed) {
        const XrLirHomeBinding *place = c_inline_binding(c, binding);
        if (!place || place->type != row || (place->kind != XR_LIR_HOME_BINDING_LOCAL &&
            place->kind != XR_LIR_HOME_BINDING_PARAMETER)) {
            c_error(c, XR_LIR_C_INVALID_LIR, "a fixed window lost its stable inline binding"); return;
        }
    }
    c_values_ensure_block(c, source);
    c_format(c, "    { const struct XrtValuePlan *xrl_fixed = xrt_native_bound_plan(&xrl_value_image, "
        "UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "));\n", row, source);
    if (shape->state_fixed) {
        c_state_check_value(c, binding, source);
        c_text(c, "    const void *borrowed = NULL;\n");
        c_state_require(c);
        c_text(c, "xrt_module_borrow("); c_value(c, binding); c_text(c, ", &borrowed)");
        c_state_require_end(c, source);
    }
    c_text(c, "    XrtManagedStatus status = xrt_fixed_window_bind("); c_view_home(c, workspace);
    c_text(c, ", xrl_fixed, ");
    if (shape->state_fixed) c_text(c, "borrowed");
    else c_value(c, binding);
    c_text(c, ", "); c_value(c, v->operands[1]); c_text(c, ", "); c_value(c, v->operands[2]);
    c_text(c, ");\n"); c_view_require(c, source); c_text(c, "    }\n");
}
static void c_view_record_get(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const uint32_t row = c_view_image_row(c, v->type);
    if (!row) return;
    c_text(c, "    { const void *borrowed = NULL;\n    { XrtManagedStatus status = xrt_window_read_record(&");
    c_value(c, v->operands[0]);
    c_format(c, ", xrt_native_bound_plan(&xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")), ",
        row, source);
    c_value(c, v->operands[1]); c_text(c, ", &borrowed);\n");
    c_view_index_require(c, v, source);
    c_format(c, "    }\n    %s input;\n    memcpy(&input, borrowed, sizeof(input));\n", c_type(c, v->type));
    c_record_publish(c, v->result, source);
    c_text(c, "    }\n");
}
static void c_view_bind(LirC *c, const XrLirInstructionView *v,
    const XrLirSliceIntrinsic *shape, const XrLirHomeWorkspace *workspace, uint32_t source) {
    if (shape->operation == XR_LIR_SLICE_OP_NEW &&
        (shape->state_fixed || xr_lir_inline_ref_payload(c->request->module, shape->binding_type))) {
        c_view_fixed_bind(c, v, shape, workspace, source); return;
    }
    const char *kind = shape->element >= XR_LIR_TYPE_COUNT ? "XRT_BACKING_ARRAY_COUNT" : c_array_kind(shape->element);
    bool state = shape->operation == XR_LIR_SLICE_OP_NEW && shape->binding_type == XR_LIR_STATE_REF;
    if (state) {
        XrLirStateReference reference = {0};
        XrLirType payload = shape->state_string ? XR_LIR_STRING : XR_LIR_ARRAY;
        XrLirType element = shape->state_string ? XR_LIR_TYPE_INVALID : shape->element;
        if (xr_lir_state_reference_view(c->request->module,
                (XrLirValue){c->request->module, c->function.id, v->operands[0]}, &reference) != XR_LIR_OK ||
            reference.payload != payload || reference.array_element != element) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Slice State read lost its exact reference shape"); return;
        }
    }
    /* All allocating setup precedes the checked binding borrow. The receiver
     * then retains the new keeper without an allocating callback. */
    c_values_ensure_block(c, source);
    c_text(c, "    { XrtManagedStatus status;\n");
    if (shape->operation == XR_LIR_SLICE_OP_BUFFER_MUT_NEW || shape->operation == XR_LIR_SLICE_OP_BUFFER_NEW) {
        bool writable = shape->operation == XR_LIR_SLICE_OP_BUFFER_MUT_NEW;
        c_format(c, "    status = %s(", writable ?
            "xrt_native_buffer_mutable_window" : "xrt_native_buffer_readonly_window");
        c_view_home(c, workspace);
        for (uint32_t a = 0; a < v->operand_count; ++a) { c_text(c, ", "); c_value(c, v->operands[a]); }
    } else if (shape->operation == XR_LIR_SLICE_OP_MUT_NEW) {
        c_text(c, "    status = xrt_mutable_window_bind("); c_view_home(c, workspace);
        c_format(c, ", %s", kind);
        for (uint32_t a = 0; a < v->operand_count; ++a) { c_text(c, ", "); c_value(c, v->operands[a]); }
        c_text(c, ", "); c_owned_source(c, source);
    } else if (shape->operation == XR_LIR_SLICE_OP_NEW) {
        c_text(c, "    const XrtManagedHeader *owner = NULL;\n");
        if (state) {
            c_state_check_value(c, v->operands[0], source);
            c_text(c, "    const void *borrowed = NULL;\n");
            c_state_require(c);
            c_text(c, "xrt_module_borrow(");
            c_value(c, v->operands[0]);
            c_text(c, ", &borrowed)");
            c_state_require_end(c, source);
            c_text(c, "    memcpy(&owner, borrowed, sizeof(owner));\n");
        } else if (shape->binding_type == XR_LIR_STRING || shape->binding_type == XR_LIR_ARRAY) {
            c_text(c, "    owner = (const XrtManagedHeader *)");
            c_value(c, v->operands[0]); c_text(c, ";\n");
        } else {
            c_text(c, "    status = xrt_place_borrow(");
            c_value(c, v->operands[0]); c_text(c, ", &owner);\n"); c_view_require(c, source);
        }
        if (shape->binding_type == XR_LIR_STRING_CELL || shape->binding_type == XR_LIR_STRING ||
            shape->state_string) {
            c_text(c, "    status = xrt_string_bytes_bind("); c_view_home(c, workspace);
            c_text(c, ", owner");
        } else {
            c_text(c, "    status = xrt_window_range_bind("); c_view_home(c, workspace);
            c_format(c, ", %s, owner, ", kind);
            c_value(c, v->operands[1]); c_text(c, ", "); c_value(c, v->operands[2]);
        }
    } else if (shape->operation == XR_LIR_SLICE_OP_REBORROW) {
        c_text(c, "    status = xrt_window_range_reborrow("); c_view_home(c, workspace);
        c_format(c, ", %s, &", kind); c_value(c, v->operands[0]);
        for (uint32_t a = 1; a < v->operand_count; ++a) { c_text(c, ", "); c_value(c, v->operands[a]); }
    } else {
        if (!c_view_value_valid(c, c->homes, v->operands[0])) return;
        c_text(c, shape->operation == XR_LIR_SLICE_OP_MUT_MOVE ?
            "    status = xrt_mutable_window_transfer(" : "    status = xrt_window_rebind(");
        c_view_home(c, workspace);
        c_format(c, ", %s, &", kind); c_value(c, v->operands[0]);
    }
    c_text(c, ");\n"); c_view_require(c, source); c_text(c, "    }\n");
}
static void c_view_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (v->op == XR_LIR_SLICE_CLEANUP) {
        c_view_cleanup(c, v, source); return;
    }
    XrLirSliceIntrinsic shape = {0};
    if (!c_view_intrinsic(c, v, &shape) || !c->homes) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "Slice role has no common native loan receiver"); return;
    }
    bool binding = xr_lir_slice_role_creates(shape.operation);
    uint32_t value = binding ? v->result : v->operands[0];
    if (!c_view_value_valid(c, c->homes, value)) return;
    const XrLirValueHome *home = &c->homes->values[value];
    const XrLirHomeWorkspace *workspace = home->view_workspace ?
        c_view_workspace(c, c->homes, home->view_workspace) : NULL;
    if (binding) {
        if (c_view_event(c, v, shape.operation, value, home->view_workspace, v->operands[0]))
            c_view_bind(c, v, &shape, workspace, source);
        return;
    }
    if (shape.operation == XR_LIR_SLICE_OP_MUT_SET) {
        c_text(c, "    { XrtManagedStatus status = xrt_mutable_window_write_bits(&");
        c_value(c, value);
        c_format(c, ", %s", c_array_kind(shape.element));
        for (uint32_t a = 1; a < v->operand_count; ++a) { c_text(c, ", "); c_value(c, v->operands[a]); }
        c_text(c, ");\n"); c_view_index_require(c, v, source); c_text(c, "    }\n"); return;
    }
    if (shape.operation == XR_LIR_SLICE_OP_LOSSY_UTF8) {
        const XrLirValueHome *result = &c->homes->values[v->result];
        if (result->owner_count != 1 || result->first_owner == SIZE_MAX) {
            c_error(c, XR_LIR_C_INVALID_LIR, "lossy decoding has no String result home");
            return;
        }
        c_values_ensure_block(c, source);
        c_text(c, "    { XrtManagedHeader *xrl_made = NULL;\n      XrtManagedStatus status = xrt_window_lossy_utf8(&");
        c_value(c, value);
        c_format(c, ", UINT32_C(%" PRIu32 "), &xrl_made);\n", source);
        c_view_require(c, source);
        c_frame_home_store(c, result->first_owner);
        c_text(c, "xrl_made);\n    }\n");
        return;
    }
    if (shape.operation == XR_LIR_SLICE_OP_COPY) {
        const XrLirValueHome *result = &c->homes->values[v->result];
        if (result->owner_count != 1 || result->first_owner == SIZE_MAX) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Slice copy has no Array result home"); return;
        }
        c_values_ensure_block(c, source);
        c_text(c, "    { XrtManagedHeader *xrl_made = NULL;\n");
        c_format(c, "    XrtManagedStatus status = xrt_native_window_copy(%s, &", c_array_kind(shape.element));
        c_value(c, value); c_format(c, ", UINT32_C(%" PRIu32 "), &xrl_made);\n", source);
        c_view_require(c, source);
        c_frame_home_store(c, result->first_owner);
        c_text(c, "xrl_made);\n    }\n");
        return;
    }
    if (shape.operation == XR_LIR_SLICE_OP_LEN || shape.operation == XR_LIR_SLICE_OP_MUT_LEN) {
        bool mutable = shape.operation == XR_LIR_SLICE_OP_MUT_LEN;
        c_format(c, "    { XrtManagedStatus status = xrt_%swindow_length(&", mutable ? "mutable_" : "");
        c_value(c, value);
        if (mutable) c_format(c, ", %s", c_array_kind(shape.element));
        c_format(c, ", &v%" PRIu32 ");\n", v->result); c_view_require(c, source); c_text(c, "    }\n"); return;
    }
    if (shape.operation == XR_LIR_SLICE_OP_GET && shape.element >= XR_LIR_TYPE_COUNT) {
        c_view_record_get(c, v, source); return;
    }
    if (shape.operation == XR_LIR_SLICE_OP_GET || shape.operation == XR_LIR_SLICE_OP_MUT_GET) {
        const char *prefix = shape.operation == XR_LIR_SLICE_OP_MUT_GET ? "mutable_" : "";
        c_format(c, "    { uint64_t bits = 0;\n    XrtManagedStatus status = xrt_%swindow_read_bits(&", prefix);
        c_value(c, value);
        c_format(c, ", %s, ", c_array_kind(shape.element)); c_value(c, v->operands[1]); c_text(c, ", &bits);\n");
        c_view_index_require(c, v, source);
        if (shape.element == XR_LIR_I64) c_format(c, "    memcpy(&v%" PRIu32 ", &bits, sizeof(bits));\n", v->result);
        else c_format(c, "    v%" PRIu32 " = (%s)bits;\n", v->result, c_type(c, v->type));
        c_text(c, "    }\n"); return;
    }
    c_error(c, XR_LIR_C_UNSUPPORTED, "Slice operation has no target execution receiver");
}
static const XrLirHomeCall *c_view_call_row(LirC *c) {
    while (c->homes && c->view_call_cursor < c->homes->call_count) {
        const XrLirHomeCall *candidate = &c->homes->calls[c->view_call_cursor];
        if (candidate->block > c->block || (candidate->block == c->block && candidate->instruction > c->instruction)) break;
        ++c->view_call_cursor;
        if (candidate->block == c->block && candidate->instruction == c->instruction) return candidate;
    }
    return NULL;
}
/* Finds where the Slice that this call returns arrives, and holds the call
 * against its row in the homes. */
static const XrLirHomeWorkspace *c_view_call_check(LirC *c, const XrLirInstructionView *v) {
    const bool indirect = v->op == XR_LIR_CALL_INDIRECT;
    const uint32_t *arguments = indirect ? v->operands + 1 : v->operands;
    const uint32_t count = v->operand_count - indirect;
    const XrLirHomeCall *call = c_view_call_row(c);
    const XrLirHomeWorkspace *workspace = call && v->result ? c_view_value_workspace(c, c->homes, v->result) : NULL;
    uint32_t lender = UINT32_MAX, type = 0;
    XrLirCallableType signature;
    if (!indirect && c->value_homes && v->callee && v->callee <= xr_lir_function_count(c->request->module) &&
        c->value_homes[v->callee - 1]) {
        lender = c->value_homes[v->callee - 1]->view_result_parameter;
        type = c->value_homes[v->callee - 1]->result_type;
    } else if (indirect && c_callable_type(c, c_value_type(c, v->operands[0]), &signature)) {
        lender = signature.result_lender - 1;
        type = c_callable_result_type(c, signature);
    }
    if (!workspace || call->callee != (indirect ? 0 : v->callee) || call->result != v->result ||
        call->count != count || call->first > c->homes->argument_count ||
        call->count > c->homes->argument_count - call->first || (call->count && !c->homes->arguments) ||
        type != c->homes->values[v->result].type ||
        call->view_result_workspace != c->homes->values[v->result].view_workspace ||
        call->view_result_parameter >= count || call->view_result_parameter != lender ||
        call->view_result_source_argument != arguments[lender] ||
        (c->homes->values[call->view_result_source_argument].view_storage &&
            !c_view_value_valid(c, c->homes, call->view_result_source_argument)) ||
        !c_view_event(c, v, XR_LIR_SLICE_OP_CALL, v->result, call->view_result_workspace,
            call->view_result_source_argument)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "Slice call lost its exact caller landing and formal origin"); return NULL;
    }
    for (uint32_t a = 0; a < count; ++a)
        if (c->homes->arguments[call->first + a] != arguments[a]) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Slice call arguments disagree with their final homes"); return NULL;
        }
    return workspace;
}
static void c_view_call_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const XrLirHomeWorkspace *workspace = c_view_call_check(c, v);
    if (!workspace) return;
    /* Preparing the landing cannot retire the caller's live source. */
    c_values_ensure_block(c, source);
    const bool moved = c_consumed_arguments_begin(c, v);
    c_text(c, "    "); c_function_name(c, v->callee);
    XrLirFunctionView callee;
    xr_lir_function_view(c->request->module,(XrLirFunction){c->request->module,v->callee},&callee);
    c_format(c, "((XrlLanding_%" PRIu32 "){xrl_frame, %zu, ", v->callee, workspace->first_owner);
    c_format(c, "(void *)((unsigned char *)xrl_payload + %zu)}", workspace->offset);
    for (uint32_t a = 0; a < v->operand_count && c_request_poll(c); ++a) {
        c_text(c, ", "); c_passed_argument(c, v, callee.parameter_types[a], a);
    }
    c_text(c, ");\n");
    c_consumed_arguments_end(c, moved);
}
