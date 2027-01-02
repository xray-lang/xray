/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree.c - Storage and queries of the program tree
 */
#include "xhir_tree_internal.h"
#include "../base/xchecks.h"
#include "../base/xhash.h"
#include <string.h>

static const uint32_t row_sizes[XR_HIR_TABLE_COUNT] = {
    [XR_HIR_TABLE_MODULES] = sizeof(XrHirModule),
    [XR_HIR_TABLE_NODES] = sizeof(XrHirNode),
    [XR_HIR_TABLE_SPANS] = sizeof(XrHirSpan),
    [XR_HIR_TABLE_LINKS] = sizeof(uint32_t),
    [XR_HIR_TABLE_DEFINITIONS] = sizeof(XrHirDefinition),
    [XR_HIR_TABLE_SIGNATURES] = sizeof(XrHirSignature),
    [XR_HIR_TABLE_COMPARISON_CONDITIONS] = sizeof(XrHirComparisonCondition),
    [XR_HIR_TABLE_ATTRIBUTES] = sizeof(XrHirAttribute),
    [XR_HIR_TABLE_ORIGINS] = sizeof(XrHirBorrowOrigin),
    [XR_HIR_TABLE_TYPES] = sizeof(XrHirTypeSyntax),
    [XR_HIR_TABLE_CALLS] = sizeof(XrHirCall),
    [XR_HIR_TABLE_ARGUMENTS] = sizeof(XrHirArgument),
    [XR_HIR_TABLE_CALL_TYPES] = sizeof(XrHirTypeId),
    [XR_HIR_TABLE_MEMBERS] = sizeof(XrHirMemberName),
    [XR_HIR_TABLE_LITERALS] = sizeof(XrHirLiteralValue),
    [XR_HIR_TABLE_IMPORTS] = sizeof(XrHirImport),
    [XR_HIR_TABLE_RANGES] = sizeof(XrHirSpan),
    [XR_HIR_TABLE_TEXTS] = sizeof(XrHirText),
    [XR_HIR_TABLE_BYTES] = 1,
    [XR_HIR_TABLE_SYNTAX_NODES] = sizeof(XrHirId),
    [XR_HIR_TABLE_UNRESOLVED] = sizeof(XrHirUnresolved),
    [XR_HIR_TABLE_OFFERS] = sizeof(XrHirOffer),
    [XR_HIR_TABLE_SPELLINGS] = sizeof(XrHirSpelling),
    [XR_HIR_TABLE_POOL] = sizeof(XrXirTypeNode),
    [XR_HIR_TABLE_NOMINALS] = sizeof(XrXirNominalDeclaration),
    [XR_HIR_TABLE_NOMINAL_DEFINITIONS] = sizeof(XrHirDefId)
};

static bool tree_fail(XrHirTree *tree, XrCompileResourceStatus status) {
    if (tree->status == XR_COMPILE_RESOURCE_OK)
        tree->status = status;
    return false;
}

XR_FUNC bool xr_hir_tree_reserve(XrHirTree *tree, void **rows, uint32_t *capacity,
    uint32_t needed, size_t size) {
    XR_DCHECK(tree && rows && capacity && size, "a growing table needs its owner");
    if (!xr_hir_tree_healthy(tree))
        return false;
    if (needed <= *capacity)
        return true;
    uint32_t next = *capacity ? *capacity : 64;
    while (next < needed)
        next = next > UINT32_MAX / 2 ? UINT32_MAX : next * 2;
    if (next > SIZE_MAX / size)
        return tree_fail(tree, XR_COMPILE_RESOURCE_OVERFLOW);
    void *grown = *rows;
    XrCompileResourceStatus status = xr_compile_resources_resize(tree->resources, &grown, (size_t)next * size);
    if (status != XR_COMPILE_RESOURCE_OK)
        return tree_fail(tree, status);
    *rows = grown;
    *capacity = next;
    return true;
}

XR_FUNC void *xr_hir_tree_append(XrHirTree *tree, XrHirTableKind table, uint32_t count) {
    XR_DCHECK(tree && table < XR_HIR_TABLE_COUNT, "rows need a table");
    XrHirTable *rows = &tree->tables[table];
    if (count > UINT32_MAX - 1 - rows->count) {
        tree_fail(tree, XR_COMPILE_RESOURCE_OVERFLOW);
        return NULL;
    }
    if (!xr_hir_tree_reserve(tree, &rows->rows, &rows->capacity, rows->count + count, row_sizes[table]))
        return NULL;
    char *first = (char *)rows->rows + (size_t)rows->count * row_sizes[table];
    memset(first, 0, (size_t)count * row_sizes[table]);
    rows->count += count;
    return first;
}

