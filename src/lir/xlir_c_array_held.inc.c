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
 *   known unshared. Held values whose owners share one home never live at
 *   the same time, so they share these locals too, and an edge between them
 *   copies nothing; the C compiler then sees one view through a loop. Element reads and writes touch only these locals, so the C
 *   compiler sees an ordinary loop; an access whose index a branch proved
 *   below the view's length is not checked again, which leaves that loop free
 *   to vectorize. The backing length is written back only before a runtime
 *   write and at unhold; while held, nothing else reads it, and failure
 *   cleanup releases scalar elements without consulting it.
 *   A held String uses the same locals for its bytes plus a fifth counting
 *   the bytes that continue a character, so appending ASCII advances only the
 *   length, and a sixth that records unwritten appends. An append
 *   only advances the locals; the length, count, terminator and cleared hash
 *   cache are written back before anything else reads the String, before a
 *   runtime append and at unhold, so synchronous reads may still borrow the
 *   held String directly.
 */
static bool c_held(LirC *c, uint32_t value) {
    return xr_lir_value_held(c->request->module, (XrLirValue){c->request->module, c->function.id, value});
}
static XrLirType c_held_element(LirC *c, uint32_t value) {
    XrLirArrayShape shape = {0};
    XrLirStatus status = xr_lir_array_shape_view(c->request->module,
        (XrLirValue){c->request->module, c->function.id, value}, &shape);
    XR_CHECK(status == XR_LIR_OK && xr_lir_array_holdable(shape.element), "a held Array has fixed scalar elements");
    return shape.element;
}
/* The held value whose view locals a held value uses: the first held value
 * with the same owner home, all landing values sharing the caller's. */
static uint32_t c_held_slot(LirC *c, uint32_t value) {
    return c->held_slots && value <= c->view.value_count && c->held_slots[value] ? c->held_slots[value] : value;
}
static void c_held_declarations(LirC *c) {
    xr_compile_resources_free(c->held_slots); c->held_slots = NULL;
    if (!c->homes || !c->homes->values) return;
    size_t owners = c->homes->frame.slot_count;
    void *slots = NULL, *firsts = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)c->view.value_count + 1,
            sizeof(uint32_t), &slots)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, owners + 2, sizeof(uint32_t), &firsts))) {
        xr_compile_resources_free(slots); xr_compile_resources_free(firsts);
        return;
    }
    c->held_slots = slots;
    uint32_t *first = firsts;
    for (uint32_t id = 1; id <= c->view.value_count && c_request_poll(c); ++id) {
        if (!c_held(c, id)) continue;
        const XrLirValueHome *home = &c->homes->values[id];
        size_t key = home->landing ? owners + 1 : home->first_owner;
        XR_CHECK(key <= owners + 1, "a held owner has a frame home or the landing");
        if (!first[key]) first[key] = id;
        c->held_slots[id] = first[key];
        if (first[key] != id) continue;
        c_format(c, "    unsigned char *xrl_he%" PRIu32 " = NULL; size_t xrl_hn%" PRIu32 " = 0, xrl_hc%" PRIu32
            " = 0, xrl_hr%" PRIu32 " = 0; bool xrl_hu%" PRIu32 " = false, xrl_hd%" PRIu32 " = false;\n",
            id, id, id, id, id, id);
        c_format(c, "    (void)xrl_he%" PRIu32 "; (void)xrl_hn%" PRIu32 "; (void)xrl_hc%" PRIu32 "; (void)xrl_hr%" PRIu32
            "; (void)xrl_hu%" PRIu32 "; (void)xrl_hd%" PRIu32 ";\n", id, id, id, id, id, id);
    }
    xr_compile_resources_free(firsts);
}
static void c_held_entry(LirC *c, uint32_t header);
/* Views in different homes travel as a parallel copy: every source is read
 * before any target is written, so two held Arrays may exchange their
 * parameters. */
