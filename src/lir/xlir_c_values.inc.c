/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_values.inc.c - Receiving plans for ordinary typed C workers
 *
 * KEY CONCEPT:
 *   Compiler resources own temporary physical descriptions. Emitted functions
 *   own values only through the execution's stable Root storage.
 */
static void c_value_allocation_status(LirC *c, XrCompileResourceStatus status) {
    XrCompileResourceStatus expected = XR_COMPILE_RESOURCE_OK;
    if (status != XR_COMPILE_RESOURCE_OK)
        (void)atomic_compare_exchange_strong_explicit(&c->value_allocation_failure, &expected,
            status, memory_order_relaxed, memory_order_relaxed);
}
static void *c_value_allocate(void *context, size_t bytes) {
    LirC *c = context; void *memory = NULL;
    c_value_allocation_status(c, xr_compile_resources_alloc(c->request->resources, bytes, &memory));
    return memory;
}
static void c_value_free(void *context, void *memory, size_t bytes) {
    (void)context; (void)bytes; xr_compile_resources_free(memory);
}
static bool c_value_resources_retain(void *context) {
    LirC *c = context;
    XrCompileResourceStatus status = xr_compile_resources_retain(c->request->resources);
    c_value_allocation_status(c, status);
    return status == XR_COMPILE_RESOURCE_OK;
}
static void c_value_resources_drop(void *context) {
    LirC *c = context; xr_compile_resources_release(c->request->resources);
}
static bool c_value_layout_status(LirC *c, XrLirValueLayoutStatus status) {
    if (!c_resource(c, atomic_load_explicit(&c->value_allocation_failure, memory_order_relaxed))) return false;
    if (status == XR_LIR_VALUE_LAYOUT_OK) return true;
    XrLirCStatus result = status == XR_LIR_VALUE_LAYOUT_OOM ? XR_LIR_C_OUT_OF_MEMORY :
        status == XR_LIR_VALUE_LAYOUT_OVERFLOW ? XR_LIR_C_OVERFLOW :
        status == XR_LIR_VALUE_LAYOUT_LIMIT ? XR_LIR_C_MEMORY_LIMIT :
        status == XR_LIR_VALUE_LAYOUT_UNSUPPORTED ? XR_LIR_C_UNSUPPORTED : XR_LIR_C_INVALID_LIR;
    c_error(c, result, "C value has no receiving physical projection");
    return false;
}
static void c_values_destroy(LirC *c) {
    if (c->value_homes) {
        uint32_t count = xr_lir_function_count(c->request->module);
        for (uint32_t f = 0; f < count; ++f) xr_lir_value_homes_destroy(c->value_homes[f]);
    }
    xr_compile_resources_free(c->value_homes);
    if (c->value_types) {
        xr_compile_resources_free(c->value_types->rows);
        xr_compile_resources_free(c->value_types->index);
        xr_compile_resources_free(c->value_types);
    }
    xr_lir_ownership_plan_destroy(c->ownership);
    xr_lir_state_projection_destroy(c->state_projection);
    xr_lir_value_image_destroy(c->value_image);
    xr_lir_value_layouts_destroy(c->value_layouts);
    xrt_billing_owner_drop(c->value_billing);
}
static bool c_value_mark(LirC *c, uint8_t *needed, size_t count, XrLirType type) {
    if (!type || type >= count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "C value has an invalid physical type identity");
        return false;
    }
    /* Arrays are keyed by their admitted element shape in the separate family
     * bitmap; the bare Array tag cannot name a receiving value layout. */
    if (type==XR_LIR_SET_I64_CELL || type==XR_LIR_SET_I64_REF) type=XR_LIR_SET_I64;
    XrLirType map = xr_lir_local_map_binding_payload(c->request->module, type);
    if (map) type = map;
    XrLirType class = xr_lir_class_ref_payload(c->request->module, type);
    if (class) type = class;
    /* A channel endpoint needs its own row: a stream's receiver arrives
     * without the Channel pair whose layout would otherwise bring it in. */
    if ((type >= XR_LIR_UNIT && type <= XR_LIR_F64) || type == XR_LIR_RUNE || type==XR_LIR_STRING || xr_lir_atomic_handle(type) ||
        xr_lir_iterator_handle(type) || xr_lir_channel_endpoint(type) || xr_lir_map_element(type) ||
        xr_lir_failure_snapshot(type) || type==XR_LIR_SET_I64 || type >= XR_LIR_TYPE_COUNT)
        needed[type] = 1;
    return true;
}
static void c_values_array_mark(const XrLirModule *module, uint8_t *needed, size_t types, XrLirType element) {
    uint32_t family = xr_lir_array_layout_family(module, element);
    XR_CHECK(family != UINT32_MAX, "a completed Array has a common layout row");
    needed[types + family] = 1;
}
static void c_values_prepare(LirC *c) {
    if (!c_request_poll(c)) return;
    const XrLirModule *module = c->request->module;
    size_t type_count = (size_t)XR_LIR_TYPE_COUNT + c->constructed_count;
    size_t function_count = xr_lir_function_count(module);
    void *flags = NULL, *memory = NULL;
    size_t arrays = (size_t)XR_LIR_ARRAY_FAMILY_COUNT + module->inline_array_count;
    if (type_count > SIZE_MAX - arrays || function_count > SIZE_MAX - type_count - arrays) {
        c_error(c,XR_LIR_C_OVERFLOW,"C value root inventory overflows"); return;
    }
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, type_count + arrays + function_count, 1, &flags))) return;
    uint8_t *needed = flags; bool projected = c->atomics || c->state || c->arrays || c->maps || c->sets;
    uint8_t *environments = needed + type_count + arrays;
    for (uint32_t slot = 0; slot < c->state_layout.slot_count && c_request_poll(c); ++slot) {
        XrLirType payload = c->state_layout.slots[slot].payload;
        if (payload == XR_LIR_I64_CELL) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"callable State requires owned code and environment transport"); break;
        }
        if (payload == XR_LIR_ARRAY) c_values_array_mark(module,needed,type_count,c->state_layout.slots[slot].array_element);
        if (!c_scalar(c, payload) || !c_value_mark(c, needed, type_count, payload)) break;
    }
    for (uint32_t i = 0; i < c->closure_count && c_request_poll(c); ++i) {
        XrLirFunction function = {module, c->closure[i]}; XrLirFunctionView view;
        xr_lir_function_view(module, function, &view);
        XrLirCallableFunctionFacts callables = {0};
        if (module->callable_facts && xr_lir_callable_facts_function(module->callable_facts,function.id,&callables) != XR_LIR_OK) {
            c_error(c,XR_LIR_C_INVALID_LIR,"C value roots lost final callable facts"); break;
        }
        for (uint32_t v = 0; callables.values && v < callables.value_count && c_request_poll(c); ++v) {
            const XrLirCallableValueFact *fact = &callables.values[v + 1];
            if (fact->operation != XR_LIR_FUNCTION_REF || fact->transport != XR_LIR_CALLABLE_TRANSPORT_OWNED) continue;
            if (!fact->known_target || fact->known_target > function_count) {
                c_error(c,XR_LIR_C_INVALID_LIR,"owning callable has no exact environment target"); break;
            }
            environments[fact->known_target - 1] = 1;
        }
        if (c->callable_used && c->callable_used[function.id - 1]) {
            XrLirClosureTarget target = {0};
            XR_CHECK(xr_lir_closure_target_view(module,function,&target) == XR_LIR_OK && target.callable,
                "an admitted callable entry keeps its exact target signature");
            projected = true;
            if (!c_value_mark(c,needed,type_count,target.callable)) break;
        }
        projected |= c_managed_leaf(view.result) || view.result >= XR_LIR_TYPE_COUNT;
        if (!c_value_mark(c, needed, type_count, view.result)) break;
        for (uint32_t p = 0; p < view.parameter_count && c_request_poll(c); ++p) {
            projected |= c_managed_leaf(view.parameter_types[p]) || view.parameter_types[p] >= XR_LIR_TYPE_COUNT;
            if (!c_value_mark(c, needed, type_count, view.parameter_types[p])) break;
        }
        for (uint32_t v = 1; v <= view.value_count && c_request_poll(c); ++v) {
            XrLirType type = 0; xr_lir_value_type(module, (XrLirValue){module, function.id, v}, &type);
            if (xr_lir_string_binding(module, (XrLirValue){module, function.id, v})) {
                needed[XR_LIR_STRING] = 1; projected = true;
                c->seen[function.id - 1] |= LIR_C_FUNCTION_STRING_BINDING;
            }
            if (type==XR_LIR_ARRAY || type==XR_LIR_ARRAY_CELL || type==XR_LIR_ARRAY_REF) {
                XrLirArrayShape shape={0};
                if (xr_lir_array_shape_view(module,(XrLirValue){module,function.id,v},&shape)!=XR_LIR_OK) {
                    c_error(c,XR_LIR_C_INVALID_LIR,"Array root lost its admitted element shape"); break;
                }
                c_values_array_mark(module,needed,type_count,shape.element);
            }
            projected |= c_managed_leaf(type) || type >= XR_LIR_TYPE_COUNT;
            if (!c_value_mark(c, needed, type_count, type)) break;
        }
    }
    if (!projected || c->status != XR_LIR_C_OK) { xr_compile_resources_free(flags); return; }
    /* Ownership events cover the complete immutable final module, so its exact
     * Record/Nullable facts include definitions outside the selected closure. */
    bool class_values = false;
    for (uint32_t i = 0; i < c->constructed_count; ++i) {
        XrLirTypeKind kind = c->constructed_types[i].shape.kind;
        if (kind == XR_LIR_TYPE_RECORD || kind == XR_LIR_TYPE_TUPLE || kind == XR_LIR_TYPE_NULLABLE ||
            kind == XR_LIR_TYPE_CLASS) needed[XR_LIR_TYPE_COUNT + i] = 1;
        class_values |= kind == XR_LIR_TYPE_CLASS;
    }
    size_t count = 0;
    for (size_t t = 1; t < type_count + arrays; ++t) count += needed[t] != 0;
    for (size_t f = 0; f < function_count; ++f) count += environments[f] != 0;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(XrLirValueLayoutKey), &memory))) {
        xr_compile_resources_free(flags); return;
    }
    XrLirValueLayoutKey *roots = memory; size_t next = 0;
    for (size_t t = 1; t < type_count + XR_LIR_ARRAY_FAMILY_COUNT; ++t)
        if (needed[t]) roots[next++] = t < type_count ? (XrLirValueLayoutKey){(XrLirType)t, 0, 0} :
            (XrLirValueLayoutKey){XR_LIR_ARRAY, xr_lir_internal_array_element_at((uint32_t)(t-type_count)), 0};
    for (uint32_t t = 0; module->inline_array_count && t < module->type_count; ++t) {
        uint32_t ordinal = module->types[t].inline_array_ordinal;
        if (ordinal && needed[type_count + XR_LIR_ARRAY_FAMILY_COUNT + ordinal - 1])
            roots[next++] = (XrLirValueLayoutKey){XR_LIR_ARRAY, XR_LIR_TYPE_COUNT + t, 0};
    }
    bool environment_values = c->cells;
    for (uint32_t f = 0; f < function_count; ++f) if (environments[f]) {
        XrLirClosureTarget target = {0};
        if (xr_lir_closure_target_view(module,(XrLirFunction){module,f + 1},&target) != XR_LIR_OK) {
            c_error(c,XR_LIR_C_INVALID_LIR,"environment root lost its exact signature"); break;
        }
        roots[next++] = (XrLirValueLayoutKey){target.callable,0,f + 1}; environment_values = true;
    }
    XrtManagedAllocator provider = {c, c_value_allocate, c_value_free, {c, c_value_resources_retain, c_value_resources_drop}};
    XrtManagedStatus created = xrt_billing_owner_new(&provider, SIZE_MAX, &c->value_billing);
    (void)c_resource(c, atomic_load_explicit(&c->value_allocation_failure, memory_order_relaxed));
    if (created != XRT_MANAGED_OK) c_error(c, XR_LIR_C_OUT_OF_MEMORY, "C receiving metadata allocation failed");
    if (c_request_poll(c)) c_value_layout_status(c, xr_lir_value_layouts_create(module, roots, count, c->value_billing, &c->value_layouts));
    xr_compile_resources_free(roots); xr_compile_resources_free(flags);
    if (!c_request_poll(c)) return;
    memory = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, 1, sizeof(*c->value_types), &memory))) return;
    c->value_types = memory; c_value_types_prepare(c, c->value_layouts, c->value_types);

    bool dynamic_values = false, typed_maps = false;
    for (size_t i = 0; c->value_types->rows && i < c->value_types->count && c_request_poll(c); ++i) {
        XrtValuePlanSpec spec = c->value_types->rows[i].spec;
        dynamic_values |= spec.dynamic_owners;
        typed_maps |= spec.kind == XRT_VALUE_MAP_STRING_JSON_SCALAR || spec.kind == XRT_VALUE_MAP_STRING_RECORD;
    }
    if ((c->state || environment_values || module->inline_array_count || c->tuple_displays || c->json_displays || class_values ||
        c->error_metadata || dynamic_values || typed_maps) && c_request_poll(c)) {
        c_value_layout_status(c, xr_lir_value_image_create(c->value_layouts, c->value_billing, &c->value_image));
        if (c->state && c_request_poll(c)) c_value_layout_status(c, xr_lir_state_projection_create(module, c->value_layouts,
            xr_lir_value_image_view(c->value_image), c->value_billing, &c->state_projection));
    }
    const XrLirOwnershipTypeFact *facts = NULL; uint32_t fact_count = 0;
    if (!c_request_poll(c) || !c_value_layout_status(c, xr_lir_value_layouts_ownership(c->value_layouts, &facts, &fact_count))) return;
    XrLirDiagnostic invalid = {0};
    XrLirStatus status = xr_lir_internal_ownership_collect(&(XrLirOwnershipRequest){module, facts, fact_count},
        NULL, 0, &c->ownership, &invalid);
    if (status != XR_LIR_OK) {
        c->function.id = invalid.function; c->block = invalid.block; c->instruction = invalid.instruction; c->source = invalid.source;
        c_error(c, status == XR_LIR_OUT_OF_MEMORY ? XR_LIR_C_OUT_OF_MEMORY : XR_LIR_C_INVALID_LIR, invalid.message);
        return;
    }
    memory = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, xr_lir_function_count(module),
        sizeof(*c->value_homes), &memory))) return;
    c->value_homes = memory;
    for (uint32_t i = 0; i < c->closure_count && c_request_poll(c); ++i) {
        XrLirFunction function = {module, c->closure[i]}; XrLirFunctionView view;
        xr_lir_function_view(module, function, &view);
        if (view.kind != XR_LIR_FUNCTION_DEFINITION) continue;
        c_value_layout_status(c, xr_lir_value_homes_create(&(XrLirValueHomesRequest){module, function,
            c->value_layouts, c->ownership}, &c->value_homes[function.id - 1]));
    }
    for (size_t i = 0; i < c->value_types->count && c_request_poll(c); ++i) {
        XrLirValueLayoutKey key; const XrtValuePlan *plan = NULL;
        xr_lir_value_layouts_at(c->value_layouts, i, &key, &plan);
        if (key.type < XR_LIR_TYPE_COUNT || key.environment_function) continue;
        LirCConstructedType *type = &c->constructed_types[key.type - XR_LIR_TYPE_COUNT];
        XrtValuePlanSpec spec; xrt_value_plan_view(plan, &spec);
        bool owners = !xrt_value_spec_owner_free(&spec);
        type->layout = (XrLirTypeLayout){spec.size, (uint32_t)spec.alignment, 0, owners};
        c->inline_values |= owners;
        snprintf(type->name, sizeof(type->name), "XrlValue_%zu", i + 1);
    }
}
static void c_values_emit_types(LirC *c) {
    if (!c->value_types) return;
    for (size_t i = 0; i < c->value_types->count && c_request_poll(c); ++i)
        c_value_type_declaration(c, c->value_types, i);
}
static void c_values_function(LirC *c) {
    c->homes = c->value_homes ? c->value_homes[c->function.id - 1] : NULL;
    c->home_edge_block_start = 0;
    c->local_owner_count = 0;
    c->home_edge_cursor = 0;
    c->string_event_cursor = c->set_event_cursor = 0;
    c->array_copy_event_cursor = c->map_copy_event_cursor = c->set_copy_event_cursor = 0;
    c->view_call_cursor = c->view_event_cursor = c->landing_call_cursor = 0;
    c->array_frame_block = 0;
    c->binding_forward_cursor = c->array_take_cursor = 0;
    c->binding_forward_pending = NULL;
    c->binding_forwarding = false;
    for (size_t n=0;c->homes && n<c->homes->event_count;++n)
        c->binding_forwarding |= c->homes->events[n].forwarding_mode!=XR_LIR_OWNERSHIP_TRANSFER_NONE;
}
static bool c_values_owned_type(LirC *c, XrLirType type) {
    if (type >= XR_LIR_TYPE_COUNT && xr_lir_class_payload(c->request->module, type, NULL)) return true;
    XrLirTypeView shape = {0};
    if (type >= XR_LIR_TYPE_COUNT &&
        xr_lir_type_view(c->request->module, type, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_NULLABLE &&
        xr_lir_invoke_managed_nullable(c->request->module, type, shape.element)) {
        /* This result also reserves source IDs before the value homes exist. */
        XrLirTypeLayout layout = {0};
        return xr_lir_type_layout(c->request->module, type, &layout) == XR_LIR_OK && layout.managed;
    }
    return c_managed_leaf(type) || (type >= XR_LIR_TYPE_COUNT &&
        type - XR_LIR_TYPE_COUNT < c->constructed_count && c->constructed_types[type - XR_LIR_TYPE_COUNT].layout.managed);
}
/* Large functions can retire hundreds of owners in succession. Use one
 * fixed C array only when its indices exactly match the canonical homes
 * in declaration and pending-exit order. No workspace slots are allocated. */
static size_t c_dense_local_owners(LirC *c) {
    /* Beyond a small set of independent locals the pending path
     * should scan a dense range instead of testing each slot in turn. */
    enum { C_DENSE_OWNERS_MIN = 16 };
    if (c->view.value_count < C_DENSE_OWNERS_MIN) return 0;
    size_t count = 0;
    for (uint32_t id = 1; id <= c->view.value_count && c_request_poll(c); ++id) {
        const XrLirValueHome *home = &c->homes->values[id];
        if (!home->owner_count || home->parameter || home->literal_borrow ||
            (home->stationary_owner && home->stationary_owner != id)) continue;
        if (home->first_owner != count) return 0;
        ++count;
    }
    return count >= C_DENSE_OWNERS_MIN ? count : 0;
}
/* Declare each distinct home once. Ordinary exits already have explicit
 * LIR drops. A direct status exit retires just the locals still occupied. */
static void c_local_owners(LirC *c, bool retire) {
    if (!retire) c->local_owner_count = c_dense_local_owners(c);
    if (c->local_owner_count) {
        if (retire)
            c_format(c, "    for (size_t i = 0; i < %zu; ++i) if (xrl_owner[i]) xrt_managed_home_clear(&xrl_owner[i]);\n",
                c->local_owner_count);
        else c_format(c, "    XrtManagedHeader *xrl_owner[%zu] = {0};\n", c->local_owner_count);
        return;
    }
    for (uint32_t id = 1; id <= c->view.value_count && c_request_poll(c); ++id) {
        const XrLirValueHome *home = &c->homes->values[id];
        if (!home->owner_count || home->parameter || home->literal_borrow ||
            (home->stationary_owner && home->stationary_owner != id)) continue;
        if (retire)
            c_format(c, "    if (xrl_owner%zu) xrt_managed_home_clear(&xrl_owner%zu);\n", home->first_owner, home->first_owner);
        else c_format(c, "    XrtManagedHeader *xrl_owner%zu = NULL;\n", home->first_owner);
    }
}
static void c_values_declarations(LirC *c) {
    if (!(c->seen[c->function.id - 1] & LIR_C_OWNER_RETURN) && !c_task_step(c, c->function.id) &&
        (c_values_owned_type(c, c->view.result) || c_slice_type(c, c->view.result)))
        c_text(c, "    (void)xrl_result;\n");
    if (!c->homes || !c->homes->owned_frame_needed) return;
    if (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) {
        c_local_owners(c, false);
        return;
    }
    /* Borrowed literals never touch the Frame, so a function may declare
     * one that this code never enters or projects. */
    c_text(c, "    XrtManagedRoot *xrl_root = NULL;\n    XrtManagedFrame *xrl_frame = NULL;\n    void *xrl_payload = NULL;\n"
        "    (void)xrl_payload;\n");
    c_format(c, "    (void)&xrl_frame_%" PRIu32 ";\n", c->function.id);
    if (c->binding_forwarding)
        c_text(c, "    XrtManagedFrameLocations xrl_frame_locations = {0};\n");
    if (c->binding_forwarding) c_text(c, "    bool xrl_binding_forwarded = false;\n    (void)xrl_binding_forwarded;\n");
}
static bool c_values_declare(LirC *c, uint32_t value) {
    if (c->homes && c->homes->bindings && (c->homes->bindings[value].kind == XR_LIR_HOME_BINDING_STATE_BORROW ||
        c->homes->bindings[value].kind == XR_LIR_HOME_BINDING_CELL_PAYLOAD_BORROW))
        c_format(c, "    XrtExternalOwner xrl_array_binding%" PRIu32 ";\n    (void)&xrl_array_binding%" PRIu32 ";\n", value, value);
    return c->homes && (c->homes->values[value].owner_count || c->homes->values[value].view_workspace ||
        c->homes->values[value].value_home ||
        (c->homes->bindings && c->homes->bindings[value].kind == XR_LIR_HOME_BINDING_LOCAL));
}
/* The owner field of one slot of this activation's Frame. Generated code
 * reads and writes it in place: the verified plan names the slot, and only
 * this activation's executor reaches it. */
static void c_frame_owner(LirC *c, size_t slot) {
    XR_CHECK(c->homes && c->homes->frame.owned_offsets && slot < c->homes->frame.slot_count,
        "an owner slot belongs to the receiving frame");
    if (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) {
        c_text(c, "&"); c_local_owner_name(c, slot);
    } else c_format(c, "(XrtManagedHeader **)(void *)((unsigned char *)xrl_payload + %zu)", c->homes->frame.owned_offsets[slot]);
}
/* Opens a store of a producer's returned owner into one owner slot of the
 * receiving Frame; the caller emits the producer call and closes with ");". */
/* A runtime entry that takes the execution context leaves a failure in its
 * status. Its call sits in a block that names the context xrl_x; the block
 * hands the status to the failure edge that follows, or with no edge leaves
 * to the context's landing pad. */
static void c_runtime_open(LirC *c) {
    c_format(c, "    { XrtExec *xrl_x = %s;\n", c_exec(c));
}
static void c_runtime_close(LirC *c) {
    uint32_t status = c_failure_status(c);
    if (status) c_format(c, "    v%" PRIu32 " = xrl_x->status; }\n", status);
    else {
        c_text(c, "    if (xrl_x->status != XRT_STATUS_OK) {\n");
        c_leave_pending(c, "      ");
        c_text(c, "    } }\n");
    }
}
static void c_frame_home_store(LirC *c, size_t slot) {
    c_text(c, "    xrt_managed_home_store("); c_frame_owner(c, slot); c_text(c, ", ");
}
/* The same for a Nullable home, which takes NULL as None. */
static void c_frame_home_replace(LirC *c, size_t slot) {
    c_text(c, "    xrt_managed_home_replace("); c_frame_owner(c, slot); c_text(c, ", ");
}
/* Retires the owner in one slot and leaves the slot empty. */
static void c_frame_owner_clear(LirC *c, const char *indent, size_t slot) {
    c_text(c, indent); c_text(c, "xrt_managed_home_clear("); c_frame_owner(c, slot); c_text(c, ");\n");
}
/* A producer of a one-owner Nullable returns its owner, or NULL for None.
 * Open precedes the emitted producer call; close stores the owner and tag. */
static void c_nullable_home_open(LirC *c) {
    c_text(c, "    { XrtManagedHeader *xrl_made = ");
}
static void c_nullable_home_close(LirC *c, uint32_t value) {
    /* Releasing the old owner may invoke its provider. Publish both fields
     * before that callback can inspect the destination. */
    c_text(c, "      "); c_value(c, value);
    c_text(c, ".tag = xrl_made != NULL;\n");
    c_frame_home_replace(c, c->homes->values[value].first_owner);
    c_text(c, "xrl_made);\n    }\n");
}
/* A taken panic is live before the handler has an activation. Every
 * failed setup must release that temporary before leaving the function. */
static void c_setup_failure(LirC *c, bool taken, const char *indent) {
    if (taken) c_format(c, "%sxrt_managed_drop(xrl_taken);\n", indent);
    c_leave_pending(c, indent);
}
static void c_values_ensure_receiving(LirC *c, uint32_t source, bool taken) {
    XR_CHECK(c->homes && c->homes->owned_frame_needed, "owned production has a stable receiving frame");
    if ((c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) ||
        c->frame_ready || (c->array_frame_block && c->array_frame_block == c->block)) return;
    bool string_binding = (c->seen[c->function.id - 1] & LIR_C_FUNCTION_STRING_BINDING) != 0;
    /* Keep the two-stage String binding setup together in its own guard. */
    bool outline = !string_binding && !c->leave_edge &&
        (!c_task_step(c, c->function.id) || c_compact_task(c, c->function.id));
    if (c->view.block_count >= 256 && outline && !c->binding_forwarding) {
        c->frame_require_payload_helper = true;
        c_format(c, "    if (!xrl_require_payload(&xrl_root, &xrl_frame_%" PRIu32 ", &xrl_frame, &xrl_payload, ", c->function.id);
        c_owned_source(c, source);
        c_text(c, ")) {\n");
        c_setup_failure(c, taken, "        ");
        c_text(c, "    }\n");
        return;
    }
    c_text(c, "    if (!xrl_frame) {\n");
    if (outline) {
        if (c->binding_forwarding) {
            c->frame_locations_helper = true;
            c_format(c, "        xrl_root = xrl_enter_locations(&xrl_frame_%" PRIu32 ", &xrl_frame_locations, ", c->function.id);
        } else {
            c->frame_payload_helper = true;
            c_format(c, "        xrl_root = xrl_enter_payload(&xrl_frame_%" PRIu32 ", &xrl_frame, &xrl_payload, ", c->function.id);
        }
        c_owned_source(c, source);
        c_text(c, ");\n        if (!xrl_root) {\n");
        c_setup_failure(c, taken, "            ");
        c_text(c, "        }\n");
    } else {
        c_text(c, "        xrl_root = xrt_native_managed_root(");
        c_owned_source(c, source);
        c_text(c, ");\n");
        /* A Root that cannot be prepared has already recorded its failure. */
        if (c->binding_forwarding)
            c_format(c, "        XrtManagedStatus status = xrl_root ? xrt_managed_frame_enter_locations(xrl_root, &xrl_frame_%" PRIu32 ", &xrl_frame_locations) : XRT_MANAGED_OK;\n", c->function.id);
        else c_format(c, "        XrtManagedStatus status = xrl_root ? xrt_managed_frame_enter_payload(xrl_root, &xrl_frame_%" PRIu32 ", &xrl_frame, &xrl_payload) : XRT_MANAGED_OK;\n", c->function.id);
        c_text(c, "        if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, ");
        c_owned_source(c, source);
        c_text(c, ");\n        if (!xrl_root || status != XRT_MANAGED_OK) {\n");
        c_setup_failure(c, taken, "            ");
        c_text(c, "        }\n");
    }
    if (c->binding_forwarding)
        c_text(c, "        xrl_frame = xrl_frame_locations.frame; xrl_payload = xrl_frame_locations.payload;\n");
    if (string_binding) {
        c_format(c, "        if (xrt_native_string_binding_prepare(UINT32_C(%" PRIu32 "))) {\n", source);
        c_setup_failure(c, taken, "            ");
        c_text(c, "        }\n");
    }
    c_text(c, "    }\n");
}
static void c_values_ensure(LirC *c, uint32_t source) {
    c_values_ensure_receiving(c, source, false);
}
static void c_values_replace_arguments(LirC *c, uint32_t value) {
    const XrLirValueHome *home = &c->homes->values[value];
    XR_CHECK(home->owner_count && !home->parameter, "an inline replacement has its own real value owner homes");
    if (!c_value_helper_use(c, home->type, LIR_C_VALUE_REPLACE_SPEC)) return;
    c_text(c, "&(XrtInlineValueHome){xrl_frame, ");
    c_format(c, "(void *)((unsigned char *)xrl_payload + %zu), %zu},\n", home->offset, home->first_owner);
    c_format(c, "        &xrl_replace_spec_%" PRIu32 ", ", home->type);
}
static void c_values_replace_begin(LirC *c, uint32_t value, uint32_t source) {
    c_values_ensure(c, source);
    c_text(c, "    { XrtManagedStatus xrl_copy_status = xrt_inline_value_replace(");
    c_values_replace_arguments(c, value);
}
static void c_values_replace_end(LirC *c, uint32_t source) {
    /* Retaining a snapshot has the same failure edge in an inline owner
     * slot as in a dynamically laid out value home. */
    c_value_copy_close(c, source);
}
static uint32_t c_values_scalar_count(LirC *c, const XrLirEdgeView *edge) {
    uint32_t count = 0;
    for (uint32_t a = 0; a < edge->argument_count; ++a)
        count += c->homes->values[edge->arguments[a]].type == 0;
    return count;
}
/* These SSA locations have no language-visible address. Mutable bindings use
 * separate Cell/State storage, so owner retirement cannot observe these phi
 * destinations. Keep every capability, pointer and aggregate on the guarded
 * publication path, including an edge that mixes them with primitives. */
static bool c_values_private_scalars(LirC *c, const XrLirEdgeView *edge) {
    bool found = false;
    for (uint32_t a = 0; a < edge->argument_count; ++a) {
        XrLirType type = c_value_type(c, edge->arguments[a]);
        if (c->homes->values[edge->arguments[a]].type) {
            if (!c_managed_leaf(type)) return false;
            continue;
        }
        switch (type) {
        case XR_LIR_I1: case XR_LIR_I8: case XR_LIR_I16: case XR_LIR_I32: case XR_LIR_I64:
        case XR_LIR_U8: case XR_LIR_U16: case XR_LIR_U32: case XR_LIR_U64: case XR_LIR_F64:
            found = true; break;
        default:
            return false;
        }
    }
    return found;
}
static void c_values_scalar_publication(LirC *c, const XrLirHomeEdge *edge) {
    XrLirBlockView block; XrLirInstructionView term;
    XrLirBlock id = {c->request->module, c->function.id, edge->block};
    xr_lir_block_view(c->request->module, id, &block);
    xr_lir_instruction_view(c->request->module, id, block.instruction_count - 1, &term);
    const XrLirEdgeView *selected = &term.edges[edge->edge - 1];
    if (!c_values_scalar_count(c, selected) || c_values_private_scalars(c, selected)) return;
    c_format(c, "typedef struct XrlScalars_%" PRIu32 "_%" PRIu32 "_%" PRIu32 " {\n", c->function.id, edge->block, edge->edge);
    for (uint32_t a = 0; a < selected->argument_count && c_request_poll(c); ++a)
        if (!c->homes->values[selected->arguments[a]].type) {
            const char *type = c_type(c, c_value_type(c, selected->arguments[a]));
            c_format(c, "    %s *destination_%" PRIu32 "; %s source_%" PRIu32 ";\n", type, a, type, a);
            if (c_value_type(c, selected->arguments[a]) == XR_LIR_STATE_REF)
                c_format(c, "    XrtModuleAccess *destination_access_%" PRIu32 "; XrtModuleAccess source_access_%" PRIu32 ";\n", a, a);
        }
    c_format(c, "} XrlScalars_%" PRIu32 "_%" PRIu32 "_%" PRIu32 ";\n", c->function.id, edge->block, edge->edge);
    c_format(c, "static void xrl_scalars_%" PRIu32 "_%" PRIu32 "_%" PRIu32 "(void *context) {\n", c->function.id, edge->block, edge->edge);
    c_format(c, "    XrlScalars_%" PRIu32 "_%" PRIu32 "_%" PRIu32 " *values = context;\n", c->function.id, edge->block, edge->edge);
    for (uint32_t a = 0; a < selected->argument_count && c_request_poll(c); ++a)
        if (!c->homes->values[selected->arguments[a]].type) {
            c_format(c, "    *values->destination_%" PRIu32 " = values->source_%" PRIu32 ";\n", a, a);
            if (c_value_type(c, selected->arguments[a]) == XR_LIR_STATE_REF)
                c_format(c, "    *values->destination_access_%" PRIu32 " = values->source_access_%" PRIu32 ";\n", a, a);
        }
    c_text(c, "}\n");
}
/* A direct call can return one owner in a register when every return
 * transfers a whole leaf and every user accepts that ABI. A callee running
 * in a consumed argument's landing must preserve that identity. */
static bool c_owner_return(LirC *c, uint32_t id, const XrLirValueHomes *homes) {
    const XrLirFunctionData *f = &c->request->module->functions[id - 1];
    uint32_t uses = c->seen[id - 1];
    if (!homes || !homes->result_type || !homes->owned_frame_needed || homes->landing_parameter ||
        !(uses & (LIR_C_CALLED_FROM_ROOT | LIR_C_NONROOT_USE)) || (uses & LIR_C_LANDING_REQUIRED) ||
        f->kind != XR_LIR_FUNCTION_DEFINITION || f->error || c_strict_utf8_function(c, id) ||
        (f->result != XR_LIR_ARRAY && f->result != XR_LIR_STRING && !xr_lir_map_element(f->result) &&
            f->result != XR_LIR_SET_I64) ||
        id == c->request->entry.id || (c->json_host_reader && id == c->json_host_reader->id) ||
        c_task_step(c, id) || c_compact_task(c, id)) return false;
    const XrtValuePlanSpec *spec = &c->value_types->rows[homes->result_type - 1].spec;
    if (spec->owned_count != 1 || spec->owned_offsets[0] || spec->size != sizeof(XrtManagedHeader *)) return false;
    bool returns = false;
    for (size_t i = 0; i < homes->event_count && c_request_poll(c); ++i) {
        const XrLirHomeEvent *event = &homes->events[i];
        if (event->kind != XR_LIR_OWNERSHIP_RETURN_TRANSFER) continue;
        const XrLirValueHome *source = &homes->values[event->source];
        if (event->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE || source->type != homes->result_type ||
            source->landing || source->parameter || source->value_home || source->owner_count != 1 ||
            source->size != spec->size || source->first_owner >= homes->frame.slot_count ||
            !homes->frame.owned_offsets || homes->frame.owned_offsets[source->first_owner] != source->offset)
            return false;
        returns = true;
    }
    return returns && c->status == XR_LIR_C_OK;
}
/* Function entries with an identical managed result use one compatible C
 * parameter type, regardless of the selected worker's function identity. */
static void c_values_landing_types(LirC *c) {
    if (!c->value_types) return;
    for (uint32_t i = 0; i < c->closure_count && c_request_poll(c); ++i) {
        const XrLirValueHomes *homes = c->value_homes[c->closure[i] - 1];
        if (c_owner_return(c, c->closure[i], homes)) {
            c->seen[c->closure[i] - 1] |= LIR_C_OWNER_RETURN;
            continue;
        }
        if (homes && homes->result_type && (!xrt_value_spec_owner_free(&c->value_types->rows[homes->result_type - 1].spec) ||
            c->value_types->rows[homes->result_type - 1].spec.kind == XRT_VALUE_SLICE_I64 ||
            c->value_types->rows[homes->result_type - 1].spec.kind == XRT_VALUE_SLICE_U8))
            c_value_landing_type(c,c->value_types,homes->result_type);
    }
    for (size_t i = 0; i < c->value_types->count && c_request_poll(c); ++i) {
        const XrtValuePlanSpec *spec = &c->value_types->rows[i].spec;
        if (spec->kind != XRT_VALUE_FUNCTION) continue;
        size_t result = c_value_type_row(c->value_types,spec->signature.result);
        XR_CHECK(result < c->value_types->count,"a callable landing has its receiving result plan");
        if (!xrt_value_spec_owner_free(&c->value_types->rows[result].spec))
            c_value_landing_type(c,c->value_types,(uint32_t)result + 1);
    }
}
/* A private owner stays in a C local through holds and control flow.
 * Copying edges, addressable storage, composite values and continuations
 * need their own representation. A MOVE edge takes every source before
 * publishing any destination, including an exchange on a backedge. */
static bool c_local_owner_slots(LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    if (f->has_cleanups || f->cleanup_owner || c->homes->landing_parameter || c->binding_forwarding ||
        c->view.error || c_task_step(c, c->function.id) ||
        (c_values_owned_type(c, c->view.result) && !(c->seen[c->function.id - 1] & LIR_C_OWNER_RETURN)) ||
        c_slice_type(c, c->view.result) ||
        (c->seen[c->function.id - 1] & (LIR_C_EAGER_RESULT_FRAME | LIR_C_FUNCTION_STRING_BINDING))) return false;
    for (size_t i = 0; i < c->homes->transfer_count && c_request_poll(c); ++i) {
        const XrLirHomeTransfer *t = &c->homes->transfers[i];
        if (t->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE || t->source_workspace || t->target_workspace ||
            t->borrowed_owner_workspace != SIZE_MAX || c->homes->values[t->source].parameter ||
            c->homes->values[t->source].literal_borrow || c->homes->values[t->target].literal_borrow ||
            c->homes->values[t->target].owner_count != 1 || c->homes->values[t->source].owner_count != 1) return false;
    }
    for (uint32_t id = 1; id <= c->view.value_count && c_request_poll(c); ++id) {
        const XrLirValueHome *home = &c->homes->values[id];
        /* A literal borrow already uses the execution's table. It never
         * reserves an owner slot or participates in a local move. */
        if (!home->type || home->parameter || home->literal_borrow) continue;
        if (home->owner_count != 1 || home->value_home || home->view_workspace ||
            home->first_owner >= c->homes->frame.slot_count || !c_managed_leaf(c_value_type(c, id))) return false;
    }
    for (uint32_t b = 0; b < f->block_count && c_request_poll(c); ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count && c_request_poll(c); ++i) {
            const XrLirInstructionView *v = &block->instructions[i].view;
            switch (v->op) {
            /* Scalar faults resume in this activation. The failure edge
             * releases the same local owners as a failing scalar call. */
            case XR_LIR_DIV: case XR_LIR_REM: case XR_LIR_ARITHMETIC_PANIC:
            case XR_LIR_FDIV: case XR_LIR_FTOI: case XR_LIR_FCAST:
            case XR_LIR_RUNE_FROM_I64: case XR_LIR_RUNE_ORDINAL:
            case XR_LIR_RUNE_IS_LETTER: case XR_LIR_RUNE_IS_WHITESPACE:
            case XR_LIR_RUNE_IS_NUMBER: case XR_LIR_RUNE_IS_ALPHANUMERIC:
            case XR_LIR_PARAMETER_ADOPT: case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN:
            case XR_LIR_ARRAY_HOLD: case XR_LIR_ARRAY_UNHOLD: case XR_LIR_ARRAY_HELD_LEN:
            case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD: case XR_LIR_STRING_HELD_LEN:
            case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_HELD_DROP: case XR_LIR_ARRAY_HELD_GET:
            case XR_LIR_ARRAY_HELD_SET: case XR_LIR_ARRAY_HELD_PUSH: case XR_LIR_ARRAY_RETAIN:
            case XR_LIR_STRING_DROP: case XR_LIR_STRING_HELD_DROP: case XR_LIR_STRING_HELD_APPEND:
            case XR_LIR_STRING_LITERAL:
            case XR_LIR_STRING_I64: case XR_LIR_STRING_F64: case XR_LIR_STRING_RUNE: case XR_LIR_STRING_CONCAT:
            case XR_LIR_STRING_RETAIN: case XR_LIR_STRING_EQUAL: case XR_LIR_STRING_REPLACE: case XR_LIR_STRING_SLICE:
            case XR_LIR_MAP_LITERAL_NEW: case XR_LIR_MAP_RETAIN: case XR_LIR_MAP_DROP:
            case XR_LIR_SET_NEW: case XR_LIR_SET_RETAIN: case XR_LIR_SET_DROP: case XR_LIR_SET_LEN:
            case XR_LIR_SET_CONTAINS: case XR_LIR_SET_DISPLAY: case XR_LIR_PRINT:
                break;
            case XR_LIR_CALL_INTRINSIC: {
                XrLirArrayIntrinsic shape = {0};
                if (!c_array_intrinsic(c, v, &shape)) {
                    uint32_t role = c_map_role(c, v);
                    if (role == XR_LIR_MAP_OP_LEN) break;
                    /* These exact scalar Map shapes return a scalar or
                     * one owner. Nullable and composite lookups require
                     * a different result layout. Mutations need a binding. */
                    if (role == XR_LIR_MAP_OP_NEW) {
                        if (!xr_lir_map_element(v->type)) return false;
                    } else if (role == XR_LIR_MAP_OP_INDEX || role == XR_LIR_MAP_OP_CONTAINS ||
                            role == XR_LIR_MAP_OP_DISPLAY || xr_lir_map_is_snapshot(role)) {
                        if (!xr_lir_map_element(c_value_type(c, v->operands[0]))) return false;
                    } else return false;
                    break;
                }
                if (!c_array_kind(xr_lir_array_intrinsic_element(&shape))) return false;
                if (shape.operation != XR_LIR_ARRAY_OP_LEN && shape.operation != XR_LIR_ARRAY_OP_NEW &&
                    shape.operation != XR_LIR_ARRAY_OP_REPEAT && shape.operation != XR_LIR_ARRAY_OP_WITH_CAPACITY &&
                    shape.operation != XR_LIR_ARRAY_OP_GET) return false;
                break;
            }
            case XR_LIR_CALL: {
                if (c->seen[v->callee - 1] & LIR_C_OWNER_RETURN) break;
                /* A synchronous scalar call has no result landing. Its
                 * consumed arguments move before entry, and failure resumes
                 * in this same C activation with the other owners intact. */
                const XrLirFunctionData *callee = &c->request->module->functions[v->callee - 1];
                if (callee->kind != XR_LIR_FUNCTION_DEFINITION || callee->error || callee->cleanup_owner ||
                    !c_export_type(callee->result) || c_task_call_site(c, v) || c_compact_task(c, v->callee))
                    return false;
                break;
            }
            case XR_LIR_FAIL_DOUBLE:
                return false;
            default:
                if (!c_export_instruction(v->op)) return false;
                break;
            }
        }
    }
    return c->status == XR_LIR_C_OK;
}
static void c_values_helpers(LirC *c) {
    if (!c->value_homes) return;
    for (uint32_t i = 0; i < c->closure_count && c_request_poll(c); ++i) {
        c->function = (XrLirFunction){c->request->module, c->closure[i]};
        xr_lir_function_view(c->request->module, c->function, &c->view);
        c_values_function(c);
        if (!c->homes) continue;
        if (c_values_owned_type(c, c->view.result) || c_slice_type(c, c->view.result)) {
            bool returns = false;
            for (size_t event = 0; event < c->homes->event_count; ++event)
                returns |= c->homes->events[event].kind == XR_LIR_OWNERSHIP_RETURN_TRANSFER;
            if (!returns) c_value_landing(c, c->homes);
        }
        if (c->homes->owned_frame_needed && c_local_owner_slots(c)) {
            c->seen[c->function.id - 1] |= LIR_C_LOCAL_OWNER_SLOTS;
            continue;
        }
        if (c->homes->owned_frame_needed) c_value_frame(c, c->homes);
        if (!(c->seen[c->function.id - 1] & LIR_C_OWNER_RETURN) && !c_task_step(c, c->function.id) &&
            (c_values_owned_type(c, c->view.result) || c_slice_type(c, c->view.result))) c_value_returns(c, c->homes);
        if (!c->homes->owned_frame_needed) continue;
        LirCEdgeEvents events = {0}; c_edge_events_prepare(c, c->homes, &events);
        for (size_t e = 0; e < c->homes->edge_count && c_request_poll(c); ++e) {
            const XrLirHomeEdge *edge = &c->homes->edges[e];
            if (c_value_edge_owners(c, c->homes, &events, edge) || c_value_edge_dynamic_count(c->homes, edge)) {
                c_value_edge(c, c->homes, &events, edge);
                c_values_scalar_publication(c, edge);
            }
        }
        xr_compile_resources_free(events.index);
    }
    c->homes = NULL;
}
static bool c_values_edge(LirC *c, const XrLirEdgeView *edge, uint32_t selected,
    uint32_t source, uint32_t offset) {
    if (!c->homes) return false;
    /* Blocks are emitted in order, but a typed error arm can precede the
     * success arm within the same block. Keep both transfer rows available. */
    while (c->home_edge_block_start < c->homes->edge_count &&
        c->homes->edges[c->home_edge_block_start].block < c->block)
        ++c->home_edge_block_start;
    const XrLirHomeEdge *home = NULL;
    /* Records are sorted by block and edge. A landed await emits its failure
     * edge before its ordinary ones, so step back within the block first. */
    while (c->home_edge_cursor) {
        const XrLirHomeEdge *before = &c->homes->edges[c->home_edge_cursor - 1];
        if (before->block < c->block || (before->block == c->block && before->edge < selected)) break;
        --c->home_edge_cursor;
    }
    while (c->home_edge_cursor < c->homes->edge_count) {
        const XrLirHomeEdge *candidate = &c->homes->edges[c->home_edge_cursor];
        if (candidate->block > c->block || (candidate->block == c->block && candidate->edge > selected)) break;
        ++c->home_edge_cursor;
        if (candidate->block == c->block && candidate->edge == selected) { home = candidate; break; }
    }
    if (!home) return false;
    bool owned = false;
    for (size_t a = 0; a < home->count; ++a) {
        const XrLirHomeTransfer *transfer = &c->homes->transfers[home->first + a];
        owned |= c->homes->values[transfer->target].owner_count != 0 || transfer->target_workspace != 0 ||
            c->homes->values[transfer->target].value_home != 0;
    }
    if (!owned) return false;
    XrLirBlockView target;
    xr_lir_block_view(c->request->module, (XrLirBlock){c->request->module, c->function.id, edge->target}, &target);
    c_text(c, "    {\n");
    bool scoped = c_held_entry_scope(c, edge->target);
    c_values_ensure(c,source);
    uint32_t scalars = c_values_scalar_count(c, edge);
    bool private_scalars = c_values_private_scalars(c, edge);
    if (private_scalars) {
        /* Snapshot all sources before the transaction or any phi assignment. */
        for (uint32_t a = 0; a < edge->argument_count && c_request_poll(c); ++a)
            if (!c->homes->values[edge->arguments[a]].type) {
                c_format(c, "    %s xrl_phi_%" PRIu32 " = ", c_type(c,c_value_type(c,edge->arguments[a])), a);
                c_value(c,edge->arguments[a]); c_text(c,";\n");
            }
    } else if (scalars) {
        c_format(c, "    XrlScalars_%" PRIu32 "_%" PRIu32 "_%" PRIu32 " values = {", c->function.id, c->block, selected);
        bool first = true;
        for (uint32_t a = 0; a < edge->argument_count && c_request_poll(c); ++a)
            if (!c->homes->values[edge->arguments[a]].type) {
                if (!first) c_text(c, ", ");
                first = false;
                c_text(c, "&"); c_value(c, target.parameters[a + offset]); c_text(c, ", "); c_value(c, edge->arguments[a]);
                if (c_value_type(c, edge->arguments[a]) == XR_LIR_STATE_REF)
                    c_format(c, ", &xrl_access%" PRIu32 ", xrl_access%" PRIu32, target.parameters[a + offset], edge->arguments[a]);
            }
        c_text(c, "};\n");
        c_format(c, "    XrtPlacePublication scalar_publication = {xrl_scalars_%" PRIu32 "_%" PRIu32 "_%" PRIu32 ", &values};\n", c->function.id, c->block, selected);
    }
    c_format(c, "    XrtManagedStatus edge_status = xrl_edge_%" PRIu32 "_%" PRIu32 "_%" PRIu32 "(xrl_frame, xrl_payload, %s",
        c->function.id, c->block, selected, scalars && !private_scalars ? "&scalar_publication" : "NULL");
    for (size_t a = 0; a < home->count && c_request_poll(c); ++a) {
        XrLirHomeTransfer transfer = c->homes->transfers[home->first + a];
        if (c->homes->values[transfer.target].value_home) continue;
        if (transfer.borrowed_owner_workspace != SIZE_MAX && !transfer.target_workspace) {
            c_text(c,", &"); c_value(c,transfer.source); continue;
        }
        if (c->homes->values[transfer.target].owner_count) continue;
        c_text(c, ", &"); c_value(c, transfer.target); c_text(c, ", &"); c_value(c, transfer.source);
    }
    c_text(c, ");\n    if (edge_status != XRT_MANAGED_OK)");
    c_managed_leave(c, "edge_status", source);
    if (private_scalars) {
        /* Success has retired the old owners;
         * only now publish the private, already snapshotted scalar values. */
        for (uint32_t a = 0; a < edge->argument_count && c_request_poll(c); ++a)
            if (!c->homes->values[edge->arguments[a]].type) {
                c_text(c,"    "); c_value(c,target.parameters[a + offset]);
                c_format(c," = xrl_phi_%" PRIu32 ";\n",a);
            }
    }
    c_held_edge(c, edge, &target, offset);
    if (scoped) c_text(c, "    }\n");
    c_loop_reads_edge(c, edge->target);
    c_held_entry(c, edge, &target, offset);
    if (offset) c_awaited_owner(c, &target, selected, source);
    c_format(c, "    goto bb%" PRIu32 ";\n    }\n", edge->target);
    return true;
}
static void c_values_signature_tail(LirC *c, bool definition) {
    for (uint32_t p = 0; p < c->view.parameter_count && c_request_poll(c); ++p) {
        if (c_landing_formal(c, p)) continue;
        c_text(c, ", ");
        c_parameter(c, p);
    }
    if (c->view.error)
        c_format(c, ", %s *xrl_error", c_type(c, c->view.error));
    if (c_strict_utf8_function(c, c->function.id)) c_text(c, ", uint32_t xrl_call_source");
    c_text(c, definition ? ") {\n" : ");\n");
}
/* The usual entry of a landing function with the context. */
static void c_values_status_entry(LirC *c) {
    c_text(c, c->view.error ? "static uint8_t " : "static void ");
    c_function_name(c, c->function.id);
    c_format(c, "(XrlLanding_%" PRIu32 " xrl_result", c->function.id);
    c_values_signature_tail(c, true);
    c_format(c, "    XrtExec *xrl_exec = xrt_exec_boundary();\n    %sxrl_f%" PRIu32 "_s(xrl_exec, xrl_result",
        c->view.error ? "uint8_t xrl_code = " : "", c->function.id);
    for (uint32_t p = 0; p < c->view.parameter_count; ++p) {
        if (c_landing_formal(c, p)) continue;
        c_format(c, ", %s%" PRIu32, c_indirect_parameter(c, c->view.parameter_types[p]) ? "arg" : "p", p);
    }
    if (c->view.error) c_text(c, ", xrl_error");
    if (c_strict_utf8_function(c, c->function.id)) c_text(c, ", xrl_call_source");
    c_text(c, ");\n");
    if (c->view.error) c_text(c, "    return xrl_code;\n");
    c_text(c, "}\n\n");
}
static bool c_values_signature(LirC *c, bool definition) {
    if (c->seen[c->function.id - 1] & LIR_C_OWNER_RETURN) return false;
    if (!c_values_owned_type(c, c->view.result) && !c_slice_type(c, c->view.result)) return false;
    if (c_values_status(c, c->function.id)) {
        c_format(c, "static %s xrl_f%" PRIu32 "_s(XrtExec *xrl_exec, XrlLanding_%" PRIu32 " xrl_result",
            c->view.error ? "uint8_t" : "void", c->function.id, c->function.id);
        c_values_signature_tail(c, definition);
        if (definition) return true;
    }
    c_text(c, c->view.error ? "static uint8_t " : "static void ");
    c_function_name(c, c->function.id);
    c_format(c, "(XrlLanding_%" PRIu32 " xrl_result", c->function.id);
    for (uint32_t p = 0; p < c->view.parameter_count && c_request_poll(c); ++p) {
        if (c_landing_formal(c, p)) continue;
        c_text(c, ", ");
        c_parameter(c, p);
    }
    if (c->view.error)
        c_format(c, ", %s *xrl_error", c_type(c, c->view.error));
    if (c_strict_utf8_function(c, c->function.id)) c_text(c, ", uint32_t xrl_call_source");
    c_text(c, definition ? ") {\n" : ");\n");
    return true;
}

