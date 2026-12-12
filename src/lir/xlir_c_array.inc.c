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
/* The status value an Array intrinsic with a failure edge writes, or 0 for
 * one that leaves on failure. A status form's failure returns normally. */
static uint32_t c_array_status(LirC *c) {
    const XrLirBlockData *block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
    return xr_lir_internal_array_status(c->request->module, &block->instructions[c->instruction - 1].view) ?
        c_failure_status(c) : 0;
}
static const char *c_array_entry(LirC *c) {
    return c_array_status(c) ? "_status" : "";
}
static void c_array_status_read(LirC *c) {
    uint32_t status = c_array_status(c);
    if (status) c_format(c, "    v%" PRIu32 " = (uint8_t)%s->status;\n", status, c_exec(c));
}
/* Constructors publish only a non-null owner. Fast callers cannot
 * resume after a failure. A status edge reads the recorded failure once. */
static void c_array_constructor_end(LirC *c) {
    if (c_array_status(c)) c_array_status_read(c);
    else if (!c->view.fast) {
        c_format(c, "    if (%s->status != XRT_STATUS_OK) {\n", c_exec(c));
        c_leave_pending(c, "        ");
        c_text(c, "    }\n");
    }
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
static bool c_array_point(LirC *c, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_CHECKED_ARRAY_PUSH || (v->op >= XR_LIR_ARRAY_HOLD && v->op <= XR_LIR_ARRAY_HELD_LEN) ||
        (v->op >= XR_LIR_STRING_HOLD && v->op <= XR_LIR_STRING_HELD_LEN)) return true;
    XrLirArrayIntrinsic shape = {0};
    return v->op == XR_LIR_CHECKED_EMPTY_ARRAY || v->op == XR_LIR_MANAGED_FAILURE ||
        c_array_intrinsic(c, v, &shape) || v->op == XR_LIR_ARRAY_RETAIN || v->op == XR_LIR_PARAMETER_ADOPT ||
        v->op == XR_LIR_ARRAY_BORROW || v->op == XR_LIR_ARRAY_REF_READ || v->op == XR_LIR_ARRAY_REF_WRITE ||
        (v->op == XR_LIR_CELL_NEW && v->type == XR_LIR_ARRAY_CELL) ||
        (v->op == XR_LIR_CELL_READ && v->type == XR_LIR_ARRAY) ||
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
    default: return "i64";
    }
}
static void c_array_require(LirC *c, uint32_t source) {
    c_format(c, "    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, UINT32_C(%" PRIu32 "));\n", source);
}
/* A hosted operation that staged its result moves the staging owner into the
 * real owner slot of the value. */
static void c_values_publish_leaf(LirC *c, uint32_t value, uint32_t source) {
    const XrLirValueHome *home=&c->homes->values[value];
    XR_CHECK(c->homes->owned_frame_needed && home->owner_count==1 && !home->parameter &&
        home->first_owner<c->homes->frame.slot_count && home->temporary_first_owner<c->homes->frame.slot_count &&
        home->first_owner!=home->temporary_first_owner,
        "leaf publication uses distinct real owner slots in its one stable Frame");
    c_format(c, "    { XrtManagedStatus status = xrt_place_frame_move_replace(xrl_frame, %zu, %zu);\n",
        home->first_owner,home->temporary_first_owner);
    c_array_require(c,source); c_text(c, "    }\n");
}
/* The pending workspace an edit of a frame-resident Array stages through. */
static const XrLirHomeWorkspace *c_array_workspace(LirC *c) {
    for (size_t i=0;i<c->homes->workspace_count;++i) {
        const XrLirHomeWorkspace *workspace=&c->homes->workspaces[i];
        if (workspace->block==c->block && workspace->instruction==c->instruction) return workspace;
    }
    c_error(c,XR_LIR_C_INVALID_LIR,"Array mutation has no common pending workspace"); return NULL;
}
/* Borrowed input stays protected by its actual caller or source home. Retain
 * and adoption return normally before a failure can leave the C activation. */