static void c_held_edge(LirC *c, const XrLirEdgeView *edge, const XrLirBlockView *target, uint32_t offset) {
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t a = 0; a < edge->argument_count && c_request_poll(c); ++a) {
            uint32_t param = target->parameters[a + offset];
            if (!c_held(c, param)) continue;
            uint32_t from = c_held_slot(c, edge->arguments[a]), to = c_held_slot(c, param);
            if (from == to) continue;
            if (!pass) {
                c_format(c, "    unsigned char *xrl_te%" PRIu32 " = xrl_he%" PRIu32 "; size_t xrl_tn%" PRIu32
                    " = xrl_hn%" PRIu32 ", xrl_tc%" PRIu32 " = xrl_hc%" PRIu32 ", xrl_tr%" PRIu32 " = xrl_hr%" PRIu32
                    ";", a, from, a, from, a, from, a, from);
                c_format(c, " bool xrl_tu%" PRIu32 " = xrl_hu%" PRIu32 ", xrl_td%" PRIu32 " = xrl_hd%" PRIu32 ";\n",
                    a, from, a, from);
            } else {
                c_format(c, "    xrl_he%" PRIu32 " = xrl_te%" PRIu32 "; xrl_hn%" PRIu32 " = xrl_tn%" PRIu32
                    "; xrl_hc%" PRIu32 " = xrl_tc%" PRIu32 "; xrl_hr%" PRIu32 " = xrl_tr%" PRIu32 ";", to, a, to, a, to, a, to, a);
                c_format(c, " xrl_hu%" PRIu32 " = xrl_tu%" PRIu32 "; xrl_hd%" PRIu32 " = xrl_td%" PRIu32 ";\n",
                    to, a, to, a);
            }
        }
    c_held_entry(c, edge->target);
}
/* Hold and unhold move the owner only between distinct homes; along a
 * stationary chain both values name one slot. */
static void c_held_move(LirC *c, uint32_t from, uint32_t to, uint32_t source) {
    const XrLirValueHome *origin = &c->homes->values[from], *destination = &c->homes->values[to];
    /* The landing chain never leaves the caller's landing. */
    XR_CHECK(origin->landing == destination->landing, "a hold stays on or off the landing chain");
    if (origin->landing) return;
    XR_CHECK(origin->owner_count == 1 && destination->owner_count == 1 && !origin->parameter &&
        !destination->parameter, "held Array transfers stay between local owner homes");
    if (origin->first_owner == destination->first_owner) return;
    c_format(c, "    { XrtManagedStatus status = xrt_place_frame_move_replace(xrl_frame, %zu, %zu);\n",
        destination->first_owner, origin->first_owner);
    c_array_require(c, source);
    c_text(c, "    }\n");
}
static void c_held_load(LirC *c, uint32_t value) {
    uint32_t s = c_held_slot(c, value);
    c_text(c, "    { XrtArrayBacking *array = (XrtArrayBacking *)"); c_value(c, value);
    c_format(c, ";\n      xrl_he%" PRIu32 " = array->elements; xrl_hn%" PRIu32 " = array->length; xrl_hc%" PRIu32
        " = array->capacity; }\n", s, s, s);
}
static void c_held_flush(LirC *c, uint32_t value) {
    c_text(c, "    ((XrtArrayBacking *)"); c_value(c, value);
    c_format(c, ")->length = xrl_hn%" PRIu32 ";\n", c_held_slot(c, value));
}
/* The ordinary copy-on-write update through the owner's home; the caller
 * completes the update and reloads the view, since the backing may move. */
static void c_held_runtime(LirC *c, uint32_t held, XrLirType element, const char *operation) {
    const XrLirValueHome *home = &c->homes->values[held];
    c_held_flush(c, held);
    if (home->landing)
        c_format(c, "    xrt_native_array_held_update_place((XrtPlace){.frame=xrl_result.frame, .slot=xrl_result.first_owner, "
            ".nulls=XRT_PLACE_NONNULL}, %s, xrl_result.frame, xrl_result.temporary_first_owner, &(XrtArrayUpdate){%s, ",
            c_array_kind(element), operation);
    else c_format(c, "    xrt_native_array_held_update_place((XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NONNULL}, "
        "%s, xrl_frame, %zu, &(XrtArrayUpdate){%s, ", home->first_owner, c_array_kind(element),
        home->temporary_first_owner, operation);
}
/* A write that cannot complete in place goes through the runtime update,
 * which leaves the owner unshared. */
