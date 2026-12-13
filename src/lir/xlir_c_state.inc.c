/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_state.inc.c - Typed module storage under the native execution owner
 *
 * KEY CONCEPT:
 *   Cache immutable reference metadata at its producer. Readiness is tested
 *   only at the actual read or write, inside its original control-flow path.
 */
static bool c_state_point(const XrLirInstructionView *v) {
    return (v->op >= XR_LIR_MODULE_BEGIN && v->op <= XR_LIR_STATE_WRITE) ||
        v->op == XR_LIR_STATE_GROUP_INITIALIZE;
}

#include "xlir_c_value_image.inc.c"
static void c_state_layout(LirC *c) {
    const XrtModuleLayoutSpec *layout = xr_lir_state_projection_view(c->state_projection);
    if (!layout) {
        c_error(c, XR_LIR_C_INVALID_LIR, "module State lost its common receiving projection"); return;
    }
    c_value_image(c, layout->values);
    if (layout->module_count) c_text(c, "static const XrtModuleSpec xrl_state_modules[] = {\n");
    for (uint32_t i = 0; i < layout->module_count && c_request_poll(c); ++i)
        c_format(c, "    {UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")},\n",
            layout->modules[i].first_dependency, layout->modules[i].dependency_count);
    if (layout->module_count) c_text(c, "};\n");
    if (layout->dependency_count) c_text(c, "static const uint32_t xrl_state_dependencies[] = {\n");
    for (uint32_t i = 0; i < layout->dependency_count && c_request_poll(c); ++i)
        c_format(c, "    UINT32_C(%" PRIu32 "),\n", layout->dependencies[i]);
    if (layout->dependency_count) c_text(c, "};\n");
    if (layout->slot_count) c_text(c, "static const XrtModuleSlotSpec xrl_state_slots[] = {\n");
    for (uint32_t i = 0; i < layout->slot_count && c_request_poll(c); ++i) {
        XrtModuleSlotSpec slot = layout->slots[i];
        c_format(c, "    {UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "),\n",
            slot.module, slot.type, slot.flags);
        c_format(c, "     UINT64_C(%" PRIu64 "), UINT64_C(%" PRIu64 "), UINT64_C(%" PRIu64 ")},\n",
            (uint64_t)slot.offset, (uint64_t)slot.size, (uint64_t)slot.alignment);
    }
    if (layout->slot_count) c_text(c, "};\n");
    c_text(c, "static const XrtModuleLayoutSpec xrl_state_spec = {\n    &xrl_value_image,\n");
    c_format(c, "    %s, UINT32_C(%" PRIu32 "), %s, UINT32_C(%" PRIu32 "),\n",
        layout->module_count ? "xrl_state_modules" : "NULL", layout->module_count,
        layout->dependency_count ? "xrl_state_dependencies" : "NULL", layout->dependency_count);
    c_format(c, "    %s, UINT32_C(%" PRIu32 "), UINT64_C(%" PRIu64 "), UINT64_C(%" PRIu64 ")\n};\n\n",
        layout->slot_count ? "xrl_state_slots" : "NULL", layout->slot_count,
        (uint64_t)layout->payload_size, (uint64_t)layout->payload_alignment);
}

/* A State operation with a failure edge writes its status and jumps past
 * the rest of the operation on a failure; elsewhere a failure leaves. */
static void c_state_require(LirC *c) {
    if (c->state_status) c_format(c, "    if ((v%" PRIu32 " = xrt_module_status(", c->state_status);
    else c_text(c, "    if (xrt_module_status(");
}
static void c_state_require_end(LirC *c, uint32_t source) {
    if (!c->state_status) {
        c_format(c, ", UINT32_C(%" PRIu32 "))) {\n", source);
        c_leave_pending(c, "        ");
        c_text(c, "    }\n");
        return;
    }
    c->state_jumped = true;
    c_format(c, ", UINT32_C(%" PRIu32 ")))) goto xrl_state_failed%" PRIu32 ";\n", source, c->state_status);
}
/* Reports a State member read before its initializer ran. */
static void c_state_uninitialized(LirC *c, uint32_t source) {
    if (!c->state_status) {
        c_format(c, "        { (void)xrt_fail_typed(xrt_exec_current(), UINT32_C(%u), UINT32_C(%" PRIu32 "));\n",
            (unsigned)XR_ERR_MOD_UNINITIALIZED, source);
        c_leave_pending(c, "          ");
        c_text(c, "        }\n");
        return;
    }
    c->state_jumped = true;
    c_format(c, "        { v%" PRIu32 " = (uint8_t)xrt_fail_typed(xrt_exec_current(), UINT32_C(%u), UINT32_C(%"
        PRIu32 ")); goto xrl_state_failed%" PRIu32 "; }\n", c->state_status, (unsigned)XR_ERR_MOD_UNINITIALIZED,
        source, c->state_status);
}

