/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_recursive_types.inc.c - Receiving nominal types that contain themselves
 *
 * KEY CONCEPT:
 *   Types that lead back to each other are one cycle. Every struct, enum and
 *   class of a cycle is declared before the fields of any of them are received,
 *   so whatever lies between them finds the types that it needs.
 */
/* Each step names a type by its index plus one, and nothing by zero. */
struct LowerTypeCycle {
    uint32_t visit, low; /* The order of the search, zero before it. */
    uint32_t parent, edge;
    uint32_t next; /* The type opened before this one, then the next of its cycle. */
    uint32_t cycle; /* The first type of its cycle, or zero outside every cycle. */
    bool open, self; /* SELF names itself as one of its parts. */
    bool naming; /* The types that its name is given are being received. */
};

/* The next part of a type that has parts itself, or zero after the last one.
 * A type that only the name of a struct is given is no part of its values. A
 * class has the fields of the class that it extends. */
static bool lower_type_part(Lower *c, uint32_t type, uint32_t *edge, uint32_t *output) {
    const XrXirTypeNode *node = &c->source->types->nodes[type - 1];
    const uint32_t parameters = node->parameters ? node->parameter_count : 0;
    const uint32_t fields = node->kind == XR_XIR_TYPE_NOMINAL ? node->nominal.field_count : 0;
    const XrXirType self = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + type - 1);
    *output = 0;
    for (;;) {
        uint32_t n = (*edge)++;
        XrXirType part;
        if (n < 2) part = n ? node->result : node->element;
        else if ((n -= 2) < parameters) part = node->parameters[n].type;
        else if ((n -= parameters) < fields) part = node->nominal.fields[n];
        else if (n > fields || !xr_xir_type_is_class(c->source->types, self)) return true;
        else if (!lower_class_base(c, self, &part)) return false;
        if (!xr_xir_type_node(c->source->types, part)) continue;
        *output = (uint32_t)part - XR_XIR_CONSTRUCTED_TYPE_BASE + 1;
        return true;
    }
}
/* Finds the cycles among the types that ROOT leads to. */
static bool lower_type_cycles(Lower *c, uint32_t root) {
    if (!c->type_cycles) c->type_cycles = lower_alloc(c, (size_t)c->source->types->count + 1, sizeof(*c->type_cycles));
    LowerTypeCycle *rows = c->type_cycles;
    if (!rows) return false;
    if (rows[root].visit) return true;
    uint32_t opened = 0;
    for (uint32_t at = root, parent = 0; at;) {
        LowerTypeCycle *row = &rows[at];
        if (!row->visit) {
            const uint32_t visit = ++c->type_visits;
            *row = (LowerTypeCycle){.visit=visit, .low=visit, .parent=parent, .next=opened, .open=true};
            opened = at;
        }
        uint32_t part = 0;
        if (!lower_type_part(c, at, &row->edge, &part)) return false;
        if (part) {
            row->self |= part == at;
            if (!rows[part].visit) {
                parent = at;
                at = part;
            } else if (rows[part].open && rows[part].visit < row->low) row->low = rows[part].visit;
            continue;
        }
        if (row->low == row->visit) {
            const uint32_t before = row->next;
            for (uint32_t member = opened; member != before; member = rows[member].next) {
                rows[member].open = false;
                rows[member].cycle = opened == at && !row->self ? 0 : opened;
                if (rows[member].next == before) { rows[member].next = 0; break; }
            }
            opened = before;
        }
        if (row->parent && row->low < rows[row->parent].low) rows[row->parent].low = row->low;
        at = row->parent;
    }
    return true;
}
/* The result of a task is an enum that the compiler makes. */
static bool lower_declared_early(Lower *c, XrXirType type) {
    const XrXirTypes *types = c->source->types;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    XrXirTaskResultType outcome = {0};
    XrXirTypeDescription description = {0};
    return node && node->kind == XR_XIR_TYPE_NOMINAL && (xr_xir_type_is_enum(types, type) ?
        !xr_xir_task_result_type_info(types, type, &outcome) :
        xr_xir_type_is_class(types, type) || lower_record_description(c, type, &description));
}
/* The identity arguments of a nominal type, in ARGUMENTS that the caller frees. */
static bool lower_nominal_identity(Lower *c, XrXirType type, const XrXirTypeDescription *description, bool named,
    XrLirRecordArgument **arguments, XrLirRecordIdentity *identity) {
    const uint32_t count = named ? description->instance->argument_count : 0;
    *arguments = count ? lower_alloc(c, count, sizeof(**arguments)) : NULL;
    if (count && !*arguments) return false;
    for (uint32_t a = 0; a < count; ++a) {
        XrXirType actual = description->instance->arguments[a];
        if (!lower_receive_type(c, actual)) return false;
        (*arguments)[a] = (XrLirRecordArgument){lower_type(c, actual), lower_array_element(c, actual),
            (uint32_t)actual};
        if (!(*arguments)[a].type) return lower_unsupported(c, "struct type argument has no canonical physical carrier");
    }
    *identity = (XrLirRecordIdentity){.module=description->module.bytes, .module_length=description->module.length,
        .name=description->name.bytes, .name_length=description->name.length, .arguments=*arguments, .argument_count=count,
        .exported=description->definition ? description->definition->exported : description->identity->exported,
        .role=lower_type_role(c, type)};
    return true;
}
/* The fields and variants of a struct or an enum. */
static bool lower_value_description(Lower *c, XrXirType type, XrXirTypeDescription *description) {
    return (xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),
            c->source->types, type, description) == XR_XIR_OK && description->kind == XR_XIR_TYPE_NOMINAL &&
        description->field_count <= 65535 && (description->nominal_kind != XR_XIR_NOMINAL_ENUM ||
            (description->variant_count && description->variants))) ||
        lower_unsupported(c, "type without resolved Checked fields and variants");
}
static bool lower_declare_recursive(Lower *c, XrXirType type) {
    XrLirType *output = &c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE];
    XrXirTypeDescription description = {0};
    LowerTypeCycle *row = &c->type_cycles[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE + 1];
    if (*output) return true;
    if (row->naming) return lower_unsupported(c, "type argument that leads back to its own type");
    const bool enumeration = xr_xir_type_is_enum(c->source->types, type);
    const bool class_type = xr_xir_type_is_class(c->source->types, type);
    XrXirType base = 0;
    if (class_type ? !lower_class_description(c, type, &description, &base) || (base && !lower_receive_type(c, base)) :
            !lower_value_description(c, type, &description)) return false;
    const uint32_t count = description.field_count, variant_count = enumeration ? description.variant_count : 0;
    XrLirRecordArgument *arguments = NULL;
    XrLirRecordIdentity identity = {0};
    XrLirRecordField *fields = lower_alloc(c, count, sizeof(*fields));
    XrLirSumVariant *variants = lower_alloc(c, variant_count, sizeof(*variants));
    row->naming = true;
    bool good = (fields || !count) && (variants || !variant_count) &&
        lower_nominal_identity(c, type, &description, true, &arguments, &identity);
    row->naming = false;
    if (good && !enumeration && !class_type) identity.flags = lower_record_flags(&description);
    for (uint32_t f = 0; f < count && good; ++f) {
        XrXirFieldDescription member = {0};
        good = lower_record_member(c, &description, f, &member);
        fields[f] = (XrLirRecordField){.name=member.name.bytes, .name_length=member.name.length,
            .flags=enumeration ? 0 : lower_field_flags(c, type, member.flags)};
    }
    for (uint32_t v = 0; v < variant_count && good; ++v)
        variants[v] = (XrLirSumVariant){.field_begin=description.variants[v].field_begin,
            .field_count=description.variants[v].field_count,
            .name=description.variants[v].name.bytes, .name_length=description.variants[v].name.length};
    good = good && lower_build(c, class_type ?
        xr_lir_internal_declare_recursive_class(c->module, &identity, fields, count,
            base ? lower_type(c, base) : XR_LIR_TYPE_INVALID, output) :
        xr_lir_internal_declare_recursive_type(c->module, &identity, fields, count, variants, variant_count, output));
    xr_free(arguments); xr_free(fields); xr_free(variants);
    return good;
}
static bool lower_define_recursive(Lower *c, XrXirType type) {
    XrXirTypeDescription description = {0};
    if (!lower_value_description(c, type, &description)) return false;
    const bool enumeration = xr_xir_type_is_enum(c->source->types, type);
    XrLirRecordField *fields = lower_alloc(c, description.field_count, sizeof(*fields));
    bool good = fields || !description.field_count;
    for (uint32_t f = 0; f < description.field_count && good; ++f) {
        XrXirFieldDescription member = {0};
        good = lower_record_member(c, &description, f, &member) && lower_receive_type(c, member.type);
        if (!good) break;
        fields[f] = (XrLirRecordField){.type=lower_type(c, member.type), .flags=enumeration ? 0 : lower_field_flags(c, type, member.flags)};
        if (fields[f].type == XR_LIR_ARRAY) fields[f].array_element = lower_array_element(c, member.type);
        if (enumeration ? !xr_lir_member_type(c->module, fields[f].type, fields[f].array_element) :
                !xr_lir_record_field_type(c->module, &fields[f], xr_xir_type_is_class(c->source->types, type)))
            good = lower_unsupported(c, enumeration ? "enum payload field type" :
                "record field has no canonical physical carrier");
    }
    good = good && lower_build(c, xr_lir_internal_define_recursive_type(c->module,
        c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE], fields));
    xr_free(fields);
    return good;
}
/* Receives TYPE with its whole cycle if it is a struct, an enum or a class of
 * one, and leaves every other type that is not there yet to the caller. */
static bool lower_receive_recursive(Lower *c, XrXirType type, bool *received) {
    const uint32_t row = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE + 1;
    *received = lower_constructed_type(c, type) != XR_LIR_TYPE_INVALID;
    if (*received || !lower_declared_early(c, type)) return true;
    if (!c->constructed_types) c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
    if (!c->constructed_types || !lower_type_cycles(c, row)) return false;
    const uint32_t first = c->type_cycles[row].cycle;
    if (!first) return true;
    *received = true;
    /* The name of another type of the cycle needs this one. */
    if (c->declaring_cycle == first) return lower_declare_recursive(c, type);
    const uint32_t outer = c->declaring_cycle;
    bool good = true;
    c->declaring_cycle = first;
    for (uint32_t member = first; member && good; member = c->type_cycles[member].next)
        if (lower_declared_early(c, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + member - 1)))
            good = lower_declare_recursive(c, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + member - 1));
    c->declaring_cycle = outer;
    for (uint32_t member = first; member && good; member = c->type_cycles[member].next)
        if (lower_declared_early(c, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + member - 1)))
            good = lower_define_recursive(c, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + member - 1));
    return good;
}
