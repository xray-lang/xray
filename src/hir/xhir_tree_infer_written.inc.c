/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_written.inc.c - Functions that the compiler writes for a type
 *
 * KEY CONCEPT:
 *   A library function can have one implementation for each type. Those for
 *   built-in types are in the library. The one for a type of the program is
 *   written here, in the language, as a module of its own that goes through
 *   the same steps as any other. It is written when something first needs it.
 */
static const struct { const char *file, *function; } library_functions[XR_HIR_LIBRARY_COUNT] = {
    [XR_HIR_LIBRARY_TEXT] = {"prelude/text.xr", "textOf"},
    [XR_HIR_LIBRARY_NAME] = {"prelude/text.xr", "nameOf"},
    [XR_HIR_LIBRARY_UNEQUAL] = {"prelude/unequal.xr", "unequal"},
    [XR_HIR_LIBRARY_JSON_VALUE] = {"json/typed-encoding.xr", "jsonValue"},
    [XR_HIR_LIBRARY_JSON_ARRAY] = {"json/value.xr", "jsonOfArray"},
    [XR_HIR_LIBRARY_JSON_OBJECT] = {"json/value.xr", "jsonOfObject"},
    [XR_HIR_LIBRARY_JSON_FROM_VALUE] = {"json/value-reading.xr", "jsonFromValue"},
    [XR_HIR_LIBRARY_JSON_CHECK_VALUE] = {"json/value-reading.xr", "jsonCheckValue"},
    [XR_HIR_LIBRARY_JSON_FROM_TEXT] = {"json/text-reading.xr", "jsonFromText"},
    [XR_HIR_LIBRARY_JSON_CHECK_TEXT] = {"json/text-reading.xr", "jsonCheckText"},
    [XR_HIR_LIBRARY_JSON_RUNS_CODE] = {"json/decoding-order.xr", "jsonRunsCode"},
    [XR_HIR_LIBRARY_JSON_ABSENT] = {"json/decoding-order.xr", "jsonAbsent"},
    [XR_HIR_LIBRARY_JSON_OWN_NAMES] = {"json/decoding-order.xr", "jsonOwnNames"},
    [XR_HIR_LIBRARY_JSON_MEMBERS] = {"json/token-index.xr", "jsonMembers"},
    [XR_HIR_LIBRARY_JSON_KIND] = {"json/value.xr", "jsonKind"},
    [XR_HIR_LIBRARY_JSON_AS_BOOL] = {"json/value.xr", "jsonBool"},
    [XR_HIR_LIBRARY_JSON_AS_I64] = {"json/value.xr", "jsonI64"},
    [XR_HIR_LIBRARY_JSON_AS_F64] = {"json/value.xr", "jsonF64"},
    [XR_HIR_LIBRARY_JSON_AS_STRING] = {"json/value.xr", "jsonString"},
    [XR_HIR_LIBRARY_JSON_AS_OBJECT] = {"json/value.xr", "jsonObject"},
};

/* A function of a library file, for the module that is being read. */
static XrHirDefId library_file(HirTyper *t, const char *file, const char *function) {
    if (!t->tree->input.library || !healthy(t))
        return 0;
    const XrHirDefId found = xr_hir_tree_library_file(t->tree, t->here.module, file, function);
    receive_modules(t);
    return healthy(t) ? found : 0;
}

static XrHirDefId library_function(HirTyper *t, XrHirLibrary library) {
    const XrHirDefId found = library_file(t, library_functions[library].file, library_functions[library].function);
    if (found)
        t->tree->library[library] = found;
    return found;
}

/* ---- The text of a module ---- */

enum { HIR_FORM_TARGETS = 64 };

typedef struct HirForm {
    char *bytes;
    uint32_t count, capacity;
    XrHirDefId named[HIR_FORM_TARGETS]; /* declarations that the text calls N0, N1 and so on */
    uint32_t name_count;
    uint32_t host;    /* one-based module that the text is for, or zero for that of N0 */
    uint32_t reader;  /* one-based module that reads a declaration of the text, or zero */
    const char *read; /* that declaration */
    uint32_t strings; /* the type parameters that stand for string */
    bool decoded;     /* it reads JSON instead of writing it */
    bool refused;     /* the text cannot say what it should */
} HirForm;

