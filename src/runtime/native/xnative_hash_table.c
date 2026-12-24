/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_hash_table.c - Ordered rows of keys and inline values
 *
 * KEY CONCEPT:
 *   Live rows are dense from row zero. Each physical row also carries three
 *   independent columns: a linear-probe bucket, an insertion order slot and a
 *   Fenwick rank over those slots. At most half of the rows are live.
 */
#include "xnative_hash_table.h"
#include "xnative_array_backing.h"
#include "xnative_managed_plan.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "base/xchecks.h"
#include "base/xhash.h"
#include "base/xsigned_rc.h"
#include <string.h>

typedef struct HashProbe {
    uint64_t hash;
    size_t bucket;
    size_t entry; /* One-based dense index. Zero means no match. */
} HashProbe;

static XR_AINLINE XrtHashRow *hash_row(const XrtHashBacking *table, const XrtHashLayout *layout, size_t index) {
    return (XrtHashRow *)((unsigned char *)(uintptr_t)(table + 1) + index * layout->stride);
}
static XR_AINLINE void *hash_value(XrtHashRow *row) { return row + 1; }

/* The callbacks identify the producer of a Map or Set. */
static bool hash_type_retain(void *type) { return xrt_value_plan_retain(type); }
static void hash_type_drop(void *type) { xrt_value_plan_drop(type); }

XR_FUNCDEF const XrtValuePlan *xrt_hash_ops_type(const XrtManagedOps *ops) {
    if (!ops) return NULL;
    const XrtManagedLease *code = &ops->plan->spec.code;
    return code->retain == hash_type_retain && code->drop == hash_type_drop ? code->context : NULL;
}
XR_FUNCDEF const XrtValuePlan *xrt_hash_type(const XrtManagedHeader *owner) {
    return owner ? xrt_hash_ops_type(owner->ops) : NULL;
}
static const XrtHashLayout *hash_layout(const XrtManagedHeader *owner) {
    XRT_PROVEN(xrt_hash_type(owner), "a Map or Set operation reads a Map or a Set");
    return xrt_value_plan_hash_layout(owner->ops->plan->spec.code.context);
}
static bool hash_part_matches(const XrtValuePlan *left, const XrtValuePlan *right) {
    if (left == right) return true;
    if (!left || !right) return false;
    XrtValuePlanSpec a, b;
    (void)xrt_value_plan_view(left, &a);
    (void)xrt_value_plan_view(right, &b);
    return a.kind == b.kind && (a.kind == XRT_VALUE_STRING || xrt_value_kind_is_scalar(a.kind));
}
XR_FUNCDEF bool xrt_hash_types_match(const XrtValuePlan *left, const XrtValuePlan *right) {
    if (left == right) return left != NULL;
    if (!left || !right) return false;
    XrtValuePlanSpec a, b;
    (void)xrt_value_plan_view(left, &a);
    (void)xrt_value_plan_view(right, &b);
    return a.kind == b.kind && (a.kind == XRT_VALUE_MAP || a.kind == XRT_VALUE_SET) &&
        hash_part_matches(a.key, b.key) && hash_part_matches(a.element, b.element);
}
XR_FUNCDEF bool xrt_hash_matches(const XrtManagedHeader *owner, const XrtValuePlan *type) {
    return xrt_hash_types_match(xrt_hash_type(owner), type);
}

/* Rows of a value that has no fixed owner slots: an enum, an optional enum or
 * a struct with one inside. */
static void hash_dynamic_drop(XrtManagedHeader *owner, void *type) {
    const XrtHashBacking *table = (const XrtHashBacking *)owner;
    const XrtHashLayout *layout = xrt_value_plan_hash_layout(type);
    for (size_t i = 0; i < table->length; ++i)
        xrt_value_drop(layout->value, hash_value(hash_row(table, layout, i)));
}
static XrtManagedStatus hash_dynamic_owners(XrtManagedHeader *owner, void *type,
    XrtManagedOwnerVisitor visit, void *context) {
    const XrtHashBacking *table = (const XrtHashBacking *)owner;
    const XrtHashLayout *layout = xrt_value_plan_hash_layout(type);
    for (size_t i = 0; i < table->length; ++i) {
        XrtManagedStatus status = xrt_value_additional_owners_traverse(layout->value,
            hash_value(hash_row(table, layout, i)), visit, context);
        if (status != XRT_MANAGED_OK) return status;
    }
    return XRT_MANAGED_OK;
}
/* A JSON value owns its payload word when its tag says so. Its row has one
 * more owner when the key is a String. */
