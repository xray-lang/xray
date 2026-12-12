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
 *   to vectorize. After an inline push, the backing length is written back
 *   before a runtime write or at unhold. A view used only for reads may point
 *   at shared storage and must leave that backing untouched.
 *   A held String uses the same locals for its bytes plus a fifth counting
 *   the bytes that continue a character, so appending ASCII advances only the
 *   length, and a sixth that records an append since the last write-back.
 *   An append only advances the locals; the length, count, terminator and
 *   cleared hash cache are written back before anything else reads the
 *   String, before a runtime append and at unhold, so synchronous reads may
 *   still borrow the held String directly.
 *   The runtime call a held write, push or append falls back to, and a loop
 *   entry's check, sit after the function's blocks: the hot path tests once
 *   and jumps there, and that code jumps back. A C compiler that keeps
 *   source order, as MSVC largely does, then lays a loop out as one run of
 *   its hot path, without cold code between its instructions or a taken
 *   jump around that code on each iteration.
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
/* An out-of-line path starts at its label, which the hot path jumps to. */
static uint32_t c_cold_label(LirC *c) {
    return ++c->cold_count;
}
static size_t c_cold_open(LirC *c, uint32_t label) {
    size_t start = c->length;
    c_format(c, "xrl_cold%" PRIu32 ": ;\n", label);
    return start;
}
/* Move the text emitted since the path opened, which ends in a jump, to the
 * function's out-of-line section. */
static void c_cold_cut(LirC *c, size_t start) {
    if (c->status != XR_LIR_C_OK) return;
    XR_DCHECK(start <= c->length, "an out-of-line path starts in the current text");
    size_t length = c->length - start;
    if (length > SIZE_MAX - c->cold_length) {
        c_error(c, XR_LIR_C_OVERFLOW, "C text exceeds machine capacity");
        return;
    }
    if (c->cold_length + length > c->cold_capacity) {
        size_t grown = c->cold_capacity ? c->cold_capacity : 1024;
        while (grown < c->cold_length + length && grown <= SIZE_MAX / 2) grown *= 2;
        if (grown < c->cold_length + length) grown = c->cold_length + length;
        void *memory = c->cold;
        if (!c_resource(c, xr_compile_resources_resize(c->request->resources, &memory, grown))) return;
        c->cold = memory;
        c->cold_capacity = grown;
    }
    memcpy(c->cold + c->cold_length, c->text + start, length);
    c->cold_length += length;
    c->length = start;
    c->text[start] = '\0';
}
/* Close a path that resumes the hot path right after its test. */
static void c_cold_return(LirC *c, uint32_t label, size_t start) {
    c_format(c, "    goto xrl_warm%" PRIu32 ";\n", label);
    c_cold_cut(c, start);
    c_format(c, "xrl_warm%" PRIu32 ": ;\n", label);
}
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
        " = array->capacity; }\n    xrl_hd%" PRIu32 " = false;\n", s, s, s, s);
}
static void c_held_flush(LirC *c, uint32_t value) {
    uint32_t s = c_held_slot(c, value);
    c_format(c, "    if (xrl_hd%" PRIu32 ") { ((XrtArrayBacking *)", s); c_value(c, value);
    c_format(c, ")->length = xrl_hn%" PRIu32 "; xrl_hd%" PRIu32 " = false; }\n", s, s);
}
/* The ordinary copy-on-write update through the owner's home; the caller
 * completes the update and reloads the view, since the backing may move. */
static void c_held_runtime(LirC *c, uint32_t held, XrLirType element, const char *operation) {
    const XrLirValueHome *home = &c->homes->values[held];
    c_held_flush(c, held);
    if (home->landing)
        c_format(c, "    { XrtManagedStatus xrl_held_status = xrt_native_array_held_update_place((XrtPlace){.frame=xrl_result.frame, .slot=xrl_result.first_owner, "
            ".nulls=XRT_PLACE_NONNULL}, %s, &(XrtArrayUpdate){%s, ", c_array_kind(element), operation);
    else c_format(c, "    { XrtManagedStatus xrl_held_status = xrt_native_array_held_update_place((XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NONNULL}, "
        "%s, &(XrtArrayUpdate){%s, ", home->first_owner, c_array_kind(element), operation);
}
/* A failed access transfers the held owner without publishing a result,
 * reloading the view, or marking its backing unique. */
