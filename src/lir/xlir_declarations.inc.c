/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_declarations.inc.c - Module-local declaration lookup
 *
 * KEY CONCEPT:
 *   A slot holds a one-based ordinal, never a pointer into a growing vector.
 *   Records share one declaration across all choices of type arguments.
 *   Equal bytes share one literal.
 */

typedef struct LirDeclarationKey {
    const XrLirRecordIdentity *record;
    const char *name;
    size_t length;
    bool literal;
} LirDeclarationKey;

static uint32_t lir_declaration_hash(LirDeclarationKey key) {
    if (!key.record) return xr_hash_bytes(key.name, key.length);
    uint32_t hash = xr_hash_bytes(key.record->module, key.record->module_length);
    return xr_hash_bytes_update(hash, key.record->name, key.record->name_length);
}

/* The key of an ordinal in the index that `like` is looked up in. */
static LirDeclarationKey lir_declaration_key(const XrLirModule *m, uint32_t ordinal, LirDeclarationKey like) {
    if (like.record) return (LirDeclarationKey){.record = &m->types[ordinal - 1].record};
    if (like.literal) {
        const XrLirLiteralData *literal = &m->literals[ordinal - 1];
        return (LirDeclarationKey){.name = (const char *)literal->bytes, .length = literal->length, .literal = true};
    }
    const XrLirFunctionData *function = &m->functions[ordinal - 1];
    return (LirDeclarationKey){.name = function->name, .length = function->name_length};
}

static uint32_t lir_declaration_slot(const XrLirModule *m, const XrLirDeclarationIndex *index,
                                     LirDeclarationKey key) {
    XR_DCHECK(index->count < index->capacity, "declaration lookup requires a free slot");
    uint32_t mask = index->capacity - 1;
    uint32_t slot = lir_declaration_hash(key) & mask;
    while (index->slots[slot]) {
        LirDeclarationKey found = lir_declaration_key(m, index->slots[slot], key);
        if (key.record ? lir_record_declaration_equal(found.record, key.record) :
                found.length == key.length && xr_lir_internal_name_bytes_equal(found.name, key.name, key.length))
            break;
        slot = (slot + 1) & mask;
    }
    return slot;
}

/* Prepare a private copy of the index descriptor. The caller owns a new
 * slot array until the declaration can be published. Repeated lookups
 * leave the existing table untouched and do not allocate. */
static bool lir_declaration_prepare(XrLirModule *m, XrLirDeclarationIndex *index,
                                    LirDeclarationKey key, uint32_t *slot) {
    if (index->capacity) {
        *slot = lir_declaration_slot(m, index, key);
        if (index->slots[*slot] || index->count < index->capacity / 2) return true;
    }
    uint64_t next = index->capacity ? (uint64_t)index->capacity * 2 : 16;
    if (next > UINT32_MAX || next > SIZE_MAX / sizeof(*index->slots)) {
        lir_fail(m, XR_LIR_OUT_OF_MEMORY);
        return false;
    }
    uint32_t *slots = lir_allocate(m, (size_t)next, sizeof(*slots));
    if (!slots) return false;
    memset(slots, 0, (size_t)next * sizeof(*slots));
    uint32_t mask = (uint32_t)next - 1;
    for (uint32_t i = 0; i < index->capacity; ++i) {
        uint32_t ordinal = index->slots[i];
        if (!ordinal) continue;
        uint32_t to = lir_declaration_hash(lir_declaration_key(m, ordinal, key)) & mask;
        while (slots[to]) to = (to + 1) & mask;
        slots[to] = ordinal;
    }
    index->slots = slots;
    index->capacity = (uint32_t)next;
    *slot = lir_declaration_slot(m, index, key);
    return true;
}

static void lir_declaration_install(XrLirDeclarationIndex *index, XrLirDeclarationIndex prepared) {
    if (index->slots != prepared.slots) xr_free(index->slots);
    *index = prepared;
}

static void lir_declaration_publish(XrLirDeclarationIndex *index, uint32_t slot, uint32_t ordinal) {
    XR_DCHECK(ordinal && !index->slots[slot], "only a newly owned declaration can occupy an empty slot");
    index->slots[slot] = ordinal;
    ++index->count;
}