static void c_held_update(LirC *c, const XrLirInstructionView *v, XrLirType element, uint32_t source) {
    uint32_t held = v->operands[0];
    bool set = v->op == XR_LIR_ARRAY_HELD_SET;
    c_held_runtime(c, held, element, set ? "XRT_ARRAY_UPDATE_SET" : "XRT_ARRAY_UPDATE_PUSH");
    if (set) c_value(c, v->operands[1]); else c_text(c, "0");
    c_text(c, ", "); c_array_item(c, element, v->operands[v->operand_count - 1]);
    c_format(c, "}, UINT32_C(%" PRIu32 "));\n", source);
    c_held_load(c, held);
}
/* Both branches of a held write leave the owner unshared. Restating it as a
 * constant lets the C compiler see that a loop's later iterations never take
 * the runtime path, so it can drop the test and the bounds checks there. */
static void c_held_unshared(LirC *c, uint32_t held) {
    c_format(c, "    xrl_hu%" PRIu32 " = true;\n", c_held_slot(c, held));
}
/* An instruction of a loop header computed again on an edge entering the
 * loop; the analysis admits only these, none of which reports a fault or
 * consumes an owner event. */
static void c_held_header_instruction(LirC *c, const XrLirInstructionView *v) {
    static const char *const predicates[] = {NULL, "==", "!=", "<", "<=", ">", ">="};
    switch (v->op) {
    case XR_LIR_ICMP:
        c_format(c, "    v%" PRIu32 " = ", v->result); c_value(c, v->operands[0]);
        c_format(c, " %s ", predicates[v->predicate]); c_value(c, v->operands[1]); c_text(c, ";\n");
        return;
    case XR_LIR_ARRAY_HELD_LEN:
        c_format(c, "    v%" PRIu32 " = (int64_t)xrl_hn%" PRIu32 ";\n", v->result, c_held_slot(c, v->operands[0]));
        return;
    case XR_LIR_STRING_HELD_LEN: {
        uint32_t s = c_held_slot(c, v->operands[0]);
        c_format(c, "    v%" PRIu32 " = (int64_t)(xrl_hn%" PRIu32 " - xrl_hr%" PRIu32 ");\n", v->result, s, s);
        return;
    }
    default:
        c_integer(c, v);
        return;
    }
}
/* On an edge entering a loop that writes these views on every iteration,
 * evaluate the loop's branch with the entry values; when it enters the body,
 * make each owner unshared before the first write. A loop that runs no
 * iteration copies nothing, as its first write would not have either. */