static void put_bytes(HirTyper *t, HirForm *form, const char *bytes, size_t length) {
    if (!healthy(t))
        return;
    if (length >= UINT32_MAX - form->count) {
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
        return;
    }
    if (!xr_hir_tree_reserve(t->tree, (void **)&form->bytes, &form->capacity, form->count + (uint32_t)length + 1, 1))
        return;
    memcpy(form->bytes + form->count, bytes, length);
    form->count += (uint32_t)length;
    form->bytes[form->count] = 0;
}

static void put(HirTyper *t, HirForm *form, const char *text) {
    put_bytes(t, form, text, strlen(text));
}

static void put_number(HirTyper *t, HirForm *form, uint32_t number) {
    char digits[10];
    size_t at = sizeof(digits);
    do {
        digits[--at] = (char)('0' + number % 10);
        number /= 10;
    } while (number);
    put_bytes(t, form, digits + at, sizeof(digits) - at);
}

/* A declaration of any module, under a name that no other can have here. */
static void put_declaration(HirTyper *t, HirForm *form, XrHirDefId definition) {
    uint32_t at = 0;
    while (at < form->name_count && form->named[at] != definition)
        ++at;
    if (at == HIR_FORM_TARGETS) {
        fail(t, XR_COMPILE_RESOURCE_OVERFLOW);
        return;
    }
    if (at == form->name_count)
        form->named[form->name_count++] = definition;
    put(t, form, "N");
    put_number(t, form, at);
}

static void put_type(HirTyper *t, HirForm *form, XrHirTypeId type);

static void put_types(HirTyper *t, HirForm *form, const char *open, const XrXirCallableParameter *types, uint32_t count,
    const char *between, const char *close) {
    put(t, form, open);
    for (uint32_t i = 0; i < count && healthy(t); ++i) {
        put(t, form, i ? between : "");
        put_type(t, form, xr_hir_type_id(types[i].type));
    }
    put(t, form, close);
}

static void put_element(HirTyper *t, HirForm *form, const char *name, XrXirType element) {
    put(t, form, name);
    put(t, form, "<");
    put_type(t, form, xr_hir_type_id(element));
    put(t, form, ">");
}

/* A type of values. The type parameters are those of the declaration that the
 * text is for. */
static void put_type(HirTyper *t, HirForm *form, XrHirTypeId type) {
    static const char *const scalars[] = {
        [XR_XIR_I64] = "i64", [XR_XIR_BOOL] = "bool", [XR_XIR_STRING] = "string", [XR_XIR_RUNE] = "rune",
        [XR_XIR_I8] = "i8", [XR_XIR_I16] = "i16", [XR_XIR_I32] = "i32", [XR_XIR_U8] = "u8", [XR_XIR_U16] = "u16",
        [XR_XIR_U32] = "u32", [XR_XIR_U64] = "u64", [XR_XIR_F32] = "f32", [XR_XIR_F64] = "f64",
        [XR_XIR_JSON_VALUE] = "JSON.Value",
    };
    const uint32_t id = type ? (uint32_t)xr_hir_type_of(type) : UINT32_MAX;
    if (id < sizeof(scalars) / sizeof(*scalars) && scalars[id]) {
        put(t, form, scalars[id]);
        return;
    }
    if (type && xr_xir_type_is_parameter((XrXirType)id)) {
        const uint32_t at = id - XR_XIR_TYPE_PARAMETER_BASE;
        if (at < HIR_BINDER_LIMIT && form->strings & 1u << at) {
            put(t, form, "string");
            return;
        }
        put(t, form, "P");
        put_number(t, form, at);
        return;
    }
    const XrXirTypeNode *known = xr_hir_pool_node(t->tree, type);
    const XrXirTypeNode row = known ? *known : (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE};
    const XrHirDefId named = xr_hir_pool_definition(t->tree, type);
    switch (row.kind) {
    case XR_XIR_TYPE_NULLABLE: {
        const bool grouped = xr_hir_pool_is(t->tree, xr_hir_type_id(row.element), XR_XIR_TYPE_DATA_UNION);
        put(t, form, grouped ? "(" : "");
        put_type(t, form, xr_hir_type_id(row.element));
        put(t, form, grouped ? ")?" : "?");
        break;
    }
    case XR_XIR_TYPE_ARRAY: put_element(t, form, "Array", row.element); break;
    case XR_XIR_TYPE_SET: put_element(t, form, "Set", row.element); break;
    case XR_XIR_TYPE_MAP: {
        const XrXirCallableParameter pair[] = {{.type = row.element}, {.type = row.result}};
        put_types(t, form, "Map<", pair, 2, ", ", ">");
        break;
    }
    case XR_XIR_TYPE_TUPLE: put_types(t, form, "(", row.parameters, row.parameter_count, ", ", ")"); break;
    case XR_XIR_TYPE_DATA_UNION: put_types(t, form, "", row.parameters, row.parameter_count, " | ", ""); break;
    case XR_XIR_TYPE_NOMINAL:
        put_declaration(t, form, named);
        for (uint32_t i = 0; i < row.nominal.argument_count && healthy(t); ++i) {
            put(t, form, i ? ", " : "<");
            put_type(t, form, xr_hir_type_id(row.nominal.arguments[i]));
        }
        put(t, form, row.nominal.argument_count ? ">" : "");
        break;
    default:
        form->refused = true; /* no value of another type is written by itself */
    }
}