/* Text index: open addressing over one-based text ordinals. */
static uint32_t text_slot(const XrHirTree *tree, const char *bytes, size_t length) {
    const XrHirText *texts = tree->tables[XR_HIR_TABLE_TEXTS].rows;
    const char *pool = tree->tables[XR_HIR_TABLE_BYTES].rows;
    uint32_t mask = tree->text_index_capacity - 1;
    uint32_t slot = xr_hash_bytes(bytes, length) & mask;
    for (;; slot = (slot + 1) & mask) {
        uint32_t text = tree->text_index[slot];
        if (!text)
            return slot;
        const XrHirText *row = &texts[text - 1];
        if (row->length == length && !memcmp(pool + row->offset, bytes, length))
            return slot;
    }
}

static bool text_index_grow(XrHirTree *tree) {
    uint32_t count = tree->tables[XR_HIR_TABLE_TEXTS].count;
    if (count < tree->text_index_capacity / 2)
        return true;
    if (tree->text_index_capacity > UINT32_MAX / 2)
        return tree_fail(tree, XR_COMPILE_RESOURCE_OVERFLOW);
    uint32_t capacity = tree->text_index_capacity ? tree->text_index_capacity * 2 : 256;
    uint32_t *grown = NULL;
    XrCompileResourceStatus status =
        xr_compile_resources_calloc(tree->resources, capacity, sizeof(*grown), (void **)&grown);
    if (status != XR_COMPILE_RESOURCE_OK)
        return tree_fail(tree, status);
    xr_compile_resources_free(tree->text_index);
    tree->text_index = grown;
    tree->text_index_capacity = capacity;
    const XrHirText *texts = tree->tables[XR_HIR_TABLE_TEXTS].rows;
    const char *pool = tree->tables[XR_HIR_TABLE_BYTES].rows;
    for (uint32_t i = 0; i < count; ++i)
        grown[text_slot(tree, pool + texts[i].offset, texts[i].length)] = i + 1;
    return true;
}

XR_FUNC XrHirTextId xr_hir_tree_intern(XrHirTree *tree, const char *bytes, size_t length) {
    if (!bytes || !xr_hir_tree_healthy(tree) || !text_index_grow(tree))
        return 0;
    if (length >= UINT32_MAX - 1) {
        tree_fail(tree, XR_COMPILE_RESOURCE_OVERFLOW);
        return 0;
    }
    uint32_t slot = text_slot(tree, bytes, length);
    if (tree->text_index[slot])
        return tree->text_index[slot];
    char *copy = xr_hir_tree_append(tree, XR_HIR_TABLE_BYTES, (uint32_t)length + 1);
    XrHirText *row = copy ? xr_hir_tree_append(tree, XR_HIR_TABLE_TEXTS, 1) : NULL;
    if (!row)
        return 0;
    memcpy(copy, bytes, length);
    row->length = (uint32_t)length;
    row->offset = tree->tables[XR_HIR_TABLE_BYTES].count - (uint32_t)length - 1;
    return tree->text_index[slot] = tree->tables[XR_HIR_TABLE_TEXTS].count;
}

/* Name index: open addressing over (owner, name). */
static uint32_t name_slot(const XrHirNameSlot *slots, uint32_t capacity, XrHirDefId owner, XrHirTextId name) {
    uint32_t key[] = {owner, name};
    uint32_t mask = capacity - 1, slot = xr_hash_bytes(key, sizeof(key)) & mask;
    while (slots[slot].definition && (slots[slot].owner != owner || slots[slot].name != name))
        slot = (slot + 1) & mask;
    return slot;
}