static void c_held_entry(LirC *c, uint32_t header) {
    const XrLirHeldFacts *facts = &c->held_facts;
    uint32_t count = xr_lir_held_entry_count(facts, c->block, header);
    if (!count) return;
    const uint32_t *views = facts->entry_view + facts->entry_first[header];
    c_text(c, "    if (");
    for (uint32_t i = 0; i < count; ++i) c_format(c, "%s!xrl_hu%" PRIu32, i ? " || " : "", c_held_slot(c, views[i]));
    c_text(c, ") {\n");
    XrLirBlock block = {c->request->module, c->function.id, header};
    XrLirBlockView view;
    xr_lir_block_view(c->request->module, block, &view);
    for (uint32_t i = 0; i + 1 < view.instruction_count && c_request_poll(c); ++i) {
        XrLirInstructionView v;
        xr_lir_instruction_view(c->request->module, block, i, &v);
        c_held_header_instruction(c, &v);
    }
    XrLirInstructionView branch;
    xr_lir_instruction_view(c->request->module, block, view.instruction_count - 1, &branch);
    c_text(c, facts->entry_body[header] ? "    if (!" : "    if ("); c_value(c, branch.operands[0]); c_text(c, ") {\n");
    for (uint32_t i = 0; i < count && c_request_poll(c); ++i) {
        uint32_t held = views[i], s = c_held_slot(c, held);
        XrLirType element = c_held_element(c, held);
        c_format(c, "    if (!xrl_hu%" PRIu32 ") {\n", s);
        c_held_runtime(c, held, element, "XRT_ARRAY_UPDATE_UNSHARE");
        c_format(c, "0, {%s, {0}}}, UINT32_C(0));\n", c_array_kind(element));
        c_held_load(c, held);
        c_format(c, "    xrl_hu%" PRIu32 " = true;\n    }\n", s);
    }
    c_text(c, "    }\n    }\n");
}
static void c_held_text_load(LirC *c, uint32_t value) {
    uint32_t s = c_held_slot(c, value);
    c_text(c, "    { XrtStringBacking *text = (XrtStringBacking *)"); c_value(c, value);
    c_format(c, ";\n      xrl_he%" PRIu32 " = (unsigned char *)text->bytes; xrl_hn%" PRIu32 " = text->length; xrl_hc%"
        PRIu32 " = text->capacity; xrl_hr%" PRIu32 " = text->length - text->runes; }\n", s, s, s, s);
}
/* An in-place append leaves the backing fields to a later write-back. */
static void c_held_text_store(LirC *c, uint32_t value) {
    c_format(c, "    xrl_hd%" PRIu32 " = true;\n", c_held_slot(c, value));
}
/* Only an unshared owner can have been appended to; a shared one is unchanged. */
static void c_held_text_flush(LirC *c, uint32_t value) {
    uint32_t s = c_held_slot(c, value);
    c_format(c, "    if (xrl_hd%" PRIu32 ") { XrtStringBacking *text = (XrtStringBacking *)", s); c_value(c, value);
    c_format(c, ";\n      text->length = xrl_hn%" PRIu32 "; text->runes = xrl_hn%" PRIu32 " - xrl_hr%" PRIu32 "; text->bytes[xrl_hn%"
        PRIu32 "] = 0;\n      atomic_store_explicit(&text->cached_hash, 0, memory_order_relaxed); xrl_hd%" PRIu32
        " = false; }\n", s, s, s, s, s);
}
static bool c_held_text(LirC *c, uint32_t value) {
    XrLirType type = XR_LIR_TYPE_INVALID;
    return value && c_held(c, value) && xr_lir_value_type(c->request->module,
        (XrLirValue){c->request->module, c->function.id, value}, &type) == XR_LIR_OK && type == XR_LIR_STRING;
}
/* Every read of a held String outside its own chain operations sees its
 * written-back fields. */
static void c_held_text_reads(LirC *c, const XrLirInstructionView *v) {
    bool chain = v->op >= XR_LIR_STRING_HOLD && v->op <= XR_LIR_STRING_HELD_LEN;
    for (uint32_t a = chain ? 1 : 0; a < v->operand_count && c_request_poll(c); ++a)
        if (c_held_text(c, v->operands[a]) && (v->op != XR_LIR_STRING_HELD_LEN && v->op != XR_LIR_STRING_UNHOLD))
            c_held_text_flush(c, v->operands[a]);
}
/* A literal suffix is copied from its constant bytes; any other suffix from
 * its backing, which a held chain never aliases. A suffix carried unchanged
 * through a loop is a literal made before it or a retained copy of one,
 * copied the same way, or a String whose bytes and lengths are read once
 * per entry into the loop. */
