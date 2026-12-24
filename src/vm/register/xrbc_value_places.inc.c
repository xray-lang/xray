/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_places.inc.c - Derive where every value of a function is read
 *
 * KEY CONCEPT:
 *   Homes, bindings and locations are sealed with the code, so the place of a
 *   value never changes between two executions of one instruction. It is
 *   derived here once per function instead of at each use.
 */

/* The kinds whose live owner slot always holds a backing. */
static bool rbc_value_kind_is_present(XrtValueKind kind) {
    return kind == XRT_VALUE_STRING || xrt_value_kind_is_array(kind) || kind == XRT_VALUE_MAP_STRING_I64 ||
        kind == XRT_VALUE_MAP_STRING_STRING || kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64 ||
        kind == XRT_VALUE_MAP_STRING_JSON_SCALAR || kind == XRT_VALUE_MAP_STRING_RECORD ||
        kind == XRT_VALUE_SET_I64 || kind == XRT_VALUE_CLASS;
}

/* The facts that a step asks about a value, whatever its place is. */
static uint16_t rbc_value_place_flags(const XrRbcModule *module, const XrRbcValueCode *code, uint32_t value) {
    const XrLirValueHome *home = rbc_value_home(code, value);
    uint32_t flags = 0;
    if (rbc_value_binding(code, value) && !rbc_value_binding_state_cap(code, value)) flags |= XR_RBC_PLACE_BOUND;
    if (rbc_value_inline(module, code, value, false)) flags |= XR_RBC_PLACE_INLINE;
    if (rbc_value_function(module, code, value, false)) flags |= XR_RBC_PLACE_FUNCTION;
    if (rbc_value_slice(module, code, value)) flags |= XR_RBC_PLACE_SLICE;
    if (rbc_value_i64_ref(module, code, value)) flags |= XR_RBC_PLACE_I64_REF;
    if (!home || !home->type) return (uint16_t)flags;
    if (home->owner_count) flags |= XR_RBC_PLACE_OWNED;
    if (home->owner_count == 1 && home->size == sizeof(XrtManagedHeader *) && !home->value_home)
        flags |= XR_RBC_PLACE_OWNER;
    if (!home->vacant && rbc_value_kind_is_present(rbc_value_kind(module, code, value))) flags |= XR_RBC_PLACE_NONNULL;
    return (uint16_t)flags;
}

/* The one-based formal whose actual holds the value, or zero. */
static uint32_t rbc_value_place_formal(const XrRbcValueCode *code, uint32_t value) {
    const XrLirHomeBinding *binding = rbc_value_binding(code, value);
    if (binding && binding->kind == XR_LIR_HOME_BINDING_PARAMETER) return binding->parameter;
    const XrLirValueHome *home = rbc_value_home(code, value);
    return home && home->parameter && (home->owner_count || code->locations[value].kind == XR_RBC_VALUE_NOWHERE) ?
        home->parameter : 0;
}

/* Fails only when a Frame offset or slot does not fit its 32-bit field. */
static bool rbc_value_place_derive(const XrRbcModule *module, const XrRbcValueCode *code, uint32_t value,
    XrRbcValuePlace *output) {
    const XrLirHomeBinding *binding = rbc_value_binding(code, value);
    const XrLirValueHome *home = rbc_value_home(code, value);
    if (home && !home->type) home = NULL;
    if (binding && binding->kind == XR_LIR_HOME_BINDING_CELL_BORROW) {
        /* A borrowed binding is read where the one it borrows is. */
        if (!rbc_value_place_derive(module, code, binding->source, output)) return false;
        output->flags |= XR_RBC_PLACE_BOUND | XR_RBC_PLACE_ALIAS;
        output->type_kind = (uint8_t)rbc_value_kind(module, code, value);
        return true;
    }
    XrRbcValuePlace at = {.type_kind = (uint8_t)rbc_value_kind(module, code, value),
        .flags = rbc_value_place_flags(module, code, value)};
    if (home) {
        if (home->size > UINT32_MAX) return false;
        at.size = (uint32_t)home->size;
    }
    uint32_t formal = rbc_value_place_formal(code, value);
    XrRbcValueLocationKind location = code->locations[value].kind;
    size_t offset = SIZE_MAX, slot = SIZE_MAX;
    if (binding && binding->kind == XR_LIR_HOME_BINDING_LOCAL && binding->inline_value) {
        /* Its bytes are the value, so whoever it is lent to gets their address. */
        at.kind = XR_RBC_PLACE_FRAME;
        offset = binding->offset;
    } else if (binding && binding->kind == XR_LIR_HOME_BINDING_LOCAL && binding->first_owner != SIZE_MAX) {
        at.kind = XR_RBC_PLACE_CELL;
        offset = binding->offset;
        slot = binding->first_owner;
    } else if (formal) {
        at.kind = XR_RBC_PLACE_FORMAL;
        at.at = formal - 1;
    } else if (!home && (location == XR_RBC_VALUE_REGISTER || location == XR_RBC_VALUE_SPILL)) {
        /* Also the State that a root holds in a register and binds itself. */
        at.kind = XR_RBC_PLACE_SCALAR;
    } else if (binding) {
        at.kind = XR_RBC_PLACE_BINDING;
    } else if (!home) {
        at.kind = XR_RBC_PLACE_NONE;
    } else if (home->literal_borrow) {
        uint32_t literal = rbc_value_literal_index(code, value);
        at.kind = literal ? XR_RBC_PLACE_LITERAL : XR_RBC_PLACE_NONE;
        at.at = literal ? literal - 1 : 0;
    } else if (home->borrow_source && location == XR_RBC_VALUE_REGISTER) {
        at.kind = XR_RBC_PLACE_FIELD;
    } else if (location == XR_RBC_VALUE_AGGREGATE) {
        at.kind = XR_RBC_PLACE_BANK;
    } else if (location == XR_RBC_VALUE_NOWHERE && home->offset != SIZE_MAX) {
        at.kind = XR_RBC_PLACE_FRAME;
        offset = home->offset;
        slot = home->owner_count ? home->first_owner : SIZE_MAX;
    }
    if ((offset != SIZE_MAX && offset > UINT32_MAX) || (slot != SIZE_MAX && slot > UINT32_MAX)) return false;
    if (offset != SIZE_MAX) at.at = (uint32_t)offset;
    if (slot != SIZE_MAX) at.slot = (uint32_t)slot;
    *output = at;
    return true;
}

XR_FUNCDEF bool xr_rbc_value_places(const XrRbcModule *module, uint32_t function, XrRbcValuePlace *rows) {
    const XrRbcValueCode *code = xr_rbc_module_value_code(module, function);
    rows[0] = (XrRbcValuePlace){0};
    for (uint32_t value = 1; value <= code->value_count; ++value)
        if (!rbc_value_place_derive(module, code, value, &rows[value])) return false;
    return true;
}