static bool name_index_grow(XrHirTree *tree) {
    if (tree->name_count < tree->name_capacity / 2)
        return true;
    if (tree->name_capacity > UINT32_MAX / 2)
        return tree_fail(tree, XR_COMPILE_RESOURCE_OVERFLOW);
    uint32_t capacity = tree->name_capacity ? tree->name_capacity * 2 : 256;
    XrHirNameSlot *grown = NULL;
    XrCompileResourceStatus status =
        xr_compile_resources_calloc(tree->resources, capacity, sizeof(*grown), (void **)&grown);
    if (status != XR_COMPILE_RESOURCE_OK)
        return tree_fail(tree, status);
    for (uint32_t i = 0; i < tree->name_capacity; ++i) {
        const XrHirNameSlot *old = &tree->names[i];
        if (old->definition)
            grown[name_slot(grown, capacity, old->owner, old->name)] = *old;
    }
    xr_compile_resources_free(tree->names);
    tree->names = grown;
    tree->name_capacity = capacity;
    return true;
}

XR_FUNC XrHirDefId xr_hir_tree_name_add(XrHirTree *tree, XrHirDefId owner, XrHirTextId name,
    XrHirDefId definition) {
    if (!name || !definition || !xr_hir_tree_healthy(tree) || !name_index_grow(tree))
        return 0;
    XrHirNameSlot *slot = &tree->names[name_slot(tree->names, tree->name_capacity, owner, name)];
    if (slot->definition)
        return slot->definition;
    *slot = (XrHirNameSlot){owner, definition, name};
    ++tree->name_count;
    return definition;
}

XR_FUNC XrHirDefId xr_hir_tree_name_find(const XrHirTree *tree, XrHirDefId owner, XrHirTextId name) {
    if (!name || !tree->name_capacity)
        return 0;
    return tree->names[name_slot(tree->names, tree->name_capacity, owner, name)].definition;
}

XR_FUNC XrHirDefId xr_hir_tree_find(const XrHirTree *tree, XrHirDefId owner, const char *name, size_t length) {
    if (!tree->text_index_capacity || length >= UINT32_MAX)
        return 0;
    return xr_hir_tree_name_find(tree, owner, tree->text_index[text_slot(tree, name, length)]);
}

static XrXirLiteral tree_text(const XrHirTree *tree, XrHirTextId name) {
    const XrHirText *text = (const XrHirText *)tree->tables[XR_HIR_TABLE_TEXTS].rows + name - 1;
    return (XrXirLiteral){(const char *)tree->tables[XR_HIR_TABLE_BYTES].rows + text->offset, text->length};
}

/* Each unknown name is compared with all that are known. Mistakes of spelling
 * are few, so the time for them is bounded where a text has thousands of
 * unknown names. */
enum { HIR_SPELLING_LIMIT = 256 };

XR_FUNC bool xr_hir_tree_spell(XrHirTree *tree, XrHirTextId name) {
    if (!xr_hir_tree_healthy(tree) || !name || tree->input.describe ||
        tree->spelled_names == HIR_SPELLING_LIMIT || tree_text(tree, name).length < 3)
        return false; /* two characters say too little */
    ++tree->spelled_names;
    tree->misspelled = name;
    tree->spelling = (XrSpelling){0};
    return true;
}

XR_FUNC void xr_hir_tree_spelled(XrHirTree *tree, uint32_t module, uint32_t line, uint32_t column) {
    /* A name that exists is not misspelled: something else is wrong with it. */
    const XrHirTextId meant = tree->spelling.nearest != tree->misspelled ? xr_spelling_meant(&tree->spelling) : 0;
    const XrHirSpelling made = {tree->misspelled, meant, module, line, column};
    const XrHirTable *table = &tree->tables[XR_HIR_TABLE_SPELLINGS];
    const XrHirSpelling *rows = table->rows;
    tree->misspelled = 0;
    /* An expression can be read more than once. */
    for (uint32_t i = 0; i < table->count; ++i)
        if (rows[i].module == module && rows[i].line == line && rows[i].column == column)
            return;
    XrHirSpelling *row = made.meant ? xr_hir_tree_append(tree, XR_HIR_TABLE_SPELLINGS, 1) : NULL;
    if (row)
        *row = made;
}

XR_FUNC bool xr_hir_tree_is_like(XrHirTree *tree, const char *name) {
    if (!tree->misspelled)
        return true;
    const XrXirLiteral asked = tree_text(tree, tree->misspelled);
    XrSpelling alone = {0};
    xr_spelling_try(&alone, asked.bytes, asked.length, name, strlen(name), 1);
    return alone.nearest != 0;
}