static bool hash_json_lane(const XrtManagedHeader *owner, size_t offset) {
    const size_t stride = owner->ops->plan->spec.stride;
    const size_t lane = (offset - sizeof(XrtHashBacking)) % stride;
    return lane == offsetof(XrtHashRow, key) || xrt_value_json_owned_lane(owner, offset);
}
XR_FUNCDEF XrtManagedStatus xrt_hash_ops_bind(XrtBillingOwner *billing, const XrtValuePlan *type,
    XrtManagedOps **empty) {
    const XrtHashLayout *layout = xrt_value_plan_hash_layout(type);
    XRT_PROVEN(billing && layout && empty && !*empty, "a Map or Set binding names its type and output");
    XrtValuePlanSpec value = {0};
    if (layout->value) (void)xrt_value_plan_view(layout->value, &value);
    const bool json = value.json_scalar && value.dynamic_owners;
    const size_t text = layout->key == XRT_VALUE_STRING;
    const size_t owned = json ? 1 : value.owned_count;
    size_t local[8], *offsets = local;
    void *allocated = NULL;
    size_t bytes = 0;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (owned > sizeof(local) / sizeof(*local) - 1) {
        if (owned > SIZE_MAX / sizeof(*offsets) - 1) return XRT_MANAGED_OVERFLOW;
        bytes = (owned + 1) * sizeof(*offsets);
        status = xrt_managed_metadata_allocate(billing, bytes, &allocated);
        if (status != XRT_MANAGED_OK) return status;
        offsets = allocated;
    }
    if (text) offsets[0] = offsetof(XrtHashRow, key);
    for (size_t i = 0; i < owned; ++i)
        offsets[text + i] = sizeof(XrtHashRow) + (json ? value.sum.payload_offset : value.owned_offsets[i]);
    XrtRuntimeTypeSpec spec = {
        .fixed_size = sizeof(XrtHashBacking), .alignment = _Alignof(XrtHashBacking),
        .capacity_offset = offsetof(XrtHashBacking, capacity), .stride = layout->stride,
        .code = {(void *)(uintptr_t)type, hash_type_retain, hash_type_drop},
        .tail_child_offsets = text + owned ? offsets : NULL, .tail_child_count = text + owned
    };
    XrtRuntimeTypePlan *plan = NULL;
    if (json) status = xrt_runtime_type_plan_new_tagged(billing, &spec, hash_json_lane, &plan);
    else if (value.dynamic_owners) {
        spec.drop_payload = hash_dynamic_drop;
        status = xrt_runtime_type_plan_new_dynamic(billing, &spec, hash_dynamic_owners, &plan);
    } else status = xrt_runtime_type_plan_new_value(billing, &spec, SIZE_MAX, &plan);
    if (allocated) xrt_managed_metadata_free(billing, allocated, bytes);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, empty);
    xrt_runtime_type_plan_drop(plan);
    return status;
}

XR_FUNCDEF uint64_t xrt_hash_key_load(const XrtValuePlan *key, const void *bytes) {
    XrtValuePlanSpec spec;
    (void)xrt_value_plan_view(key, &spec);
    uint64_t word = 0;
    if (spec.size) memcpy(&word, bytes, spec.size);
    if (spec.kind == XRT_VALUE_I8) return (uint64_t)(int64_t)(int8_t)word;
    if (spec.kind == XRT_VALUE_I16) return (uint64_t)(int64_t)(int16_t)word;
    if (spec.kind == XRT_VALUE_I32) return (uint64_t)(int64_t)(int32_t)word;
    return word;
}
XR_FUNCDEF void xrt_hash_key_store(const XrtValuePlan *key, uint64_t word, void *bytes) {
    XrtValuePlanSpec spec;
    (void)xrt_value_plan_view(key, &spec);
    if (spec.size) memcpy(bytes, &word, spec.size);
}
/* Every NaN is one key and both zeros are one key. The stored word keeps the
 * bits that the program inserted. */
static XR_AINLINE uint64_t hash_key_canonical(XrtValueKind kind, uint64_t word) {
    if (kind == XRT_VALUE_F64) {
        double number;
        memcpy(&number, &word, sizeof(number));
        return number != number ? UINT64_C(0x7ff8000000000000) : number == 0 ? 0 : word;
    }
    if (kind == XRT_VALUE_F32) {
        uint32_t bits = (uint32_t)word;
        float number;
        memcpy(&number, &bits, sizeof(number));
        return number != number ? UINT64_C(0x7fc00000) : number == 0 ? 0 : word;
    }
    return word;
}
static XR_AINLINE XrtStringBacking *hash_key_text(uint64_t word) { return (XrtStringBacking *)(uintptr_t)word; }
static XR_AINLINE uint64_t hash_key_hash(XrtValueKind kind, uint64_t word) {
    if (kind == XRT_VALUE_STRING) {
        XRT_PROVEN(word, "a String key is live");
        return xrt_string_backing_hash(hash_key_text(word));
    }
    return xr_hash_int((int64_t)hash_key_canonical(kind, word));
}
static XR_AINLINE bool hash_key_equal(XrtValueKind kind, const XrtHashRow *row, uint64_t word) {
    if (kind == XRT_VALUE_STRING) {
        const XrtStringBacking *text = hash_key_text(word);
        return row->key.text == text || xrt_map_key_bytes_equal(row->key.text, text);
    }
    return row->key.bits == word || hash_key_canonical(kind, row->key.bits) == hash_key_canonical(kind, word);
}