/* The call's verified home row says which argument, if any, the callee runs
 * in this call's landing. That argument moves into the result's own slot
 * first unless the two already share it. */
static uint32_t c_values_landing_argument(LirC *c, const XrLirInstructionView *v) {
    /* Home calls are in block and instruction order, like emission. */
    const XrLirHomeCall *call = NULL;
    while (c->landing_call_cursor < c->homes->call_count) {
        const XrLirHomeCall *candidate = &c->homes->calls[c->landing_call_cursor];
        if (candidate->block > c->block || (candidate->block == c->block && candidate->instruction > c->instruction)) break;
        ++c->landing_call_cursor;
        if (candidate->block == c->block && candidate->instruction == c->instruction) { call = candidate; break; }
    }
    const XrLirValueHomes *callee = c->value_homes ? c->value_homes[v->callee - 1] : NULL;
    uint32_t landing = call ? call->landing_argument : 0;
    if (!call || call->callee != v->callee || call->result != v->result ||
        landing != (callee ? callee->landing_parameter : 0) || landing > v->operand_count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "owned call lost its verified landing row");
        return 0;
    }
    if (!landing) return 0;
    const XrLirValueHome *argument = &c->homes->values[v->operands[landing - 1]];
    const XrLirValueHome *result = &c->homes->values[v->result];
    if (argument->owner_count != 1 || result->owner_count != 1 || argument->parameter || result->parameter ||
        argument->type != result->type || argument->first_owner == SIZE_MAX || result->first_owner == SIZE_MAX) {
        c_error(c, XR_LIR_C_INVALID_LIR, "landing call lost its caller owner slots");
        return 0;
    }
    c_frame_move_owner(c, result->first_owner, argument->first_owner);
    return landing;
}
static void c_values_call_landing(LirC *c, uint32_t callee, uint32_t destination) {
    const XrLirValueHome *home = &c->homes->values[destination];
    /* A value-home result has no owner slots: its landing names only bytes. */
    if (home->value_home) {
        c_format(c, "(XrlLanding_%" PRIu32 "){xrl_frame, SIZE_MAX, (void *)((unsigned char *)xrl_payload + %zu)}",
            callee, home->offset);
        return;
    }
    c_format(c, "(XrlLanding_%" PRIu32 "){xrl_frame, %zu, (void *)((unsigned char *)xrl_payload + %zu)}",
        callee, home->first_owner, home->offset);
}
static void c_values_root(LirC *c) {
    uint32_t entry = c->request->entry.id;
    c->function = c->request->entry;
    c_text(c, c->state ? "static void xrl_invoke(void *context, XrtModuleState *state) {\n" :
        "static void xrl_invoke(void *context) {\n");
    c_root_unpin(c);
    c_text(c,
        "    xrt_standalone_guard_result((XrtManagedHeader **)context);\n"
        "    static const size_t offsets[] = {0};\n"
        "    static const XrtManagedFrameSpec spec = {.slot_count=1, .payload_size=sizeof(XrtManagedHeader *),"
        " .payload_alignment=_Alignof(XrtManagedHeader *), .owned_offsets=offsets};\n"
        "    XrtManagedRoot *root = xrt_native_managed_root(0);\n"
        "    if (!root) return;\n"
        "    XrtManagedFrame *landing = NULL; void *storage = NULL;\n"
        "    XrtManagedStatus status = xrt_managed_frame_enter_payload(root, &spec, &landing, &storage);\n"
        "    if (status != XRT_MANAGED_OK) { (void)xrt_fail_managed(xrt_exec_current(), status, 0); return; }\n"
        "    XrtManagedHeader **destination = storage;\n    ");
    c_function_name(c, entry);
    c_format(c, "((XrlLanding_%" PRIu32 "){landing, 0, destination}%s);\n", entry,
        c->state ? ", state" : "");
    c_text(c, "    if (xrt_exec_current()->status == XRT_STATUS_OK)\n"
        "        *(XrtManagedHeader **)context = xrt_managed_home_take(destination);\n"
        "    if (xrt_managed_frame_leave(root, landing) != XRT_MANAGED_OK) abort();\n}\n"
        "XrtManagedHeader *xray_lir_entry(void) {\n    XrtManagedHeader *result = NULL;\n");
    const char *runner = c->state ?
        (c->host_text_result ? "xrt_run_standalone_state_receiving_temp" : "xrt_run_standalone_state") :
        (c->host_text_result ? "xrt_run_standalone_receiving_temp" : "xrt_run_standalone");
    c_format(c, "    %s(&xrt_standalone_source_map, xrl_invoke, &result%s, %s, %s);\n",
        runner, c->state ? ", &xrl_state_spec" : "", c_execution_flags(c), c_task_runtime(c));
    c_text(c, "    return result;\n}\n");
}
static void c_values_json_host_result(LirC *c) {
    const uint32_t entry = c->request->entry.id;
    const XrLirValueHomes *homes = c->value_homes ? c->value_homes[entry - 1] : NULL;
    if (!homes || !homes->result_type || !c->value_image) {
        c_error(c, XR_LIR_C_INVALID_LIR, "native JSON root lost its exact result plan");
        return;
    }
    const XrLirFunction receiver = *c->json_host_reader;
    XrLirFunctionView reader;
    const XrLirValueHomes *receiver_homes = c->value_homes[receiver.id - 1];
    if (!receiver_homes || xr_lir_function_view(c->request->module, receiver, &reader) != XR_LIR_OK ||
        !reader.parameters[0] || reader.parameters[0] > receiver_homes->value_count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "native JSON reader lost its receiving formal");
        return;
    }
    const XrLirValueHome *formal = &receiver_homes->values[reader.parameters[0]];
    if (formal->type != homes->result_type || formal->parameter != 1 || formal->value_home ||
        formal->temporary_value_home || formal->borrow_source ||
        formal->offset != SIZE_MAX || formal->first_owner != SIZE_MAX || formal->owner_count ||
        c_indirect_parameter(c, reader.parameter_types[0])) {
        c_error(c, XR_LIR_C_INVALID_LIR, "native JSON reader lost its exact borrow placement");
        return;
    }
    c_text(c, "static void xrl_invoke(const XrtNativeJsonHostLanding *landing) {\n    ");
    c_function_name(c, entry);
    c_format(c, "((XrlLanding_%" PRIu32 "){landing->frame, SIZE_MAX, landing->destination});\n}\n", entry);
    c_text(c, "XrtExecutionStatus xray_lir_take_json(XrtValueRoot *root, XrtExecutionFailure *failure, "
        "XrtNativeJsonHostValue **empty) {\n"
        "    return xrt_native_json_host_take(&xrt_standalone_source_map, &xrl_value_image, ");
    c_format(c, "UINT32_C(%" PRIu32 "), xrl_invoke, root, failure, empty, %s);\n}\n",
        homes->result_type, c_execution_flags(c));
    c_format(c, "static int64_t xrl_read_json(const void *bytes) {\n    %s value;\n"
        "    memcpy(&value, bytes, sizeof(value));\n    return ", c_type(c, reader.parameter_types[0]));
    c_function_name(c, receiver.id);
    c_text(c, "(value);\n}\n");
    c_text(c, "XrtExecutionStatus xray_lir_receive_json(XrtValueRoot *root, XrtExecutionFailure *failure, "
        "const XrtNativeJsonHostValue *value, int64_t *output) {\n"
        "    return xrt_native_json_host_receive(&xrt_standalone_source_map, &xrl_value_image, ");
    c_format(c, "UINT32_C(%" PRIu32 "), xrl_read_json, root, failure, value, output, %s);\n}\n",
        homes->result_type, c_execution_flags(c));
}
/* A borrowed literal reads the execution's String through a local that
 * the first executed definition in this call fills, so it needs no Frame;
 * an owned literal's own home takes one more reference to that String. */