static void c_state_check_value(LirC *, uint32_t, uint32_t);
static void c_state_place_borrow(LirC *c, uint32_t value, uint32_t state_ref, uint32_t source) {
    c_state_check_value(c, state_ref, source);
    c_text(c, "    { XrtManagedStatus status = xrt_module_external_owner("); c_value(c, state_ref);
    c_format(c, ", 0, &xrl_array_binding%" PRIu32 ");\n", value);
    c_binding_require(c, source); c_text(c, "    }\n");
    c_format(c, "    v%" PRIu32 " = (XrtPlace){.external=&xrl_array_binding%" PRIu32
        ", .nulls=XRT_PLACE_NONNULL};\n", value, value);
}

static void c_state_reference_cache(LirC *c, uint32_t value, uint32_t source) {
    c_state_require(c);
    c_format(c, "xrt_module_reference_access(v%" PRIu32 ", &xrl_access%" PRIu32 ")", value, value);
    c_state_require_end(c, source);
}

static void c_state_check_access(LirC *c, uint32_t reference, uint32_t source) {
    c_format(c, "    if (!xrt_module_reference_ready(xrl_access%" PRIu32 ".reference))\n", reference);
    c_state_uninitialized(c, source);
}
/* Collection, String and slice operations borrow a State member in place. An
 * initializer can reach a later member through a call, so these report the
 * same panic as a read. */
static void c_state_check_value(LirC *c, uint32_t reference, uint32_t source) {
    c_text(c, "    if (!xrt_module_reference_ready("); c_value(c, reference); c_text(c, "))\n");
    c_state_uninitialized(c, source);
}

/* Lazy cache admission preserves the first evaluated reference and read,
 * including diagnostics, across zero-trip loops and conditional paths. */
static bool c_state_stable_reference(LirC *c, uint32_t value) {
    if (c_task_step(c, c->function.id)) return false;
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    const XrLirInstructionView *v = xr_lir_internal_value_definition(f, value);
    XrLirStateReference shape;
    if (!v || v->op != XR_LIR_STATE_REFERENCE ||
        xr_lir_state_reference_view(c->request->module,
            (XrLirValue){c->request->module, c->function.id, value}, &shape) != XR_LIR_OK ||
        shape.mutable || shape.payload != XR_LIR_ARRAY) return false;
    const XrLirValueData *state = &f->values[v->operands[0] - 1];
    return state->parameter && !state->block;
}