XR_UNUSED static bool hash_shape(const XrtHashBacking *table) {
    return (!table->capacity && !table->length && !table->order_count) ||
        (table->capacity >= 8 && !(table->capacity & (table->capacity - 1)) &&
         table->length <= table->capacity / 2 && table->length <= table->order_count &&
         table->order_count <= table->capacity);
}
static XrtManagedStatus hash_capacity(size_t current, size_t required, size_t stride, size_t *output) {
    size_t maximum = (SIZE_MAX - sizeof(XrtHashBacking)) / stride;
    if (required > INT64_MAX || required > maximum / 2) return XRT_MANAGED_OVERFLOW;
    size_t capacity = current;
    if (required > capacity / 2) {
        capacity = 8;
        while (required > capacity / 2) {
            if (capacity > maximum / 2) return XRT_MANAGED_OVERFLOW;
            capacity *= 2;
        }
    }
    *output = capacity;
    return XRT_MANAGED_OK;
}
/* A reader needs the matched row; an edit also needs the hash and the bucket
 * where a missing key belongs. */
static XR_AINLINE XrtHashRow *hash_find(const XrtHashBacking *table, const XrtHashLayout *layout,
    uint64_t key, HashProbe *edit) {
    XRT_PROVEN(hash_shape(table), "a Map or Set keeps its index columns whole");
    uint64_t hash = hash_key_hash(layout->key, key);
    size_t capacity = table->capacity, bucket = 0, found = 0;
    XrtHashRow *match = NULL;
    if (capacity) {
        size_t mask = capacity - 1, remaining = capacity;
        bucket = (size_t)hash & mask;
        for (; remaining; --remaining, bucket = (bucket + 1) & mask) {
            size_t index = hash_row(table, layout, bucket)->bucket;
            if (!index) break;
            XRT_PROVEN(index <= table->length, "a bucket names a live entry");
            XrtHashRow *row = hash_row(table, layout, index - 1);
            if (row->hash == hash && hash_key_equal(layout->key, row, key)) {
                found = index;
                match = row;
                break;
            }
        }
        XRT_PROVEN(remaining, "half load leaves an empty bucket on every probe path");
    }
    if (edit) *edit = (HashProbe){hash, bucket, found};
    return match;
}
/* The dense index of the entry at an insertion position below the length. */
static size_t hash_order_entry(const XrtHashBacking *table, const XrtHashLayout *layout, size_t ordinal) {
    size_t position = ordinal;
    if (table->order_count != table->length) {
        position = 0;
        for (size_t step = table->capacity; step; step >>= 1) {
            size_t next = position + step;
            if (next > table->capacity) continue;
            size_t rank = hash_row(table, layout, next - 1)->rank;
            if (rank <= ordinal) {
                ordinal -= rank;
                position = next;
            }
        }
    }
    XRT_PROVEN(position < table->order_count, "an ordinal below the length names an insertion position");
    size_t entry = hash_row(table, layout, position)->order;
    XRT_PROVEN(entry && entry <= table->length, "an insertion position names a live entry");
    return entry - 1;
}
static void hash_order_rebuild_ranks(XrtHashBacking *table, const XrtHashLayout *layout) {
    for (size_t i = 0; i < table->capacity; ++i) hash_row(table, layout, i)->rank = i < table->length;
    for (size_t i = 0; i < table->capacity; ++i) {
        size_t parent = i | (i + 1);
        if (parent < table->capacity)
            hash_row(table, layout, parent)->rank += hash_row(table, layout, i)->rank;
    }
}
static void hash_order_compact(XrtHashBacking *table, const XrtHashLayout *layout) {
    size_t count = 0;
    for (size_t i = 0; i < table->order_count; ++i) {
        size_t entry = hash_row(table, layout, i)->order;
        if (!entry) continue;
        hash_row(table, layout, count)->order = entry;
        hash_row(table, layout, entry - 1)->entry_order = count++;
    }
    XR_CHECK(count == table->length, "order compaction keeps every live entry");
    for (size_t i = count; i < table->capacity; ++i) hash_row(table, layout, i)->order = 0;
    hash_order_rebuild_ranks(table, layout);
    table->order_count = count;
}
/* The caller has already written the key and the value of the next dense row.
 * Nothing allocates or retires before the row is live. */
static XR_AINLINE void hash_publish(XrtHashBacking *table, const XrtHashLayout *layout, const HashProbe *probe) {
    size_t entry = table->length;
    XR_CHECK(entry < table->capacity / 2, "a new entry takes a free dense row");
    if (table->order_count == table->capacity) hash_order_compact(table, layout);
    size_t position = table->order_count++;
    XrtHashRow *row = hash_row(table, layout, entry);
    row->hash = probe->hash;
    row->entry_order = position;
    hash_row(table, layout, probe->bucket)->bucket = entry + 1;
    hash_row(table, layout, position)->order = entry + 1;
    for (size_t p = position; p < table->capacity; p |= p + 1) ++hash_row(table, layout, p)->rank;
    ++table->length;
}
/* Copies take a new reference to each owner. The receiving home is empty. */
static XR_AINLINE XrtManagedStatus hash_value_copy(const XrtHashLayout *layout, const void *source, void *empty) {
    if (layout->value) return xrt_value_copy_empty(layout->value, source, empty);
    if (layout->value_size == sizeof(uint64_t)) memcpy(empty, source, sizeof(uint64_t));
    else if (layout->value_size) memcpy(empty, source, layout->value_size);
    return XRT_MANAGED_OK;
}
static XR_AINLINE bool hash_key_retain(const XrtHashLayout *layout, uint64_t key) {
    return layout->key != XRT_VALUE_STRING || xrt_managed_retain(&hash_key_text(key)->managed);
}
static XR_AINLINE void hash_key_release(const XrtHashLayout *layout, uint64_t key) {
    if (layout->key == XRT_VALUE_STRING) xrt_managed_drop(&hash_key_text(key)->managed);
}
/* An unpublished table is built in insertion order without holes, so its
 * ranks are filled in once at the end. */
