/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_semantic_impl.h - What each name of a file stands for
 *
 * KEY CONCEPT:
 *   The checker knows the declaration behind a name; the colors say what kind
 *   it is. A place that the checker does not explain has no token, and the
 *   editor keeps the color of its own grammar there.
 */
#include "../../types/xty_interface.h"
#include "xlsp_semantic_legend.h"
struct XlspSourceTokens {XrCompileResources *resources;XlspSourceToken *items;size_t count,capacity;};
void xlsp_source_tokens_free(XlspSourceTokens *tokens) {
    if(tokens){xr_compile_resources_free(tokens->items);xr_compile_resources_free(tokens);}
}
const XlspSourceToken *xlsp_source_tokens_items(const XlspSourceTokens *tokens,size_t *count) {
    if(count)*count=tokens?tokens->count:0;
    return tokens?tokens->items:NULL;
}
XR_FUNC XrXirStatus xlsp_source_tokens_clone(XrCompileResources *resources,const XlspSourceTokens *input,XlspSourceTokens **out) {
    if(!resources||!input||!out||*out||input->count>input->capacity||(input->count&&!input->items))return XR_XIR_BAD_STRUCTURE;
    if(input->count>SIZE_MAX/sizeof(*input->items))return XR_XIR_BUDGET;
    XlspSourceTokens *tokens=NULL;
    XrXirStatus status=xir_compile_resource_status(xr_compile_resources_calloc(resources,1,sizeof(*tokens),(void **)&tokens));
    if(status!=XR_XIR_OK)return status;
    tokens->resources=resources;size_t bytes=input->count*sizeof(*input->items);
    if(bytes){
        status=xir_compile_resource_status(xr_compile_resources_alloc(resources,bytes,(void **)&tokens->items));
        if(status!=XR_XIR_OK){xlsp_source_tokens_free(tokens);return status;}
        memcpy(tokens->items,input->items,bytes);
    }
    tokens->count=tokens->capacity=input->count;*out=tokens;return XR_XIR_OK;
}

typedef struct SemanticFile {
    const XlspSourceSnapshot *snapshot;
    const LspSourceText *text;
    const XrXirTreeFactsView *view;
    const XrXirSourceSyntaxView *syntax;
    XlspSourceTokens *tokens;
} SemanticFile;
typedef struct SemanticKind {
    XlspSemanticTokenType type;
    uint32_t modifiers;
} SemanticKind;

// ============================================================================
// Declarations
// ============================================================================