static void c_held_text_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    uint32_t held = v->operands[0], hs = c_held_slot(c, held);
    switch (v->op) {
    case XR_LIR_STRING_HOLD:
        if (!c_landing(c, v->result)) c_values_ensure(c, source);
        c_held_move(c, held, v->result, source);
        c_held_text_load(c, v->result);
        c_format(c, "    xrl_hd%" PRIu32 " = false;\n", c_held_slot(c, v->result));
        c_format(c, "    xrl_hu%" PRIu32 " = atomic_load_explicit(&((XrtStringBacking *)", c_held_slot(c, v->result));
        c_value(c, v->result); c_text(c, ")->managed.references, memory_order_relaxed) == 1;\n");
        return;
    case XR_LIR_STRING_UNHOLD:
        if (!c_landing(c, v->result)) c_values_ensure(c, source);
        c_held_text_flush(c, held);
        c_held_move(c, held, v->result, source);
        return;
    case XR_LIR_STRING_HELD_LEN:
        c_format(c, "    v%" PRIu32 " = (int64_t)(xrl_hn%" PRIu32 " - xrl_hr%" PRIu32 ");\n", v->result, hs, hs);
        return;
    case XR_LIR_STRING_HELD_APPEND: {
        const XrLirFunctionData *function = &c->request->module->functions[c->function.id - 1];
        const XrLirInstructionView *literal = xr_lir_internal_value_definition(function, v->operands[1]);
        if (literal && literal->op != XR_LIR_STRING_LITERAL) literal = NULL;
        uint32_t read = xr_lir_loop_read(&c->loop_reads, c->block, c->instruction - 1);
        bool kept = !literal && read && c->loop_reads.kind[read - 1] == XR_LIR_LOOP_READ_APPEND_SUFFIX;
        uint64_t ordinal = literal ? literal->bits : kept ? c->loop_reads.literal[read - 1] : 0;
        bool constant = ordinal != 0;
        kept = kept && !constant;
        size_t length = 0, continuing = 0;
        if (constant) {
            const XrLirLiteralData *bytes = &c->request->module->literals[ordinal - 1];
            length = bytes->length;
            for (size_t i = 0; i < length; ++i) continuing += ((unsigned char)bytes->bytes[i] & 0xC0u) == 0x80u;
            c_format(c, "    if (xrl_hu%" PRIu32 " && UINT64_C(%zu) < xrl_hc%" PRIu32 " - xrl_hn%" PRIu32 ") {\n",
                hs, length, hs, hs);
            if (length) {
                c_format(c, "    memcpy(xrl_he%" PRIu32 " + xrl_hn%" PRIu32 ", xrl_literal%" PRIu64 ", %zu);\n",
                    hs, hs, ordinal, length);
                c_format(c, "    xrl_hn%" PRIu32 " += %zu;\n", hs, length);
                if (continuing) c_format(c, "    xrl_hr%" PRIu32 " += %zu;\n", hs, continuing);
                c_held_text_store(c, held);
            }
        } else if (kept) {
            uint32_t r = read - 1;
            c_format(c, "    if (!xrl_mm%" PRIu32 ") { const XrtStringBacking *xrl_suffix = (const XrtStringBacking *)", r);
            c_value(c, v->operands[1]);
            c_format(c, ";\n      xrl_sb%" PRIu32 " = (const unsigned char *)xrl_suffix->bytes; xrl_sn%" PRIu32
                " = xrl_suffix->length; xrl_sr%" PRIu32 " = xrl_suffix->length - xrl_suffix->runes;\n", r, r, r);
            c_format(c, "      xrt_string_bytes_words(xrl_sw%" PRIu32 ", xrl_sb%" PRIu32 ", xrl_sn%" PRIu32 "); xrl_mm%"
                PRIu32 " = true; }\n", r, r, r, r);
            c_format(c, "    if (xrl_hu%" PRIu32 " && xrl_sn%" PRIu32 " < xrl_hc%" PRIu32 " - xrl_hn%" PRIu32 ") {\n",
                hs, r, hs, hs);
            c_format(c, "    xrt_string_bytes_put(xrl_he%" PRIu32 " + xrl_hn%" PRIu32 ", xrl_hc%" PRIu32 " - xrl_hn%" PRIu32
                ", xrl_sw%" PRIu32 ", xrl_sb%" PRIu32 ", xrl_sn%" PRIu32 ");\n", hs, hs, hs, hs, r, r, r);
            c_format(c, "    xrl_hn%" PRIu32 " += xrl_sn%" PRIu32 "; xrl_hr%" PRIu32 " += xrl_sr%" PRIu32 ";\n",
                hs, r, hs, r);
            c_held_text_store(c, held);
        } else {
            /* The suffix fields are read once: the byte copy may alias any
             * object, so reading them after it would load them again. */
            c_text(c, "    { const XrtStringBacking *xrl_suffix = (const XrtStringBacking *)"); c_value(c, v->operands[1]);
            c_text(c, ";\n    size_t xrl_sn = xrl_suffix->length, xrl_sr = xrl_sn - xrl_suffix->runes;\n");
            c_format(c, "    if (xrl_hu%" PRIu32 " && xrl_sn < xrl_hc%" PRIu32 " - xrl_hn%" PRIu32 ") {\n",
                hs, hs, hs);
            c_format(c, "    xrt_string_bytes_copy(xrl_he%" PRIu32 " + xrl_hn%" PRIu32
                ", (const unsigned char *)xrl_suffix->bytes, xrl_sn);\n", hs, hs);
            c_format(c, "    xrl_hn%" PRIu32 " += xrl_sn; xrl_hr%" PRIu32 " += xrl_sr;\n", hs, hs);
            c_held_text_store(c, held);
        }
        const XrLirValueHome *home = &c->homes->values[held];
        c_text(c, "    } else {\n");
        if (literal) c_values_literal_keeper(c, literal, source);
        c_held_text_flush(c, held);
        /* A landing String grows in its caller's slot, staging included. */
        if (home->landing)
            c_text(c, "    xrt_native_string_append_place((XrtPlace){.frame=xrl_result.frame, .slot=xrl_result.first_owner, "
                ".nulls=XRT_PLACE_NONNULL}, xrl_result.frame, xrl_result.temporary_first_owner, (const XrtStringBacking *)");
        else c_format(c, "    xrt_native_string_append_place((XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NONNULL}, "
            "xrl_frame, %zu, (const XrtStringBacking *)", home->first_owner, home->temporary_first_owner);
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        c_held_text_load(c, held);
        c_text(c, constant || kept ? "    }\n" : "    } }\n");
        c_held_unshared(c, held);
        return;
    }
    default:
        c_error(c, XR_LIR_C_INVALID_LIR, "held String operation is unknown");
        return;
    }
}
static void c_held_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (v->op >= XR_LIR_STRING_HOLD && v->op <= XR_LIR_STRING_HELD_LEN) { c_held_text_instruction(c, v, source); return; }
    uint32_t held = v->operands[0], hs = c_held_slot(c, held);
    XrLirType element = c_held_element(c, v->op == XR_LIR_ARRAY_HOLD ? v->result : held);
    const char *bounds = xr_lir_held_fact(&c->held_facts, c->block, c->instruction - 1, XR_LIR_HELD_IN_BOUNDS) ? NULL :
        "    if ((uint64_t)";
    bool unshared = xr_lir_held_fact(&c->held_facts, c->block, c->instruction - 1, XR_LIR_HELD_UNSHARED);
    switch (v->op) {
    case XR_LIR_ARRAY_HOLD:
        if (!c_landing(c, v->result)) c_values_ensure(c, source);
        c_held_move(c, held, v->result, source);
        c_held_load(c, v->result);
        c_format(c, "    xrl_hu%" PRIu32 " = atomic_load_explicit(&((XrtArrayBacking *)", c_held_slot(c, v->result));
        c_value(c, v->result); c_text(c, ")->managed.references, memory_order_relaxed) == 1;\n");
        return;
    case XR_LIR_ARRAY_UNHOLD:
        if (!c_landing(c, v->result)) c_values_ensure(c, source);
        c_held_flush(c, held);
        c_held_move(c, held, v->result, source);
        return;
    case XR_LIR_ARRAY_HELD_LEN:
        c_format(c, "    v%" PRIu32 " = (int64_t)xrl_hn%" PRIu32 ";\n", v->result, hs);
        return;
    case XR_LIR_ARRAY_HELD_GET:
        if (bounds) {
            c_text(c, bounds); c_value(c, v->operands[1]);
            c_format(c, " >= xrl_hn%" PRIu32 ") xrt_native_managed_failure(XRT_MANAGED_BOUNDS, UINT32_C(%" PRIu32 "));\n",
                hs, source);
        }
        if (element == XR_LIR_U8) {
            c_format(c, "    v%" PRIu32 " = xrl_he%" PRIu32 "[(size_t)", v->result, hs);
            c_value(c, v->operands[1]); c_text(c, "];\n");
        } else {
            c_format(c, "    memcpy(&v%" PRIu32 ", xrl_he%" PRIu32 " + (size_t)", v->result, hs);
            c_value(c, v->operands[1]);
            c_format(c, " * sizeof(v%" PRIu32 "), sizeof(v%" PRIu32 "));\n", v->result, v->result);
        }
        return;
    case XR_LIR_ARRAY_HELD_SET:
        if (bounds) {
            c_text(c, bounds); c_value(c, v->operands[1]);
            c_format(c, " >= xrl_hn%" PRIu32 ") xrt_native_managed_failure(XRT_MANAGED_BOUNDS, UINT32_C(%" PRIu32 "));\n",
                hs, source);
        }
        if (!unshared) c_format(c, "    if (xrl_hu%" PRIu32 ") {\n", hs);
        if (element == XR_LIR_U8) {
            c_format(c, "    xrl_he%" PRIu32 "[(size_t)", hs); c_value(c, v->operands[1]);
            c_text(c, "] = "); c_value(c, v->operands[2]); c_text(c, ";\n");
        } else {
            c_format(c, "    memcpy(xrl_he%" PRIu32 " + (size_t)", hs); c_value(c, v->operands[1]);
            c_text(c, " * sizeof("); c_value(c, v->operands[2]); c_text(c, "), &"); c_value(c, v->operands[2]);
            c_text(c, ", sizeof("); c_value(c, v->operands[2]); c_text(c, "));\n");
        }
        /* A loop entry already made the owner unshared. */
        if (unshared) return;
        c_text(c, "    } else {\n");
        c_held_update(c, v, element, source);
        c_text(c, "    }\n");
        c_held_unshared(c, held);
        return;
    case XR_LIR_ARRAY_HELD_PUSH:
        if (unshared) c_format(c, "    if (xrl_hn%" PRIu32 " < xrl_hc%" PRIu32 ") {\n", hs, hs);
        else c_format(c, "    if (xrl_hu%" PRIu32 " && xrl_hn%" PRIu32 " < xrl_hc%" PRIu32 ") {\n", hs, hs, hs);
        if (element == XR_LIR_U8) {
            c_format(c, "    xrl_he%" PRIu32 "[xrl_hn%" PRIu32 "] = ", hs, hs);
            c_value(c, v->operands[1]); c_text(c, ";\n");
        } else {
            c_format(c, "    memcpy(xrl_he%" PRIu32 " + xrl_hn%" PRIu32 " * sizeof(", hs, hs);
            c_value(c, v->operands[1]); c_text(c, "), &"); c_value(c, v->operands[1]);
            c_text(c, ", sizeof("); c_value(c, v->operands[1]); c_text(c, "));\n");
        }
        c_format(c, "    ++xrl_hn%" PRIu32 ";\n    } else {\n", hs);
        c_held_update(c, v, element, source);
        c_text(c, "    }\n");
        c_held_unshared(c, held);
        return;
    default:
        c_error(c, XR_LIR_C_INVALID_LIR, "held Array operation is unknown");
        return;
    }
}