static void c_values_string_literal_at(LirC *c, const XrLirInstructionView *v, uint32_t source, bool now) {
    if (!c->homes || !c->homes->values) {
        c_error(c, XR_LIR_C_INVALID_LIR, "String literal has no common activation homes"); return;
    }
    const XrLirValueHome *home = c_string_home(c, v->result, c->homes->values[v->result].literal_borrow);
    if (!home || (!home->literal_borrow && !c_string_owner_slot(c, home))) return;
    XrLirLiteral literal = {c->request->module, (uint32_t)v->bits};
    const uint8_t *bytes = NULL; size_t length = 0;
    if (xr_lir_literal_view(c->request->module, literal, &bytes, &length) != XR_LIR_OK) {
        c_error(c, XR_LIR_C_INVALID_LIR, "String literal has no admitted byte source"); return;
    }
    if (!now && c->deferred_literals && c->deferred_literals[v->result]) return;
    if (home->literal_borrow) {
        c_format(c, "    if (!xrl_lit%" PRIu64 ") { xrl_lit%" PRIu64 " = xrt_native_literal_borrow(&xrl_literal_set, UINT32_C(%"
            PRIu64 "), (const char *)xrl_literal%" PRIu64 ", %zu, UINT32_C(%" PRIu32 "));\n",
            v->bits, v->bits, v->bits, v->bits, length, source);
        c_format(c, "        if (!xrl_lit%" PRIu64 ") {\n", v->bits);
        c_leave_pending(c, "            ");
        c_text(c, "        }\n    }\n");
        return;
    }
    c_values_ensure(c, source);
    /* An owned, immediate literal at the start of a block always enters
     * the frame or leaves the function. No later ordinary instruction can
     * detach the frame; a task resume could enter after this guard. */
    if (!now && c->instruction == 1 && !c->leave_edge && !c_task_step(c, c->function.id))
        c->frame_ready = true;
    c_format(c, "    { XrtManagedHeader *xrl_kept = xrt_native_literal_keep(&xrl_literal_set, UINT32_C(%" PRIu64 "), "
        "(const char *)xrl_literal%" PRIu64 ", %zu, UINT32_C(%" PRIu32 "));\n", v->bits, v->bits, length, source);
    c_text(c, "        if (!xrl_kept) {\n");
    c_leave_pending(c, "            ");
    c_text(c, "        }\n");
    c_frame_home_store(c, home->first_owner);
    c_text(c, "xrl_kept); }\n");
}
static void c_values_string_literal(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c_values_string_literal_at(c, v, source, false);
}
/* Creates a deferred literal's String where a runtime append reads it. */
static void c_values_literal_keeper(LirC *c, const XrLirInstructionView *literal, uint32_t source) {
    if (c->deferred_literals && c->deferred_literals[literal->result])
        c_values_string_literal_at(c, literal, source, true);
}
/* Frame leave only detaches the proven top frame and retires owners.
 * An implementation returning any other result violates that invariant;
 * a pending failure must never be overwritten during retirement. */