static void c_state_access(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    uint32_t reference = v->operands[0];
    XrLirStateReference shape = {0};
    if (xr_lir_state_reference_view(c->request->module,
        (XrLirValue){c->request->module, c->function.id, reference}, &shape) != XR_LIR_OK) {
        c_error(c, XR_LIR_C_INVALID_LIR, "module reference lost its owned shape");
        return;
    }
    if (v->op == XR_LIR_STATE_WRITE && !shape.mutable) {
        c_error(c, XR_LIR_C_INVALID_LIR, "module reference is immutable"); return;
    }
    if (v->op == XR_LIR_STATE_READ && c->homes && c->homes->values[v->result].module_array_slot) {
        c_format(c, "    if (v%" PRIu32 " == NULL) {\n", v->result);
        c_state_check_access(c, reference, source);
        c_format(c, "    memcpy(&v%" PRIu32 ", xrl_access%" PRIu32 ".payload, sizeof(v%" PRIu32 "));\n    }\n",
            v->result, reference, v->result);
        return;
    }
    c_state_check_access(c, reference, source);
    if (v->op == XR_LIR_STATE_READ) {
        if (shape.payload == XR_LIR_UNIT) return;
        if (shape.payload >= XR_LIR_TYPE_COUNT &&
            (xr_lir_inline_aggregate_type(c->request->module, shape.payload) ||
             xr_lir_state_owned_sum(c->request->module, shape.payload) ||
             xr_lir_json_scalar_type(c->request->module, shape.payload) || c_callable_type(c,shape.payload,NULL) ||
             xr_lir_class_payload(c->request->module, shape.payload, NULL))) {
            const XrLirValueHome *home = c->homes ? &c->homes->values[v->result] : NULL;
            if (home && home->value_home) {
                c_values_ensure(c,source);
                c_value_drop_home(c,home->type,"xrl_payload",home->offset);
                c_state_require(c); c_text(c,"xrt_module_copy(");
                c_value(c,reference);
                c_format(c,", (unsigned char *)xrl_payload + %zu)",home->offset);
                c_state_require_end(c,source);
                return;
            }
            bool owned = home && home->owner_count;
            /* Frame acquisition can call a provider that changes State. Take
             * the checked borrow only after that allocation has completed. */
            if (owned) c_values_ensure(c, source);
            c_text(c, "    { const void *borrowed = NULL;\n"); c_state_require(c); c_text(c, "xrt_module_borrow(");
            c_value(c, reference); c_text(c, ", &borrowed)"); c_state_require_end(c, source);
            if (owned) {
                c_values_replace_begin(c, v->result, source); c_text(c, "borrowed"); c_values_replace_end(c, source);
            } else c_format(c, "    memcpy(&v%" PRIu32 ", borrowed, sizeof(v%" PRIu32 "));\n", v->result, v->result);
            c_text(c, "    }\n");
        } else if (c_managed_leaf(shape.payload) || xr_lir_json_map_element(c->request->module,shape.payload)) {
            c_values_ensure(c, source);
            c_text(c, "    { XrtExternalOwner binding;\n"); c_state_require(c); c_text(c, "xrt_module_external_owner(");
            c_value(c, reference); c_text(c, ", 0, &binding)"); c_state_require_end(c, source);
            c_state_require(c);
            c_format(c, "xrt_place_copy_replace((XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NULLABLE},\n",
                c->homes->values[v->result].first_owner);
            c_text(c, "        (XrtPlace){.external=&binding, .nulls=XRT_PLACE_NONNULL}, NULL)");
            c_state_require_end(c, source); c_text(c, "    }\n");
        } else {
            c_format(c, "    memcpy(&v%" PRIu32 ", xrl_access%" PRIu32 ".payload, sizeof(v%" PRIu32 "));\n",
                v->result, reference, v->result);
        }
    } else if ((shape.payload == XR_LIR_MAP_STRING_I64 || shape.payload == XR_LIR_SET_I64) &&
        c->homes->values[v->operands[1]].parameter) {
        c_collection_binding_copy(c,reference,v->operands[1],source);
    } else if (c_managed_leaf(shape.payload) || shape.payload == XR_LIR_UNIT || shape.payload >= XR_LIR_TYPE_COUNT) {
        c_state_require(c); c_text(c, "xrt_module_replace("); c_value(c, reference); c_text(c, ", ");
        if (shape.payload == XR_LIR_UNIT) c_text(c, "NULL");
        else { c_text(c, "&"); c_value(c, v->operands[1]); }
        c_text(c, ")"); c_state_require_end(c, source);
    } else {
        c_format(c, "    *(%s *)xrl_access%" PRIu32 ".payload = ", c_type(c, shape.payload), reference);
        c_value(c, v->operands[1]); c_text(c, ";\n");
    }
}

static void c_state_operation(LirC *c, const XrLirInstructionView *v, uint32_t source, uint32_t group);
static void c_state_begin(LirC *c, uint32_t status) {
    XR_CHECK(!c->state_jumped, "a previous State jump reached its failure transfer");
    c->state_status = status;
    if (status) c_format(c, "    v%" PRIu32 " = 0;\n", status);
}
static void c_state_end(LirC *c) {
    c->state_status = 0;
}
/* A State operation with a failure edge (see xr_lir_internal_status_point)
 * writes its status: zero, or the failure it records before it jumps past
 * the rest of the operation. A scope's member reports to its group. */