/* What a type parameter must be able to do. */
static void put_bound(HirTyper *t, HirForm *form, XrHirSyntaxId syntax) {
    const XrHirTypeSyntax row = *syntax_at(t, syntax);
    /* The bound can name an import, which stands for what it imports. */
    const XrHirDefId target = subject_of(t, row.target);
    if (target && def_at(t, target)->module != UINT32_MAX)
        put_declaration(t, form, target);
    else
        put(t, form, text_at(t, row.name));
    for (uint32_t i = 0; i < row.count && healthy(t); ++i) {
        put(t, form, i ? ", " : "<");
        put_type(t, form, written_type(t, HIR_ROWS(LINKS, uint32_t)[row.first + i]));
    }
    put(t, form, row.count ? ">" : "");
}

/* The type parameters of a declaration where they are used. */
static void put_arguments(HirTyper *t, HirForm *form, XrHirDefId definition) {
    const uint32_t count = own_parameters(t, definition);
    for (uint32_t i = 0; i < count; ++i) {
        put(t, form, i ? ", " : "<");
        put_type(t, form, scalar((XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i)));
    }
    put(t, form, count ? ">" : "");
}

/* `<P0: Bound, P1>`. A value of each type in `coded` has a JSON form. */
static void put_parameters(HirTyper *t, HirForm *form, XrHirDefId definition, uint32_t coded) {
    const uint32_t count = own_parameters(t, definition);
    bool any = false;
    for (uint32_t i = 0; i < count && healthy(t); ++i) {
        if (form->strings & 1u << i)
            continue;
        put(t, form, any ? ", P" : "<P");
        put_number(t, form, i);
        any = true;
        const XrHirSyntaxId syntax = def_at(t, signature_of(t, definition)->first_type_parameter + i)->type;
        const XrHirTypeSyntax bounds = syntax ? *syntax_at(t, syntax) : (XrHirTypeSyntax){0};
        for (uint32_t b = 0; b < bounds.count; ++b) {
            put(t, form, b ? " & " : ": ");
            put_bound(t, form, HIR_ROWS(LINKS, uint32_t)[bounds.first + b]);
        }
        if (coded & 1u << i && !asks_coding(t, syntax, form->decoded)) {
            put(t, form, bounds.count ? " & JSON." : ": JSON.");
            put(t, form, form->decoded ? "Decodable" : "Encodable");
        }
    }
    put(t, form, any ? ">" : "");
}

/* Say where the names come from, and hand the text over. Gives the declaration
 * that the form is written to read. */
