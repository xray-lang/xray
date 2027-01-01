/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_value_refs.inc.c - A lent inline value is the address of its place
 *
 * KEY CONCEPT:
 *   A reference to an inline value is one pointer. A lent place without owners
 *   is an ordinary C local, so the C compiler still sees through it. A place
 *   that owns something, or that a suspension can outlive, lies in the
 *   activation's Frame, which keeps its address and retires what is left.
 */
static const XrLirHomeBinding *c_inline_binding(const LirC *c, uint32_t value) {
    const XrLirHomeBinding *home = c->homes && c->homes->bindings ? &c->homes->bindings[value] : NULL;
    return home && home->inline_value ? home : NULL;
}
static bool c_inline_cell(const LirC *c, uint32_t value) {
    const XrLirHomeBinding *home = c_inline_binding(c, value);
    return home && home->kind == XR_LIR_HOME_BINDING_LOCAL;
}
static bool c_inline_owns(const LirC *c, const XrLirHomeBinding *home) {
    return !xrt_value_spec_owner_free(&c->value_types->rows[home->type - 1].spec);
}
static bool c_value_tagged_owners(const LirC *c, uint32_t type) {
    return c->value_types->rows[type - 1].spec.dynamic_owners;
}
/* Whether VALUE is an inline value that has no owner anywhere in it. */
static bool c_plain_value(const LirC *c, uint32_t value) {
    uint32_t type = c->homes ? c->homes->values[value].type : 0;
    return type && xrt_value_spec_owner_free(&c->value_types->rows[type - 1].spec);
}
static bool c_inline_cell_local(const LirC *c, uint32_t value) {
    return c_inline_cell(c, value) && !c_inline_owns(c, &c->homes->bindings[value]) && !c_task_step(c, c->function.id);
}
static void c_inline_cell_name(LirC *c, uint32_t value) {
    const char *type = c_value_type(c, value) == XR_LIR_I64_CELL ? "(int64_t *)" : "";
    if (c_inline_cell_local(c, value)) c_format(c, "(%s(void *)&xrl_cell_%" PRIu32 ")", type, value);
    else c_format(c, "(%s(void *)((unsigned char *)xrl_payload + %zu))", type, c->homes->bindings[value].offset);
}
static void c_inline_cell_declarations(LirC *c) {
    for (uint32_t id = 1; id <= c->view.value_count && c_request_poll(c); ++id) {
        if (!c_inline_cell_local(c, id)) continue;
        XrLirType type = c_value_type(c, id);
        XrLirType payload = type == XR_LIR_I64_CELL ? XR_LIR_I64 : xr_lir_inline_ref_payload(c->request->module, type);
        c_format(c, "    %s xrl_cell_%" PRIu32 ";\n", c_type(c, payload), id);
    }
}
static void c_inline_drop(LirC *c, const XrLirHomeBinding *home, uint32_t reference) {
    if (!c_value_helper_use(c, home->type, LIR_C_VALUE_DROP)) return;
    c_format(c, "    xrl_drop_%" PRIu32 "(", home->type); c_value(c, reference); c_text(c, ");\n");
}
/* The place is empty: a new one, or one whose former value was just taken out.
 * GIVEN is a value that ends here, so its owners move instead. */
static void c_inline_store(LirC *c, const XrLirHomeBinding *home, uint32_t reference, uint32_t value, bool given,
    uint32_t source) {
    if (given) {
        c_text(c, "    memcpy("); c_value(c, reference); c_text(c, ", &"); c_value(c, value);
        c_format(c, ", sizeof(XrlValue_%" PRIu32 "));\n    memset(&", home->type); c_value(c, value);
        c_format(c, ", 0, sizeof(XrlValue_%" PRIu32 "));\n", home->type);
        return;
    }
    if (!c_inline_owns(c, home)) {
        c_format(c, "    { %s xrl_stored = ", c_type(c, c_value_type(c, value))); c_value(c, value);
        c_text(c, "; memcpy("); c_value(c, reference); c_text(c, ", &xrl_stored, sizeof(xrl_stored)); }\n");
        return;
    }
    c_value_copy_open(c, home->type);
    c_text(c, "&"); c_value(c, value); c_text(c, ", "); c_value(c, reference);
    c_value_copy_close(c, source);
}
/* TAKE leaves an empty value behind, which the place may hold until it is
 * filled again. */
