/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_decode.inc.c - Values of the types of a program from JSON
 *
 * KEY CONCEPT:
 *   A document is read from its text or from a JSON value. Each has a library
 *   function with an implementation for each type, and a program gets those of
 *   the sources that it reads. The default of a field and a constructor are
 *   code of the program. No such code runs before the whole document is known
 *   to fit, so a type that has some gets a second function, which only checks.
 */

/* ---- Which types a document can make ---- */

static bool has_default(HirTyper *t, XrHirDefId field) {
    return def_at(t, field)->flags & XR_HIR_DEF_OPTIONAL || child_of(t, def_at(t, field)->node, 0);
}

/* A default that is written out is the same whenever it is taken. */
static bool default_runs(HirTyper *t, XrHirDefId field) {
    const uint32_t kind = node_at(t, child_of(t, def_at(t, field)->node, 0))->kind;
    return has_default(t, field) && kind != XR_HIR_NODE_INT && kind != XR_HIR_NODE_FLOAT &&
        kind != XR_HIR_NODE_STRING && kind != XR_HIR_NODE_BOOL && kind != XR_HIR_NODE_NULL;
}

static XrHirDefId written_constructor(HirTyper *t, XrHirDefId definition) {
    XrHirDefId at = def_at(t, definition)->first;
    while (at && def_at(t, at)->kind != XR_HIR_DEF_CONSTRUCTOR)
        at = def_at(t, at)->next;
    return at;
}

/* The next parameter of a constructor, after `parameter` or from the start. */
static XrHirDefId next_parameter(HirTyper *t, XrHirDefId constructor, XrHirDefId parameter) {
    XrHirDefId at = parameter ? def_at(t, parameter)->next : def_at(t, constructor)->first;
    while (at && def_at(t, at)->kind != XR_HIR_DEF_PARAMETER)
        at = def_at(t, at)->next;
    return at;
}

static XrHirMaking find_making(HirTyper *t, XrHirDefId definition) {
    if (own_parameters(t, definition) || extended(t, definition))
        return XR_HIR_MAKING_NOT_PLAIN;
    const XrHirDefId init = written_constructor(t, definition);
    if (!init || def_at(t, init)->flags & (XR_HIR_DEF_PRIVATE | XR_HIR_DEF_PROTECTED))
        return XR_HIR_MAKING_NO_INIT;
    if (error_of(t, init) != scalar(XR_XIR_NEVER))
        return XR_HIR_MAKING_INIT_KIND;
    uint32_t fields = 0, parameters = 0;
    for (XrHirDefId f = next_field(t, definition, 0); f; f = next_field(t, definition, f))
        ++fields;
    for (XrHirDefId p = next_parameter(t, init, 0); p && healthy(t); p = next_parameter(t, init, p), ++parameters) {
        const XrHirDefinition row = *def_at(t, p);
        if (row.mode != XR_PARAM_READ || row.flags & XR_HIR_DEF_REST)
            return XR_HIR_MAKING_INIT_KIND;
        const XrHirDefId field = find_member(t, definition, row.name);
        if (def_at(t, field)->kind != XR_HIR_DEF_FIELD || def_at(t, field)->flags & XR_HIR_DEF_STATIC)
            return XR_HIR_MAKING_NAMES;
        if (has_default(t, p) || has_default(t, field) || is_hidden(t, field) ||
            value_type(t, p) != value_type(t, field))
            return XR_HIR_MAKING_FIELDS;
    }
    return fields == parameters ? XR_HIR_MAKING_DECODABLE : XR_HIR_MAKING_NAMES;
}

/* Whether a document can make an object of the class. A checked module says
 * so, and only the reason against it is looked for. */
static XrHirMaking making_of(HirTyper *t, XrHirDefId definition) {
    if (!def_at(t, definition)->making) {
        const XrHirMaking found = find_making(t, definition);
        const bool given = t->tree->input.modules[def_at(t, definition)->module].outline;
        def_at(t, definition)->making =
            (uint8_t)(given && found == XR_HIR_MAKING_DECODABLE ? XR_HIR_MAKING_NO_INIT : found);
    }
    return (XrHirMaking)def_at(t, definition)->making;
}