static XrHirDefId close_form(HirTyper *t, HirForm *form) {
    uint32_t targets[HIR_FORM_TARGETS + 1], count = 0;
    targets[count++] = form->host ? form->host - 1 : def_at(t, form->named[0])->module;
    for (uint32_t i = 0; i < form->name_count && healthy(t); ++i) {
        const XrHirDefinition row = *def_at(t, form->named[i]);
        uint32_t at = 0;
        while (at < count && targets[at] != row.module)
            ++at;
        if (at == count)
            targets[count++] = row.module;
        put(t, form, "import { ");
        put(t, form, text_at(t, row.name));
        put(t, form, " as N");
        put_number(t, form, i);
        put(t, form, " } from \"module/");
        put_number(t, form, at);
        put(t, form, "\"\n");
    }
    const XrHirDefId written = healthy(t) && !form->refused ?
        xr_hir_tree_write(t->tree, form->reader, form->read, form->bytes, targets, count) : 0;
    xr_compile_resources_free(form->bytes);
    receive_modules(t);
    return written;
}

/* ---- Regular expressions ---- */

/* A literal of the language that stands for these bytes of UTF-8. */
static void put_text(HirTyper *t, HirForm *form, XrHirTextId text) {
    static const char digits[] = "0123456789abcdef";
    const uint32_t length = text ? HIR_ROWS(TEXTS, XrHirText)[text - 1].length : 0;
    put(t, form, "\"");
    for (uint32_t i = 0; i < length && healthy(t); ++i) {
        const unsigned char byte = (unsigned char)text_at(t, text)[i];
        const char escaped[] = {'\\', (char)byte}, code[] = {'\\', 'x', digits[byte >> 4], digits[byte & 15]};
        if (byte == '"' || byte == '\\' || byte == '$')
            put_bytes(t, form, escaped, sizeof(escaped));
        else if (byte < ' ')
            put_bytes(t, form, code, sizeof(code));
        else
            put_bytes(t, form, (const char *)&byte, 1);
    }
    put(t, form, "\"");
}

/* `re"..."`. The program has one constant for each pattern, however often it is
 * written. The compiler makes what the constant holds, so no pattern is read
 * while the program runs. */
static XrHirTypeId infer_regex(HirTyper *t, XrHirId node) {
    static const char file[] = "prelude/regex.xr";
    const XrHirTextId pattern = HIR_ROWS(LITERALS, XrHirLiteralValue)[node_at(t, node)->data - 1].text;
    const XrHirDefId compile = library_file(t, file, "regexProgram"), make = library_file(t, file, "regexLiteral");
    const XrHirDefId type = library_definition(t, "Regex");
    if (!compile || !make || !type)
        return 0;
    HirForm form = {.named = {compile, make}, .name_count = 2, .reader = t->here.module + 1, .read = "literal"};
    put(t, &form, "export const literal = N1(");
    put_text(t, &form, pattern);
    put(t, &form, ", comptime N0(");
    put_text(t, &form, pattern);
    put(t, &form, "))\n");
    const XrHirDefId literal = close_form(t, &form);
    HIR_ROWS(LITERALS, XrHirLiteralValue)[node_at(t, node)->data - 1].made = literal;
    return applied_type(t, type, NULL, 0);
}

/* ---- Enums ---- */

/* The name of a variant, alone or after the name of its enum. */
static void write_names(HirTyper *t, XrHirDefId definition, XrHirDefId function, bool qualified) {
    HirForm form = {.named = {definition, function}, .name_count = 2};
    put(t, &form, "@by_type(N1, N0");
    put_arguments(t, &form, definition);
    put(t, &form, ")\nnosuspend fn written");
    put_parameters(t, &form, definition, 0);
    put(t, &form, "(value: N0");
    put_arguments(t, &form, definition);
    put(t, &form, ") -> string {\n    return match (value.ordinal) {\n");
    uint32_t ordinal = 0;
    for (XrHirDefId at = def_at(t, definition)->first; at; at = def_at(t, at)->next) {
        if (def_at(t, at)->kind != XR_HIR_DEF_VARIANT)
            continue;
        XrHirDefId later = def_at(t, at)->next;
        while (later && def_at(t, later)->kind != XR_HIR_DEF_VARIANT)
            later = def_at(t, later)->next;
        put(t, &form, "        ");
        if (later)
            put_number(t, &form, ordinal++);
        else
            put(t, &form, "_");
        put(t, &form, " => \"");
        if (qualified) {
            put(t, &form, text_at(t, def_at(t, definition)->name));
            put(t, &form, ".");
        }
        put(t, &form, text_at(t, def_at(t, at)->name));
        put(t, &form, later ? "\",\n" : "\"\n");
    }
    put(t, &form, "    }\n}\n");
    close_form(t, &form);
}

