/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_boxes.inc.c - Captured variables that live in an object
 *
 * KEY CONCEPT:
 *   A closure and the function around it read and write one variable. A Cell
 *   with an owner count of its own holds a number or a Map from String to i64.
 *   Every other captured variable is the only field of a hidden object. Both
 *   sides own that object, and a path that starts at the variable starts at the
 *   field, so what works on a field of a class works on the variable as well.
 *   A program that lends a shared number to a function has its shared numbers
 *   in such objects too.
 */

/* How many Checked types there can be, the predeclared ones included. */
static size_t lower_box_count(const Lower *c) {
    return (size_t)XR_XIR_CONSTRUCTED_TYPE_BASE + (c->source->types ? c->source->types->count : 0);
}
/* The object for a captured variable with CONTENTS, or an invalid type. */
static XrLirType lower_box_type(const Lower *c, XrXirType contents) {
    return c->box_types && contents != XR_XIR_NEVER ? c->box_types[contents] : XR_LIR_TYPE_INVALID;
}
/* The Cell that keeps such an object through a call with several ways out. */
static XrLirType lower_box_cell(const Lower *c, XrXirType contents) {
    return c->box_types[lower_box_count(c) + contents];
}

/* Whether the binding VALUE names lives in an object of its own. */
static bool lower_boxed(const Lower *c, const XrXirFunction *f, uint32_t value) {
    return c->box_types && lower_owned_cell(c, (uint32_t)(f - c->source->functions), value) &&
        lower_box_type(c, xr_xir_contents(c->source->types, xr_xir_operand_type(f, value))) != XR_LIR_TYPE_INVALID;
}
/* Whether formal P of F is a captured variable that lives in an object. */
static bool lower_boxed_formal(const Lower *c, const XrXirFunction *f, uint32_t p) {
    return p < c->source->declarations->functions[f - c->source->functions].capture_count &&
        lower_box_type(c, xr_xir_cell_element(c->source->types, f->parameters[p])) != XR_LIR_TYPE_INVALID;
}

/* Admits CELL, the reference by which a closure names its variable. */
static bool lower_receive_box(Lower *c, XrXirType cell) {
    static const char module[] = "builtin:closure", name[] = "Variable", field[] = "value";
    XrXirType contents = xr_xir_cell_element(c->source->types, cell);
    if (lower_box_type(c, contents)) return true;
    if (!lower_receive_type(c, contents)) return false;
    XrLirType type = lower_type(c, contents);
    const XrLirRecordArgument argument = {.type=type,
        .array_element=type == XR_LIR_ARRAY ? lower_array_element(c, contents) : XR_LIR_TYPE_INVALID};
    const XrLirRecordField value = {.name=field, .name_length=sizeof(field) - 1, .type=type,
        .flags=XR_LIR_RECORD_MUTABLE, .array_element=argument.array_element};
    if (!type || !xr_lir_record_field_type(c->module, &value, true))
        return lower_unsupported(c, "captured variable of this type");
    if (!c->box_types) c->box_types = lower_alloc(c, lower_box_count(c) * 2, sizeof(*c->box_types));
    if (!c->box_types) return false;
    const XrLirRecordIdentity identity = {.module=module, .module_length=sizeof(module) - 1,
        .name=name, .name_length=sizeof(name) - 1, .arguments=&argument, .argument_count=1};
    c->arrays |= type == XR_LIR_ARRAY;
    c->maps |= xr_lir_map_value_type(c->module, type) != XR_LIR_TYPE_INVALID;
    c->string_appends |= type == XR_LIR_STRING;
    XrLirType *box = &c->box_types[contents];
    return lower_build(c, xr_lir_internal_named_class_type(c->module, &identity, &value, 1, XR_LIR_TYPE_INVALID, box)) &&
        lower_build(c, xr_lir_value_ref_type(c->module, *box, box + lower_box_count(c)));
}

/* Admits TYPE, in which a function gets something that it captures. */
static bool lower_receive_captured(Lower *c, XrXirType type) {
    if (!xr_xir_type_is_cell(c->source->types, type)) return true;
    if (lower_type(c, type) != XR_LIR_I64_CELL) return lower_receive_box(c, type);
    c->scalar_bindings = true;
    return true;
}