/* What the kind of a declaration says about reading it. The fields follow. */
static bool reads_declaration(HirTyper *t, HirShape *shape) {
    const XrHirDefinition row = *def_at(t, shape->definition);
    if (row.kind == XR_HIR_DEF_CLASS) {
        shape->runs = true;
        return row.flags & XR_HIR_DEF_DERIVES_JSON && making_of(t, shape->definition) == XR_HIR_MAKING_DECODABLE;
    }
    if (row.kind != XR_HIR_DEF_STRUCT || written_constructor(t, shape->definition))
        return false;
    for (XrHirDefId f = next_field(t, shape->definition, 0); f; f = next_field(t, shape->definition, f))
        shape->runs |= default_runs(t, f);
    return true;
}

/* ---- The functions ---- */

/* Where a value is read from. */
typedef struct HirReading {
    XrHirLibrary read, check;
    const char *parameters, *same; /* what a function takes, and the same as arguments */
    const char *before, *after;    /* what stands around the name or the ordinal of a field in a call */
} HirReading;

static const HirReading json_readings[] = {
    {XR_HIR_LIBRARY_JSON_FROM_VALUE, XR_HIR_LIBRARY_JSON_CHECK_VALUE, "from: JSON.Value, strict: bool",
        "(from, strict)", "(object[\"", "\"], strict)"},
    {XR_HIR_LIBRARY_JSON_FROM_TEXT, XR_HIR_LIBRARY_JSON_CHECK_TEXT,
        "bytes: Array<u8>, index: Array<i64>, at: i64, strict: bool", "(bytes, index, at, strict)",
        "(bytes, index, members[", "], strict)"},
};

/* A bit beside those of the rows. */
enum { HIR_READS_REST = 1u << sizeof(json_readings) / sizeof(*json_readings) };

/* What is written for one declaration. */
typedef struct HirReader {
    HirForm form;
    const HirReading *from;
    XrHirDefId definition;
    HirShape shape;
    bool value, checks; /* it reads a JSON value; it makes nothing */
} HirReader;

static void put_library(HirTyper *t, HirForm *form, XrHirLibrary library) {
    const XrHirDefId function = library_function(t, library);
    form->refused |= !function;
    if (function)
        put_declaration(t, form, function);
}

/* `@by_type(function, Type) fn written<...>(parameters)` */
static HirForm open_reader(HirTyper *t, XrHirDefId definition, const HirShape *shape, XrHirLibrary function,
    const char *parameters) {
    HirForm form = {.host = def_at(t, definition)->module + 1, .strings = shape->keys, .decoded = true};
    put(t, &form, "@by_type(");
    put_library(t, &form, function);
    put(t, &form, ", ");
    put_type(t, &form, self_type(t, definition));
    put(t, &form, ")\nfn written");
    put_parameters(t, &form, definition, shape->values);
    put(t, &form, "(");
    put(t, &form, parameters);
    put(t, &form, ")");
    return form;
}

static void put_failure(HirTyper *t, HirForm *form, const char *error) {
    put(t, form, " { throw JSON.ParseError.");
    put(t, form, error);
    put(t, form, " }\n");
}

/* `N0<Type>`, for the function that the type is read with. */
static void put_function(HirTyper *t, HirForm *form, XrHirLibrary function, XrHirTypeId type) {
    put_library(t, form, function);
    put(t, form, "<");
    put_type(t, form, type);
    put(t, form, ">");
}

/* Whether an object can do without the field. A type parameter leaves that to
 * its argument. */
static bool can_be_absent(HirTyper *t, XrHirDefId field) {
    const XrHirTypeId type = value_type(t, field);
    return has_default(t, field) || xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) ||
        xr_xir_type_is_parameter(xr_hir_type_of(type));
}

/* Whether the object has the field. */
static void put_present(HirTyper *t, HirReader *reader, XrHirDefId field, uint32_t ordinal, bool present) {
    HirForm *form = &reader->form;
    if (reader->value) {
        put(t, form, present ? "object.containsKey(\"" : "!object.containsKey(\"");
        put(t, form, text_at(t, def_at(t, field)->name));
        put(t, form, "\")");
    } else {
        put(t, form, "members[");
        put_number(t, form, ordinal);
        put(t, form, present ? "] >= 0" : "] < 0");
    }
}

/* Read the field or check it. */
static void put_field_call(HirTyper *t, HirReader *reader, XrHirDefId field, uint32_t ordinal) {
    HirForm *form = &reader->form;
    put_function(t, form, reader->checks ? reader->from->check : reader->from->read, value_type(t, field));
    put(t, form, reader->from->before);
    if (reader->value)
        put(t, form, text_at(t, def_at(t, field)->name));
    else
        put_number(t, form, ordinal);
    put(t, form, reader->from->after);
}

