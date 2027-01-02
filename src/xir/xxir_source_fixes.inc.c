/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_fixes.inc.c - The change of a text that takes a mistake back
 *
 * KEY CONCEPT:
 *   A mistake has a fix when one change is certain to be the right one. The
 *   change is read off the program tree and the text, so that it does not
 *   depend on how far the construction came. Words are looked up in the text
 *   because the tree has the places of names and not of keywords.
 */
static bool source_opens_nullable(const SourceNode *node);

/* One line of a file that the author of the program can change. */
typedef struct SourceLine {
    const char *text, *end; // END is that of the file
    int length;
} SourceLine;

static bool source_line_at(const char *text, const char *end, SourceLine *output) {
    const char *next = memchr(text, '\n', (size_t)(end - text));
    const ptrdiff_t length = (next ? next : end) - text;
    if (length > INT_MAX) return false;
    *output = (SourceLine){text, end, (int)length};
    return true;
}
static bool source_line_next(SourceLine *line) {
    const char *behind = line->text + line->length;
    return behind < line->end && source_line_at(behind + 1, line->end, line);
}
static bool source_line(const SourceContext *ctx, uint32_t module, int line, SourceLine *output) {
    if (!ctx->graph || module >= (uint32_t)ctx->graph->spec_count || line <= 0) return false;
    const XrModuleSpec *spec = &ctx->graph->specs[module];
    if (!spec->source_text || spec->embedded_source || spec->host || spec->authority.kind == XR_MODULE_IDENTITY_STDLIB ||
        spec->authority.kind == XR_MODULE_IDENTITY_PACKAGE ||
        !source_line_at(spec->source_text, spec->source_text + spec->source_length, output)) return false;
    for (int row = 1; row < line; ++row) if (!source_line_next(output)) return false;
    return true;
}
static bool source_word_byte(char byte) {
    return byte == '_' || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
        (unsigned char)byte >= 0x80;
}
/* Where the word before COLUMN starts, or zero. Columns count bytes from one. */
static int source_word_before(const SourceLine *line, int column, int *length) {
    int end = column - 1;
    if (end <= 0 || end > line->length) return 0;
    while (end && line->text[end - 1] == ' ') --end;
    if (end == column - 1) return 0;
    int start = end;
    while (start && source_word_byte(line->text[start - 1])) --start;
    *length = end - start;
    return start == end || (start && line->text[start - 1] == '@') ? 0 : start + 1;
}
static bool source_word_is(const SourceLine *line, int column, int length, const char *word) {
    return column && strlen(word) == (size_t)length && !memcmp(line->text + column - 1, word, (size_t)length);
}
static void source_fix_title(XrXirSourceFix *fix, const char *format, const char *name) XR_PRINTF_FMT(2, 0);
static void source_fix_title(XrXirSourceFix *fix, const char *format, const char *name) {
    const int written = snprintf(fix->title, sizeof(fix->title), format, name ? name : "?");
    if (!name || written < 0 || (size_t)written >= sizeof(fix->title)) fix->title[0] = '\0';
}
static XrXirSourceFix source_fix_insert(uint32_t module, int line, int column, const char *text, const char *format,
    const char *name) {
    XrXirSourceFix fix = {.module = module, .line = line, .column = column};
    snprintf(fix.text, sizeof(fix.text), "%s", text);
    source_fix_title(&fix, format, name);
    return fix;
}
/* Puts a word before the declaration of a name: before its keyword, and also
 * before the words in front of that one unless only the KEYWORD may follow. */
static XrXirSourceFix source_fix_declaration(const SourceContext *ctx, const XrHirDefinition *d, const char *word,
    const char *keyword, const char *format) {
    SourceLine line = {0};
    int length = 0, column = 0;
    if (!source_line(ctx, d->module, (int)d->range.line, &line)) return (XrXirSourceFix){0};
    column = source_word_before(&line, (int)d->range.column, &length);
    if (!column || (keyword && !source_word_is(&line, column, length, keyword))) return (XrXirSourceFix){0};
    for (int before = column; !keyword && before; before = source_word_before(&line, before, &length)) column = before;
    return source_fix_insert(d->module, (int)d->range.line, column, word, format, source_tree_text(ctx, d->name));
}

/* ---- Places that cannot be changed ---- */

/* The name that the place of a node starts with. */
static const SourceNode *source_fix_root(const SourceContext *ctx, const SourceNode *node) {
    for (unsigned depth = 0; node && depth < 128; ++depth) {
        if (source_is_name(node) || source_is(node, XR_HIR_NODE_THIS)) return node;
        if (!source_is_member(ctx, node) && !source_is_index(ctx, node) && !source_opens_nullable(node) &&
            !source_is(node, XR_HIR_NODE_ASSIGN) && !source_is(node, XR_HIR_NODE_UPDATE)) return NULL;
        node = source_child(ctx, node, 0);
    }
    return NULL;
}
/* `const x = …` becomes `var x = …`. An exported name stays a constant, and
 * a name of a loop or a pattern has no such word of its own. */
