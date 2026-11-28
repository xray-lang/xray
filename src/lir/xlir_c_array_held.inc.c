/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_array_held.inc.c - Held Arrays as C locals beside their Frame owner
 *
 * KEY CONCEPT:
 *   A held value keeps its owner in its common home and borrows the backing
 *   through four locals: elements, length, capacity and whether the owner is
 *   known unshared. Element reads and writes touch only these locals, so the C
 *   compiler sees an ordinary loop. The backing length is written back only
 *   before a runtime write and at unhold; while held, nothing else reads it,
 *   and failure cleanup releases scalar elements without consulting it.
 */
static bool c_held(LirC *c, uint32_t value) {
    return xr_lir_array_held(c->request->module, (XrLirValue){c->request->module, c->function.id, value});
}
static XrLirType c_held_element(LirC *c, uint32_t value) {
    XrLirArrayShape shape = {0};
    XrLirStatus status = xr_lir_array_shape_view(c->request->module,
        (XrLirValue){c->request->module, c->function.id, value}, &shape);
    XR_CHECK(status == XR_LIR_OK && xr_lir_array_holdable(shape.element), "a held Array has fixed scalar elements");
    return shape.element;
}
static void c_held_declarations(LirC *c) {
    for (uint32_t id = 1; id <= c->view.value_count && c_request_poll(c); ++id) {
        if (!c_held(c, id)) continue;
        c_format(c, "    unsigned char *xrl_he%" PRIu32 " = NULL; size_t xrl_hn%" PRIu32 " = 0, xrl_hc%" PRIu32
            " = 0; bool xrl_hu%" PRIu32 " = false;\n", id, id, id, id);
        c_format(c, "    (void)xrl_he%" PRIu32 "; (void)xrl_hn%" PRIu32 "; (void)xrl_hc%" PRIu32 "; (void)xrl_hu%" PRIu32
            ";\n", id, id, id, id);
    }
}
/* Views travel as a parallel copy: every source is read before any target
 * is written, so two held Arrays may exchange their parameters. */
static void c_held_edge(LirC *c, const XrLirEdgeView *edge, const XrLirBlockView *target, uint32_t offset) {
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t a = 0; a < edge->argument_count && c_request_poll(c); ++a) {
            uint32_t from = edge->arguments[a], to = target->parameters[a + offset];
            if (from == to || !c_held(c, to)) continue;
            if (!pass)
                c_format(c, "    unsigned char *xrl_te%" PRIu32 " = xrl_he%" PRIu32 "; size_t xrl_tn%" PRIu32
                    " = xrl_hn%" PRIu32 ", xrl_tc%" PRIu32 " = xrl_hc%" PRIu32 "; bool xrl_tu%" PRIu32 " = xrl_hu%"
                    PRIu32 ";\n", a, from, a, from, a, from, a, from);
            else
                c_format(c, "    xrl_he%" PRIu32 " = xrl_te%" PRIu32 "; xrl_hn%" PRIu32 " = xrl_tn%" PRIu32
                    "; xrl_hc%" PRIu32 " = xrl_tc%" PRIu32 "; xrl_hu%" PRIu32 " = xrl_tu%" PRIu32 ";\n",
                    to, a, to, a, to, a, to, a);
        }
}
/* Hold and unhold move the owner only between distinct homes; along a
 * stationary chain both values name one slot. */
static void c_held_move(LirC *c, uint32_t from, uint32_t to, uint32_t source) {
    const XrLirValueHome *origin = &c->homes->values[from], *destination = &c->homes->values[to];
    XR_CHECK(origin->owner_count == 1 && destination->owner_count == 1 && !origin->parameter &&
        !destination->parameter, "held Array transfers stay between local owner homes");
    if (origin->first_owner == destination->first_owner) return;
    c_format(c, "    { XrtManagedStatus status = xrt_place_frame_move_replace(xrl_frame, %zu, %zu);\n",
        destination->first_owner, origin->first_owner);
    c_array_require(c, source);
    c_text(c, "    }\n");
}
static void c_held_load(LirC *c, uint32_t value) {
    c_text(c, "    { XrtArrayBacking *array = (XrtArrayBacking *)"); c_value(c, value);
    c_format(c, ";\n      xrl_he%" PRIu32 " = array->elements; xrl_hn%" PRIu32 " = array->length; xrl_hc%" PRIu32
        " = array->capacity; }\n", value, value, value);
}
static void c_held_flush(LirC *c, uint32_t value) {
    c_text(c, "    ((XrtArrayBacking *)"); c_value(c, value);
    c_format(c, ")->length = xrl_hn%" PRIu32 ";\n", value);
}
/* A write that cannot complete in place goes through the owner's home with
 * the ordinary copy-on-write update, then reloads the view. The update leaves
 * the owner unshared. */