/* What the field holds when the object does not have it. */
static void put_absent(HirTyper *t, HirReader *reader, XrHirDefId field) {
    HirForm *form = &reader->form;
    const XrHirTypeId type = value_type(t, field);
    if (has_default(t, field)) {
        put_type(t, form, self_type(t, reader->definition));
        put(t, form, ".");
        put(t, form, text_at(t, def_at(t, field)->name));
    } else if (xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE)) {
        put(t, form, "null");
    } else {
        put_function(t, form, XR_HIR_LIBRARY_JSON_ABSENT, type);
        put(t, form, "()");
    }
}

/* Find the fields, and report those that are missing or unknown. */
static void put_members(HirTyper *t, HirReader *reader) {
    HirForm *form = &reader->form;
    const XrHirDefId definition = reader->definition;
    uint32_t ordinal = 0, required = 0;
    if (reader->value) {
        put(t, form, "    if (");
        put_library(t, form, XR_HIR_LIBRARY_JSON_KIND);
        put(t, form, "(from) != 6)");
        put_failure(t, form, "TypeMismatch");
        put(t, form, "    const object = ");
        put_library(t, form, XR_HIR_LIBRARY_JSON_AS_OBJECT);
        put(t, form, "(from)\n");
    } else {
        put(t, form, "    const names: Array<string> = [");
        for (XrHirDefId f = next_field(t, definition, 0); f && healthy(t); f = next_field(t, definition, f)) {
            put(t, form, ordinal++ ? ", \"" : "\"");
            put(t, form, text_at(t, def_at(t, f)->name));
            put(t, form, "\"");
        }
        put(t, form, "]\n    const members = ");
        put_library(t, form, XR_HIR_LIBRARY_JSON_MEMBERS);
        put(t, form, "(bytes, index, at, names, strict)\n");
    }
    ordinal = 0;
    for (XrHirDefId f = next_field(t, definition, 0); f && healthy(t); f = next_field(t, definition, f), ++ordinal) {
        const bool left_open = xr_xir_type_is_parameter(xr_hir_type_of(value_type(t, f))) && !has_default(t, f);
        required += !can_be_absent(t, f);
        if (!left_open && can_be_absent(t, f))
            continue;
        put(t, form, "    if (");
        put_present(t, reader, f, ordinal, false);
        put(t, form, ")");
        if (!left_open) {
            put_failure(t, form, "MissingField");
            continue;
        }
        put(t, form, " { ");
        put_absent(t, reader, f);
        put(t, form, " }\n");
    }
    if (!reader->value)
        return;
    put(t, form, "    if (strict && len(object) != ");
    put_number(t, form, required);
    for (XrHirDefId f = next_field(t, definition, 0); f && healthy(t); f = next_field(t, definition, f)) {
        if (!can_be_absent(t, f))
            continue;
        put(t, form, " + (");
        put_present(t, reader, f, 0, true);
        put(t, form, " ? 1 : 0)");
    }
    put(t, form, ")");
    put_failure(t, form, "UnknownField");
}

/* The kind that a JSON value has for a scalar, which is then taken where it
 * stands. That saves a call for each. A float has two kinds, as an integer
 * can be one, so the library reads it. */
static XrHirLibrary scalar_reader(XrHirTypeId type, uint32_t *kind) {
    static const struct { XrXirType type; uint32_t kind; XrHirLibrary function; } known[] = {
        {XR_XIR_BOOL, 1, XR_HIR_LIBRARY_JSON_AS_BOOL}, {XR_XIR_I64, 2, XR_HIR_LIBRARY_JSON_AS_I64},
        {XR_XIR_STRING, 4, XR_HIR_LIBRARY_JSON_AS_STRING},
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(*known); ++i)
        if (is_scalar(type, known[i].type)) {
            *kind = known[i].kind;
            return known[i].function;
        }
    return XR_HIR_LIBRARY_COUNT;
}

/* Whether reading the field can run code. */
static bool field_runs(HirTyper *t, XrHirDefId definition, XrHirDefId field) {
    HirShape shape = {.definition = definition, .decoded = true};
    has_form(t, &shape, value_type(t, field), false, 0);
    return shape.runs || shape.values;
}

/* Whether the defaults wait for the fields that the object has, as they do in
 * a literal. They have to when a field after a default can run code too. */