static void c_values_leave(LirC *c, uint32_t source) {
    (void)source;
    if (c->homes && c->homes->owned_frame_needed && !(c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS))
        c_text(c, "    if (xrl_frame && xrt_managed_frame_leave(xrl_root, xrl_frame) != XRT_MANAGED_OK) abort();\n");
}
/* A line's scalar texts are formatted into stack buffers and its Strings
 * lend their bytes, so printing allocates nothing. */
static void c_print(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    c_text(c, "    {\n");
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        XrLirType type = c_value_type(c, v->operands[a]);
        if (type == XR_LIR_I64 || type == XR_LIR_U8 || type == XR_LIR_F64 || type == XR_LIR_RUNE)
            c_format(c, "      char xrl_print_text%" PRIu32 "[XRT_PRINT_TEXT_MAX];\n", a);
        if (type == XR_LIR_F64) {
            c_format(c, "      uint64_t xrl_print_bits%" PRIu32 "; memcpy(&xrl_print_bits%" PRIu32 ", &", a, a);
            c_value(c, v->operands[a]);
            c_format(c, ", sizeof(xrl_print_bits%" PRIu32 "));\n", a);
        }
    }
    c_format(c, "      const XrtPrintPiece xrl_print_pieces[%" PRIu32 "] = {\n", v->operand_count);
    for (uint32_t a = 0; a < v->operand_count; ++a) {
        XrLirType type = c_value_type(c, v->operands[a]);
        c_text(c, "        ");
        if (type == XR_LIR_STRING) {
            c_text(c, "{((const XrtStringBacking *)"); c_value(c, v->operands[a]);
            c_text(c, ")->bytes, ((const XrtStringBacking *)"); c_value(c, v->operands[a]);
            c_text(c, ")->length}");
        } else if (type == XR_LIR_I1) {
            c_text(c, "{"); c_value(c, v->operands[a]); c_text(c, " ? \"true\" : \"false\", ");
            c_value(c, v->operands[a]); c_text(c, " ? 4u : 5u}");
        } else if (type == XR_LIR_F64) {
            c_format(c, "{xrl_print_text%" PRIu32 ", xrt_print_text_f64(xrl_print_text%" PRIu32 ", xrl_print_bits%" PRIu32 ")}",
                a, a, a);
        } else if (type == XR_LIR_RUNE) {
            c_format(c, "{xrl_print_text%" PRIu32 ", xrt_print_text_rune(xrl_print_text%" PRIu32 ", ", a, a);
            c_value(c, v->operands[a]); c_format(c, ", UINT32_C(%" PRIu32 "))}", source);
        } else if (type == XR_LIR_I64 || type == XR_LIR_U8) {
            c_format(c, "{xrl_print_text%" PRIu32 ", xrt_print_text_i64(xrl_print_text%" PRIu32 ", (int64_t)", a, a);
            c_value(c, v->operands[a]); c_text(c, ")}");
        } else {
            c_error(c, XR_LIR_C_INVALID_LIR, "print operand has no text format");
            return;
        }
        c_text(c, a + 1 < v->operand_count ? ",\n" : "};\n");
    }
    c_format(c, "      if (xrt_print_line(xrl_print_pieces, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "))) {\n",
        v->operand_count, source);
    c_leave_pending(c, "        ");
    c_text(c, "      }\n    }\n");
}
static void c_socket_status(LirC *c) {
    uint32_t status = c_failure_status(c);
    if (status) c_format(c, "    v%u = %s->status;\n", status, c_exec(c));
    else c_status_leave(c, "    ");
}
static void c_socket_nullable_close(LirC *c, uint32_t value) {
    c_socket_status(c);
    if (c_failure_status(c)) c_format(c, "      if (!v%u) {\n", c_failure_status(c));
    c_nullable_home_close(c, value);
    if (c_failure_status(c)) c_text(c, "    }\n");
}
/* Find the physical offset of an ordinary String release. A literal
 * borrow and a separately materialized owner never use this storage. */