static void c_held_update(LirC *c, const XrLirInstructionView *v, XrLirType element, uint32_t source) {
    uint32_t held = v->operands[0];
    const XrLirValueHome *home = &c->homes->values[held];
    bool set = v->op == XR_LIR_ARRAY_HELD_SET;
    c_held_flush(c, held);
    c_format(c, "    xrt_native_array_held_update_place((XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NONNULL}, "
        "%s, xrl_frame, %zu, &(XrtArrayUpdate){%s, ", home->first_owner, c_array_kind(element),
        home->temporary_first_owner, set ? "XRT_ARRAY_UPDATE_SET" : "XRT_ARRAY_UPDATE_PUSH");
    if (set) c_value(c, v->operands[1]); else c_text(c, "0");
    c_text(c, ", "); c_array_item(c, element, v->operands[v->operand_count - 1]);
    c_format(c, "}, UINT32_C(%" PRIu32 "));\n", source);
    c_held_load(c, held);
}
/* Both branches of a held write leave the owner unshared. Restating it as a
 * constant lets the C compiler see that a loop's later iterations never take
 * the runtime path, so it can drop the test and the bounds checks there. */
static void c_held_unshared(LirC *c, uint32_t held) {
    c_format(c, "    xrl_hu%" PRIu32 " = true;\n", held);
}
static void c_held_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    uint32_t held = v->operands[0];
    XrLirType element = c_held_element(c, v->op == XR_LIR_ARRAY_HOLD ? v->result : held);
    const char *bounds = "    if ((uint64_t)";
    switch (v->op) {
    case XR_LIR_ARRAY_HOLD:
        c_values_ensure(c, source);
        c_held_move(c, held, v->result, source);
        c_held_load(c, v->result);
        c_format(c, "    xrl_hu%" PRIu32 " = atomic_load_explicit(&((XrtArrayBacking *)", v->result);
        c_value(c, v->result); c_text(c, ")->managed.references, memory_order_relaxed) == 1;\n");
        return;
    case XR_LIR_ARRAY_UNHOLD:
        c_values_ensure(c, source);
        c_held_flush(c, held);
        c_held_move(c, held, v->result, source);
        return;
    case XR_LIR_ARRAY_HELD_LEN:
        c_format(c, "    v%" PRIu32 " = (int64_t)xrl_hn%" PRIu32 ";\n", v->result, held);
        return;
    case XR_LIR_ARRAY_HELD_GET:
        c_text(c, bounds); c_value(c, v->operands[1]);
        c_format(c, " >= xrl_hn%" PRIu32 ") xrt_native_managed_failure(XRT_MANAGED_BOUNDS, UINT32_C(%" PRIu32 "));\n",
            held, source);
        if (element == XR_LIR_U8) {
            c_format(c, "    v%" PRIu32 " = xrl_he%" PRIu32 "[(size_t)", v->result, held);
            c_value(c, v->operands[1]); c_text(c, "];\n");
        } else {
            c_format(c, "    memcpy(&v%" PRIu32 ", xrl_he%" PRIu32 " + (size_t)", v->result, held);
            c_value(c, v->operands[1]);
            c_format(c, " * sizeof(v%" PRIu32 "), sizeof(v%" PRIu32 "));\n", v->result, v->result);
        }
        return;
    case XR_LIR_ARRAY_HELD_SET:
        c_text(c, bounds); c_value(c, v->operands[1]);
        c_format(c, " >= xrl_hn%" PRIu32 ") xrt_native_managed_failure(XRT_MANAGED_BOUNDS, UINT32_C(%" PRIu32 "));\n",
            held, source);
        c_format(c, "    if (xrl_hu%" PRIu32 ") {\n", held);
        if (element == XR_LIR_U8) {
            c_format(c, "    xrl_he%" PRIu32 "[(size_t)", held); c_value(c, v->operands[1]);
            c_text(c, "] = "); c_value(c, v->operands[2]); c_text(c, ";\n");
        } else {
            c_format(c, "    memcpy(xrl_he%" PRIu32 " + (size_t)", held); c_value(c, v->operands[1]);
            c_text(c, " * sizeof("); c_value(c, v->operands[2]); c_text(c, "), &"); c_value(c, v->operands[2]);
            c_text(c, ", sizeof("); c_value(c, v->operands[2]); c_text(c, "));\n");
        }
        c_text(c, "    } else {\n");
        c_held_update(c, v, element, source);
        c_text(c, "    }\n");
        c_held_unshared(c, held);
        return;
    case XR_LIR_ARRAY_HELD_PUSH:
        c_format(c, "    if (xrl_hu%" PRIu32 " && xrl_hn%" PRIu32 " < xrl_hc%" PRIu32 ") {\n", held, held, held);
        if (element == XR_LIR_U8) {
            c_format(c, "    xrl_he%" PRIu32 "[xrl_hn%" PRIu32 "] = ", held, held);
            c_value(c, v->operands[1]); c_text(c, ";\n");
        } else {
            c_format(c, "    memcpy(xrl_he%" PRIu32 " + xrl_hn%" PRIu32 " * sizeof(", held, held);
            c_value(c, v->operands[1]); c_text(c, "), &"); c_value(c, v->operands[1]);
            c_text(c, ", sizeof("); c_value(c, v->operands[1]); c_text(c, "));\n");
        }
        c_format(c, "    ++xrl_hn%" PRIu32 ";\n    } else {\n", held);
        c_held_update(c, v, element, source);
        c_text(c, "    }\n");
        c_held_unshared(c, held);
        return;
    default:
        c_error(c, XR_LIR_C_INVALID_LIR, "held Array operation is unknown");
        return;
    }
}