static bool defaults_wait(HirTyper *t, XrHirDefId definition) {
    bool found = false;
    for (XrHirDefId f = next_field(t, definition, 0); f && healthy(t); f = next_field(t, definition, f)) {
        if (found && field_runs(t, definition, f))
            return true;
        found |= default_runs(t, f);
    }
    return false;
}

static bool waits(HirTyper *t, XrHirDefId field) {
    return default_runs(t, field) && !xr_xir_type_is_parameter(xr_hir_type_of(value_type(t, field)));
}

/* Whether a type parameter is a part of the type. Nothing says that there can
 * be two values of it, so a name for one has to give it away. */
static bool has_parameter(HirTyper *t, XrHirTypeId type) {
    const XrXirTypeNode *node = xr_xir_type_node(t->tree->view.pool, xr_hir_type_of(type));
    return xr_xir_type_is_parameter(xr_hir_type_of(type)) || (node && node->parameter_span);
}

/* `const gN: T? = ` the field, or null when the object does not have it. */
static void put_given(HirTyper *t, HirReader *reader, XrHirDefId field, uint32_t ordinal) {
    HirForm *form = &reader->form;
    const XrHirTypeId type = value_type(t, field);
    put(t, form, "    const g");
    put_number(t, form, ordinal);
    put(t, form, ": ");
    put_type(t, form, type);
    put(t, form, xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) ? " = " : "? = ");
    put_present(t, reader, field, ordinal, true);
    put(t, form, " ? ");
    put_field_call(t, reader, field, ordinal);
    put(t, form, " : null\n");
}

/* `const vN = ` what the field holds, which `gN` has when it is `given`. */
static void put_field(HirTyper *t, HirReader *reader, XrHirDefId field, uint32_t ordinal, bool given) {
    HirForm *form = &reader->form;
    const XrHirTypeId type = value_type(t, field);
    const bool open = can_be_absent(t, field);
    uint32_t kind = 0;
    const XrHirLibrary function = reader->value && !open ? scalar_reader(type, &kind) : XR_HIR_LIBRARY_COUNT;
    if (kind) {
        put(t, form, "    const m");
        put_number(t, form, ordinal);
        put(t, form, " = object[\"");
        put(t, form, text_at(t, def_at(t, field)->name));
        put(t, form, "\"]\n    if (");
        put_library(t, form, XR_HIR_LIBRARY_JSON_KIND);
        put(t, form, "(m");
        put_number(t, form, ordinal);
        put(t, form, ") != ");
        put_number(t, form, kind);
        put(t, form, ")");
        put_failure(t, form, "TypeMismatch");
    }
    put(t, form, "    const v");
    put_number(t, form, ordinal);
    put(t, form, ": ");
    put_type(t, form, type);
    put(t, form, " = ");
    if (kind) {
        put_library(t, form, function);
        put(t, form, "(m");
        put_number(t, form, ordinal);
        put(t, form, ")\n");
        return;
    }
    if (open) {
        put_present(t, reader, field, ordinal, true);
        put(t, form, " ? ");
    }
    if (given) {
        const bool forced = !xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE), given_away = has_parameter(t, type);
        put(t, form, given_away ? forced ? "(move g" : "move g" : "g");
        put_number(t, form, ordinal);
        put(t, form, forced ? given_away ? ")!" : "!" : "");
    } else {
        put_field_call(t, reader, field, ordinal);
    }
    if (open) {
        put(t, form, " : ");
        put_absent(t, reader, field);
    }
    put(t, form, "\n");
}

/* The place of a field among the values that were read. */
static uint32_t ordinal_of(HirTyper *t, XrHirDefId definition, XrHirTextId name) {
    uint32_t ordinal = 0;
    for (XrHirDefId f = next_field(t, definition, 0); f && def_at(t, f)->name != name;
            f = next_field(t, definition, f))
        ++ordinal;
    return ordinal;
}

/* Make the value. A class takes the fields in the order of its constructor. */
static void put_object(HirTyper *t, HirReader *reader) {
    HirForm *form = &reader->form;
    const XrHirDefId definition = reader->definition;
    const bool constructed = def_at(t, definition)->kind == XR_HIR_DEF_CLASS;
    const XrHirDefId init = constructed ? written_constructor(t, definition) : 0;
    put(t, form, "    return ");
    put_type(t, form, self_type(t, definition));
    put(t, form, constructed ? "(" : "{");
    bool any = false;
    for (XrHirDefId at = constructed ? next_parameter(t, init, 0) : next_field(t, definition, 0); at && healthy(t);
            at = constructed ? next_parameter(t, init, at) : next_field(t, definition, at)) {
        const XrHirTextId name = def_at(t, at)->name;
        put(t, form, any ? ", " : "");
        if (!constructed) {
            put(t, form, text_at(t, name));
            put(t, form, ": ");
        }
        put(t, form, !constructed && has_parameter(t, value_type(t, at)) ? "move v" : "v");
        put_number(t, form, ordinal_of(t, definition, name));
        any = true;
    }
    put(t, form, constructed ? ")\n}\n" : "}\n}\n");
}