static void c_state_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    uint32_t group = c_current_group(c);
    c_state_begin(c, group || !xr_lir_internal_status_point(v->op) ? 0 : c_failure_status(c));
    c_state_operation(c, v, source, group);
    c_state_end(c);
}
static void c_state_operation(LirC *c, const XrLirInstructionView *v, uint32_t source, uint32_t group) {
    if (group && v->op == XR_LIR_STATE_REFERENCE) {
        c_format(c,"    if (!xrt_native_scope_status(v%u, xrt_module_access(",group);
        c_value(c,v->operands[0]);
        c_format(c,", %u, &xrl_access%u), %u)) goto xrl_scope_abort%u;\n"
            "    v%u = xrl_access%u.reference;\n",(uint32_t)v->bits,v->result,source,group,v->result,v->result);
        return;
    }
    if (group && v->op == XR_LIR_STATE_READ && xr_lir_channel_endpoint(v->type)) {
        uint32_t ref = v->operands[0];
        c_format(c,"    { XrtExternalOwner binding; XrtModuleStatus status = XRT_MANAGED_UNINITIALIZED;\n"
            "      if (xrt_module_reference_ready(xrl_access%u.reference))\n"
            "          status = xrt_module_external_owner(v%u, 0, &binding);\n",ref,ref);
        c_format(c,"      if (status == XRT_MANAGED_OK) status = xrt_place_copy_replace("
            "(XrtPlace){.frame=xrl_frame,.slot=%zu,.nulls=XRT_PLACE_NULLABLE},"
            "(XrtPlace){.external=&binding,.nulls=XRT_PLACE_NONNULL}, NULL);\n", c->homes->values[v->result].first_owner);
        c_format(c,"      if (!xrt_native_scope_status(v%u, status, %u)) goto xrl_scope_abort%u; }\n",
            group,source,group);
        return;
    }
    if (v->op == XR_LIR_STATE_GROUP_INITIALIZE) {
        XrLirType type = c_value_type(c, v->operands[1]);
        uint32_t count = c->constructed_types[type - XR_LIR_TYPE_COUNT].shape.count;
        bool pair = xr_lir_state_channel_pair(c->request->module, type);
        c_state_require(c);
        c_text(c, pair ? "xrt_module_initialize_channel_pair(" : "xrt_module_initialize_scalar_group(");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu64 ")", v->bits);
        if (!pair) c_format(c, ", UINT32_C(%" PRIu32 ")", count);
        c_text(c, ", &");
        c_value(c, v->operands[1]);
        c_text(c, ", sizeof(");
        c_value(c, v->operands[1]);
        c_text(c, "))");
        c_state_require_end(c, source);
        return;
    }
    if (v->op == XR_LIR_STATE_READ || v->op == XR_LIR_STATE_WRITE) {
        c_state_access(c, v, source);
        return;
    }
    if (v->op == XR_LIR_STATE_REFERENCE) {
        if (c_state_stable_reference(c, v->result))
            c_format(c, "    if (xrl_access%" PRIu32 ".reference == NULL)\n", v->result);
        c_state_require(c); c_text(c, "xrt_module_access(");
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu64 "), &xrl_access%" PRIu32 ")", v->bits, v->result);
        c_state_require_end(c, source);
        c_format(c, "    v%" PRIu32 " = xrl_access%" PRIu32 ".reference;\n", v->result, v->result);
        return;
    }
    const char *operation = NULL;
    switch (v->op) {
    case XR_LIR_MODULE_BEGIN: operation = "xrt_module_begin"; break;
    case XR_LIR_MODULE_READY: operation = "xrt_module_ready"; break;
    case XR_LIR_STATE_CONSTRUCT: operation = "xrt_module_construct"; break;
    case XR_LIR_STATE_PUBLISH: operation = "xrt_module_publish"; break;
    case XR_LIR_STATE_INITIALIZE: operation = "xrt_module_initialize"; break;
    default: c_error(c, XR_LIR_C_INVALID_LIR, "invalid module state operation"); return;
    }
    if (v->op == XR_LIR_STATE_CONSTRUCT || v->op == XR_LIR_STATE_REFERENCE)
        c_format(c, "    v%" PRIu32 " = NULL;\n", v->result);
    c_state_require(c); c_format(c, "%s(", operation);
    c_value(c, v->operands[0]);
    if (v->op != XR_LIR_STATE_PUBLISH) c_format(c, ", UINT32_C(%" PRIu64 ")", v->bits);
    if (v->op == XR_LIR_STATE_CONSTRUCT || v->op == XR_LIR_STATE_INITIALIZE) {
        c_text(c, ", ");
        if (v->operand_count == 1) c_text(c, "NULL");
        else { c_text(c, "&"); c_value(c, v->operands[1]); }
    }
    if (v->op == XR_LIR_STATE_CONSTRUCT || v->op == XR_LIR_STATE_REFERENCE)
        c_format(c, ", &v%" PRIu32, v->result);
    c_text(c, ")");
    c_state_require_end(c, source);
    if (v->op == XR_LIR_STATE_CONSTRUCT || v->op == XR_LIR_STATE_REFERENCE)
        c_state_reference_cache(c, v->result, source);
}