static void c_array_copy_end(LirC *c, uint32_t value, uint32_t source) {
    const XrLirValueHome *home=&c->homes->values[value];
    c_text(c, ";\n");
    uint32_t status = c_array_status(c);
    if (status) {
        /* A failed copy leaves the home empty for the landing. */
        c_format(c, "    if (!xrt_managed_retain(owner)) { (void)xrt_fail_managed(%s, XRT_MANAGED_REFCOUNT, "
            "UINT32_C(%" PRIu32 ")); owner = NULL; }\n", c_exec(c), source);
        c_format(c, "    v%" PRIu32 " = (uint8_t)%s->status;\n", status, c_exec(c));
    } else
        c_format(c, "    if (!xrt_managed_retain(owner)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, UINT32_C(%" PRIu32 "));\n",source);
    c_text(c, "    xrt_managed_home_store("); c_frame_owner(c, home->first_owner); c_text(c, ", owner); }\n");
}
/* The adopted formal already carries the caller's reference. Adoption is
 * the entry block's first event, so the home's slot is still empty and takes
 * the reference directly. String bindings deferred until then prepare after
 * the last one. */
static void c_array_adopt_end(LirC *c, uint32_t value, uint32_t source) {
    const XrLirValueHome *home=&c->homes->values[value];
    c_text(c, ";\n");
    c_text(c, "    *"); c_frame_owner(c, home->first_owner); c_text(c, " = owner; }\n");
    if (c->binding_prepare_deferred && !c_values_unadopted(c, c->instruction, false)) {
        c_format(c, "    if (xrt_native_string_binding_prepare(UINT32_C(%" PRIu32 "))) {\n", source);
        c_leave_pending(c, "        ");
        c_text(c, "    }\n");
        c->binding_prepare_deferred = false;
    }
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
/* Exact scalar tails have no child owner to retain. The original receiver
 * owns rejection and its diagnostic order; only admitted reads load bytes. */
static void c_array_scalar_get(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c_text(c,"    { const XrtArrayBacking *array = (const XrtArrayBacking *)");
    c_value(c,v->operands[0]); c_text(c,";\n    const int64_t index = ");
    c_value(c,v->operands[1]); c_text(c,";\n");
    if (xr_lir_held_fact(&c->held_facts, c->block, c->instruction - 1, XR_LIR_HELD_IN_BOUNDS)) {
        c_format(c,"    memcpy(&v%" PRIu32 ", xrt_array_elements(array) + (size_t)index * sizeof(v%" PRIu32 "), sizeof(v%" PRIu32 "));\n    }\n",
            v->result,v->result,v->result);
        /* The proof removes the bounds check after lowering has already
         * given this read a failure edge. The load always succeeds. */
        uint32_t status = c_array_status(c);
        if (status) c_format(c, "    v%" PRIu32 " = 0;\n", status);
        return;
    }
    /* An unsigned comparison against a valid signed extent rejects negative
     * and oversized indices together. Any unrepresentable or malformed extent
     * keeps the receiver's original slow path and error ordering. */
    c_text(c,"    const size_t extent = array && array->length <= array->capacity && array->length <= INT64_MAX ? array->length : 0;\n"
        "    if ((uint64_t)index < extent) {\n");
    c_format(c,"        memcpy(&v%" PRIu32 ", xrt_array_elements(array) + (size_t)index * sizeof(v%" PRIu32 "), sizeof(v%" PRIu32 "));\n",
        v->result,v->result,v->result);
    c_text(c,"    } else { XrtArrayItem item = {0};\n");
    c_format(c,"        xrt_native_array_get%s((const XrtManagedHeader *)array, %s, index, &item, UINT32_C(%" PRIu32 "));\n",
        c_array_entry(c),c_array_kind(v->type),source);
    c_format(c,"        v%" PRIu32 " = item.value.%s;\n    }\n    }\n",v->result,c_array_member(v->type));
    c_array_status_read(c);
}
static void c_array_copy_close(LirC *c, uint32_t source) {
    c_format(c, ");\n      if (xrl_copy_status != XRT_MANAGED_OK) (void)xrt_fail_managed(%s, "
        "xrl_copy_status, UINT32_C(%" PRIu32 ")); }\n", c_exec(c), source);
}
static void c_array_inline(LirC *c, const XrLirInstructionView *v, const XrLirArrayIntrinsic *shape,
    XrLirType element, uint32_t source) {
    if (shape->operation == XR_LIR_ARRAY_OP_NEW) {
        c_values_ensure(c,source);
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
        c_array_constructor_end(c);
        return;
    }
    if (shape->operation == XR_LIR_ARRAY_OP_PUSH || shape->operation == XR_LIR_ARRAY_OP_SET) {
        bool setting = shape->operation == XR_LIR_ARRAY_OP_SET;
        bool json = xr_lir_json_scalar_type(c->request->module, element);
        bool aggregate = xr_lir_inline_array_row_append(c->request->module, element);
        c_values_ensure(c,source);
        const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
        XR_CHECK(binding->kind == XR_LIR_HOME_BINDING_LOCAL &&
            binding->first_owner < c->homes->frame.slot_count,
            "verified local inline Array edit names a local binding");
        bool record_set = setting && xr_lir_inline_array_aggregate_element(c->request->module, element);
        if (setting)
            c_text(c, json ? "    xrt_native_array_json_set(" :
                record_set ? "    xrt_native_array_inline_record_set(" : "    xrt_native_array_inline_nested_set(");
        else
            c_text(c, json ? "    xrt_native_array_json_append(" :
                aggregate ? "    xrt_native_array_inline_aggregate_append(" : "    xrt_native_array_inline_class_append(");
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), ", binding->type);
        if (setting) {
            c_value(c, v->operands[1]);
            c_text(c, ", ");
        }
        c_text(c, json || record_set || (!setting && aggregate) ? "&" : "(XrtManagedHeader *)");
        c_value(c, v->operands[v->operand_count - 1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_array_constructor_end(c);
        return;
    }
    if (shape->operation != XR_LIR_ARRAY_OP_GET) {
        c_error(c,XR_LIR_C_UNSUPPORTED,"inline Array operation has no target receiver"); return;
    }
    const XrLirValueHome *result = &c->homes->values[v->result];
    if (result->owner_count || result->value_home) c_values_ensure(c,source);
    const XrLirValueHome *array = &c->homes->values[v->operands[0]];
    c_text(c,"    { const void *row = xrt_native_array_inline_at("); c_value(c,v->operands[0]);
    c_format(c,", &xrl_value_image, UINT32_C(%" PRIu32 "), ",array->type);
    c_value(c,v->operands[1]);
    c_format(c,", UINT32_C(%" PRIu32 "));\n",source);
    /* A rejected lookup has no row to copy. Its destination stays
     * untouched when the bounds check fails. */
    c_text(c, "    if (!row) {\n");
    c->leave_edge = c_failure_status(c);
    c_leave_pending(c, "        ");
    c_text(c, "    }\n");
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
    if (!c->leave_edge) c_array_constructor_end(c);
}
/* A Task Array operation with a failure edge records its managed status on
 * the execution and writes the failure status; otherwise it leaves. */
static void c_task_array_failed(LirC *c, uint32_t status, uint32_t source) {
    if (status) c_format(c, " v%" PRIu32 " = xrl_status == XRT_MANAGED_OK ? 0 : "
        "(uint8_t)xrt_fail_managed(%s, xrl_status, UINT32_C(%" PRIu32 "));", status, c_exec(c), source);
    else c_format(c, " if (xrl_status != XRT_MANAGED_OK) xrt_native_managed_failure(xrl_status, %u);", source);
}
static void c_task_array_call(LirC *c, const XrLirInstructionView *v,
    XrLirType element, XrLirArrayOperation op, uint32_t source) {
    uint32_t status = c_array_status(c);
    if (op == XR_LIR_ARRAY_OP_NEW) {
        c_values_ensure(c, source);
        c_format(c, "    { XrtManagedHeader *xrl_made = NULL; XrtManagedStatus xrl_status = "
            "xrt_native_task_array_create_checked(%s, ",
            element == XR_LIR_TASK_STRING ? "XRT_VALUE_ARRAY_TASK_STRING" :
            element == XR_LIR_TASK_I64 ? "XRT_VALUE_ARRAY_TASK_I64" : "XRT_VALUE_ARRAY_TASK_UNIT");
        if (v->operand_count) {
            c_text(c, "(const XrtTaskHandle[]){");
            for (uint32_t i = 0; i < v->operand_count; ++i) {
                if (i) c_text(c, ", ");
                c_value(c, v->operands[i]);
            }
            c_text(c, "}");
        } else c_text(c, "NULL");
        c_format(c, ", %u, &xrl_made);", v->operand_count);
        c_task_array_failed(c, status, source);
        c_text(c, "\n");
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrl_made); }\n");
        if (c->status == XR_LIR_C_OK) c->array_frame_block = c->block;
    } else if (op == XR_LIR_ARRAY_OP_PUSH) {
        c_values_ensure(c, source);
        c_text(c, "    { XrtManagedStatus xrl_status = xrt_native_task_array_push_checked(");
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_text(c, ");");
        c_task_array_failed(c, status, source);
        c_text(c, " }\n");
    } else if (op == XR_LIR_ARRAY_OP_TASK_FIRST || op == XR_LIR_ARRAY_OP_TASK_ALL_I64) {
        c_format(c, "    { XrtTaskHandle task = 0; XrtManagedStatus xrl_status = xrt_native_task_%s_checked((XrtManagedHeader *)",
            op == XR_LIR_ARRAY_OP_TASK_FIRST ? "first" : "all_i64");
        c_value(c,v->operands[0]);
        c_format(c,", %u, &task);", source);
        c_task_array_failed(c, status, source);
        c_format(c, " v%u = task; }\n", v->result);
    } else if (op == XR_LIR_ARRAY_OP_GET && status) {
        c_format(c, "    { XrtTaskHandle xrl_task = 0; XrtManagedStatus xrl_status = xrt_native_task_array_get_checked(");
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_text(c, ", &xrl_task);");
        c_task_array_failed(c, status, source);
        c_format(c, " v%u = xrl_task; }\n", v->result);
    } else if (op == XR_LIR_ARRAY_OP_GET || op == XR_LIR_ARRAY_OP_LEN) {
        c_format(c, "    v%u = xrt_native_task_array_%s(", v->result,
            op == XR_LIR_ARRAY_OP_GET ? "get" : "length");
        c_value(c, v->operands[0]);
        if (op == XR_LIR_ARRAY_OP_GET) {
            c_text(c, ", ");
            c_value(c, v->operands[1]);
        }
        c_format(c, ", %u);\n", source);
    } else c_error(c, XR_LIR_C_UNSUPPORTED, "unsupported task Array operation");
}