/* The variant that a string names. */
static void put_variants(HirTyper *t, HirReader *reader) {
    HirForm *form = &reader->form;
    put(t, form, "    const name = ");
    put_function(t, form, reader->from->read, scalar(XR_XIR_STRING));
    put(t, form, reader->from->same);
    put(t, form, "\n");
    for (XrHirDefId v = def_at(t, reader->definition)->first; v && healthy(t); v = def_at(t, v)->next) {
        if (def_at(t, v)->kind != XR_HIR_DEF_VARIANT)
            continue;
        put(t, form, "    if (name == \"");
        put(t, form, text_at(t, def_at(t, v)->name));
        put(t, form, "\") { return ");
        put_type(t, form, self_type(t, reader->definition));
        put(t, form, ".");
        put(t, form, text_at(t, def_at(t, v)->name));
        put(t, form, " }\n");
    }
    put(t, form, "    throw JSON.ParseError.TypeMismatch\n}\n");
}

static void write_reader(HirTyper *t, const HirReading *from, XrHirDefId definition, const HirShape *shape,
    bool checks) {
    const XrHirLibrary function = checks ? from->check : from->read;
    if (t->forms[definition] & 1u << function)
        return;
    t->forms[definition] |= 1u << function;
    HirReader reader = {.form = open_reader(t, definition, shape, function, from->parameters), .from = from,
        .definition = definition, .shape = *shape, .value = from == json_readings, .checks = checks};
    HirForm *form = &reader.form;
    put(t, form, " throws(JSON.ParseError)");
    if (!checks) {
        put(t, form, " -> ");
        put_type(t, form, self_type(t, definition));
    }
    put(t, form, " {\n");
    if (def_at(t, definition)->kind == XR_HIR_DEF_ENUM) {
        put_variants(t, &reader);
        close_form(t, form);
        return;
    }
    put_members(t, &reader);
    const bool later = !checks && defaults_wait(t, definition);
    uint32_t ordinal = 0;
    for (XrHirDefId f = next_field(t, definition, 0); f && healthy(t); f = next_field(t, definition, f), ++ordinal) {
        if (later && waits(t, f)) {
            put_given(t, &reader, f, ordinal);
            continue;
        }
        if (!checks) {
            put_field(t, &reader, f, ordinal, false);
            continue;
        }
        const bool open = can_be_absent(t, f);
        put(t, form, open ? "    if (" : "    ");
        if (open) {
            put_present(t, &reader, f, ordinal, true);
            put(t, form, ") { ");
        }
        put_field_call(t, &reader, f, ordinal);
        put(t, form, open ? " }\n" : "\n");
    }
    ordinal = 0;
    for (XrHirDefId f = next_field(t, definition, 0); later && f && healthy(t);
            f = next_field(t, definition, f), ++ordinal)
        if (waits(t, f))
            put_field(t, &reader, f, ordinal, true);
    if (checks)
        put(t, form, "}\n");
    else
        put_object(t, &reader);
    close_form(t, form);
}

/* Whether reading the type runs code, which its arguments can decide. */
static void write_runs(HirTyper *t, XrHirDefId definition, const HirShape *shape) {
    if (t->forms[definition] & 1u << XR_HIR_LIBRARY_JSON_RUNS_CODE)
        return;
    t->forms[definition] |= 1u << XR_HIR_LIBRARY_JSON_RUNS_CODE;
    HirForm form = open_reader(t, definition, shape, XR_HIR_LIBRARY_JSON_RUNS_CODE, "");
    put(t, &form, " -> bool { return ");
    bool any = false;
    for (uint32_t i = 0; i < HIR_BINDER_LIMIT && !shape->runs; ++i) {
        if (!(shape->values & 1u << i))
            continue;
        put(t, &form, any ? " || " : "");
        put_function(t, &form, XR_HIR_LIBRARY_JSON_RUNS_CODE,
            scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i)));
        put(t, &form, "()");
        any = true;
    }
    put(t, &form, any ? " }\n" : "true }\n");
    close_form(t, &form);
}