static XrtManagedStatus hash_build_append(XrtHashBacking *table, const XrtHashLayout *layout,
    uint64_t key, uint64_t hash, const void *value) {
    size_t entry = table->length, mask = table->capacity - 1, bucket = (size_t)hash & mask;
    XR_CHECK(entry < table->capacity / 2 && table->order_count == entry, "a built table has room and no holes");
    while (hash_row(table, layout, bucket)->bucket) bucket = (bucket + 1) & mask;
    if (!hash_key_retain(layout, key)) return XRT_MANAGED_REFCOUNT;
    XrtHashRow *row = hash_row(table, layout, entry);
    XrtManagedStatus status = hash_value_copy(layout, value, hash_value(row));
    if (status != XRT_MANAGED_OK) {
        hash_key_release(layout, key);
        return status;
    }
    row->key.bits = key;
    row->hash = hash;
    row->entry_order = entry;
    row->order = entry + 1;
    hash_row(table, layout, bucket)->bucket = entry + 1;
    ++table->length;
    ++table->order_count;
    return XRT_MANAGED_OK;
}
/* Replaces a value in place. The new owners are held before the old ones
 * retire, so writing back an owner that only this row holds cannot free it. */
static XrtManagedStatus hash_value_replace(const XrtHashLayout *layout, XrtHashRow *row, const void *value) {
    if (!layout->value) return hash_value_copy(layout, value, hash_value(row));
    size_t pinned = 0;
    XrtManagedStatus status = xrt_value_pin_owners(layout->value, value, &pinned);
    if (status != XRT_MANAGED_OK) {
        xrt_value_unpin_prefix(layout->value, value, &pinned);
        return status;
    }
    xrt_value_drop(layout->value, hash_value(row));
    memcpy(hash_value(row), value, layout->value_size);
    return XRT_MANAGED_OK;
}

static void hash_swap_values(const XrtHashLayout *layout, XrtHashRow *left, XrtHashRow *right) {
    unsigned char buffer[64], *a = hash_value(left), *b = hash_value(right);
    for (size_t left_bytes = layout->value_size; left_bytes;) {
        size_t count = left_bytes < sizeof(buffer) ? left_bytes : sizeof(buffer);
        memcpy(buffer, a, count);
        memcpy(a, b, count);
        memcpy(b, buffer, count);
        a += count, b += count, left_bytes -= count;
    }
}
/* Unlinks one entry and fills its dense row with the last one. The removed
 * key and value retire from the freed row, after the table is whole again. */
static void hash_remove(XrtHashBacking *table, const XrtHashLayout *layout, const HashProbe *probe) {
    size_t mask = table->capacity - 1, removed = probe->entry - 1, last = table->length - 1, hole = probe->bucket;
    XrtHashRow *row = hash_row(table, layout, removed), *tail = hash_row(table, layout, last);
    size_t position = row->entry_order;
    XR_CHECK(position < table->order_count && hash_row(table, layout, position)->order == probe->entry,
        "a live entry holds its insertion position");
    hash_row(table, layout, position)->order = 0;
    for (size_t p = position; p < table->capacity; p |= p + 1) --hash_row(table, layout, p)->rank;
    for (size_t bucket = (hole + 1) & mask; hash_row(table, layout, bucket)->bucket; bucket = (bucket + 1) & mask) {
        size_t entry = hash_row(table, layout, bucket)->bucket - 1;
        size_t home = (size_t)hash_row(table, layout, entry)->hash & mask;
        if (((bucket - home) & mask) < ((bucket - hole) & mask)) continue;
        hash_row(table, layout, hole)->bucket = entry + 1;
        hole = bucket;
    }
    hash_row(table, layout, hole)->bucket = 0;
    if (removed != last) {
        size_t bucket = (size_t)tail->hash & mask;
        while (hash_row(table, layout, bucket)->bucket != last + 1) bucket = (bucket + 1) & mask;
        hash_row(table, layout, bucket)->bucket = removed + 1;
        hash_row(table, layout, tail->entry_order)->order = removed + 1;
        uint64_t key = row->key.bits;
        row->key = tail->key;
        row->hash = tail->hash;
        row->entry_order = tail->entry_order;
        tail->key.bits = key;
        hash_swap_values(layout, row, tail);
    }
    if (!--table->length) table->order_count = 0;
    uint64_t key = tail->key.bits;
    tail->key.bits = tail->hash = 0;
    tail->entry_order = 0;
    if (layout->value) xrt_value_drop(layout->value, hash_value(tail));
    if (layout->value_size) memset(hash_value(tail), 0, layout->value_size);
    hash_key_release(layout, key);
}
static void hash_clear(XrtHashBacking *table, const XrtHashLayout *layout) {
    size_t length = table->length;
    table->length = table->order_count = 0;
    for (size_t i = 0; i < table->capacity; ++i) {
        XrtHashRow *row = hash_row(table, layout, i);
        row->bucket = row->order = row->rank = 0;
    }
    for (size_t i = 0; i < length; ++i) {
        XrtHashRow *row = hash_row(table, layout, i);
        uint64_t key = row->key.bits;
        row->key.bits = row->hash = 0;
        row->entry_order = 0;
        if (layout->value) xrt_value_drop(layout->value, hash_value(row));
        if (layout->value_size) memset(hash_value(row), 0, layout->value_size);
        hash_key_release(layout, key);
    }
}