static void c_array_call(LirC *c, const XrLirInstructionView *v,
    const XrLirArrayIntrinsic *shape, uint32_t source) {
    XrLirType element = xr_lir_array_intrinsic_element(shape);
    if (xr_lir_task_handle(element)) {
        c_task_array_call(c, v, element, shape->operation, source); return;
    }
    if (shape->operation == XR_LIR_ARRAY_OP_LEN) {
        c_format(c,"    v%" PRIu32 " = (int64_t)((const XrtArrayBacking *)",v->result);
        c_value(c,v->operands[0]); c_text(c,")->length;\n"); return;
    }
    if (xr_lir_inline_array_ordinal(c->request->module,element)) {
        c_array_inline(c,v,shape,element,source); return;
    }
    const char *kind=c_array_kind(element);
    if (!kind) { c_error(c,XR_LIR_C_UNSUPPORTED,"Array element has no target receiver"); return; }
    if (shape->operation == XR_LIR_ARRAY_OP_TIMING_EQUAL) {
        c_text(c,"    { bool equal = false; XrtManagedStatus status = xrt_native_array_timing_equal(");
        c_value(c,v->operands[0]); c_text(c,", "); c_value(c,v->operands[1]); c_text(c,", &equal);\n");
        c->leave_edge = c_array_status(c);
        c_format(c,"      if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(%s, status, UINT32_C(%" PRIu32 "));\n",
            c_exec(c), source);
        c_status_leave(c, "      ");
        c_format(c,"      v%" PRIu32 " = equal; }\n",v->result);
        return;
    }
    if (shape->operation == XR_LIR_ARRAY_OP_CAPACITY) {
        c_format(c,"    v%" PRIu32 " = xrt_native_array_capacity(",v->result); c_value(c,v->operands[0]);
        c_format(c,", %s, UINT32_C(%" PRIu32 "));\n",kind,source); return;
    }
    const XrLirValueHome *home=v->result ? &c->homes->values[v->result] : NULL;
    /* A binding update builds its replacement in its own pending backing and
     * needs the Frame only when its binding lives there. */
    if ((shape->operation != XR_LIR_ARRAY_OP_GET || element == XR_LIR_STRING) &&
        ((home && home->owner_count) || c->homes->owned_frame_needed)) c_values_ensure(c,source);
    if (shape->operation == XR_LIR_ARRAY_OP_WITH_CAPACITY) {
        c_frame_home_store(c,home->first_owner);
        c_format(c,"xrt_native_array_with_capacity(%s, ",kind);
        c_value(c,v->operands[0]);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        c_array_constructor_end(c);
        if (c->status == XR_LIR_C_OK) c->array_frame_block = c->block;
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
        c_array_constructor_end(c);
        /* Both setup and publication must succeed before later instructions
         * run. This function's Frame cannot leave until a terminating return.
         * Merely emitting an ensure inside conditional C proves nothing. */
        if (c->status == XR_LIR_C_OK) c->array_frame_block = c->block;
        return;
    case XR_LIR_ARRAY_OP_GET:
        if (element == XR_LIR_I1 || element == XR_LIR_RUNE) {
            c_format(c, "    { XrtArrayItem item = {0};\n    xrt_native_array_get%s(", c_array_entry(c));
            c_value(c,v->operands[0]); c_format(c, ", %s, ", kind);
            c_value(c,v->operands[1]);
            c_format(c, ", &item, UINT32_C(%" PRIu32 "));\n    v%" PRIu32 " = item.value.%s%s; }\n",
                source, v->result, c_array_member(element), element == XR_LIR_I1 ? " != 0" : "");
            c_array_status_read(c);
            return;
        }
        if (element != XR_LIR_STRING) { c_array_scalar_get(c,v,source); return; }
        c_frame_home_store(c,c->homes->values[v->result].first_owner);
        c_format(c,"xrt_native_array_string_read_copy%s(", c_array_entry(c));
        c_value(c,v->operands[0]); c_text(c,", "); c_value(c,v->operands[1]);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        c_array_status_read(c);
        return;
    case XR_LIR_ARRAY_OP_RANDOM_BYTES: {
        const XrLirHomeBinding *binding = &c->homes->bindings[v->operands[0]];
        if (element != XR_LIR_U8 || !binding->type) {
            c_error(c, XR_LIR_C_INVALID_LIR, "random byte fill lost its exact Array reference");
            return;
        }
        c->leave_edge = c_array_status(c);
        c_text(c, "    xrt_native_array_update_place_status(");
        c_value(c, v->operands[0]);
        c_format(c, ", XRT_BACKING_ARRAY_U8, "
            "&(XrtArrayUpdate){.operation=XRT_ARRAY_UPDATE_RANDOM_BYTES,.item={.kind=XRT_BACKING_ARRAY_U8}}, "
            "UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return;
    }
    case XR_LIR_ARRAY_OP_SET: case XR_LIR_ARRAY_OP_PUSH: {
        const XrLirHomeBinding *binding=&c->homes->bindings[v->operands[0]];
        if (!binding->type) {
            c_error(c,XR_LIR_C_INVALID_LIR,"Array mutation lost its exact binding type"); return;
        }
        c_format(c,"    xrt_native_array_update_place%s(", c_array_entry(c)); c_value(c,v->operands[0]);
        c_format(c,", %s, &(XrtArrayUpdate){%s, ",kind,
            shape->operation==XR_LIR_ARRAY_OP_SET ? "XRT_ARRAY_UPDATE_SET" : "XRT_ARRAY_UPDATE_PUSH");
        if (shape->operation==XR_LIR_ARRAY_OP_SET) c_value(c,v->operands[1]); else c_text(c,"0");
        c_text(c,", "); c_array_item(c,element,v->operands[v->operand_count-1]);
        c_format(c,"}, UINT32_C(%" PRIu32 "));\n",source);
        c_array_status_read(c);
        return;
    }
    case XR_LIR_ARRAY_OP_REPEAT:
        c_frame_home_store(c,home->first_owner);
        c_text(c,"xrt_native_array_repeat(&(XrtArrayItem)");
        c_array_item(c,element,v->operands[1]); c_text(c,", "); c_value(c,v->operands[0]);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        c_array_constructor_end(c);
        return;
    case XR_LIR_ARRAY_OP_RESERVE:
        c_frame_home_store(c,home->first_owner); c_text(c,"xrt_native_array_reserve(");
        c_value(c,v->operands[0]); c_format(c,", %s, ",kind); c_value(c,v->operands[1]);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        c_array_constructor_end(c);
        return;
    case XR_LIR_ARRAY_OP_APPEND_BYTES:
        c_frame_home_store(c,home->first_owner); c_text(c,"xrt_native_array_append_bytes(");
        c_value(c,v->operands[0]); c_text(c,", "); c_value(c,v->operands[1]);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        c_array_constructor_end(c);
        return;
    case XR_LIR_ARRAY_OP_REPEAT_BYTES:
        c_frame_home_store(c,home->first_owner); c_text(c,"xrt_native_array_repeat_bytes(");
        c_value(c,v->operands[0]); c_text(c,", "); c_value(c,v->operands[1]);
        c_text(c,", "); c_value(c,v->operands[2]);
        c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        c_array_constructor_end(c);
        return;
    case XR_LIR_ARRAY_OP_COPY_STRING_BYTES:
        c_frame_home_store(c,home->first_owner); c_text(c,"xrt_native_string_copy_bytes((const XrtStringBacking *)");
        c_value(c,v->operands[0]); c_format(c,", UINT32_C(%" PRIu32 ")));\n",source);
        c_array_constructor_end(c);
        return;
    case XR_LIR_ARRAY_OP_DISPLAY:
        c_frame_home_store(c,home->first_owner); c_text(c,"xrt_native_array_display("); c_value(c,v->operands[0]);
        c_format(c,", %s, UINT32_C(%" PRIu32 ")));\n",kind,source);
        c_array_constructor_end(c);
        return;
    default: c_error(c,XR_LIR_C_UNSUPPORTED,"Array operation has no target receiver"); return;
    }
}

static void c_checked_managed_frame(LirC *c) {
    bool locations = c->binding_forwarding;
    c_text(c, "    { XrtManagedStatus xrl_checked_status = XRT_MANAGED_OK;\n"
        "      if (!xrl_frame) {\n"
        "        xrl_checked_status = xrt_native_managed_root_checked(&xrl_root);\n"
        "        if (xrl_checked_status == XRT_MANAGED_OK) {\n");
    if (locations) {
        c_format(c, "          xrl_checked_status = xrt_managed_frame_enter_locations(xrl_root, &xrl_frame_%" PRIu32
            ", &xrl_frame_locations);\n", c->function.id);
        c_text(c, "          if (xrl_checked_status == XRT_MANAGED_OK) {\n"
            "            xrl_frame = xrl_frame_locations.frame; xrl_payload = xrl_frame_locations.payload;\n"
            "          }\n");
    } else
        c_format(c, "          xrl_checked_status = xrt_managed_frame_enter_payload(xrl_root, &xrl_frame_%" PRIu32
            ", &xrl_frame, &xrl_payload);\n", c->function.id);
    c_text(c, "        }\n      }\n      if (xrl_checked_status == XRT_MANAGED_OK)\n");
}

static void c_checked_empty_array(LirC *c, const XrLirInstructionView *instruction) {
    const XrLirModule *module = c->request->module;
    XrLirBlockView normal, failure;
    xr_lir_block_view(module, (XrLirBlock){module,c->function.id,instruction->edges[0].target}, &normal);
    xr_lir_block_view(module, (XrLirBlock){module,c->function.id,instruction->edges[1].target}, &failure);
    XrLirArrayIntrinsic shape = {0};
    if (xr_lir_array_intrinsic_view(module, (uint32_t)instruction->bits, &shape) != XR_LIR_OK ||
        shape.operation != XR_LIR_ARRAY_OP_NEW) {
        c_error(c, XR_LIR_C_INVALID_LIR, "checked empty Array has no exact constructor");
        return;
    }
    const XrLirValueHome *home = &c->homes->values[normal.parameters[0]];
    if (!c->homes->owned_frame_needed || home->owner_count != 1 || home->first_owner >= c->homes->frame.slot_count ||
        (c->seen[c->function.id - 1] & LIR_C_FUNCTION_STRING_BINDING)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "checked empty Array has no private receiving home");
        return;
    }
    const char *kind = c_array_kind(shape.result_element);
    bool inline_element = xr_lir_inline_array_ordinal(module, shape.result_element) != 0;
    if (!kind && !inline_element) {
        c_error(c, XR_LIR_C_INVALID_LIR, "checked empty Array has no physical array family");
        return;
    }
    c_checked_managed_frame(c);
    c_text(c, "      { XrtManagedHeader *xrl_made = NULL;\n");
    if (inline_element)
        c_format(c, "        xrl_checked_status = xrt_native_array_inline_empty_checked(&xrl_value_image,"
            " UINT32_C(%" PRIu32 "), &xrl_made);\n", home->type);
    else
        c_format(c, "        xrl_checked_status = xrt_native_array_empty_checked(%s, &xrl_made);\n", kind);
    c_frame_home_store(c, home->first_owner);
    c_text(c, "xrl_made); }\n");
    c_format(c, "      if (xrl_checked_status != XRT_MANAGED_OK) { v%" PRIu32 " = (uint64_t)xrl_checked_status; goto bb%" PRIu32
        "; }\n", failure.parameters[0], instruction->edges[1].target);
   
    c_format(c, "      goto bb%" PRIu32 ";\n    }\n", instruction->edges[0].target);
}