static bool semantic_literal_is(XrXirLiteral literal, const char *text) {
    return text && strlen(text) == literal.length && !memcmp(text, literal.bytes, literal.length);
}
static bool semantic_is_interface(const XrXirTreeFactsView *view, const XrXirTreeFactsDeclaration *d) {
    static const char word[] = "interface ";
    if (d->signature) return !strncmp(d->signature, word, sizeof(word) - 1); /* of the language */
    const XrXirInterfaceTable *table = view->types ? view->types->interfaces : NULL;
    if (!table || d->range.module >= view->module_count) return false;
    for (uint32_t i = 0; i < table->count; ++i)
        if (semantic_literal_is(table->declarations[i].name, d->name) &&
            semantic_literal_is(table->declarations[i].module, view->modules[d->range.module].identity)) return true;
    return false;
}
/* The nominal declaration of a type, or NULL for any other type. */
static const XrXirNominalDeclaration *semantic_nominal(const XrXirTreeFactsView *view, const XrXirTreeFactsDeclaration *d) {
    const XrXirTypeNode *node = d->type.known ? hover_node(view, d->type.type) : NULL;
    const XrXirNominalTable *nominals = view->types ? view->types->nominals : NULL;
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || !nominals || node->nominal.declaration >= nominals->count) return NULL;
    return &nominals->declarations[node->nominal.declaration];
}
static XlspSemanticTokenType semantic_type_kind(const XrXirTreeFactsView *view, const XrXirTreeFactsDeclaration *d) {
    const XrXirNominalDeclaration *nominal = semantic_nominal(view, d);
    if (nominal)
        return nominal->kind == XR_XIR_NOMINAL_ENUM ? XLSP_TOKEN_ENUM :
            nominal->kind == XR_XIR_NOMINAL_CLASS ? XLSP_TOKEN_CLASS : XLSP_TOKEN_STRUCT;
    return !d->type.known && semantic_is_interface(view, d) ? XLSP_TOKEN_INTERFACE : XLSP_TOKEN_TYPE;
}
static XlspSemanticTokenType semantic_member_kind(const XrXirTreeFactsView *view, const XrXirTreeFactsDeclaration *d) {
    /* The language writes a member down as `: type` or as what a function looks like. */
    if (d->native_identity && d->signature && *d->signature != ':') return XLSP_TOKEN_METHOD;
    if (!d->parent || d->parent > view->declaration_count) return XLSP_TOKEN_PROPERTY;
    const XrXirTreeFactsDeclaration *parent = &view->declarations[d->parent - 1];
    if (parent->kind != XR_XIR_SOURCE_TYPE) return XLSP_TOKEN_PROPERTY;
    const XrXirNominalDeclaration *nominal = semantic_nominal(view, parent);
    if (nominal) return nominal->kind == XR_XIR_NOMINAL_ENUM ? XLSP_TOKEN_ENUM_MEMBER : XLSP_TOKEN_PROPERTY;
    return semantic_is_interface(view, parent) ? XLSP_TOKEN_METHOD : XLSP_TOKEN_PROPERTY;
}
static SemanticKind semantic_kind(const SemanticFile *file, const XrXirTreeFactsDeclaration *d) {
    const XrXirSourceDeclarationSyntax *fact = &file->syntax->declarations[d->id - 1];
    SemanticKind kind = {XLSP_TOKEN_COUNT, d->native_identity ? XLSP_MOD_DEFAULT_LIBRARY : 0};
    if (fact->role == XR_XIR_SOURCE_SYNTAX_METHOD) {
        kind.type = XLSP_TOKEN_METHOD;
        if (fact->flags & XR_XIR_SOURCE_SYNTAX_STATIC) kind.modifiers |= XLSP_MOD_STATIC;
        return kind;
    }
    switch (d->kind) {
    case XR_XIR_SOURCE_FUNCTION: kind.type = XLSP_TOKEN_FUNCTION; break;
    case XR_XIR_SOURCE_BINDING: kind.type = XLSP_TOKEN_VARIABLE; break;
    case XR_XIR_SOURCE_PARAMETER: kind.type = XLSP_TOKEN_PARAMETER; break;
    case XR_XIR_SOURCE_TYPE_PARAMETER: kind.type = XLSP_TOKEN_TYPE_PARAMETER; break;
    case XR_XIR_SOURCE_IMPORT: case XR_XIR_SOURCE_MODULE: kind.type = XLSP_TOKEN_NAMESPACE; break;
    case XR_XIR_SOURCE_TYPE: kind.type = semantic_type_kind(file->view, d); break;
    case XR_XIR_SOURCE_MEMBER: kind.type = semantic_member_kind(file->view, d); break;
    case XR_XIR_SOURCE_INTRINSIC:
        kind.type = !d->parent ? XLSP_TOKEN_FUNCTION :
            d->signature && *d->signature && *d->signature != ':' ? XLSP_TOKEN_METHOD : XLSP_TOKEN_PROPERTY;
        break;
    }
    bool value = kind.type == XLSP_TOKEN_VARIABLE || kind.type == XLSP_TOKEN_PARAMETER ||
        kind.type == XLSP_TOKEN_PROPERTY || kind.type == XLSP_TOKEN_ENUM_MEMBER;
    if (value && !d->mutable) kind.modifiers |= XLSP_MOD_READONLY;
    return kind;
}
static bool semantic_defines(XlspSemanticTokenType type) {
    return type == XLSP_TOKEN_FUNCTION || type == XLSP_TOKEN_METHOD || type == XLSP_TOKEN_CLASS ||
        type == XLSP_TOKEN_ENUM || type == XLSP_TOKEN_INTERFACE || type == XLSP_TOKEN_STRUCT;
}

// ============================================================================
// Places
// ============================================================================

/* A range of the checker may cover a whole expression. Only one name, or the
 * number of a tuple element, gets a color. */