XR_FUNCDEF const void *xrt_hash_find(const XrtManagedHeader *owner, uint64_t key) {
    XrtHashRow *row = hash_find((const XrtHashBacking *)owner, hash_layout(owner), key, NULL);
    return row ? hash_value(row) : NULL;
}
XR_FUNCDEF const void *xrt_hash_at(const XrtManagedHeader *owner, size_t ordinal, uint64_t *key) {
    const XrtHashBacking *table = (const XrtHashBacking *)owner;
    const XrtHashLayout *layout = hash_layout(owner);
    XRT_PROVEN(ordinal < table->length, "an ordinal is below the length");
    XrtHashRow *row = hash_row(table, layout, hash_order_entry(table, layout, ordinal));
    if (key) *key = row->key.bits;
    return hash_value(row);
}
XR_FUNCDEF const void *xrt_hash_key_at(const XrtManagedHeader *owner, size_t ordinal) {
    const XrtHashBacking *table = (const XrtHashBacking *)owner;
    const XrtHashLayout *layout = hash_layout(owner);
    XRT_PROVEN(ordinal < table->length, "an ordinal is below the length");
    return &hash_row(table, layout, hash_order_entry(table, layout, ordinal))->key.bits;
}

static XrtManagedStatus hash_prepare(XrtManagedOps *ops, const XrtHashLayout *layout, size_t capacity,
    XrtManagedPending *pending) {
    return xrt_managed_prepare(ops, sizeof(XrtHashBacking) + capacity * layout->stride, pending);
}
static XrtManagedStatus hash_finish(XrtManagedPending *pending, const XrtHashLayout *layout,
    XrtManagedStatus status, XrtManagedHeader **empty) {
    if (status == XRT_MANAGED_OK) {
        hash_order_rebuild_ranks((XrtHashBacking *)pending->value, layout);
        status = xrt_managed_commit(pending, empty);
    }
    if (status != XRT_MANAGED_OK) xrt_managed_abort(pending);
    return status;
}
/* One pair of an unpublished table: a later equal key keeps the first key and
 * its position and takes the later value. */
static XrtManagedStatus hash_build_put(XrtHashBacking *table, const XrtHashLayout *layout,
    uint64_t key, const void *value) {
    HashProbe probe;
    XrtHashRow *row = hash_find(table, layout, key, &probe);
    return row ? hash_value_replace(layout, row, value) : hash_build_append(table, layout, key, probe.hash, value);
}

typedef struct HashLiteralPins {
    size_t items; /* Items whose every owner is held. */
    size_t value_owners; /* Owners of all explicit values, in item order. */
} HashLiteralPins;
static XrtManagedStatus hash_literal_pin(const XrtMapLiteral *literal, const XrtHashLiteralInput *inputs,
    const XrtHashLayout *layout, HashLiteralPins *pins) {
    for (; pins->items < literal->count; ++pins->items) {
        const XrtHashLiteralInput *input = &inputs[pins->items];
        if (literal->items[pins->items].kind) {
            if (!xrt_managed_retain((XrtManagedHeader *)(uintptr_t)input->source.spread)) return XRT_MANAGED_REFCOUNT;
            continue;
        }
        if (layout->value) {
            XrtManagedStatus status = xrt_value_pin_owners(layout->value, input->value, &pins->value_owners);
            if (status != XRT_MANAGED_OK) return status;
        }
        if (!hash_key_retain(layout, input->source.key)) return XRT_MANAGED_REFCOUNT;
    }
    return XRT_MANAGED_OK;
}
static void hash_literal_unpin(const XrtMapLiteral *literal, const XrtHashLiteralInput *inputs,
    const XrtHashLayout *layout, HashLiteralPins *pins) {
    for (size_t n = 0; n < literal->count && pins->value_owners; ++n)
        if (!literal->items[n].kind) xrt_value_unpin_prefix(layout->value, inputs[n].value, &pins->value_owners);
    while (pins->items) {
        const XrtHashLiteralInput *input = &inputs[--pins->items];
        if (literal->items[pins->items].kind) xrt_managed_drop((XrtManagedHeader *)(uintptr_t)input->source.spread);
        else hash_key_release(layout, input->source.key);
    }
}
/* Live rows fill at most the lower half. The insertion slots of the upper
 * half remember which explicit item first named each entry; a spread may
 * replace a value without erasing that. */