static size_t c_string_clear_offset(const LirC *c, const XrLirInstructionView *v) {
    if (v->op != XR_LIR_STRING_DROP) return SIZE_MAX;
    uint32_t id = v->operands[0];
    const XrLirValueHome *home = &c->homes->values[id];
    if (home->literal_borrow || home->landing || home->parameter || home->owner_count != 1 ||
        (c->owner_local && c->owner_local[id]) || home->first_owner >= c->homes->frame.slot_count) return SIZE_MAX;
    if (c->local_owner_count) return home->first_owner < c->local_owner_count ? home->first_owner : SIZE_MAX;
    return c->homes->frame.owned_offsets[home->first_owner];
}
/* Keep visiting the individual instructions for their source locations.
 * The first emits a loop over exactly the consecutive fields selected by
 * the plan. Shared release ladders still require individual jump targets. */
static bool c_string_clear_run(LirC *c, const XrLirInstructionView *v) {
    if (c->release_ladder || !c->homes || !c->homes->frame.owned_offsets ||
        (!c->local_owner_count && (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS))) return false;
    if (c->instruction <= c->string_clear_until) return true;
    size_t start = c_string_clear_offset(c, v);
    if (start == SIZE_MAX) return false;
    const XrLirBlockData *block = &c->request->module->functions[c->function.id - 1].blocks[c->block - 1];
    size_t previous = start, step = c->local_owner_count ? 1 : sizeof(XrtManagedHeader *);
    uint32_t last = c->instruction;
    while (last < block->instruction_count && c_request_poll(c)) {
        size_t next = c_string_clear_offset(c, &block->instructions[last].view);
        if (next == SIZE_MAX || next < previous || next - previous != step) break;
        previous = next;
        ++last;
    }
    uint32_t count = last - c->instruction + 1;
    if (count < 8) return false;
    c->string_clear_until = last;
    c_format(c, "    for (size_t i = 0; i < %" PRIu32 "; ++i) xrt_managed_home_clear(", count);
    if (c->local_owner_count) c_format(c, "&xrl_owner[%zu + i]);\n", start);
    else c_format(c, "(XrtManagedHeader **)(void *)((unsigned char *)xrl_payload + %zu + i * sizeof(XrtManagedHeader *)));\n", start);
    return true;
}
static bool c_values_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (v->op == XR_LIR_MEM_FENCE) {
        c_text(c, "    xrt_native_mem_fence(");
        c_value(c, v->operands[0]);
        c_text(c, ");\n");
        return true;
    }
    if (v->op == XR_LIR_CLASS_IS) {
        /* The target class identity is an image row; resolve its one-based id. */
        const XrtValuePlan *plan = NULL; uint32_t target = 0;
        if (xr_lir_value_layouts_lookup(c->value_layouts, (XrLirValueLayoutKey){(XrLirType)v->bits, 0, 0},
            &plan, &target) != XR_LIR_VALUE_LAYOUT_OK) {
            c_error(c, XR_LIR_C_INVALID_LIR, "Class test target has no receiving class identity");
            return true;
        }
        c_format(c, "    v%" PRIu32 " = xrt_native_class_is(", v->result);
        c_value(c, v->operands[0]);
        c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 "));\n", target, source);
        c_status_leave(c, "    ");
        return true;
    }
    if (v->op == XR_LIR_ASSERT_CONDITION) {
        /* A deferred literal message is borrowed only on the failing path. */
        uint32_t message = v->operands[1];
        bool deferred = message <= c->view.value_count && c->deferred_literals && c->deferred_literals[message];
        if (deferred) {
            const XrLirInstructionView *literal =
                xr_lir_internal_value_definition(&c->request->module->functions[c->function.id - 1], message);
            XR_CHECK(literal && literal->op == XR_LIR_STRING_LITERAL, "a deferred message names its literal");
            c_text(c, "    if (!"); c_value(c, v->operands[0]); c_text(c, ") {\n");
            c_values_literal_keeper(c, literal, source);
        }
        /* With a failure edge the failed check records its panic and the
         * edge reads the status. */
        uint32_t status = c_failure_status(c);
        if (status) {
            if (!deferred) { c_text(c, "    if (!"); c_value(c, v->operands[0]); c_text(c, ") {\n"); }
            c_format(c, "    v%" PRIu32 " = (uint8_t)xrt_assert_check(%s, ", status, c_exec(c));
            c_value(c, v->operands[0]);
        } else {
            c_format(c, "    if (xrt_assert_check(%s, ", c_exec(c)); c_value(c, v->operands[0]);
        }
        c_text(c, ", (const XrtStringBacking *)"); c_value(c, message);
        c_format(c, ", UINT32_C(%" PRIu32 "))", source);
        if (status) c_format(c, ";\n    } else v%" PRIu32 " = 0;\n", status);
        else {
            c_text(c, " != XRT_STATUS_OK) {\n");
            c_leave_pending(c, "        ");
            c_text(c, "    }\n");
            if (deferred) c_text(c, "    }\n");
        }
        return true;
    }
    if (v->op == XR_LIR_CALL && c_slice_type(c, v->type)) {
        c_view_call_instruction(c, v, source);
        if (c_pending_call(c, v->callee) && !c_failure_status(c)) c_status_leave(c, "    ");
        return true;
    }
    if (v->op == XR_LIR_CALL && c_values_owned_type(c, v->type)) {
        XrLirFunctionView callee;
        xr_lir_function_view(c->request->module,(XrLirFunction){c->request->module,v->callee},&callee);
        c_values_ensure(c, source);
        c->landing_argument = c_values_landing_argument(c, v);
        if (c->status != XR_LIR_C_OK) return true;
        c_consumed_arguments_begin(c, &callee, v);
        /* With a failure edge, a callee with the context leaves its failure
         * there for the status read that follows. */
        bool direct = (c->seen[v->callee - 1] & LIR_C_OWNER_RETURN) != 0;
        bool context = c_values_status(c, v->callee) && c_failure_status(c);
        if (direct) {
            size_t slot = c->homes->values[v->result].first_owner;
            if (c_value_paranoid()) {
                c_text(c, "    if (");
                if (!(c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS))
                    c_text(c, "!xrl_root || !xrl_frame || !xrl_payload || ");
                c_text(c, "*"); c_frame_owner(c, slot); c_text(c, ") abort();\n");
            }
            c_frame_home_store(c, slot);
        }
        else c_text(c, "    ");
        if (context) c_format(c, "xrl_f%" PRIu32 "_s(%s", v->callee, c_exec(c));
        else { c_function_name(c, v->callee); c_text(c, "("); }
        if (!direct) {
            if (context) c_text(c, ", ");
            c_values_call_landing(c, v->callee, v->result);
        }
        for (uint32_t a = 0; a < v->operand_count && c_request_poll(c); ++a) {
            if (a + 1 == c->landing_argument) continue;
            if (!direct || context || a) c_text(c, ", ");
            c_consumed_argument(c, &callee, v, a);
        }
        c_text(c, direct ? "));\n" : ");\n");
        c_consumed_arguments_end(c, &callee);
        if (c_pending_call(c, v->callee) && !c_failure_status(c)) c_status_leave(c, "    ");
        /* A consumed argument already occupies the destination. Only a
         * successful call publishes this result to its normal successor. */
        if (c->landing_argument && c_failure_status(c)) {
            c_format(c, "    if (%s->status != XRT_STATUS_OK) {\n", c_exec(c));
            c_frame_owner_clear(c, "        ", c->homes->values[v->result].first_owner);
            c_text(c, "    }\n");
        }
        c->landing_argument = 0;
        return true;
    }
    if (v->op == XR_LIR_RET && (c->seen[c->function.id - 1] & LIR_C_OWNER_RETURN)) {
        if (c_value_paranoid() && !(c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS))
            c_text(c, "    if (!xrl_root || !xrl_frame || !xrl_payload) abort();\n");
        c_text(c, "    { XrtManagedHeader *xrl_returned = xrt_managed_home_take(");
        c_frame_owner(c, c->homes->values[v->operands[0]].first_owner);
        c_text(c, ");\n");
        if (c_value_paranoid()) c_text(c, "    if (!xrl_returned) abort();\n");
        c_values_leave(c, source);
        c_text(c, "    return xrl_returned; }\n");
        return true;
    }
    if (v->op == XR_LIR_RET && v->operand_count == 1 && c_landing(c, v->operands[0])) {
        /* The result already sits in the caller's landing. */
        c_values_leave(c, source);
        c_text(c, "    return;\n");
        return true;
    }
    if (v->op == XR_LIR_RET && (c_values_owned_type(c, c->view.result) || c_slice_type(c, c->view.result))) {
        c_format(c, "    { XrtManagedStatus status = xrl_return_%" PRIu32 "_%" PRIu32 "_%" PRIu32 "(",
            c->function.id, c->block, c->instruction);
        c_text(c,c->homes->owned_frame_needed ? "xrl_root, xrl_frame, " : "NULL, NULL, ");
        if (!c->homes->values[v->operands[0]].owner_count && !c->homes->values[v->operands[0]].value_home) {
            c_text(c,"&"); c_value(c,v->operands[0]);
        } else c_text(c,"xrl_payload");
        c_text(c,", xrl_result);\n");
        c_text(c, "      if (status != XRT_MANAGED_OK)");
        c_managed_leave(c, "status", source);
        c_text(c, c->view.error ? "      return UINT8_C(0); }\n" : "      return; }\n");
        return true;
    }
    if (v->op == XR_LIR_RETURN_ERROR && c->homes && c->homes->values[v->operands[0]].value_home) {
        /* The error moves its bytes into the caller's empty landing home
         * before this frame leaves, so leaving releases nothing of it. */
        const XrLirValueHome *home = &c->homes->values[v->operands[0]];
        c_format(c, "    { unsigned char *xrl_thrown = (unsigned char *)xrl_payload + %zu;\n"
            "      memcpy(xrl_error, xrl_thrown, %zu);\n      memset(xrl_thrown, 0, %zu); }\n",
            home->offset, home->size, home->size);
        c_values_leave(c, source);
        c_error_return(c);
        return true;
    }
    if (xr_lir_function_exit(v->op)) c_values_leave(c, source);
    if (v->op == XR_LIR_HOST_STRING_QUERY) {
        c->leave_edge = c_failure_status(c);
        c_values_ensure(c, source);
        c_format(c, "    { XrtManagedHeader *xrl_made = xrt_native_host_string_create(UINT32_C(%" PRIu64
            "), UINT32_C(%" PRIu32 "));\n", v->bits, source);
        c_status_leave(c, "      ");
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrl_made); }\n");
        return true;
    }
    if (v->op == XR_LIR_STRING_I64 || v->op == XR_LIR_STRING_RUNE) {
        c_values_ensure(c, source);
        c_runtime_open(c);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, v->op == XR_LIR_STRING_RUNE ? "xrt_native_string_rune_create(xrl_x, " :
            "xrt_native_string_i64_create(xrl_x, ");
        c_value(c,v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n",source);
        c_runtime_close(c);
        return true;
    }
    if (v->op == XR_LIR_STRING_F64) {
        c_values_ensure(c, source);
        c_runtime_open(c);
        c_text(c, "    { uint64_t bits; memcpy(&bits, &"); c_value(c, v->operands[0]); c_text(c, ", sizeof(bits));\n");
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_format(c, "xrt_native_string_f64_create(xrl_x, bits, UINT32_C(%" PRIu32 "))); }\n", source);
        c_runtime_close(c);
        return true;
    }
    if (v->op == XR_LIR_STRING_LITERAL) {
        c_values_string_literal(c, v, source);
        return true;
    }
    if (v->op == XR_LIR_STRING_RETAIN) {
        c_values_ensure(c, source);
        c_text(c, "    { XrtManagedHeader *owner = "); c_value(c, v->operands[0]); c_text(c, ";\n");
        c_text(c, "        if (!xrt_managed_retain(owner))");
        c->leave_edge = c_failure_status(c);
        c_managed_leave(c, "XRT_MANAGED_REFCOUNT", source);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "owner);\n    }\n");
        return true;
    }
    if (v->op == XR_LIR_STRING_CONCAT) {
        c_values_ensure(c, source);
        c_runtime_open(c);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrt_native_string_concat_create(xrl_x, "); c_value(c, v->operands[0]); c_text(c, ", ");
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", source);
        c_runtime_close(c);
        return true;
    }
    if (v->op == XR_LIR_STRING_REPLACE) {
        c_values_ensure(c, source);
        c_runtime_open(c);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrt_native_string_replace_create(xrl_x");
        for (uint32_t a = 0; a < 3; ++a) {
            c_text(c, ", (const XrtStringBacking *)");
            c_value(c, v->operands[a]);
        }
        c_text(c, v->bits ? ", true" : ", false");
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", source);
        c_runtime_close(c);
        return true;
    }
    if (v->op == XR_LIR_STRING_SLICE) {
        c_values_ensure(c, source);
        c_runtime_open(c);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_text(c, "xrt_native_string_slice_create(xrl_x");
        for (uint32_t a = 0; a < 3; ++a) {
            c_text(c, ", ");
            c_value(c, v->operands[a]);
        }
        c_format(c, ", UINT32_C(%" PRIu32 ")));\n", source);
        c_runtime_close(c);
        return true;
    }
    if (v->op == XR_LIR_STRING_DROP) {
        if (c_string_clear_run(c, v)) return true;
        if (c->homes->values[v->operands[0]].literal_borrow) return true;
        if (c->owner_local && c->owner_local[v->operands[0]]) {
            c_text(c, "    xrt_managed_drop("); c_value(c, v->operands[0]); c_text(c, ");\n");
            return true;
        }
        c_frame_owner_clear(c, "    ", c->homes->values[v->operands[0]].first_owner);
        return true;
    }
    if (v->op == XR_LIR_BUFFER_ALLOC) {
        c->leave_edge = c_failure_status(c);
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_values_ensure(c, source);
        c_frame_home_store(c, home->first_owner);
        c_format(c, "xrt_native_buffer_storage_allocate(&xrl_value_image, %u, %u, ", home->type, (uint32_t)v->bits);
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        if (v->operand_count == 2) c_value(c, v->operands[1]);
        else c_text(c, "INT64_C(0)");
        c_format(c, ", %u));\n", source);
        c_status_leave(c, "    ");
        return true;
    }
    if (v->op == XR_LIR_BUFFER_BORROW_PTR) {
        c->leave_edge = c_failure_status(c);
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_values_ensure(c, source);
        c_frame_home_store(c, home->first_owner);
        c_format(c, "xrt_native_buffer_storage_borrow_pointer(&xrl_value_image, %u, ", home->type);
        c_value(c, v->operands[0]);
        c_format(c, ", %u, %u));\n", c->homes->values[v->operands[0]].type, source);
        c_status_leave(c, "    ");
        return true;
    }
    if (v->op == XR_LIR_BUFFER_LENGTH || v->op == XR_LIR_BUFFER_RESIZE) {
        c->leave_edge = c_failure_status(c);
        bool resize = v->op == XR_LIR_BUFFER_RESIZE;
        c_format(c, "    v%" PRIu32 " = %s(&xrl_value_image, %u, ",
            v->result, resize ? "xrt_native_buffer_storage_resize" : "xrt_native_buffer_storage_length",
            c->homes->values[v->operands[0]].type);
        c_value(c, v->operands[0]);
        if (resize) {
            c_text(c, ", ");
            c_value(c, v->operands[1]);
        }
        c_format(c, ", %u);\n", source);
        c_status_leave(c, "    ");
        return true;
    }
    if (v->op == XR_LIR_BUFFER_PTR_READONLY || v->op == XR_LIR_BUFFER_PTR_OFFSET) {
        c->leave_edge = c_failure_status(c);
        bool readonly = v->op == XR_LIR_BUFFER_PTR_READONLY;
        const XrLirValueHome *home = &c->homes->values[v->result];
        c_values_ensure(c, source);
        c_frame_home_store(c, home->first_owner);
        c_format(c, "%s(&xrl_value_image, %u, ", readonly ?
            "xrt_native_buffer_pointer_readonly" : "xrt_native_buffer_pointer_offset", home->type);
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        if (readonly) c_format(c, "%u", c->homes->values[v->operands[0]].type);
        else c_value(c, v->operands[1]);
        c_format(c, ", %u));\n", source);
        c_status_leave(c, "    ");
        return true;
    }
    if (v->op == XR_LIR_BUFFER_PTR_LOAD || v->op == XR_LIR_BUFFER_PTR_STORE) {
        c->leave_edge = c_failure_status(c);
        bool store = v->op == XR_LIR_BUFFER_PTR_STORE;
        if (store) c_text(c, "    ");
        else c_format(c, "    v%" PRIu32 " = ", v->result);
        c_format(c, "%s(&xrl_value_image, %u, ", store ?
            "xrt_native_buffer_pointer_store" : "xrt_native_buffer_pointer_load",
            c->homes->values[v->operands[0]].type);
        c_value(c, v->operands[0]);
        c_text(c, ", ");
        c_value(c, v->operands[1]);
        if (store) {
            c_text(c, ", ");
            c_value(c, v->operands[2]);
        }
        c_format(c, ", %u);\n", source);
        c_status_leave(c, "    ");
        return true;
    }
    if (v->op == XR_LIR_BUFFER_PTR_COPY || v->op == XR_LIR_BUFFER_PTR_MOVE) {
        c->leave_edge = c_failure_status(c);
        c_format(c, "    xrt_native_buffer_pointer_copy(&xrl_value_image, %u, ",
            c->homes->values[v->operands[0]].type);
        c_value(c, v->operands[0]);
        c_format(c, ", %u, ", c->homes->values[v->operands[1]].type);
        c_value(c, v->operands[1]);
        c_text(c, ", ");
        c_value(c, v->operands[2]);
        c_format(c, ", %s, %u);\n", v->op == XR_LIR_BUFFER_PTR_MOVE ? "true" : "false", source);
        c_status_leave(c, "    ");
        return true;
    }
    if (v->op == XR_LIR_NET_TLS_SERVER_CONTEXT) {
        c_values_ensure(c, source);
        c_nullable_home_open(c);
        c_format(c, "xrt_native_tls_server_context(&(XrtNativeTlsServerContextCall){.image=&xrl_value_image, "
            ".result_type=%u", c->homes->values[v->result].type);
        const char *fields[] = {"cert_file", "key_file", "ca_file", "require_client_certificate", "alpn"};
        for (uint32_t i = 0; i < 5; ++i) {
            c_format(c, ", .%s=%s", fields[i], i == 3 ? "" : "(const XrtManagedHeader *)");
            c_value(c, v->operands[i]);
        }
        c_format(c, "}, %u);\n", source);
        c_socket_nullable_close(c, v->result);
        return true;
    }
    if (v->op == XR_LIR_NET_LISTEN || v->op == XR_LIR_NET_UDP_BIND || v->op == XR_LIR_NET_UDP_MULTICAST_BIND) {
        const bool multicast = v->op == XR_LIR_NET_UDP_MULTICAST_BIND;
        const bool datagram = v->op != XR_LIR_NET_LISTEN;
        const XrLirValueHome *home = &c->homes->values[v->result];
        const XrtValueImageType *optional = &xr_lir_value_image_view(c->value_image)->types[home->type - 1];
        XR_CHECK(optional->kind == XRT_VALUE_NULLABLE, "verified socket result has a nullable owner");
        c_values_ensure(c, source);
        c_nullable_home_open(c);
        if (datagram) {
            if (multicast) c_text(c, "xrt_native_net_udp_multicast_bind(&(XrtNativeUdpMulticastBindCall){.bind={");
            else c_text(c, "xrt_native_net_udp_bind(&(XrtNativeUdpBindCall){");
            c_format(c, ".image=&xrl_value_image, .result_type=%u, .port=", home->type);
            c_value(c, v->operands[multicast ? 1 : 0]);
            c_text(c, ", .address=(const struct XrtStringBacking *)");
            c_value(c, v->operands[multicast ? 0 : 1]);
            if (multicast) {
                c_text(c, "}, .ttl=");
                c_value(c, v->operands[2]);
                c_text(c, ", .loopback=");
                c_value(c, v->operands[3]);
            }
            c_format(c, "}, %u);\n", source);
            c_socket_nullable_close(c, v->result);
            return true;
        }
        c_format(c, "xrt_native_net_listen(&(XrtNativeListenerCall){.image=&xrl_value_image,"
            " .result_type=%u, .port=", home->type);
        c_value(c, v->operands[0]);
        c_text(c, ", .backlog=");
        c_value(c, v->operands[1]);
        c_text(c, ", .force_ipv4=");
        c_value(c, v->operands[2]);
        c_format(c, "}, %u);\n", source);
        c_socket_nullable_close(c, v->result);
        return true;
    }
    if (v->op == XR_LIR_NET_UDP_PEER_HOST) {
        c_values_ensure(c, source);
        c_frame_home_store(c, c->homes->values[v->result].first_owner);
        c_format(c, "xrt_native_net_udp_peer_host(&xrl_value_image, %u, ", c->homes->values[v->operands[0]].type);
        c_value(c, v->operands[0]);
        c_format(c, ", %u));\n", source);
        c_socket_status(c);
        return true;
    }
    if (v->op == XR_LIR_NET_TLS_PROTOCOL) {
        c_values_ensure(c, source);
        c_nullable_home_open(c);
        c_format(c, "xrt_native_net_tls_negotiated_protocol(&xrl_value_image, %u, ",
            c->homes->values[v->operands[0]].type);
        c_value(c, v->operands[0]);
        c_format(c, ", %u);\n", source);
        c_socket_nullable_close(c, v->result);
        return true;
    }
    if (v->op == XR_LIR_NET_CONN_CLOSE || v->op == XR_LIR_NET_LISTENER_CLOSE) {
        const char *operation = v->op == XR_LIR_NET_CONN_CLOSE ? "xrt_native_net_conn_close" : "xrt_native_net_listener_close";
        c_format(c, "    %s(&xrl_value_image, %u, ", operation,
            c->homes->values[v->operands[0]].type);
        c_value(c, v->operands[0]);
        c_format(c, ", %u);\n", source);
        c_socket_status(c);
        return true;
    }
    if (v->op == XR_LIR_NET_UDP_PEER_PORT || v->op == XR_LIR_NET_CONN_CODE || v->op == XR_LIR_NET_LISTENER_PORT ||
        v->op == XR_LIR_NET_LISTENER_CODE || v->op == XR_LIR_NET_CONN_IS_TLS ||
        v->op == XR_LIR_NET_SOCKET_FD || v->op == XR_LIR_NET_SOCKET_ERRNO) {
        const char *operation = "xrt_native_net_listener_port";
        if (v->op == XR_LIR_NET_CONN_CODE) operation = "xrt_native_net_conn_last_code";
        if (v->op == XR_LIR_NET_LISTENER_CODE) operation = "xrt_native_net_listener_last_code";
        if (v->op == XR_LIR_NET_UDP_PEER_PORT) operation = "xrt_native_net_udp_peer_port";
        if (v->op == XR_LIR_NET_CONN_IS_TLS) operation = "xrt_native_net_conn_is_tls";
        if (v->op == XR_LIR_NET_SOCKET_FD)
            operation = v->bits == XR_NATIVE_CALLABLE_NET_CONN_FD ?
                "xrt_native_net_conn_fd" : "xrt_native_net_listener_fd";
        if (v->op == XR_LIR_NET_SOCKET_ERRNO)
            operation = v->bits == XR_NATIVE_CALLABLE_NET_CONN_ERRNO ?
                "xrt_native_net_conn_last_errno" : "xrt_native_net_listener_last_errno";
        c_format(c, "    v%" PRIu32 " = %s(&xrl_value_image, %u, ", v->result, operation,
            c->homes->values[v->operands[0]].type);
        c_value(c, v->operands[0]);
        c_format(c, ", %u);\n", source);
        if (xr_lir_internal_status_point(v->op)) c_socket_status(c);
        return true;
    }
    if (v->op == XR_LIR_NET_ACCEPT_DEADLINE || v->op == XR_LIR_NET_CONN_SET_DEADLINE ||
        v->op == XR_LIR_NET_CONN_SHUTDOWN) {
        const char *operation = v->op == XR_LIR_NET_ACCEPT_DEADLINE ?
            "xrt_native_net_accept_deadline" : v->op == XR_LIR_NET_CONN_SET_DEADLINE ?
                "xrt_native_net_conn_set_deadline" : "xrt_native_net_conn_shutdown";
        c_format(c, "    v%u = %s(&xrl_value_image, %u, ", v->result, operation,
            c->homes->values[v->operands[0]].type);
        c_value(c, v->operands[0]);
        for (uint32_t p = 1; p < v->operand_count; ++p) {
            c_text(c, ", ");
            c_value(c, v->operands[p]);
        }
        c_format(c, ", %u);\n", source);
        c_socket_status(c);
        return true;
    }
    if (v->op == XR_LIR_HOST_PATH_BOOL) {
        c->leave_edge = c_failure_status(c);
        bool pair = v->operand_count == 2;
        c_format(c, "    v%" PRIu32 " = %s(UINT32_C(%" PRIu64 ")", v->result,
            pair ? "xrt_native_host_path_pair_bool" : "xrt_native_host_path_bool", v->bits);
        for (uint32_t i = 0; i < v->operand_count; ++i) {
            c_text(c, ", (const XrtStringBacking *)");
            c_value(c, v->operands[i]);
        }
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_status_leave(c, "    ");
        return true;
    }
    if (v->op == XR_LIR_STRING_INDEX_OF) {
        c_runtime_open(c);
        c_format(c, "    v%" PRIu32 " = xrt_native_string_index_of(xrl_x, (const XrtStringBacking *)", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ", (const XrtStringBacking *)"); c_value(c, v->operands[1]);
        c_text(c, ", "); c_value(c, v->operands[2]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_runtime_close(c);
        return true;
    }
    if (v->op == XR_LIR_STRING_ORDER) {
        static const char *const symbols[] = {"< 0", "<= 0", "> 0", ">= 0"};
        if (v->predicate < XR_LIR_LT || v->predicate > XR_LIR_GE) {
            c_error(c, XR_LIR_C_INVALID_LIR, "ordered String comparison has an invalid predicate");
            return false;
        }
        uint32_t symbol = (uint32_t)(v->predicate - XR_LIR_LT);
        c_runtime_open(c);
        c_format(c, "    v%" PRIu32 " = xrt_native_string_order(xrl_x, (const XrtStringBacking *)", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ", (const XrtStringBacking *)"); c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 ")) %s;\n", source, symbols[symbol]);
        c_runtime_close(c);
        return true;
    }
    if (v->op == XR_LIR_STRING_LAST_INDEX_OF) {
        c_runtime_open(c);
        c_format(c, "    v%" PRIu32 " = xrt_native_string_last_index_of(xrl_x, (const XrtStringBacking *)", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ", (const XrtStringBacking *)"); c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_runtime_close(c);
        return true;
    }
    if (v->op == XR_LIR_STRING_TEST) {
        c_runtime_open(c);
        c_format(c, "    v%" PRIu32 " = xrt_native_string_test(xrl_x, (const XrtStringBacking *)", v->result);
        c_value(c, v->operands[0]);
        c_text(c, ", (const XrtStringBacking *)");
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu64 "), UINT32_C(%" PRIu32 "));\n", v->bits, source);
        c_runtime_close(c);
        return true;
    }
    if (v->op == XR_LIR_UNICODE_PROPERTY_ID) {
        c_format(c, "    v%" PRIu32 " = xrt_native_unicode_property_id((const XrtStringBacking *)", v->result);
        c_value(c, v->operands[0]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        return true;
    }
    if (v->op == XR_LIR_I64_TRY_PARSE || v->op == XR_LIR_F64_TRY_PARSE || v->op == XR_LIR_BOOL_TRY_PARSE) {
        c_format(c, "    v%" PRIu32 " = (%s){0};\n", v->result, c_type(c, v->type));
        c_format(c, "    v%" PRIu32 ".tag = xrt_native_string_try_parse_%s((const XrtStringBacking *)",
            v->result, v->op == XR_LIR_I64_TRY_PARSE ? "i64" : v->op == XR_LIR_BOOL_TRY_PARSE ? "bool" : "f64");
        c_value(c, v->operands[0]);
        c_format(c, ", &v%" PRIu32 ".payload);\n", v->result);
        return true;
    }
    if (v->op == XR_LIR_STRING_EQUAL) {
        c_text(c, "    { const XrtStringBacking *xrl_left = (const XrtStringBacking *)");
        c_value(c, v->operands[0]);
        c_text(c, "; const XrtStringBacking *xrl_right = (const XrtStringBacking *)");
        c_value(c, v->operands[1]);
        c_text(c, ";\n");
        c_format(c, "      v%" PRIu32 " = xrl_left->length == xrl_right->length &&\n"
                    "          (!xrl_left->length || !memcmp(xrl_left->bytes, xrl_right->bytes, xrl_left->length));\n",
                 v->result);
        if (v->predicate == XR_LIR_NE)
            c_format(c, "      v%" PRIu32 " = !v%" PRIu32 ";\n", v->result, v->result);
        c_text(c, "    }\n");
        return true;
    }
    if (v->op == XR_LIR_PRINT) {
        c_print(c, v, source);
        return true;
    }
    if (v->op == XR_LIR_STRING_LEN || v->op == XR_LIR_STRING_BYTE_LEN) {
        c_text(c, "    { const XrtStringBacking *value = (const XrtStringBacking *)");
        c_value(c, v->operands[0]); c_text(c, ";\n");
        /* No allocation reaches PTRDIFF_MAX bytes, so a live String's byte
         * and rune counts both fit an i64 and reading them cannot fail. */
        if (v->op == XR_LIR_STRING_BYTE_LEN) c_format(c, "      v%" PRIu32 " = (int64_t)value->length;\n", v->result);
        else c_format(c, "      v%" PRIu32 " = (int64_t)value->runes;\n", v->result);
        c_text(c, "    }\n");
        return true;
    }
    return false;
}