static void c_held_failure(LirC *c, const char *failure, uint32_t source, uint32_t status) {
    if (!status) {
        c_format(c, " xrt_native_managed_failure(%s, UINT32_C(%" PRIu32 "));\n", failure, source);
        return;
    }
    c_format(c, " { v%" PRIu32 " = (uint8_t)xrt_fail_managed(%s, %s, UINT32_C(%" PRIu32
        ")); goto xrl_held_failed%" PRIu32 "; }\n", status, c_exec(c), failure, source, status);
    c->held_jumped = true;
}
/* A write that cannot complete in place goes through the runtime update,
 * which leaves the owner unshared. */
static void c_held_update(LirC *c, const XrLirInstructionView *v, XrLirType element, uint32_t source) {
    uint32_t held = v->operands[0];
    bool set = v->op == XR_LIR_ARRAY_HELD_SET;
    c_held_runtime(c, held, element, set ? "XRT_ARRAY_UPDATE_SET" : "XRT_ARRAY_UPDATE_PUSH");
    if (set) c_value(c, v->operands[1]); else c_text(c, "0");
    c_text(c, ", "); c_array_item(c, element, v->operands[v->operand_count - 1]);
    c_format(c, "}, UINT32_C(%" PRIu32 "));\n    if (xrl_held_status != XRT_MANAGED_OK)", source);
    c_held_failure(c, "xrl_held_status", source, c_array_status(c));
    c_text(c, "    }\n");
    c_held_load(c, held);
}
/* Both branches of a held write leave the owner unshared. Restating it as a
 * constant lets the C compiler see that a loop's later iterations never take
 * the runtime path, so it can drop the test and the bounds checks there. */
static void c_held_unshared(LirC *c, uint32_t held) {
    c_format(c, "    xrl_hu%" PRIu32 " = true;\n", c_held_slot(c, held));
}
/* An instruction of a block that a loop entry's check computes again; the
 * analysis admits only these, none of which reports a fault or consumes an
 * owner event. Its result is not live on the entering edge, since only
 * blocks of the loop define it. A held length after the entered header
 * reads the view the check makes unshared, given as view. */