static void write_own_names(HirTyper *t, XrHirDefId definition, const HirShape *shape) {
    if (t->forms[definition] & 1u << XR_HIR_LIBRARY_JSON_OWN_NAMES)
        return;
    t->forms[definition] |= 1u << XR_HIR_LIBRARY_JSON_OWN_NAMES;
    HirForm form = open_reader(t, definition, shape, XR_HIR_LIBRARY_JSON_OWN_NAMES, "");
    put(t, &form, " -> Array<string>? {\n    const names: Array<string> = [");
    bool any = false;
    for (XrHirDefId f = next_field(t, definition, 0); f && healthy(t); f = next_field(t, definition, f)) {
        put(t, &form, any ? ", \"" : "\"");
        put(t, &form, text_at(t, def_at(t, f)->name));
        put(t, &form, "\"");
        any = true;
    }
    put(t, &form, "]\n    return names\n}\n");
    close_form(t, &form);
}

static void write_readers(HirTyper *t, XrHirDefId definition) {
    const HirShape shape = shape_of(t, definition, true);
    if (shape.refused)
        return; /* the place that decodes it is refused */
    const bool plain = def_at(t, definition)->kind == XR_HIR_DEF_ENUM, runs = shape.runs || shape.values;
    for (uint32_t r = 0; r < sizeof(json_readings) / sizeof(*json_readings) && healthy(t); ++r) {
        if (!(t->readings & 1u << r))
            continue;
        write_reader(t, &json_readings[r], definition, &shape, false);
        if (!plain && runs)
            write_reader(t, &json_readings[r], definition, &shape, true);
    }
    if (!plain && runs)
        write_runs(t, definition, &shape);
    if (!plain && t->readings & HIR_READS_REST)
        write_own_names(t, definition, &shape);
}

static void write_decoder(HirTyper *t, XrHirTypeId type) {
    const XrXirTypeNode row = *xr_hir_pool_node(t->tree, type);
    if (row.kind == XR_XIR_TYPE_NULLABLE || row.kind == XR_XIR_TYPE_ARRAY)
        needs_coding(t, xr_hir_type_id(row.element), true);
    if (row.kind == XR_XIR_TYPE_MAP)
        needs_coding(t, xr_hir_type_id(row.result), true);
    if (row.kind != XR_XIR_TYPE_NOMINAL)
        return;
    for (uint32_t i = 0; i < row.nominal.argument_count; ++i)
        needs_coding(t, xr_hir_type_id(xr_hir_pool_node(t->tree, type)->nominal.arguments[i]), true);
    write_readers(t, xr_hir_pool_definition(t->tree, type));
}

/* ---- What was noted ---- */

/* The sources that the program reads values from, and whether it keeps the
 * entries that a type does not have. A checked module does not say which of
 * them its functions take. */
static uint32_t sources_read(HirTyper *t) {
    uint32_t sources = 0;
    bool given = false;
    for (uint32_t m = 0; m < t->modules; ++m)
        given |= t->tree->input.modules[m].outline != NULL;
    for (uint32_t r = 0; r < sizeof(json_readings) / sizeof(*json_readings); ++r)
        if (t->tree->library[json_readings[r].read] || (given && library_function(t, json_readings[r].read)))
            sources |= 1u << r;
    return given || t->keeps_rest ? sources | HIR_READS_REST : sources;
}

/* Write the functions for the types that were noted. A module that comes in
 * can bring the second source, and then all types are looked at again. */
static void write_coders(HirTyper *t) {
    uint32_t at = 0;
    while (at < t->coded_count && !t->coded[at].decoded)
        ++at;
    if (at < t->coded_count) {
        t->here = (HirPlace){.module = t->coded[at].host};
        const uint32_t sources = sources_read(t);
        t->coded_written = sources == t->readings ? t->coded_written : 0;
        t->readings = sources;
    }
    for (; t->coded_written < t->coded_count && healthy(t); ++t->coded_written) {
        const HirCoded next = t->coded[t->coded_written];
        t->here = (HirPlace){.module = next.host};
        if (next.decoded)
            write_decoder(t, next.type);
        else if (library_function(t, XR_HIR_LIBRARY_JSON_VALUE))
            write_encoder(t, next.type, next.host);
    }
}