static void c_inline_load(LirC *c, const XrLirHomeBinding *home, const XrLirInstructionView *v, uint32_t source) {
    if (!c_inline_owns(c, home)) {
        c_text(c, "    memcpy(&"); c_value(c, v->result); c_text(c, ", "); c_value(c, v->operands[0]);
        c_text(c, ", sizeof("); c_value(c, v->result); c_text(c, "));\n");
        return;
    }
    if (!c_value_helper_use(c, home->type, LIR_C_VALUE_DROP)) return;
    if (!c_landing(c, v->result)) c_values_ensure_block(c, source);
    c_format(c, "    xrl_drop_%" PRIu32 "(&", home->type); c_value(c, v->result); c_text(c, ");\n");
    if (v->op == XR_LIR_CELL_READ) {
        c_value_copy_open(c, home->type);
        c_value(c, v->operands[0]); c_text(c, ", &"); c_value(c, v->result);
        c_value_copy_close(c, source);
        return;
    }
    size_t size = c->value_types->rows[home->type - 1].spec.size;
    c_text(c, "    memcpy(&"); c_value(c, v->result); c_text(c, ", "); c_value(c, v->operands[0]);
    c_format(c, ", %zu);\n    memset(", size); c_value(c, v->operands[0]); c_format(c, ", 0, %zu);\n", size);
}
static void c_inline_ref_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const bool produces = v->op == XR_LIR_CELL_NEW || v->op == XR_LIR_VALUE_REF_STATE;
    const uint32_t reference = produces ? v->result : v->operands[0];
    const XrLirHomeBinding *home = c_inline_binding(c, reference);
    if (!home || !home->type || !c->value_types || home->type > c->value_types->count) {
        c_error(c, XR_LIR_C_INVALID_LIR, "a lent inline value lost its place");
        return;
    }
    /* The owner that the place carries lies in it already. */
    if (c_carried(c, v)) return;
    switch (v->op) {
    case XR_LIR_VALUE_REF_STATE:
        c_state_check_access(c, v->operands[0], source);
        c_format(c, "    v%" PRIu32 " = xrl_access%" PRIu32 ".payload;\n", reference, v->operands[0]);
        return;
    case XR_LIR_CELL_NEW:
        if (!c_inline_cell_local(c, reference)) c_values_ensure_block(c, source);
        c_inline_store(c, home, reference, v->operands[0], c_given(c, v), source);
        return;
    case XR_LIR_CELL_WRITE: {
        /* The end of the former value can run cleanups that read or fill the
         * place, so it has its new value by then. */
        const bool owns = c_inline_owns(c, home) && c_value_helper_use(c, home->type, LIR_C_VALUE_DROP);
        if (owns) {
            c_format(c, "    { XrlValue_%" PRIu32 " xrl_former;\n    memcpy(&xrl_former, ", home->type); c_value(c, reference);
            c_text(c, ", sizeof(xrl_former));\n    memset("); c_value(c, reference); c_text(c, ", 0, sizeof(xrl_former));\n");
        }
        c_inline_store(c, home, reference, v->operands[1], c_given(c, v), source);
        if (owns) c_format(c, "    xrl_drop_%" PRIu32 "(&xrl_former); }\n", home->type);
        return;
    }
    case XR_LIR_VALUE_CELL_DROP:
        if (c_inline_owns(c, home)) c_inline_drop(c, home, reference);
        return;
    default: c_inline_load(c, home, v, source); return;
    }
}