static XrXirSourceFix source_fix_variable(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *root = source_fix_root(ctx, node);
    const XrHirDefinition *d = root && source_is_name(root) ? source_definition(ctx, root) : NULL;
    SourceLine line = {0};
    int length = 0;
    if (!d || d->kind != XR_HIR_DEF_BINDING || d->flags & (XR_HIR_DEF_MUTABLE | XR_HIR_DEF_EXPORTED) ||
        !source_line(ctx, d->module, (int)d->range.line, &line)) return (XrXirSourceFix){0};
    const int column = source_word_before(&line, (int)d->range.column, &length);
    if (!source_word_is(&line, column, length, "const")) return (XrXirSourceFix){0};
    XrXirSourceFix fix = source_fix_insert(d->module, (int)d->range.line, column, "var", "Declare `%.80s` with `var`",
        source_tree_text(ctx, d->name));
    memcpy(fix.former, "const", sizeof("const"));
    return fix;
}
/* `name()` becomes `ref name()`. */
static XrXirSourceFix source_fix_receiver(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *root = source_fix_root(ctx, node);
    const XrHirDefinition *receiver = root && source_is(root, XR_HIR_NODE_THIS) ? source_definition(ctx, root) : NULL;
    if (!receiver || receiver->kind != XR_HIR_DEF_RECEIVER || !receiver->parent) return (XrXirSourceFix){0};
    const XrHirDefinition *method = &ctx->tree->view.definitions[receiver->parent - 1];
    SourceLine line = {0};
    if (method->kind != XR_HIR_DEF_METHOD || !source_line(ctx, method->module, (int)method->range.line, &line))
        return (XrXirSourceFix){0};
    return source_fix_insert(method->module, (int)method->range.line, (int)method->range.column, "ref ",
        "Add `ref` to `%.80s`", source_tree_text(ctx, method->name));
}

/* ---- Words before a value ---- */

/* Takes out the word that stands at the value or directly before it. */
static XrXirSourceFix source_fix_word(const SourceContext *ctx, const SourceNode *node, const char *const words[2],
    const char *format) {
    SourceLine line = {0};
    const SourceSpan at = source_span(ctx, node);
    const uint32_t module = source_node_module(ctx, node);
    if (!source_line(ctx, module, at.line, &line) || at.column <= 0 || at.column > line.length) return (XrXirSourceFix){0};
    for (unsigned pass = 0; pass < 2; ++pass) {
        int length = 0, column = at.column;
        if (pass) column = source_word_before(&line, at.column, &length);
        else while (column + length <= line.length && strchr("trymovef?!", line.text[column - 1 + length])) ++length;
        for (unsigned w = 0; w < 2 && words[w]; ++w) {
            if (!source_word_is(&line, column, length, words[w])) continue;
            int end = column + length;
            while (end <= line.length && line.text[end - 1] == ' ') ++end;
            XrXirSourceFix fix = source_fix_insert(module, at.line, column, "", format, words[w]);
            if ((size_t)(end - column) >= sizeof(fix.former)) return (XrXirSourceFix){0};
            memcpy(fix.former, line.text + column - 1, (size_t)(end - column));
            return fix;
        }
    }
    return (XrXirSourceFix){0};
}
static XrXirSourceFix source_fix_access(const SourceContext *ctx, const SourceNode *node) {
    static const char *const words[2] = {"ref", "move"};
    return source_fix_word(ctx, node, words, "Pass the argument without `%s`");
}
static XrXirSourceFix source_fix_return(const SourceContext *ctx, const SourceNode *node) {
    static const char *const words[2] = {"move", NULL};
    return source_fix_word(ctx, node, words, "Return the value without `%s`");
}
static XrXirSourceFix source_fix_try(const SourceContext *ctx, const SourceNode *node) {
    static const char *const words[2] = {"try?", "try!"};
    return source_fix_word(ctx, node, words, "Remove `%s`");
}
/* `f(x)` becomes `f(ref x)` when `x` is a place that may change. */
static XrXirSourceFix source_fix_reference(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *root = source_fix_root(ctx, node);
    const XrHirDefinition *d = root && source_is_name(root) ? source_definition(ctx, root) : NULL;
    SourceLine line = {0};
    if (!d || (d->kind == XR_HIR_DEF_PARAMETER ? d->mode != XR_PARAM_REF :
            d->kind != XR_HIR_DEF_BINDING || !(d->flags & XR_HIR_DEF_MUTABLE))) return (XrXirSourceFix){0};
    const uint32_t module = source_node_module(ctx, root);
    const SourceSpan at = source_span(ctx, root);
    if (!source_line(ctx, module, at.line, &line)) return (XrXirSourceFix){0};
    return source_fix_insert(module, at.line, at.column, "ref ", "Pass `%.80s` with `ref`", source_tree_text(ctx, d->name));
}