static bool semantic_one_name(const LspSourceText *text, XrXirSourceRange range, size_t *begin) {
    if (range.line <= 0 || range.end_line != range.line || range.end_column <= range.column ||
        xlsp_source_lines_offset(text->lines, range.line, range.column, begin) != XR_XIR_OK) return false;
    size_t end = *begin + (size_t)(range.end_column - range.column);
    if (end > text->length || (*begin && xlsp_source_name_byte(text->text[*begin - 1])) ||
        (end < text->length && xlsp_source_name_byte(text->text[end]))) return false;
    for (size_t i = *begin; i < end; ++i)
        if (!xlsp_source_name_byte(text->text[i])) return false;
    return true;
}
static XrXirStatus semantic_add(SemanticFile *file, XrXirSourceRange range, SemanticKind kind) {
    size_t begin = 0;
    XrLspPosition start, end;
    bool here = false;
    (void)lsp_text_has_module(file->text, range.module, &here);
    if (!here || kind.type == XLSP_TOKEN_COUNT || !semantic_one_name(file->text, range, &begin) ||
        xlsp_source_lines_position(file->text->lines, range.line, range.column, &start) != XR_XIR_OK ||
        xlsp_source_lines_position(file->text->lines, range.line, range.end_column, &end) != XR_XIR_OK) return XR_XIR_OK;
    XlspSourceTokens *tokens = file->tokens;
    if (tokens->count == tokens->capacity) {
        size_t next = tokens->capacity ? tokens->capacity * 2 : 256;
        if (next > SIZE_MAX / sizeof(*tokens->items)) return XR_XIR_BUDGET;
        XrXirStatus status = xir_compile_resource_status(xr_compile_resources_resize(tokens->resources,
            (void **)&tokens->items, next * sizeof(*tokens->items)));
        if (status != XR_XIR_OK) return status;
        tokens->capacity = next;
    }
    tokens->items[tokens->count++] = (XlspSourceToken){start.line, start.character,
        end.character - start.character, (uint32_t)kind.type, kind.modifiers};
    return XR_XIR_OK;
}

// ============================================================================
// Facts
// ============================================================================

static XrXirStatus semantic_declarations(SemanticFile *file) {
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 0; i < file->view->declaration_count && status == XR_XIR_OK; ++i) {
        const XrXirSourceDeclarationSyntax *fact = &file->syntax->declarations[i];
        uint32_t target = i + 1;
        if ((fact->role != XR_XIR_SOURCE_SYNTAX_NAME && fact->role != XR_XIR_SOURCE_SYNTAX_METHOD) ||
            lsp_target(file->view, &target) != XR_XIR_OK) continue;
        SemanticKind kind = semantic_kind(file, &file->view->declarations[target - 1]);
        kind.modifiers |= XLSP_MOD_DECLARATION;
        if (semantic_defines(kind.type)) kind.modifiers |= XLSP_MOD_DEFINITION;
        status = semantic_add(file, fact->name, kind);
    }
    return status;
}
static XrXirStatus semantic_references(SemanticFile *file) {
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 0; i < file->view->reference_count && status == XR_XIR_OK; ++i) {
        const XrXirSourceReference *reference = &file->view->references[i];
        uint32_t target = reference->target ? reference->target : reference->declaration;
        if (lsp_absent_selection(file->view->references[i].range) || lsp_target(file->view, &target) != XR_XIR_OK) continue;
        const XrXirTreeFactsDeclaration *d = &file->view->declarations[target - 1];
        SemanticKind kind = semantic_kind(file, d);
        bool called = reference->access == XR_XIR_SOURCE_CALL || reference->access == XR_XIR_SOURCE_FUNCTION_VALUE;
        if (d->kind == XR_XIR_SOURCE_INTRINSIC && called) {
            kind.type = d->parent ? XLSP_TOKEN_METHOD : XLSP_TOKEN_FUNCTION;
            kind.modifiers &= ~(uint32_t)XLSP_MOD_READONLY;
        }
        if (reference->access == XR_XIR_SOURCE_WRITE || reference->access == XR_XIR_SOURCE_READ_WRITE)
            kind.modifiers |= XLSP_MOD_MODIFICATION;
        status = semantic_add(file, file->view->references[i].range, kind);
    }
    return status;
}
/* `ref` and `move` are words of the language only at some places. */
static XrXirStatus semantic_markers(SemanticFile *file) {
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 0; i < file->syntax->marker_count && status == XR_XIR_OK; ++i) {
        const XrXirSourceMarker *marker = &file->syntax->markers[i];
        if (marker->role == XR_XIR_SOURCE_MARKER_REF || marker->role == XR_XIR_SOURCE_MARKER_MOVE ||
            marker->role == XR_XIR_SOURCE_MARKER_REF_PLACE || marker->role == XR_XIR_SOURCE_MARKER_MOVE_VALUE)
            status = semantic_add(file, marker->range, (SemanticKind){XLSP_TOKEN_MODIFIER, 0});
    }
    return status;
}

