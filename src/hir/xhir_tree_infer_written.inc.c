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
};

/* ---- The text of a module ---- */

enum { HIR_FORM_TARGETS = 32 };

typedef struct HirForm {
    char *bytes;
    uint32_t count, capacity;
    XrHirDefId named[HIR_FORM_TARGETS]; /* declarations that the text calls N0, N1 and so on */
    uint32_t name_count;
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

/* A type as the declaration `owner` wrote it. */
static void put_type(HirTyper *t, HirForm *form, XrHirDefId owner, XrHirSyntaxId syntax) {
    const XrHirTypeSyntax row = *syntax_at(t, syntax);
    const XrHirDefId target = row.target;
    if (row.kind == XR_HIR_SYNTAX_OPTIONAL) {
        put_type(t, form, owner, HIR_ROWS(LINKS, uint32_t)[row.first]);
        put(t, form, "?");
        return;
    }
    if (def_at(t, target)->kind == XR_HIR_DEF_TYPE_PARAMETER) {
        put(t, form, "P");
        put_number(t, form, target - signature_of(t, owner)->first_type_parameter);
    } else if (target && def_at(t, target)->module != UINT32_MAX) {
        put_declaration(t, form, target);
    } else {
        put(t, form, text_at(t, row.name));
    }
    for (uint32_t i = 0; i < row.count && healthy(t); ++i) {
        put(t, form, i ? ", " : "<");
        put_type(t, form, owner, HIR_ROWS(LINKS, uint32_t)[row.first + i]);
    }
    if (row.count)
        put(t, form, ">");
}

/* `<P0: Bound, P1>`, or without the bounds where they are used. */
static void put_parameters(HirTyper *t, HirForm *form, XrHirDefId definition, bool declares) {
    const uint32_t count = own_parameters(t, definition);
    for (uint32_t i = 0; i < count; ++i) {
        put(t, form, i ? ", P" : "<P");
        put_number(t, form, i);
        if (!declares)
            continue;
        const XrHirSyntaxId syntax = def_at(t, signature_of(t, definition)->first_type_parameter + i)->type;
        const XrHirTypeSyntax bounds = syntax ? *syntax_at(t, syntax) : (XrHirTypeSyntax){0};
        for (uint32_t b = 0; b < bounds.count; ++b) {
            put(t, form, b ? " & " : ": ");
            put_type(t, form, definition, HIR_ROWS(LINKS, uint32_t)[bounds.first + b]);
        }
    }
    if (count)
        put(t, form, ">");
}

/* Say where the names come from, and hand the text over. The module of the
 * first name is the one that the text is for. */
static void close_form(HirTyper *t, HirForm *form) {
    uint32_t targets[HIR_FORM_TARGETS], count = 0;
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
    if (healthy(t))
        xr_hir_tree_write(t->tree, form->bytes, targets, count);
    xr_compile_resources_free(form->bytes);
    receive_modules(t);
}

/* ---- Enums ---- */

/* The name of a variant, alone or after the name of its enum. */
static void write_names(HirTyper *t, XrHirDefId definition, XrHirDefId function, bool qualified) {
    HirForm form = {.named = {definition, function}, .name_count = 2};
    put(t, &form, "@by_type(N1, N0");
    put_parameters(t, &form, definition, false);
    put(t, &form, ")\nnosuspend fn written");
    put_parameters(t, &form, definition, true);
    put(t, &form, "(value: N0");
    put_parameters(t, &form, definition, false);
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

static void needs_form(HirTyper *t, XrHirLibrary library, XrHirTypeId type) {
    const XrHirDefId definition = xr_hir_pool_definition(t->tree, type);
    if (def_at(t, definition)->kind != XR_HIR_DEF_ENUM || t->forms[definition] & 1u << library)
        return;
    t->forms[definition] |= (uint8_t)(1u << library);
    write_names(t, definition, t->tree->library[library], library == XR_HIR_LIBRARY_TEXT);
}

/* The compiler calls the function for a value of this type. */
static void uses_library(HirTyper *t, XrHirLibrary library, XrHirTypeId type) {
    if (!t->tree->input.library || !healthy(t))
        return;
    const XrHirDefId found = xr_hir_tree_library_file(t->tree, t->here.module, library_functions[library].file,
        library_functions[library].function);
    receive_modules(t);
    if (!found || !healthy(t))
        return;
    t->tree->library[library] = found;
    needs_form(t, library, type);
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

/* The children of a node from `first` on, which are shown. */
static void shows_children(HirTyper *t, XrHirId node, uint32_t first) {
    for (uint32_t i = first; i < node_at(t, node)->count && healthy(t); ++i)
        shows(t, node_at(t, child_of(t, node, i))->type);
}