static void c_held_header_instruction(LirC *c, const XrLirInstructionView *v, uint32_t view) {
    switch (v->op) {
    case XR_LIR_ICMP:
        if (c_fused(c, v->result)) return;
        c_format(c, "    v%" PRIu32 " = ", v->result); c_value(c, v->operands[0]);
        c_format(c, " %s ", c_predicates[v->predicate]); c_value(c, v->operands[1]); c_text(c, ";\n");
        return;
    case XR_LIR_ARRAY_HELD_LEN:
        c_format(c, "    v%" PRIu32 " = (int64_t)xrl_hn%" PRIu32 ";\n", v->result,
            c_held_slot(c, view ? view : v->operands[0]));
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
/* Compute a block again for a loop entry's check, and when its terminator
 * branches, open the side that leads on through the given edge; returns
 * whether it opened one. */
static bool c_held_evaluate(LirC *c, uint32_t id, uint8_t edge, uint32_t view) {
    XrLirBlock block = {c->request->module, c->function.id, id};
    XrLirBlockView shape;
    xr_lir_block_view(c->request->module, block, &shape);
    for (uint32_t i = 0; i + 1 < shape.instruction_count && c_request_poll(c); ++i) {
        XrLirInstructionView v;
        xr_lir_instruction_view(c->request->module, block, i, &v);
        c_held_header_instruction(c, &v, view);
    }
    XrLirInstructionView branch;
    xr_lir_instruction_view(c->request->module, block, shape.instruction_count - 1, &branch);
    if (branch.op != XR_LIR_CONDBR) return false;
    c_text(c, "    if ("); c_condition(c, branch.operands[0], edge != 0); c_text(c, ") {\n");
    return true;
}
/* The integer parameters a block the check computes again receives along
 * the edge it is entered through; the others never reach a branch it
 * evaluates, and one that names another value has nothing to assign. */
static void c_held_step_parameters(LirC *c, uint32_t from, uint8_t edge, uint32_t id) {
    XrLirBlock source = {c->request->module, c->function.id, from}, target = {c->request->module, c->function.id, id};
    XrLirBlockView shape, block;
    xr_lir_block_view(c->request->module, source, &shape);
    xr_lir_block_view(c->request->module, target, &block);
    XrLirInstructionView term;
    xr_lir_instruction_view(c->request->module, source, shape.instruction_count - 1, &term);
    uint32_t offset = xr_lir_edge_parameter_offset(&term, edge);
    for (uint32_t a = 0; a < term.edges[edge].argument_count && c_request_poll(c); ++a) {
        uint32_t parameter = block.parameters[a + offset];
        XrLirType type = c_value_type(c, parameter);
        if (type < XR_LIR_I1 || type > XR_LIR_U64 || c_aliased(c, parameter)) continue;
        c_format(c, "    v%" PRIu32 " = ", parameter); c_value(c, term.edges[edge].arguments[a]); c_text(c, ";\n");
    }
}
/* One loop entry's check: the entered header's branch with the entry
 * values, then each block on the way to the loop that writes, until that
 * loop's own branch; when every branch leads on, make the owner unshared.
 * The copy keeps the length, so the C compiler still sees it unchanged
 * across the loop. */
static void c_held_entry_check(LirC *c, uint32_t header, uint32_t entry) {
    const XrLirHeldFacts *facts = &c->held_facts;
    uint32_t held = facts->entry_view[entry], s = c_held_slot(c, held);
    XrLirType element = c_held_element(c, held);
    uint32_t open = 1;
    c_format(c, "    if (!xrl_hu%" PRIu32 ") {\n", s);
    open += c_held_evaluate(c, header, facts->entry_body[header], 0);
    for (uint32_t k = facts->entry_step[entry]; k < facts->entry_step[entry + 1] && c_request_poll(c); ++k) {
        bool first = k == facts->entry_step[entry];
        c_held_step_parameters(c, first ? header : facts->step_block[k - 1],
            first ? facts->entry_body[header] : facts->step_edge[k - 1], facts->step_block[k]);
        open += c_held_evaluate(c, facts->step_block[k], facts->step_edge[k], held);
    }
    c_held_runtime(c, held, element, "XRT_ARRAY_UPDATE_UNSHARE");
    /* held_qualifies excludes every side exit, including failure edges. */
    c_format(c, "0, {%s, {0}}}, UINT32_C(0));\n    if (xrl_held_status != XRT_MANAGED_OK)", c_array_kind(element));
    c_held_failure(c, "xrl_held_status", 0, 0);
    c_text(c, "    }\n");
    c_text(c, "    { XrtArrayBacking *array = (XrtArrayBacking *)"); c_value(c, held);
    c_format(c, ";\n      xrl_he%" PRIu32 " = array->elements; xrl_hc%" PRIu32 " = array->capacity; }\n", s, s);
    c_format(c, "    xrl_hu%" PRIu32 " = true;\n", s);
    while (open--) c_text(c, "    }\n");
}
/* An edge whose loop entry check jumps back into it declares its copies in
 * an inner scope, so that jump skips no initialization. */
static bool c_held_entry_scope(LirC *c, uint32_t header) {
    bool entry = xr_lir_held_entry_count(&c->held_facts, c->block, header) != 0;
    if (entry) c_text(c, "    {\n");
    return entry;
}
/* Where the check rejoins the entering edge, its integer header parameters
 * are assigned again, constants written as themselves: the loop then starts
 * from values set in the one block that enters it, after anything the check
 * called, which C compilers need to transform the loop. The edge's sources
 * are defined outside the loop, so the check leaves them unchanged and the
 * assignments repeat the edge's copies. */
static void c_held_entry_values(LirC *c, const XrLirEdgeView *edge, const XrLirBlockView *target, uint32_t offset) {
    for (uint32_t a = 0; a < edge->argument_count && c_request_poll(c); ++a) {
        uint32_t parameter = target->parameters[a + offset];
        if (!c_plain_integer(c, parameter) || c_aliased(c, parameter) ||
            xr_lir_home_stationary_edge(c->homes, edge->arguments[a], parameter)) continue;
        c_format(c, "    v%" PRIu32 " = ", parameter);
        if (!c_integer_constant(c, edge->arguments[a])) c_value(c, edge->arguments[a]);
        c_text(c, ";\n");
    }
}
/* On an edge entering a loop whose writes skip the shared-owner test, run
 * its checks when some owner is not yet known unshared, out of line, and
 * rejoin the edge before it goes on into the loop. A loop that runs no
 * iteration copies nothing, as its first write would not have either. */
static void c_held_entry(LirC *c, const XrLirEdgeView *edge, const XrLirBlockView *target, uint32_t offset) {
    const XrLirHeldFacts *facts = &c->held_facts;
    uint32_t header = edge->target;
    uint32_t count = xr_lir_held_entry_count(facts, c->block, header);
    if (!count) return;
    uint32_t first = facts->entry_first[header], label = c_cold_label(c);
    c_text(c, "    if (");
    for (uint32_t e = 0; e < count; ++e)
        c_format(c, "%s!xrl_hu%" PRIu32, e ? " || " : "", c_held_slot(c, facts->entry_view[first + e]));
    c_format(c, ") goto xrl_cold%" PRIu32 ";\n", label);
    size_t start = c_cold_open(c, label);
    for (uint32_t e = first; e < first + count && c_request_poll(c); ++e) c_held_entry_check(c, header, e);
    c_cold_return(c, label, start);
    c_held_entry_values(c, edge, target, offset);
}
static void c_held_text_load(LirC *c, uint32_t value) {
    uint32_t s = c_held_slot(c, value);
    c_text(c, "    { XrtStringBacking *text = (XrtStringBacking *)"); c_value(c, value);
    c_format(c, ";\n      xrl_he%" PRIu32 " = (unsigned char *)text->bytes; xrl_hn%" PRIu32 " = text->length; xrl_hc%"
        PRIu32 " = text->capacity; xrl_hr%" PRIu32 " = text->length - text->runes; }\n", s, s, s, s);
}
/* An append leaves the backing fields to a later write-back. It is recorded
 * after both of its paths have rejoined: one that went through the runtime
 * has written the fields already, so its write-back repeats them, but the
 * flag is then the same constant on both paths. Recorded only on the in-place
 * path, it would be a loop-carried record of which path the last append took,
 * kept alive by the next append's runtime path: a compare and a conditional
 * set per append, which on Apple M1 compete with the loop's own compares and
 * branches for the three units that execute them. */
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
    case XR_LIR_STRING_HELD_DROP:
        c_held_text_flush(c, held);
        /* The caller retires a failed result landing, even when the
         * callee failed before entry. A local slot ends here. */
        if (!c_landing(c, held)) c_frame_owner_clear(c, "    ", c->homes->values[held].first_owner);
        return;
    case XR_LIR_STRING_HELD_LEN:
        c_format(c, "    v%" PRIu32 " = (int64_t)(xrl_hn%" PRIu32 " - xrl_hr%" PRIu32 ");\n", v->result, hs, hs);
        return;
    case XR_LIR_STRING_HELD_APPEND: {
        uint32_t status = c_failure_status(c);
        if (status) c_format(c, "    v%" PRIu32 " = 0;\n", status);
        const XrLirFunctionData *function = &c->request->module->functions[c->function.id - 1];
        const XrLirInstructionView *literal = xr_lir_internal_value_definition(function, v->operands[1]);
        if (literal && literal->op != XR_LIR_STRING_LITERAL) literal = NULL;
        uint32_t read = xr_lir_loop_read(&c->loop_reads, c->block, c->instruction - 1);
        bool kept = !literal && read && c->loop_reads.kind[read - 1] == XR_LIR_LOOP_READ_APPEND_SUFFIX;
        uint64_t ordinal = literal ? literal->bits : kept ? c->loop_reads.literal[read - 1] : 0;
        bool constant = ordinal != 0;
        kept = kept && !constant;
        size_t length = 0, continuing = 0;
        uint32_t label = c_cold_label(c);
        if (constant) {
            const XrLirLiteralData *bytes = &c->request->module->literals[ordinal - 1];
            length = bytes->length;
            for (size_t i = 0; i < length; ++i) continuing += ((unsigned char)bytes->bytes[i] & 0xC0u) == 0x80u;
            c_format(c, "    if (!(xrl_hu%" PRIu32 " && UINT64_C(%zu) < xrl_hc%" PRIu32 " - xrl_hn%" PRIu32 ")) goto xrl_cold%"
                PRIu32 ";\n", hs, length, hs, hs, label);
            if (length) {
                c_format(c, "    memcpy(xrl_he%" PRIu32 " + xrl_hn%" PRIu32 ", xrl_literal%" PRIu64 ", %zu);\n",
                    hs, hs, ordinal, length);
                c_format(c, "    xrl_hn%" PRIu32 " += %zu;\n", hs, length);
                if (continuing) c_format(c, "    xrl_hr%" PRIu32 " += %zu;\n", hs, continuing);
            }
        } else if (kept) {
            uint32_t r = read - 1;
            c_format(c, "    if (!xrl_mm%" PRIu32 ") { const XrtStringBacking *xrl_suffix = (const XrtStringBacking *)", r);
            c_value(c, v->operands[1]);
            c_format(c, ";\n      xrl_sb%" PRIu32 " = (const unsigned char *)xrl_suffix->bytes; xrl_sn%" PRIu32
                " = xrl_suffix->length; xrl_sr%" PRIu32 " = xrl_suffix->length - xrl_suffix->runes;\n", r, r, r);
            c_format(c, "      xrt_string_bytes_words(xrl_sw%" PRIu32 ", xrl_sb%" PRIu32 ", xrl_sn%" PRIu32 "); xrl_mm%"
                PRIu32 " = true; }\n", r, r, r, r);
            c_format(c, "    if (!(xrl_hu%" PRIu32 " && xrl_sn%" PRIu32 " < xrl_hc%" PRIu32 " - xrl_hn%" PRIu32 ")) goto xrl_cold%"
                PRIu32 ";\n", hs, r, hs, hs, label);
            c_format(c, "    xrt_string_bytes_put(xrl_he%" PRIu32 " + xrl_hn%" PRIu32 ", xrl_hc%" PRIu32 " - xrl_hn%" PRIu32
                ", xrl_sw%" PRIu32 ", xrl_sb%" PRIu32 ", xrl_sn%" PRIu32 ");\n", hs, hs, hs, hs, r, r, r);
            c_format(c, "    xrl_hn%" PRIu32 " += xrl_sn%" PRIu32 "; xrl_hr%" PRIu32 " += xrl_sr%" PRIu32 ";\n",
                hs, r, hs, r);
        } else {
            /* The suffix fields are read once: the byte copy may alias any
             * object, so reading them after it would load them again. */
            c_text(c, "    { const XrtStringBacking *xrl_suffix = (const XrtStringBacking *)"); c_value(c, v->operands[1]);
            c_text(c, ";\n    size_t xrl_sn = xrl_suffix->length, xrl_sr = xrl_sn - xrl_suffix->runes;\n");
            c_format(c, "    if (!(xrl_hu%" PRIu32 " && xrl_sn < xrl_hc%" PRIu32 " - xrl_hn%" PRIu32 ")) goto xrl_cold%"
                PRIu32 ";\n", hs, hs, hs, label);
            c_format(c, "    xrt_string_bytes_copy(xrl_he%" PRIu32 " + xrl_hn%" PRIu32
                ", (const unsigned char *)xrl_suffix->bytes, xrl_sn);\n", hs, hs);
            c_format(c, "    xrl_hn%" PRIu32 " += xrl_sn; xrl_hr%" PRIu32 " += xrl_sr;\n", hs, hs);
            c_text(c, "    }\n");
        }
        const XrLirValueHome *home = &c->homes->values[held];
        /* The runtime append reads the suffix value itself, never the
         * scoped locals above. */
        size_t start = c_cold_open(c, label);
        if (literal) c_values_literal_keeper(c, literal, source);
        c_held_text_flush(c, held);
        /* A landing String grows in its caller's slot. */
        c_text(c, "    { XrtManagedStatus status = ");
        if (home->landing)
            c_text(c, "xrt_native_string_append_place((XrtPlace){.frame=xrl_result.frame, .slot=xrl_result.first_owner, "
                ".nulls=XRT_PLACE_NONNULL}, (const XrtStringBacking *)");
        else c_format(c, "xrt_native_string_append_place((XrtPlace){.frame=xrl_frame, .slot=%zu, .nulls=XRT_PLACE_NONNULL}, "
            "(const XrtStringBacking *)", home->first_owner);
        c_value(c, v->operands[1]);
        c_format(c, ", UINT32_C(%" PRIu32 "));\n", source);
        if (status) {
            c_text(c, "    if (status != XRT_MANAGED_OK)");
            c_held_failure(c, "status", source, status);
        } else c_binding_require(c, source);
        c_text(c, "    }\n");
        c_held_text_load(c, held);
        c_cold_return(c, label, start);
        /* An empty literal leaves nothing to write back on either path. */
        if (!constant || length) c_held_text_store(c, held);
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
    uint32_t status = c_array_status(c);
    if (status) c_format(c, "    v%" PRIu32 " = 0;\n", status);
    switch (v->op) {
    case XR_LIR_ARRAY_HELD_DROP:
        /* Only scalar element chains are holdable. Publishing the final
         * length also makes the frame cleanup independent of its view. */
        c_held_flush(c, held);
        /* The caller retires a failed result landing, even when the
         * callee failed before entry. A local slot ends here. */
        if (!c_landing(c, held)) c_frame_owner_clear(c, "    ", c->homes->values[held].first_owner);
        return;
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
            c_format(c, " >= xrl_hn%" PRIu32 ")", hs);
            c_held_failure(c, "XRT_MANAGED_BOUNDS", source, status);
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
    case XR_LIR_ARRAY_HELD_SET: {
        if (bounds) {
            c_text(c, bounds); c_value(c, v->operands[1]);
            c_format(c, " >= xrl_hn%" PRIu32 ")", hs);
            c_held_failure(c, "XRT_MANAGED_BOUNDS", source, status);
        }
        uint32_t label = unshared ? 0 : c_cold_label(c);
        if (!unshared) c_format(c, "    if (!xrl_hu%" PRIu32 ") goto xrl_cold%" PRIu32 ";\n", hs, label);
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
        size_t start = c_cold_open(c, label);
        c_held_update(c, v, element, source);
        c_cold_return(c, label, start);
        c_held_unshared(c, held);
        return;
    }
    case XR_LIR_ARRAY_HELD_PUSH: {
        uint32_t label = c_cold_label(c);
        if (unshared) c_format(c, "    if (xrl_hn%" PRIu32 " >= xrl_hc%" PRIu32 ") goto xrl_cold%" PRIu32 ";\n",
            hs, hs, label);
        else c_format(c, "    if (!xrl_hu%" PRIu32 " || xrl_hn%" PRIu32 " >= xrl_hc%" PRIu32 ") goto xrl_cold%" PRIu32
            ";\n", hs, hs, hs, label);
        if (element == XR_LIR_U8) {
            c_format(c, "    xrl_he%" PRIu32 "[xrl_hn%" PRIu32 "] = ", hs, hs);
            c_value(c, v->operands[1]); c_text(c, ";\n");
        } else {
            c_format(c, "    memcpy(xrl_he%" PRIu32 " + xrl_hn%" PRIu32 " * sizeof(", hs, hs);
            c_value(c, v->operands[1]); c_text(c, "), &"); c_value(c, v->operands[1]);
            c_text(c, ", sizeof("); c_value(c, v->operands[1]); c_text(c, "));\n");
        }
        c_format(c, "    ++xrl_hn%" PRIu32 "; xrl_hd%" PRIu32 " = true;\n", hs, hs);
        size_t start = c_cold_open(c, label);
        c_held_update(c, v, element, source);
        c_cold_return(c, label, start);
        c_held_unshared(c, held);
        return;
    }
    default:
        c_error(c, XR_LIR_C_INVALID_LIR, "held Array operation is unknown");
        return;
    }
}