/* ---- What asks for them ---- */

static void write_form(HirTyper *t, XrHirLibrary library, XrHirDefId definition) {
    if (def_at(t, definition)->kind != XR_HIR_DEF_ENUM || t->forms[definition] & 1u << library)
        return;
    t->forms[definition] |= 1u << library;
    write_names(t, definition, t->tree->library[library], library == XR_HIR_LIBRARY_TEXT);
}

/* The compiler calls the function for a value of this type. */
static void uses_library(HirTyper *t, XrHirLibrary library, XrHirTypeId type) {
    if (library_function(t, library))
        write_form(t, library, xr_hir_pool_definition(t->tree, type));
}

/* A place that shows a value as text. Most types have an instruction for it. */
static void shows(HirTyper *t, XrHirTypeId type) {
    const XrHirTypeId element = xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) ?
        xr_hir_pool_element(t->tree, type) : 0;
    if (def_at(t, xr_hir_pool_definition(t->tree, type))->kind == XR_HIR_DEF_ENUM ||
        is_scalar(element, XR_XIR_STRING) || (xr_hir_pool_is(t->tree, element, XR_XIR_TYPE_ARRAY) &&
            is_scalar(xr_hir_pool_element(t->tree, element), XR_XIR_U8)))
        uses_library(t, XR_HIR_LIBRARY_TEXT, type);
}

/* A value of a type with equality holds enums only as itself, in an optional
 * or in an array. */
static XrHirTypeId compared_leaf(HirTyper *t, XrHirTypeId type) {
    while (xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_NULLABLE) || xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_ARRAY))
        type = xr_hir_pool_element(t->tree, type);
    return type;
}

/* A failed `expectEqual` shows its values. In a generic function they can be
 * of any enum that takes the place of a type parameter somewhere. */
static void shows_unequal(HirTyper *t, XrHirTypeId type) {
    if (!library_function(t, XR_HIR_LIBRARY_UNEQUAL))
        return;
    const XrHirTypeId leaf = compared_leaf(t, type);
    if (def_at(t, xr_hir_pool_definition(t->tree, leaf))->kind == XR_HIR_DEF_ENUM)
        uses_library(t, XR_HIR_LIBRARY_TEXT, leaf);
    t->shows_any |= xr_xir_type_is_parameter(xr_hir_type_of(leaf));
}

static void binds_shown(HirTyper *t, const HirBinder *binder) {
    for (uint32_t i = 0; i < binder->count; ++i) {
        const XrHirDefId definition = xr_hir_pool_definition(t->tree, compared_leaf(t, binder->with[i]));
        if (def_at(t, definition)->kind == XR_HIR_DEF_ENUM)
            t->forms[definition] |= HIR_FORM_BOUND;
    }
}

/* A checked module does not say whether its generic functions show values. */
static void write_shown(HirTyper *t) {
    for (uint32_t m = 0; m < t->modules; ++m)
        t->shows_any |= t->tree->input.modules[m].outline != NULL;
    for (XrHirDefId d = 1; t->shows_any && d <= t->definitions && healthy(t); ++d) {
        if (!(t->forms[d] & HIR_FORM_BOUND))
            continue;
        t->here = (HirPlace){.module = def_at(t, d)->module};
        if (library_function(t, XR_HIR_LIBRARY_TEXT))
            write_form(t, XR_HIR_LIBRARY_TEXT, d);
    }
}

/* The children of a node from `first` on, which are shown. */
static void shows_children(HirTyper *t, XrHirId node, uint32_t first) {
    for (uint32_t i = first; i < node_at(t, node)->count && healthy(t); ++i)
        shows(t, node_at(t, child_of(t, node, i))->type);
}
