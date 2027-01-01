/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_type_uses.inc.c - References of the types that a program writes
 *
 * KEY CONCEPT:
 *   Checking asks for one written type many times, or never when nothing needs
 *   it. The tree holds every written type once with its name resolved, so an
 *   editor gets its references from there. The parser puts a copy of its body
 *   where an alias is used; the copies have the place of the original.
 */
typedef struct SourceTypeUse {
    uint32_t line, column, length, binding, target;
} SourceTypeUse;

static int source_type_use_order(const void *left, const void *right) {
    const SourceTypeUse *a = left, *b = right;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return a->column == b->column ? 0 : a->column < b->column ? -1 : 1;
}
/* The name that a module-level definition has in its module. */
static const SourceName *source_defined_name(SourceContext *ctx, XrHirDefId definition) {
    const XrHirDefinition *row = &ctx->tree->view.definitions[definition - 1];
    return row->module < ctx->module_count ? find_name(ctx, ctx->names[row->module], source_tree_text(ctx, row->name)) : NULL;
}
/* Sets what the program names and what that stands for. They differ for an
 * imported name. Leaves both zero for a type that the program does not declare. */
static bool source_type_use(SourceContext *ctx, const XrHirTypeSyntax *type, uint32_t *names, SourceTypeUse *use) {
    *use = (SourceTypeUse){0};
    const XrHirSpan at = type->range;
    if (type->kind != XR_HIR_SYNTAX_NAMED || !type->target || !at.line || at.end_line != at.line) return true;
    const char *spelling = source_tree_text(ctx, type->name), *dot = source_text_find(ctx, spelling, '.');
    /* What constructs a value is an expression, and has its references already. */
    if (ctx->diagnostic.status != XR_XIR_OK || at.end_column <= at.column ||
        at.end_column - at.column != source_text_size(ctx, dot ? dot + 1 : spelling)) return true;
    XrHirDefId named = type->target, meant = named;
    const XrHirDefinition *rows = ctx->tree->view.definitions;
    if (rows[named - 1].kind == XR_HIR_DEF_IMPORT && rows[named - 1].target) meant = rows[named - 1].target;
    const uint32_t kind = rows[meant - 1].kind;
    if (kind < XR_HIR_DEF_CLASS || kind > XR_HIR_DEF_ENUM) return true;
    for (uint32_t i = 0; i < 2; ++i) {
        uint32_t *known = &names[(i ? meant : named) - 1];
        if (!*known) {
            const SourceName *name = source_defined_name(ctx, i ? meant : named);
            if (ctx->diagnostic.status != XR_XIR_OK) return false;
            *known = name && name->declaration ? name->declaration : UINT32_MAX;
        }
        if (*known == UINT32_MAX) return true;
    }
    *use = (SourceTypeUse){at.line, at.column, at.end_column - at.column, names[named - 1], names[meant - 1]};
    return true;
}
/* The module that stands before the type, as `shapes` in `shapes.Circle`. */
static bool source_type_qualifier(SourceContext *ctx, const XrHirTypeSyntax *type, uint32_t module, SourceTypeUse *use) {
    *use = (SourceTypeUse){0};
    const char *spelling = type->kind == XR_HIR_SYNTAX_NAMED && type->line ? source_tree_text(ctx, type->name) : NULL;
    const char *dot = spelling ? source_text_find(ctx, spelling, '.') : NULL;
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (!dot || type->range.end_line != type->range.line) return true;
    const size_t length = (size_t)(dot - spelling);
    char *prefix = source_alloc(ctx, length + 1, 1);
    if (!prefix || !source_copy_bytes(ctx, NULL, prefix, spelling, length)) return false;
    const SourceName *name = find_name(ctx, ctx->names[module], prefix);
    if (name && name->kind == SOURCE_MODULE && name->declaration)
        *use = (SourceTypeUse){type->line, type->column, (uint32_t)length, name->declaration, name->declaration};
    return ctx->diagnostic.status == XR_XIR_OK;
}
static bool source_query_type_uses(SourceContext *ctx) {
    if (!ctx->call_observations) return true;
    const XrHirTreeView *tree = &ctx->tree->view;
    const uint32_t outside = ctx->module;
    uint32_t largest = 0;
    for (uint32_t m = 0; m < tree->module_count; ++m)
        if (tree->modules[m].type_count > largest) largest = tree->modules[m].type_count;
    if (!largest) return true;
    uint32_t *names = source_alloc(ctx, tree->definition_count, sizeof(*names));
    SourceTypeUse *uses = source_alloc(ctx, (size_t)largest * 2, sizeof(*uses));
    bool ok = names && uses;
    for (uint32_t m = 0; ok && m < tree->module_count; ++m) {
        const XrHirModule *module = &tree->modules[m];
        uint32_t count = 0;
        for (uint32_t t = 0; ok && t < module->type_count; ++t) {
            const XrHirTypeSyntax *type = &tree->types[module->first_type - 1 + t];
            ok = (t % 64 || source_request_poll(ctx, NULL)) && source_type_use(ctx, type, names, &uses[count]);
            count += uses[count].target != 0;
            ok = ok && source_type_qualifier(ctx, type, m, &uses[count]);
            count += uses[count].target != 0;
        }
        if (ok && count) qsort(uses, count, sizeof(*uses), source_type_use_order);
        ctx->module = m;
        for (uint32_t u = 0; ok && u < count; ++u) {
            if (u && !source_type_use_order(&uses[u - 1], &uses[u])) continue;
            const XrXirSourceRange range = {m, (int)uses[u].line, (int)uses[u].column, (int)uses[u].line,
                (int)(uses[u].column + uses[u].length)};
            XrXirSourceReference *record = source_query_reference_slot(ctx);
            ok = record != NULL;
            if (!ok) break;
            const XrXirSourceAccess access = ctx->query.declarations[uses[u].target - 1].kind == XR_XIR_SOURCE_MODULE ?
                XR_XIR_SOURCE_READ : XR_XIR_SOURCE_TYPE_USE;
            *record = (XrXirSourceReference){range, uses[u].binding, uses[u].target, access, NULL, false};
            ok = source_query_syntax_reference(ctx, range);
        }
    }
    ctx->module = outside;
    if (uses) source_retire_array(ctx, uses);
    if (names) source_retire_array(ctx, names);
    return ok;
}