static XrtManagedStatus hash_literal_fill(XrtHashBacking *table, const XrtHashLayout *layout,
    const XrtMapLiteral *literal, const XrtHashLiteralInput *inputs, XrtMapLiteralDuplicate *duplicate) {
    const size_t half = table->capacity / 2;
    for (size_t n = 0; n < literal->count; ++n) {
        if (literal->items[n].kind) {
            const XrtHashBacking *spread = (const XrtHashBacking *)inputs[n].source.spread;
            for (size_t ordinal = 0; ordinal < spread->length; ++ordinal) {
                XrtHashRow *row = hash_row(spread, layout, hash_order_entry(spread, layout, ordinal));
                XrtManagedStatus status = hash_build_put(table, layout, row->key.bits, hash_value(row));
                if (status != XRT_MANAGED_OK) return status;
            }
            continue;
        }
        HashProbe probe;
        XrtHashRow *row = hash_find(table, layout, inputs[n].source.key, &probe);
        size_t entry = row ? probe.entry - 1 : table->length;
        size_t *first = &hash_row(table, layout, half + entry)->entry_order;
        if (*first) {
            *duplicate = (XrtMapLiteralDuplicate){*first - 1, n};
            return XRT_MANAGED_DUPLICATE_KEY;
        }
        XrtManagedStatus status = row ? hash_value_replace(layout, row, inputs[n].value) :
            hash_build_append(table, layout, inputs[n].source.key, probe.hash, inputs[n].value);
        if (status != XRT_MANAGED_OK) return status;
        *first = n + 1;
    }
    for (size_t i = half; i < table->capacity; ++i) hash_row(table, layout, i)->entry_order = 0;
    return XRT_MANAGED_OK;
}
XR_UNUSED static bool hash_literal_valid(const XrtMapLiteral *literal, const XrtHashLiteralInput *inputs,
    const XrtValuePlan *type) {
    for (size_t n = 0; n < literal->count; ++n) {
        const XrtMapLiteralOrigin *origin = &literal->items[n];
        if (origin->kind > 1 || !origin->line || !origin->column ||
            (origin->kind && !xrt_hash_matches(inputs[n].source.spread, type))) return false;
    }
    return true;
}
XR_FUNCDEF XrtManagedStatus xrt_hash_literal_create(XrtManagedOps *ops, const XrtMapLiteral *literal,
    const XrtHashLiteralInput *inputs, XrtMapLiteralDuplicate *duplicate, XrtManagedHeader **empty) {
    const XrtValuePlan *type = xrt_hash_ops_type(ops);
    const XrtHashLayout *layout = type ? xrt_value_plan_hash_layout(type) : NULL;
    XRT_PROVEN(layout && literal && duplicate && empty && !*empty && hash_literal_valid(literal, inputs, type),
        "a literal names the Ops of its type and live items");
    size_t entries = 0, capacity = 0;
    for (size_t n = 0; n < literal->count; ++n) {
        size_t count = literal->items[n].kind ? ((const XrtHashBacking *)inputs[n].source.spread)->length : 1;
        if (count > SIZE_MAX - entries) return XRT_MANAGED_OVERFLOW;
        entries += count;
    }
    XrtManagedStatus status = hash_capacity(0, entries, layout->stride, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    HashLiteralPins pins = {0};
    status = hash_literal_pin(literal, inputs, layout, &pins);
    XrtManagedPending pending = {0};
    if (status == XRT_MANAGED_OK) status = hash_prepare(ops, layout, capacity, &pending);
    if (status == XRT_MANAGED_OK) {
        status = hash_literal_fill((XrtHashBacking *)pending.value, layout, literal, inputs, duplicate);
        status = hash_finish(&pending, layout, status, empty);
    }
    hash_literal_unpin(literal, inputs, layout, &pins);
    return status;
}

/* The rows of an Array of any scalar, String or inline element. An Array
 * keeps a rune in half the room that the value alone takes. */
typedef struct HashArrayRows {
    size_t head, stride;
    bool rune;
} HashArrayRows;
static HashArrayRows hash_array_rows(const XrtValuePlan *plan) {
    XrtValuePlanSpec element;
    (void)xrt_value_plan_view(plan, &element);
    size_t head = sizeof(XrtArrayBacking);
    if (element.alignment > _Alignof(XrtArrayBacking)) head = (head + element.alignment - 1) & ~(element.alignment - 1);
    const bool rune = element.kind == XRT_VALUE_RUNE;
    return (HashArrayRows){head, rune ? sizeof(uint32_t) : element.size, rune};
}
/* The value of one row, in ROOM when the Array keeps it in another form. */
static const void *hash_array_value(HashArrayRows rows, const unsigned char *first, size_t index, uint64_t *room) {
    const unsigned char *row = first + index * rows.stride;
    if (!rows.rune) return row;
    uint32_t rune;
    memcpy(&rune, row, sizeof(rune));
    *room = rune;
    return room;
}
XR_FUNCDEF XrtManagedStatus xrt_hash_from_arrays(XrtManagedOps *ops, const XrtManagedHeader *keys,
    const XrtManagedHeader *values, XrtManagedHeader **empty) {
    const XrtValuePlan *type = xrt_hash_ops_type(ops);
    XRT_PROVEN(type && keys && empty && !*empty, "a construction names the Ops of its type and its key Array");
    const XrtHashLayout *layout = xrt_value_plan_hash_layout(type);
    XrtValuePlanSpec spec;
    (void)xrt_value_plan_view(type, &spec);
    const bool map = spec.kind == XRT_VALUE_MAP;
    size_t count = ((const XrtArrayBacking *)keys)->length, capacity = 0;
    XRT_PROVEN(map == (values != NULL) && (!map || ((const XrtArrayBacking *)values)->length == count),
        "every key of a Map has one value");
    XrtManagedStatus status = hash_capacity(0, count, layout->stride, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *held_keys = (XrtManagedHeader *)(uintptr_t)keys, *held_values = (XrtManagedHeader *)(uintptr_t)values;
    if (!xrt_managed_retain(held_keys)) return XRT_MANAGED_REFCOUNT;
    if (values && !xrt_managed_retain(held_values)) {
        xrt_managed_drop(held_keys);
        return XRT_MANAGED_REFCOUNT;
    }
    XrtManagedPending pending = {0};
    status = hash_prepare(ops, layout, capacity, &pending);
    if (status == XRT_MANAGED_OK) {
        const XrtValuePlan *key_plan = map ? spec.key : spec.element;
        const HashArrayRows key_rows = hash_array_rows(key_plan), value_rows = hash_array_rows(spec.element);
        const unsigned char *key = (const unsigned char *)keys + key_rows.head;
        const unsigned char *value = map ? (const unsigned char *)values + value_rows.head : NULL;
        uint64_t key_room, value_room;
        for (size_t i = 0; i < count && status == XRT_MANAGED_OK; ++i)
            status = hash_build_put((XrtHashBacking *)pending.value, layout,
                xrt_hash_key_load(key_plan, hash_array_value(key_rows, key, i, &key_room)),
                map ? hash_array_value(value_rows, value, i, &value_room) : NULL);
        status = hash_finish(&pending, layout, status, empty);
    }
    if (values) xrt_managed_drop(held_values);
    xrt_managed_drop(held_keys);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_hash_column_create(const XrtManagedHeader *owner, const XrtHashColumn *column,
    XrtManagedHeader **empty) {
    const XrtHashBacking *table = (const XrtHashBacking *)owner;
    const XrtHashLayout *layout = hash_layout(owner);
    XrtValuePlanSpec spec;
    (void)xrt_value_plan_view(xrt_hash_type(owner), &spec);
    const bool map = spec.kind == XRT_VALUE_MAP;
    XRT_PROVEN((column->keys || map) && empty && !*empty, "a column names its keys or the values of a Map");
    const XrtValuePlan *plan = column->keys && map ? spec.key : spec.element;
    XrtManagedHeader *held = (XrtManagedHeader *)(uintptr_t)owner;
    if (!xrt_managed_retain(held)) return XRT_MANAGED_REFCOUNT;
    const size_t count = table->length;
    XrtManagedPending pending = {0};
    const HashArrayRows rows = hash_array_rows(plan);
    XrtManagedOps *ops = column->kind == XRT_BACKING_ARRAY_COUNT ? column->inline_ops :
        column->types->arrays[column->kind];
    XrtManagedStatus status = count > (SIZE_MAX - rows.head) / rows.stride ? XRT_MANAGED_OVERFLOW :
        xrt_managed_prepare(ops, rows.head + count * rows.stride, &pending);
    if (status == XRT_MANAGED_OK) {
        XrtArrayBacking *array = (XrtArrayBacking *)pending.value;
        unsigned char *output = (unsigned char *)pending.value + rows.head;
        for (size_t i = 0; i < count && status == XRT_MANAGED_OK; ++i, output += rows.stride) {
            XrtHashRow *row = hash_row(table, layout, hash_order_entry(table, layout, i));
            if (rows.rune) {
                uint64_t rune = row->key.bits;
                if (!column->keys) memcpy(&rune, hash_value(row), sizeof(rune));
                const uint32_t packed = (uint32_t)rune;
                memcpy(output, &packed, sizeof(packed));
            } else if (!column->keys) {
                /* The rows behind the length hold no value yet. */
                if (layout->value) memset(output, 0, rows.stride);
                status = hash_value_copy(layout, hash_value(row), output);
            } else if (!hash_key_retain(layout, row->key.bits)) status = XRT_MANAGED_REFCOUNT;
            else xrt_hash_key_store(plan, row->key.bits, output);
            /* An abort releases the rows that the length covers. */
            if (status == XRT_MANAGED_OK) array->length = i + 1;
        }
        if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
        if (status != XRT_MANAGED_OK) xrt_managed_abort(&pending);
    }
    xrt_managed_drop(held);
    return status;
}

typedef struct HashEdit {
    const XrtHashUpdate *update;
    XrtHashBacking *source;
    HashProbe probe;
    size_t capacity;
    bool applied, removed;
} HashEdit;
/* Completes an edit that needs no new table. An update without effect never
 * detaches a shared table. */
static XrtManagedStatus hash_try_edit(XrtManagedHeader *owner, void *context) {
    HashEdit *edit = context;
    const XrtHashUpdate *update = edit->update;
    const XrtHashLayout *layout = hash_layout(owner);
    XrtHashBacking *table = edit->source = (XrtHashBacking *)owner;
    XrtHashRow *row = NULL;
    edit->applied = edit->removed = false;
    edit->capacity = 0;
    if (update->operation == XRT_MAP_UPDATE_CLEAR) edit->applied = !table->length;
    else {
        row = hash_find(table, layout, update->key, &edit->probe);
        edit->capacity = table->capacity;
        if (update->operation == XRT_MAP_UPDATE_REMOVE) edit->applied = !row;
        else if (!row) {
            XrtManagedStatus status = hash_capacity(table->capacity, table->length + 1, layout->stride, &edit->capacity);
            if (status != XRT_MANAGED_OK) return status;
        } else edit->applied = !layout->value_size && !update->value;
    }
    if (edit->applied) return XRT_MANAGED_OK;
    if (edit->capacity > table->capacity || !xr_signed_rc_unique(&owner->references)) return XRT_MANAGED_OK;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (update->operation == XRT_MAP_UPDATE_CLEAR) hash_clear(table, layout);
    else if (update->operation == XRT_MAP_UPDATE_REMOVE) {
        hash_remove(table, layout, &edit->probe);
        edit->removed = true;
    } else if (row) status = hash_value_replace(layout, row, update->value);
    else {
        XrtHashRow *next = hash_row(table, layout, table->length);
        if (!hash_key_retain(layout, update->key)) return XRT_MANAGED_REFCOUNT;
        status = hash_value_copy(layout, update->value, hash_value(next));
        if (status == XRT_MANAGED_OK) {
            next->key.bits = update->key;
            hash_publish(table, layout, &edit->probe);
        } else hash_key_release(layout, update->key);
    }
    edit->applied = status == XRT_MANAGED_OK;
    return status;
}
static XrtManagedStatus hash_edit_copy(XrtManagedOps *ops, HashEdit *edit, XrtManagedHeader **empty) {
    const XrtHashUpdate *update = edit->update;
    const XrtHashBacking *source = edit->source;
    const XrtHashLayout *layout = hash_layout(&source->managed);
    XRT_PROVEN(xrt_hash_types_match(xrt_hash_ops_type(ops), xrt_hash_type(&source->managed)),
        "a changed copy keeps the type of its source");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = hash_prepare(ops, layout, edit->capacity, &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtHashBacking *table = (XrtHashBacking *)pending.value;
    const bool set = update->operation == XRT_MAP_UPDATE_SET;
    if (update->operation != XRT_MAP_UPDATE_CLEAR) {
        for (size_t p = 0; p < source->order_count && status == XRT_MANAGED_OK; ++p) {
            size_t entry = hash_row(source, layout, p)->order;
            if (!entry || (!set && entry == edit->probe.entry)) continue;
            XrtHashRow *row = hash_row(source, layout, entry - 1);
            status = hash_build_append(table, layout, row->key.bits, row->hash,
                set && entry == edit->probe.entry ? update->value : hash_value(row));
        }
        if (status == XRT_MANAGED_OK && set && !edit->probe.entry)
            status = hash_build_append(table, layout, update->key, edit->probe.hash, update->value);
    }
    status = hash_finish(&pending, layout, status, empty);
    if (status == XRT_MANAGED_OK) edit->removed = update->operation == XRT_MAP_UPDATE_REMOVE;
    return status;
}
static XrtManagedStatus hash_edit_detach(XrtPlaceUpdate *held, HashEdit *edit, const XrtHashResolver *resolver) {
    const XrtHashUpdate *update = edit->update;
    const XrtHashLayout *layout = hash_layout(&edit->source->managed);
    const bool set = update->operation == XRT_MAP_UPDATE_SET;
    size_t pinned = 0;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (set && !hash_key_retain(layout, update->key)) return XRT_MANAGED_REFCOUNT;
    if (set && layout->value) status = xrt_value_pin_owners(layout->value, update->value, &pinned);
    XrtManagedOps *ops = NULL;
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = resolver->resolve(resolver->context, &ops);
    if (status == XRT_MANAGED_OK) status = hash_edit_copy(ops, edit, &made);
    if (pinned) xrt_value_unpin_prefix(layout->value, update->value, &pinned);
    if (set) hash_key_release(layout, update->key);
    if (status == XRT_MANAGED_OK) xrt_place_update_publish(held, made);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_hash_update_place(XrtPlace place, const XrtHashUpdate *update,
    const XrtHashResolver *resolver, bool *removed) {
    XRT_PROVEN(update && resolver && place.nulls == XRT_PLACE_NONNULL, "an update names its edit and a non-null place");
    HashEdit edit = {.update = update};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (!place.external) status = xrt_managed_slot_edit_local(place.frame, place.slot, hash_try_edit, &edit);
    if (status == XRT_MANAGED_OK && !edit.applied) {
        XrtPlaceUpdate held = {0};
        status = xrt_place_update_begin(place, &held);
        if (status != XRT_MANAGED_OK) return status;
        status = hash_try_edit(xrt_place_update_owner(&held), &edit);
        if (status == XRT_MANAGED_OK && !edit.applied) status = hash_edit_detach(&held, &edit, resolver);
        xrt_place_update_end(&held);
    }
    if (status == XRT_MANAGED_OK && removed) *removed = edit.removed;
    return status;
}