XR_FUNC void xr_hir_tree_offer(XrHirTree *tree, XrHirOffer offer) {
    const XrHirTable *table = &tree->tables[XR_HIR_TABLE_OFFERS];
    const XrHirOffer *rows = table->rows;
    if (!offer.name || offer.name == tree->wanted)
        return;
    if (tree->misspelled) {
        const XrXirLiteral asked = tree_text(tree, tree->misspelled), name = tree_text(tree, offer.name);
        xr_spelling_try(&tree->spelling, asked.bytes, asked.length, name.bytes, name.length, offer.name);
        return;
    }
    for (uint32_t i = 0; i < table->count; ++i)
        if (rows[i].name == offer.name)
            return;
    XrHirOffer *row = xr_hir_tree_append(tree, XR_HIR_TABLE_OFFERS, 1);
    if (row)
        *row = offer;
}

XR_FUNC XrHirDefId xr_hir_tree_subject(const XrHirTree *tree, XrHirDefId definition) {
    const XrHirTable *table = &tree->tables[XR_HIR_TABLE_DEFINITIONS];
    for (uint32_t step = 0; step < XR_HIR_LINK_LIMIT && definition && definition <= table->count; ++step) {
        XrHirDefId target = ((const XrHirDefinition *)table->rows)[definition - 1].target;
        if (!target)
            break;
        definition = target;
    }
    return definition;
}

XR_FUNC void xr_hir_tree_free(XrHirTree *tree) {
    if (!tree)
        return;
    for (uint32_t i = 0; i < XR_HIR_TABLE_COUNT; ++i)
        xr_compile_resources_free(tree->tables[i].rows);
    xr_compile_resources_free(tree->text_index);
    xr_compile_resources_free(tree->names);
    xr_hir_pool_free(tree);
    xr_compile_resources_free(tree);
}

XR_FUNC const XrHirTreeView *xr_hir_tree_view(const XrHirTree *tree) {
    return tree ? &tree->view : NULL;
}

XR_FUNC XrHirId xr_hir_tree_node_of(const XrHirTreeView *view, uint32_t syntax) {
    return view && syntax && syntax <= view->syntax_node_count ? view->syntax_nodes[syntax - 1] : 0;
}

XR_FUNC const char *xr_hir_tree_text(const XrHirTreeView *view, XrHirTextId text, size_t *length) {
    bool known = view && text && text <= view->text_count;
    if (length)
        *length = known ? view->texts[text - 1].length : 0;
    return known ? view->bytes + view->texts[text - 1].offset : "";
}

static const struct { const char *name; XrHirNodeClass kind; } node_kinds[XR_HIR_NODE_KIND_COUNT] = {
#define X(name, class, spelling) {spelling, XR_HIR_CLASS_##class},
    XR_HIR_NODE_KINDS(X)
#undef X
};

XR_FUNC const char *xr_hir_node_kind_name(uint32_t kind) {
    return kind < XR_HIR_NODE_KIND_COUNT ? node_kinds[kind].name : "invalid";
}

XR_FUNC XrHirNodeClass xr_hir_node_kind_class(uint32_t kind) {
    return kind < XR_HIR_NODE_KIND_COUNT ? node_kinds[kind].kind : XR_HIR_CLASS_EXPRESSION;
}

XR_FUNC const char *xr_hir_def_kind_name(uint32_t kind) {
    static const char *const names[XR_HIR_DEF_KIND_COUNT] = {
        "none", "module", "import", "function", "method", "constructor", "class", "struct", "union",
        "enum", "interface", "alias", "field", "variant", "type-parameter", "parameter",
        "receiver", "binding", "builtin-function", "builtin-type", "builtin-namespace",
        "native"
    };
    return kind < XR_HIR_DEF_KIND_COUNT ? names[kind] : "invalid";
}

XR_FUNC const char *xr_hir_operator_name(uint32_t op) {
    static const char *const names[XR_HIR_OPERATOR_COUNT] = {
        "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "==", "!=", "<", "<=", ">", ">=",
        "&&", "||", "-", "!", "~"
    };
    return op < XR_HIR_OPERATOR_COUNT ? names[op] : "invalid";
}

XR_FUNC const char *xr_hir_poison_name(uint32_t reason) {
    static const char *const names[XR_HIR_POISON_COUNT] = {
        "none", "unknown name", "unknown export", "unknown module", "no enclosing loop",
        "no receiver", "unexpected syntax", "reported"
    };
    return reason < XR_HIR_POISON_COUNT ? names[reason] : "invalid";
}