/* ---- Modules ---- */

static bool source_line_starts(const SourceLine *line, const char *word) {
    const size_t length = strlen(word);
    return (size_t)line->length >= length && !memcmp(line->text, word, length);
}
static bool source_line_blank(const SourceLine *line) {
    for (int i = 0; i < line->length; ++i) if (!strchr(" \t\r", line->text[i])) return false;
    return true;
}
/* The first import of a file, or the paragraph that its first statement is in:
 * comments at the top of a file are about the file, and so is `@entry(main)`. */
static int source_import_line(const SourceContext *ctx, uint32_t module, bool *imports) {
    SourceLine line = {0};
    int paragraph = 1;
    bool comment = false, more = source_line(ctx, module, 1, &line);
    for (int row = 1; more; ++row, more = source_line_next(&line)) {
        if (source_line_blank(&line)) { if (!comment) paragraph = row + 1; continue; }
        const bool opened = !comment && source_line_starts(&line, "/*");
        if (opened || comment) {
            comment = true;
            for (int i = 0; i + 1 < line.length; ++i) if (line.text[i] == '*' && line.text[i + 1] == '/') comment = false;
            continue;
        }
        if (source_line_starts(&line, "@entry")) paragraph = row + 1;
        if (source_line_starts(&line, "@entry") || source_line_starts(&line, "//")) continue;
        *imports = source_line_starts(&line, "import ");
        return *imports ? row : paragraph;
    }
    return 0;
}
/* What a module declares or imports under a name. */
static const XrHirDefinition *source_module_member(const SourceContext *ctx, uint32_t module, const char *name) {
    const XrHirTreeView *view = &ctx->tree->view;
    if (module >= view->module_count || !name) return NULL;
    for (XrHirDefId d = view->definitions[view->modules[module].definition - 1].first; d; d = view->definitions[d - 1].next) {
        const char *text = source_tree_text(ctx, view->definitions[d - 1].name);
        if (text && !strcmp(text, name)) return &view->definitions[d - 1];
    }
    return NULL;
}
/* Imports a module of the library that the file does not know yet. */
static XrXirSourceFix source_fix_library(const SourceContext *ctx, uint32_t module, const char *name) {
    char text[sizeof(((XrXirSourceFix *)0)->text)];
    bool imports = false;
    if (!ctx->tree || name[0] == '_' || !xr_stdlib_source_descriptor(name) || source_module_member(ctx, module, name))
        return (XrXirSourceFix){0};
    const int row = source_import_line(ctx, module, &imports);
    const int written = snprintf(text, sizeof(text), imports ? "import %s\n" : "import %s\n\n", name);
    if (!row || written < 0 || (size_t)written >= sizeof(text)) return (XrXirSourceFix){0};
    return source_fix_insert(module, row, 1, text, "Import `%.80s`", name);
}
/* A text that begins with a module and a dot, as `time.Duration` does. */
static XrXirSourceFix source_fix_path(const SourceContext *ctx, uint32_t module, const char *path, int length) {
    char name[64];
    int end = 0;
    while (path && end < length && source_word_byte(path[end])) ++end;
    if (!end || end >= length || path[end] != '.' || (size_t)end >= sizeof(name)) return (XrXirSourceFix){0};
    memcpy(name, path, (size_t)end);
    name[end] = '\0';
    return source_fix_library(ctx, module, name);
}
static XrXirSourceFix source_fix_import(const SourceContext *ctx, const SourceNode *node) {
    const SourceSpan at = source_span(ctx, node);
    const uint32_t module = source_node_module(ctx, node);
    SourceLine line = {0};
    if (!source_line(ctx, module, at.line, &line) || at.column <= 0 || at.column > line.length) return (XrXirSourceFix){0};
    int start = at.column - 1;
    /* A literal stands at the last name of its type. */
    if (start && line.text[start - 1] == '.') --start;
    while (start < at.column - 1 && start && source_word_byte(line.text[start - 1])) --start;
    return source_fix_path(ctx, module, line.text + start, line.length - start);
}
/* The declaration of a module that an import asks for is there, but private. */
static XrXirSourceFix source_fix_export(const SourceContext *ctx, uint32_t module, const char *name) {
    const XrHirDefinition *row = source_module_member(ctx, module, name);
    if (!row || row->kind == XR_HIR_DEF_IMPORT || row->flags & (XR_HIR_DEF_EXPORTED | XR_HIR_DEF_MUTABLE))
        return (XrXirSourceFix){0};
    return source_fix_declaration(ctx, row, "export ", row->kind == XR_HIR_DEF_BINDING ? "const" : NULL, "Export `%.80s`");
}
/* A class that another file names is exported already. */
static XrXirSourceFix source_fix_open(const SourceContext *ctx, const XrHirDefinition *parent) {
    if (!(parent->flags & XR_HIR_DEF_EXPORTED)) return (XrXirSourceFix){0};
    return source_fix_declaration(ctx, parent, "open ", "class", "Add `open` to class `%.80s`");
}