static bool c_array_take(LirC *c, const XrLirInstructionView *v) {
    if (v->op!=XR_LIR_CELL_READ) return false;
    while (c->array_take_cursor<c->homes->event_count) {
        const XrLirHomeEvent *event=&c->homes->events[c->array_take_cursor];
        if (event->kind!=XR_LIR_OWNERSHIP_BINDING_READ || event->transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_MOVE) {
            ++c->array_take_cursor;
            continue;
        }
        if (event->block>c->block || (event->block==c->block && event->instruction>c->instruction)) break;
        ++c->array_take_cursor;
        if (event->block!=c->block || event->instruction!=c->instruction) continue;
        const XrLirHomeBinding *binding=&c->homes->bindings[v->operands[0]];
        const XrLirValueHome *result=&c->homes->values[v->result];
        if (event->source!=v->operands[0] || event->target!=v->result || event->edge!=1 ||
            !event->target_block || !c_failure_status(c) || binding->kind!=XR_LIR_HOME_BINDING_LOCAL ||
            !binding->type || result->type!=binding->type || result->owner_count!=1 ||
            result->first_owner==binding->first_owner || binding->first_owner>=c->homes->frame.slot_count ||
            result->first_owner>=c->homes->frame.slot_count) {
            c_error(c,XR_LIR_C_INVALID_LIR,"Array read-back lost its checked owner move");
            return false;
        }
        return true;
    }
    return false;
}