static void c_state_root(LirC *c, XrLirType result) {
    const char *type = c_type(c, result);
    c_text(c, "static void xrl_invoke(void *context, XrtModuleState *state) {\n");
    c_root_unpin(c);
    if (result == XR_LIR_UNIT) c_text(c, "    (void)context;\n    ");
    else c_format(c, "    %s xrl_result = ", type);
    c_function_name(c, c->request->entry.id); c_text(c, "(state);\n");
    if (result != XR_LIR_UNIT)
        c_format(c, "    if (xrt_exec_current()->status == XRT_STATUS_OK) *(%s *)context = xrl_result;\n", type);
    c_text(c, "}\n\n");
    c_format(c, "%s xray_lir_entry(void) {\n", type);
    if (result != XR_LIR_UNIT) c_format(c, "    %s result = {0};\n", type);
    c_format(c, "    %s(&xrt_standalone_source_map, xrl_invoke, %s, &xrl_state_spec, %s, %s);\n",
        c->host_text_result ? "xrt_run_standalone_state_receiving_temp" : "xrt_run_standalone_state",
        result == XR_LIR_UNIT ? "NULL" : "&result", c_execution_flags(c), c_task_runtime(c));
    if (result != XR_LIR_UNIT) c_text(c, "    return result;\n");
    c_text(c, "}\n\n");
}

static void c_test_session_root(LirC *c, XrLirFunction function, uint32_t index) {
    XrLirFunctionView view;
    xr_lir_function_view(c->request->module, function, &view);
    c_format(c, "static void xrl_test_root_%" PRIu32 "(void *context, XrtModuleState *state) {\n", index);
    c_text(c, "    (void)context;\n");
    if (!view.parameter_count) c_text(c, "    (void)state;\n");
    c_text(c, "    ");
    c_function_name(c, function.id);
    c_text(c, view.parameter_count ? "(state);\n}\n\n" : "();\n}\n\n");
}

static void c_test_session_roots(LirC *c) {
    c_test_session_root(c, c->request->entry, 0);
    for (uint32_t i = 0; i < c->test_action_count && c_request_poll(c); ++i)
        c_test_session_root(c, c->test_actions[i], i + 1);
    c_text(c, "static const XrtSynchronousStateRoot xrl_test_actions[] = {\n");
    for (uint32_t i = 0; i < c->test_action_count && c_request_poll(c); ++i)
        c_format(c, "    xrl_test_root_%" PRIu32 ",\n", i + 1);
    c_text(c, "};\n\n");
    if (c->test_deadlines.count) {
        c_format(c, "static const XrtNativeTestDeadline xrl_test_deadlines[%" PRIu32 "] = {\n",
            c->test_action_count);
        for (uint32_t i = 0; i < c->test_action_count && c_request_poll(c); ++i) {
            uint32_t milliseconds = 0;
            for (uint32_t d = 0; d < c->test_deadlines.count; ++d)
                if (c->test_deadlines.items[d].action == i + 1)
                    milliseconds = c->test_deadlines.items[d].milliseconds;
            if (milliseconds)
                c_format(c, "    {xrl_test_root_%" PRIu32 ", UINT32_C(%" PRIu32 ")},\n", i + 1, milliseconds);
            else
                c_text(c, "    {NULL, 0},\n");
        }
        c_text(c, "};\n");
    }
    c_format(c, "const XrtNativeTestFile xrl_test_file = {\n"
        "    &xrt_standalone_source_map, %s, xrl_test_root_0, xrl_test_actions, %" PRIu32 ", %s, %s\n};\n",
        c->state ? "&xrl_state_spec" : "NULL", c->test_action_count, c_execution_flags(c),
        c->test_deadlines.count ? "xrl_test_deadlines" : "NULL");
}