/* ---- The mistakes ---- */

/* A mistake with one text has one fix. Who reports a mistake that names its
 * subject gives the fix along. */
typedef struct SourceFixRule {
    const char *message;
    XrXirSourceFix (*find)(const SourceContext *, const SourceNode *);
} SourceFixRule;
static const SourceFixRule source_fix_rules[] = {
    {"E0336: this expression cannot throw", source_fix_try},
    {"E0351: there is no type with this name here", source_fix_import},
    {"E0351: there is no value with this name here", source_fix_import},
    {"E0353: only a `var`", source_fix_variable},
    {"E0353: this method only reads `this`", source_fix_receiver},
    {"E0356: a ref argument must be a `var`", source_fix_variable},
    {"E0356: a ref parameter requires a ref argument", source_fix_reference},
    {"E0356: return move is not allowed", source_fix_return},
    {"E0356: this call edits its argument, which must be a `var`", source_fix_variable},
    {"E0356: this parameter only reads its argument", source_fix_access},
};
static XrXirSourceFix source_fix_find(const SourceContext *ctx, const SourceNode *node, const XrHirTypeSyntax *written,
    const char *message) {
    if (!ctx->tree) return (XrXirSourceFix){0};
    if (written) {
        const char *path = !strncmp(message, "E0351: ", 7) ? source_tree_text(ctx, written->name) : NULL;
        return source_fix_path(ctx, ctx->diagnostic.module, path, path ? (int)strlen(path) : 0);
    }
    if (!node || source_made(node)) return (XrXirSourceFix){0};
    for (size_t i = 0; i < sizeof(source_fix_rules) / sizeof(*source_fix_rules); ++i)
        if (!strncmp(message, source_fix_rules[i].message, strlen(source_fix_rules[i].message)))
            return source_fix_rules[i].find(ctx, node);
    return (XrXirSourceFix){0};
}

/* ---- Names that are spelled wrong ---- */

/* Whether MESSAGE ends with the name, which can be a part of `module.name`. */
static bool source_is_said(const char *message, const char *name) {
    const size_t length = strlen(name);
    const char *said = strrchr(message, '`');
    while (said && said > message && said[-1] != '`') --said;
    for (; said && *said; ++said) {
        if (!strncmp(said, name, length) && (said[length] == '`' || said[length] == '.')) return true;
        said = strpbrk(said, ".`");
        if (!said) break;
    }
    return false;
}

/* A mistake says which name is not known, and the program tree has the place of
 * the name and the one that is meant. */
static void source_fix_spelling(SourceContext *ctx) {
    XrXirSourceDiagnostic *said = &ctx->diagnostic;
    const XrHirTreeView *view = ctx->tree ? &ctx->tree->view : NULL;
    const XrHirSpelling *found = NULL;
    SourceLine line = {0};
    if (!view || said->fix.title[0]) return;
    for (uint32_t i = 0; i < view->spelling_count; ++i) {
        const XrHirSpelling *row = &view->spellings[i];
        if (row->module == said->module && (int)row->line == said->line && (int)row->column >= said->column &&
            (!found || row->column < found->column) && source_is_said(said->message, source_tree_text(ctx, row->name)))
            found = row;
    }
    if (!found || !source_line(ctx, found->module, (int)found->line, &line)) return;
    const char *name = source_tree_text(ctx, found->name), *meant = source_tree_text(ctx, found->meant);
    XrXirSourceFix fix = {.module = found->module, .line = (int)found->line, .column = (int)found->column};
    const int titled = snprintf(fix.title, sizeof(fix.title), "Change `%s` to `%s`", name, meant);
    const int written = snprintf(fix.text, sizeof(fix.text), "%s", meant);
    if (titled < 0 || (size_t)titled >= sizeof(fix.title) || written < 0 || (size_t)written >= sizeof(fix.text)) return;
    snprintf(fix.former, sizeof(fix.former), "%s", name);
    said->fix = fix;
}