// ============================================================================
// Order
// ============================================================================

static int semantic_order(const void *left, const void *right) {
    const XlspSourceToken *a = left, *b = right;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    if (a->column != b->column) return a->column < b->column ? -1 : 1;
    return (a->type > b->type) - (a->type < b->type);
}
/* One name may state several facts. A short pattern or literal names a field
 * and a variable: the field is the more telling one. */
static unsigned semantic_rank(uint32_t type) {
    switch (type) {
    case XLSP_TOKEN_PROPERTY: case XLSP_TOKEN_ENUM_MEMBER: return 2;
    case XLSP_TOKEN_VARIABLE: case XLSP_TOKEN_PARAMETER: case XLSP_TOKEN_NAMESPACE: return 0;
    default: return 1;
    }
}
static void semantic_merge(XlspSourceTokens *tokens) {
    if (!tokens->count) return;
    qsort(tokens->items, tokens->count, sizeof(*tokens->items), semantic_order);
    size_t kept = 0;
    for (size_t i = 1; i < tokens->count; ++i) {
        XlspSourceToken *last = &tokens->items[kept], next = tokens->items[i];
        if (last->line != next.line || last->column != next.column) tokens->items[++kept] = next;
        else if (last->type == next.type) last->modifiers |= next.modifiers;
        else if (semantic_rank(next.type) > semantic_rank(last->type)) *last = next;
    }
    tokens->count = kept + 1;
}

static const LspSourceText *semantic_text(const XlspSourceSnapshot *s, const char *uri, size_t length) {
    for (size_t i = 0; i < s->count; ++i)
        if (s->texts[i].uri_length == length && !memcmp(s->texts[i].uri, uri, length))
            return s->texts[i].module == UINT32_MAX ? NULL : &s->texts[i];
    return NULL;
}
XrXirStatus xlsp_source_semantic_tokens(const XlspSourceSnapshot *s, const char *uri, size_t length, XlspSourceTokens **output) {
    if (!s || !uri || !output || *output) return XR_XIR_BAD_STRUCTURE;
    const XrXirTreeFactsView *view = xr_xir_tree_facts_view(s->query);
    SemanticFile file = {.snapshot = s, .text = semantic_text(s, uri, length), .view = view, .syntax = lsp_syntax(s, view)};
    if (!file.text || !file.syntax) return XR_XIR_UNRESOLVED;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_calloc(s->resources, 1, sizeof(*file.tokens), (void **)&file.tokens));
    if (status != XR_XIR_OK) return status;
    file.tokens->resources = s->resources;
    status = semantic_declarations(&file);
    if (status == XR_XIR_OK) status = semantic_references(&file);
    if (status == XR_XIR_OK) status = semantic_markers(&file);
    if (status != XR_XIR_OK) {
        xlsp_source_tokens_free(file.tokens);
        return status;
    }
    semantic_merge(file.tokens);
    *output = file.tokens;
    return XR_XIR_OK;
}
XrXirStatus xlsp_source_semantic_range(const XlspSourceSnapshot *s, const char *uri, size_t length, XrLspRange range) {
    if (!s || !uri || range.start.line > range.end.line ||
        (range.start.line == range.end.line && range.start.character > range.end.character)) return XR_XIR_BAD_STRUCTURE;
    return semantic_text(s, uri, length) ? XR_XIR_OK : XR_XIR_UNRESOLVED;
}