static void c_array_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if ((v->op >= XR_LIR_ARRAY_HOLD && v->op <= XR_LIR_ARRAY_HELD_LEN) ||
        (v->op >= XR_LIR_STRING_HOLD && v->op <= XR_LIR_STRING_HELD_LEN)) {
        c_held_instruction(c, v, source);
        return;
    }
    if (v->op == XR_LIR_CHECKED_EMPTY_ARRAY) {
        c_checked_empty_array(c, v);
        return;
    }
    if (v->op == XR_LIR_CHECKED_ARRAY_PUSH) {
        c_format(c, "    v%" PRIu32 " = xrt_native_array_update_place_checked(", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ", XRT_BACKING_ARRAY_STRING, &(XrtArrayUpdate){XRT_ARRAY_UPDATE_PUSH, 0, ");
        c_array_item(c, XR_LIR_STRING, v->operands[1]);
        c_text(c, "});\n");
        return;
    }
    if (v->op == XR_LIR_MANAGED_FAILURE) {
        if (v->bits == XR_LIR_MANAGED_STRING_RECV) {
            c_text(c, "    xrt_native_channel_send_fail(xrl_send_failure);\n");
            c_leave_pending(c, "    ");
            return;
        }
        if (v->bits == XR_LIR_MANAGED_PIPE_CALL || v->bits == XR_LIR_MANAGED_PIPE_ROOT ||
            v->bits == XR_LIR_MANAGED_PIPE_READ) {
            c_text(c, "    xrt_native_pipe_call_failure(");
            c_value(c, v->operands[0]);
            c_text(c, ");\n");
            return;
        }
        if (v->bits == XR_LIR_MANAGED_PIPE_OPEN) {
            c_text(c, "    xrt_native_pipe_open_failure(");
            c_value(c, v->operands[0]);
            c_text(c, ");\n");
            c_leave_pending(c, "    ");
            return;
        }
        if (v->bits == XR_LIR_MANAGED_NULL_UNWRAP) {
            c_format(c, "    xrt_null_unwrap(UINT32_C(%" PRIu32 "));\n", source);
            return;
        }
        if (v->bits == XR_LIR_MANAGED_DIRECT) {
            c_text(c, "    xrt_native_managed_call_failure(");
            c_value(c, v->operands[0]);
            c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
            return;
        }
        if (v->bits == XR_LIR_MANAGED_SHIFT) {
            c_text(c, "    if (");
            c_value(c, v->operands[0]);
            c_format(c, " == XRT_ARRAY_I64_SHIFT_CANCELLED) {\n        xrt_native_task_cancel_fail(UINT32_C(%" PRIu32 "));\n",
                source);
            c_leave_pending(c, "        ");
            c_text(c, "    }\n");
        }
        c_text(c, v->operand_count == 2 ? "    xrt_native_managed_failure_with_directory((XrtManagedStatus)" :
            "    xrt_native_managed_failure((XrtManagedStatus)");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 ")", source);
        if (v->operand_count == 2) {
            c_text(c, ", ");
            c_value(c, v->operands[1]);
        }
        c_text(c, ");\n");
        if (v->operand_count == 2) c_leave_pending(c, "    ");
        return;
    }
    XrLirArrayIntrinsic shape={0};
    if (c_array_intrinsic(c,v,&shape)) { c_array_call(c,v,&shape,source); return; }
    bool binding_copy=v->op==XR_LIR_CELL_NEW || v->op==XR_LIR_CELL_WRITE || v->op==XR_LIR_ARRAY_REF_WRITE;
    if (binding_copy && c->homes->values[v->operands[v->operand_count-1]].parameter) {
        c_collection_binding_stage_copy(c,v->op==XR_LIR_CELL_NEW ? v->result : v->operands[0],
            v->operands[v->operand_count-1],source); return;
    }
    /* The landing formal is already where its chain lives. */
    if (v->op==XR_LIR_PARAMETER_ADOPT && c_landing(c,v->result)) return;
    if (v->op == XR_LIR_ARRAY_DROP && c->homes->values[v->operands[0]].module_array_slot) return;
    bool forwarded_drop=(v->op==XR_LIR_ARRAY_DROP || v->op==XR_LIR_ARRAY_CELL_DROP) && c_binding_forward_drop(c,v);
    if (!forwarded_drop && v->op!=XR_LIR_ARRAY_BORROW) c_values_ensure(c,source);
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
    } else if (v->op==XR_LIR_PARAMETER_ADOPT) {
        c_text(c,"    { XrtManagedHeader *owner = "); c_value(c,v->operands[0]); c_array_adopt_end(c,v->result,source);
    } else if (v->op==XR_LIR_ARRAY_DROP || v->op==XR_LIR_ARRAY_CELL_DROP) {
        size_t slot=v->op==XR_LIR_ARRAY_DROP ? c->homes->values[v->operands[0]].first_owner : c->homes->bindings[v->operands[0]].first_owner;
        c_frame_owner_clear(c,"    ",slot);
    } else {
        bool read=v->op==XR_LIR_CELL_READ || v->op==XR_LIR_ARRAY_REF_READ;
        const XrLirValueHome *home=&c->homes->values[read ? v->result : v->operands[v->operand_count-1]];
        if (!read && !home->owner_count) { c_error(c,XR_LIR_C_UNSUPPORTED,"Array assignment requires its final owned source home"); return; }
        bool take=c_array_take(c,v);
        bool forwarded_copy=!take && c_binding_forward_begin(c,v);
        c_text(c,take ? "    { XrtManagedStatus status=xrt_place_move_replace(" :
            "    { XrtManagedStatus status=xrt_place_copy_replace(");
        if (read) c_format(c,"(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE}",home->first_owner);
        else c_value(c,v->op==XR_LIR_CELL_NEW ? v->result : v->operands[0]);
        c_text(c,", ");
        if (read) c_value(c,v->operands[0]);
        else c_format(c,"(XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NONNULL}",home->first_owner);
        c_text(c,", NULL);\n");
        c_binding_require(c, source);
        c_text(c,"    }\n");
        if (forwarded_copy) c_text(c,"    }\n");
    }
    if (forwarded_drop) c_text(c,"    }\n");
}
