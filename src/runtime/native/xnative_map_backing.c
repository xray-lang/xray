/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_map_backing.c - Ordered fixed Map transactions over real key owners
 *
 * KEY CONCEPT:
 *   Dense key owners, linear-probe buckets and Fenwick order ranks share one
 *   allocation. Every unpublished candidate is retired by its full capacity.
 */
#include "xnative_map_backing.h"
#include "xnative_value_image.h"
#include "xnative_array_backing.h"
#include "xnative_string_backing.h"
#include "xnative_status.h"
#include "xnative_value_plan.h"
#include "base/xchecks.h"
#include <string.h>

typedef struct MapProbe {
    uint64_t hash;
    size_t bucket;
    size_t entry_id; // One-based dense index. Zero means no match.
} MapProbe;
typedef struct MapEdit {
    MapProbe probe;
    size_t capacity;
    bool noop;
} MapEdit;
typedef struct MapDelete {
    size_t end, last_bucket;
} MapDelete;
/* A Map candidate is a pending token committed into a true-empty output. */
typedef struct MapDestination {
    const XrtBackingTypes *types;
    XrtManagedHeader **empty;
    XrtManagedPending pending;
} MapDestination;

XR_UNUSED static bool map_shape(const XrtMapBacking *map) {
    return map && ((!map->capacity && !map->length && !map->order_count) ||
        (map->capacity >= 8 && !(map->capacity & (map->capacity - 1)) &&
         map->length <= map->capacity / 2 && map->length <= map->order_count && map->order_count <= map->capacity));
}
XR_UNUSED static bool map_scalar_shape(const XrtMapBacking *map) {
    return xrt_backing_collection_matches((const XrtManagedHeader *)map, XRT_VALUE_MAP_STRING_I64) && map_shape(map);
}
static XrtManagedStatus map_snapshot_fill(XrtArrayBacking *array, const XrtMapBacking *map,
    XrtBackingArrayKind kind, bool keys) {
    size_t count = 0;
    for (size_t i = 0; i < map->order_count; ++i) {
        size_t ordinal = map->rows[i].order;
        if (!ordinal) continue;
        XRT_PROVEN(ordinal <= map->length && count < array->capacity, "a snapshot index is within the live rows");
        const XrtMapBackingRow *entry = &map->rows[ordinal - 1];
        XRT_PROVEN(entry->key && entry->entry_order == i, "the order column names each live entry once");
        if (kind == XRT_BACKING_ARRAY_STRING) {
            XrtStringBacking *string = keys ? entry->key : entry->string_value;
            XRT_PROVEN(string, "a live String column holds an owner");
            XrtManagedHeader *owner = &string->managed;
            if (!xrt_managed_retain(owner)) return XRT_MANAGED_REFCOUNT;
            memcpy(array->elements + count * sizeof(owner), &owner, sizeof(owner));
        } else if (kind == XRT_BACKING_ARRAY_BOOL) {
            XRT_PROVEN((uint64_t)entry->value <= 1, "a Bool Map holds zero or one");
            array->elements[count] = (uint8_t)entry->value;
        } else memcpy(array->elements + count * sizeof(entry->value), &entry->value, sizeof(entry->value));
        array->length = ++count;
    }
    XRT_PROVEN(count == array->capacity, "the order column names every live entry");
    return XRT_MANAGED_OK;
}
/* Keys of every String-keyed Map snapshot as Strings; scalar Maps also
 * snapshot their values in the column's own element kind. */
/* Scalar and String columns snapshot either side; other value kinds only
 * their keys. */
XR_UNUSED static bool map_snapshot_matches(const XrtManagedHeader *owner, bool columns, bool keys) {
    return columns || (keys && (xrt_map_json_value_plan(owner) || xrt_map_record_value_plan(owner)));
}
XR_FUNCDEF XrtManagedStatus xrt_map_backing_snapshot_held(
    const XrtBackingTypes *types, const XrtMapBacking *map, bool keys, XrtManagedHeader **empty) {
    const XrtManagedHeader *owner = (const XrtManagedHeader *)map;
    bool integer = xrt_backing_collection_matches(owner, XRT_VALUE_MAP_STRING_I64);
    bool boolean = !integer && xrt_backing_collection_matches(owner, XRT_VALUE_MAP_STRING_BOOL);
    bool floating = !integer && !boolean && xrt_backing_collection_matches(owner, XRT_VALUE_MAP_STRING_F64);
    bool strings = xrt_map_string_value_matches(owner);
    XrtBackingArrayKind kind = keys || strings ? XRT_BACKING_ARRAY_STRING : boolean ? XRT_BACKING_ARRAY_BOOL :
        floating ? XRT_BACKING_ARRAY_F64 : XRT_BACKING_ARRAY_I64;
    XRT_PROVEN(types && types->arrays[kind] && empty && !*empty && map_shape(map) &&
        map_snapshot_matches(owner, integer || boolean || floating || strings, keys),
        "a snapshot names a whole Map of its column kind and a true-empty output");
    size_t stride = xrt_backing_array_stride(kind);
    if (map->length > (SIZE_MAX - sizeof(XrtArrayBacking)) / stride) return XRT_MANAGED_OVERFLOW;
    XrtManagedPending pending = {0};
    size_t bytes = sizeof(XrtArrayBacking) + map->length * stride;
    XrtManagedStatus status = xrt_managed_prepare(types->arrays[kind], bytes, &pending);
    if (status == XRT_MANAGED_OK) {
        status = map_snapshot_fill((XrtArrayBacking *)pending.value, map, kind, keys);
        if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
        if (status != XRT_MANAGED_OK) xrt_managed_abort(&pending);
    }
    return status;
}
static XrtManagedStatus map_capacity(size_t current, size_t required, size_t *output) {
    size_t maximum = (SIZE_MAX - sizeof(XrtMapBacking)) / sizeof(XrtMapBackingRow);
    if (required > INT64_MAX || required > maximum / 2) return XRT_MANAGED_OVERFLOW;
    size_t capacity = current;
    if (required > capacity / 2) {
        capacity = 8;
        while (required > capacity / 2) {
            if (capacity > maximum / 2) return XRT_MANAGED_OVERFLOW;
            capacity *= 2;
        }
    }
    if (capacity > maximum) return XRT_MANAGED_OVERFLOW;
    *output = capacity;
    return XRT_MANAGED_OK;
}
static inline bool map_key_equal(const XrtStringBacking *left, const XrtStringBacking *right) {
    return left == right || (left->length == right->length &&
        (!right->length || !memcmp(left->bytes, right->bytes, right->length)));
}
/* Readers need the matched row, while an edit also needs the insertion
 * bucket and hash. Inline the common walk to specialize its output. */
static XR_AINLINE XrtManagedStatus map_find(const XrtMapBacking *map, const XrtStringBacking *key,
    MapProbe *edit, const XrtMapBackingRow **read) {
    XRT_PROVEN(key, "a Map key is a live String");
    uint64_t hash = xrt_string_backing_hash(key);
    size_t capacity = map->capacity, bucket = 0, found = 0;
    const XrtMapBackingRow *match = NULL;
    if (capacity) {
        size_t mask = capacity - 1;
        bucket = (size_t)hash & mask;
        size_t remaining = capacity;
        for (; remaining; --remaining, bucket = (bucket + 1) & mask) {
            size_t index = map->rows[bucket].bucket;
            if (!index) break;
            const XrtMapBackingRow *entry = &map->rows[index - 1];
            XRT_PROVEN(index <= map->length && entry->key, "a bucket names a live entry");
            if (entry->hash == hash && map_key_equal(entry->key, key)) {
                found = index;
                match = entry;
                break;
            }
        }
        XRT_PROVEN(remaining, "half load leaves an empty bucket on every probe path");
    }
    if (read) *read = match;
    if (edit) *edit = (MapProbe){.hash=hash, .bucket=bucket, .entry_id=found};
    return XRT_MANAGED_OK;
}
static XrtManagedStatus map_probe(const XrtMapBacking *map, const XrtStringBacking *key, MapProbe *output) {
    return map_find(map, key, output, NULL);
}
static size_t map_order_entry(const XrtMapBacking *map, size_t ordinal) {
    size_t position = 0;
    for (size_t step = map->capacity; step; step >>= 1) {
        size_t next = position + step;
        if (next <= map->capacity && map->rows[next - 1].rank <= ordinal) {
            ordinal -= map->rows[next - 1].rank;
            position = next;
        }
    }
    if (position >= map->order_count) return SIZE_MAX;
    size_t entry = map->rows[position].order;
    return entry && entry <= map->length ? entry - 1 : SIZE_MAX;
}
XR_FUNCDEF const XrtMapBackingRow *xrt_map_backing_at(const XrtMapBacking *map, size_t ordinal) {
    XRT_PROVEN(map_scalar_shape(map) && ordinal < map->length, "an ordinal of a Map is below its length");
    const size_t entry = map_order_entry(map, ordinal);
    XRT_PROVEN(entry != SIZE_MAX, "every ordinal below the length names a live entry");
    return &map->rows[entry];
}
enum MapFormatNode { MAP_FORMAT_ROOT, MAP_FORMAT_KEY, MAP_FORMAT_VALUE };

static int map_format_read(const void *context, XrValueFormatNode node, XrValueFormatView *view) {
    switch (node.type) {
    case MAP_FORMAT_ROOT:
        view->kind = XR_VALUE_FORMAT_MAP;
        view->unsigned_value = ((const XrtMapBacking *)context)->length;
        return 1;
    case MAP_FORMAT_KEY: {
        const XrtStringBacking *key = node.value;
        view->kind = XR_VALUE_FORMAT_BYTES;
        view->bytes = (const unsigned char *)key->bytes;
        view->size = key->length;
        view->quote = '"';
        return 1;
    }
    case MAP_FORMAT_VALUE:
        view->kind = XR_VALUE_FORMAT_SIGNED;
        view->signed_value = *(const int64_t *)node.value;
        return 1;
    default: return 0;
    }
}

static int map_format_child(const void *context, XrValueFormatNode node, uint32_t index, XrValueFormatNode *child) {
    const XrtMapBacking *map = context;
    if (node.type != MAP_FORMAT_ROOT || index / 2 >= map->length) return 0;
    size_t position = map_order_entry(map, index / 2);
    if (position == SIZE_MAX) return 0;
    const XrtMapBackingRow *entry = &map->rows[position];
    if (!entry->key || entry->entry_order >= map->order_count ||
        map->rows[entry->entry_order].order != position + 1) return 0;
    *child = index % 2 ? (XrValueFormatNode){&entry->value, MAP_FORMAT_VALUE} :
        (XrValueFormatNode){entry->key, MAP_FORMAT_KEY};
    return 1;
}

XR_FUNCDEF XrtManagedStatus xrt_map_backing_display_held(
    const XrtBackingTypes *types, const XrtMapBacking *map, XrtManagedHeader **empty) {
    XRT_PROVEN(map_scalar_shape(map), "a display names a whole scalar Map");
    if (map->length > INT64_MAX) return XRT_MANAGED_OVERFLOW;
    XrValueFormatReader reader = {map, map_format_read, map_format_child};
    return xrt_string_backing_format_create(types, reader, (XrValueFormatNode){map, MAP_FORMAT_ROOT}, empty);
}
static void map_order_compact(XrtMapBacking *map) {
    size_t count = 0;
    for (size_t i = 0; i < map->order_count; ++i) {
        size_t entry = map->rows[i].order;
        if (!entry) continue;
        map->rows[count].order = entry;
        map->rows[entry - 1].entry_order = count++;
    }
    XR_CHECK(count == map->length, "order compaction preserves every dense key owner");
    for (size_t i = count; i < map->capacity; ++i) map->rows[i].order = 0;
    for (size_t i = 0; i < map->capacity; ++i) map->rows[i].rank = i < count;
    for (size_t i = 0; i < map->capacity; ++i) {
        size_t parent = i | (i + 1);
        if (parent < map->capacity) map->rows[parent].rank += map->rows[i].rank;
    }
    map->order_count = count;
}
static void map_order_append(XrtMapBacking *map, size_t entry) {
    if (map->order_count == map->capacity) map_order_compact(map);
    size_t position = map->order_count++;
    XR_CHECK(position < map->capacity, "half load reserves a fresh insertion position");
    map->rows[position].order = entry + 1;
    map->rows[entry].entry_order = position;
    for (size_t p = position; p < map->capacity; p |= p + 1) ++map->rows[p].rank;
}
/* The typed caller has already prepared the value column. No allocation
 * or retirement happens between assigning the value and publishing the row. */
static void map_publish(XrtMapBacking *map, XrtStringBacking *owned, uint64_t hash, size_t bucket) {
    size_t entry = map->length;
    XR_CHECK(entry < map->capacity / 2 && !map->rows[entry].key, "new entry consumes an empty owned tail slot");
    map->rows[entry].key = owned;
    map->rows[entry].hash = hash;
    map->rows[bucket].bucket = entry + 1;
    map_order_append(map, entry);
    ++map->length;
}
static XrtManagedStatus map_append(XrtMapBacking *map, const XrtStringBacking *key, int64_t value, uint64_t hash) {
    XRT_PROVEN(key, "a Map key is a live String");
    size_t mask = map->capacity - 1, bucket = (size_t)hash & mask, n = 0;
    for (; n < map->capacity && map->rows[bucket].bucket; ++n) bucket = (bucket + 1) & mask;
    XRT_PROVEN(n < map->capacity, "half load leaves a free bucket on every probe path");
    XrtStringBacking *owned = (XrtStringBacking *)key;
    if (!xrt_managed_retain(&owned->managed)) return XRT_MANAGED_REFCOUNT;
    map->rows[map->length].value = value;
    map_publish(map, owned, hash, bucket);
    return XRT_MANAGED_OK;
}
static XrtManagedStatus map_prepare_ops(MapDestination *destination, XrtManagedOps *ops,
    size_t capacity, XrtMapBacking **output) {
    XRT_PROVEN(ops && destination->empty && !*destination->empty,
        "a Map candidate names its family and a true-empty output");
    size_t bytes = sizeof(XrtMapBacking) + capacity * sizeof(XrtMapBackingRow);
    XrtManagedStatus status = xrt_managed_prepare(ops, bytes, &destination->pending);
    if (status == XRT_MANAGED_OK) *output = (XrtMapBacking *)destination->pending.value;
    return status;
}
static XrtManagedStatus map_prepare(MapDestination *destination, size_t capacity, XrtMapBacking **output) {
    const XrtBackingTypes *types = destination->types;
    XRT_PROVEN(types && xrt_map_scalar_ops_match(types->map), "a scalar Map candidate names its family");
    return map_prepare_ops(destination, types->map, capacity, output);
}
static XrtManagedStatus map_finish(MapDestination *destination, XrtManagedStatus status) {
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&destination->pending, destination->empty);
    if (status != XRT_MANAGED_OK) xrt_managed_abort(&destination->pending);
    return status;
}
/* Construct the final plan in its consumer. Keeping the common lookup and
 * plan together lets in-place edits keep the fields they actually use. */
static XR_AINLINE XrtManagedStatus map_edit_shape(const XrtMapBacking *map, XrtMapUpdateKind operation,
    const XrtStringBacking *key, MapEdit *edit) {
    if (operation == XRT_MAP_UPDATE_CLEAR) {
        *edit = (MapEdit){.noop=!map->length};
        return XRT_MANAGED_OK;
    }
    XRT_PROVEN(operation == XRT_MAP_UPDATE_SET || operation == XRT_MAP_UPDATE_REMOVE,
        "an edit is a set, a remove or a clear");
    XrtManagedStatus status = map_find(map, key, &edit->probe, NULL);
    if (status != XRT_MANAGED_OK) return status;
    edit->noop = operation == XRT_MAP_UPDATE_REMOVE && !edit->probe.entry_id;
    if (operation == XRT_MAP_UPDATE_SET)
        return map_capacity(map->capacity, map->length + !edit->probe.entry_id, &edit->capacity);
    edit->capacity = map->capacity;
    return XRT_MANAGED_OK;
}
/* A bool or f64 Map is edited only by set; its key is a live String and a
 * bool value is zero or one. */
XR_UNUSED static bool map_edit_matches(const XrtMapBacking *map, const XrtMapUpdate *update, XrtValueKind kind) {
    if (!update) return false;
    if (kind == XRT_VALUE_MAP_STRING_I64) return map_scalar_shape(map);
    return (kind == XRT_VALUE_MAP_STRING_BOOL || kind == XRT_VALUE_MAP_STRING_F64) &&
        update->operation == XRT_MAP_UPDATE_SET &&
        (kind != XRT_VALUE_MAP_STRING_BOOL || (uint64_t)update->value <= 1) &&
        xrt_backing_string_matches((const XrtManagedHeader *)update->key) &&
        xrt_backing_collection_matches((const XrtManagedHeader *)map, kind) && map_shape(map);
}
static XR_AINLINE XrtManagedStatus map_edit(const XrtMapBacking *map, const XrtMapUpdate *update,
    XrtValueKind kind, MapEdit *edit) {
    XRT_PROVEN(map_edit_matches(map, update, kind), "an edit names a whole Map of its kind");
    return map_edit_shape(map, update->operation, update->key, edit);
}
/* The entry's order slot names it, and every rank on its Fenwick path counts it. */
XR_UNUSED static bool map_order_path_valid(const XrtMapBacking *map, size_t entry_id) {
    size_t position = map->rows[entry_id - 1].entry_order;
    if (position >= map->order_count || map->rows[position].order != entry_id) return false;
    for (size_t p = position; p < map->capacity; p |= p + 1)
        if (!map->rows[p].rank || map->rows[p].rank > map->length) return false;
    return true;
}
static XrtManagedStatus map_delete_preflight(const XrtMapBacking *map,
    size_t entry_id, size_t hit_bucket, MapDelete *output) {
    MapDelete plan = {0};
    size_t last = map->length - 1, mask = map->capacity - 1;
    XRT_PROVEN(map_order_path_valid(map, entry_id), "a live entry holds its order position");
    if (entry_id - 1 != last) {
        size_t bucket = (size_t)map->rows[last].hash & mask, n = 0;
        for (; n < map->capacity && map->rows[bucket].bucket != last + 1; ++n) {
            XRT_PROVEN(map->rows[bucket].bucket && map->rows[bucket].bucket <= map->length,
                "a probe path holds live entries up to its key");
            bucket = (bucket + 1) & mask;
        }
        XRT_PROVEN(n < map->capacity, "the last entry lies on its own probe path");
        plan.last_bucket = bucket;
    }
    size_t bucket = (hit_bucket + 1) & mask, n = 0;
    for (; n < map->capacity && map->rows[bucket].bucket; ++n) {
        XRT_PROVEN(map->rows[bucket].bucket <= map->length, "a bucket names a live entry");
        bucket = (bucket + 1) & mask;
    }
    XRT_PROVEN(n < map->capacity, "half load leaves an empty bucket after every probe path");
    plan.end = bucket;
    *output = plan;
    return XRT_MANAGED_OK;
}
static XrtStringBacking *map_delete_publish(XrtMapBacking *map, size_t entry_id, size_t hit_bucket,
    MapDelete plan, XrtManagedHeader **retired_value) {
    size_t last = map->length - 1, mask = map->capacity - 1, hole = hit_bucket;
    size_t removed = entry_id - 1;
    XrtStringBacking *owned = map->rows[removed].key;
    if (retired_value) *retired_value = map->rows[removed].value_owner;
    size_t position = map->rows[removed].entry_order;
    map->rows[position].order = 0;
    for (size_t p = position; p < map->capacity; p |= p + 1) --map->rows[p].rank;
    for (size_t bucket = (hole + 1) & mask; bucket != plan.end; bucket = (bucket + 1) & mask) {
        size_t entry = map->rows[bucket].bucket - 1;
        size_t home = (size_t)map->rows[entry].hash & mask;
        if (((bucket - home) & mask) >= ((bucket - hole) & mask)) {
            map->rows[hole].bucket = map->rows[bucket].bucket;
            if (entry == last) plan.last_bucket = hole;
            hole = bucket;
        }
    }
    map->rows[hole].bucket = 0;
    if (removed != last) {
        // Move only entry fields; the other columns index physical row positions.
        map->rows[removed].key = map->rows[last].key;
        if (retired_value) map->rows[removed].value_owner = map->rows[last].value_owner;
        else map->rows[removed].value = map->rows[last].value;
        map->rows[removed].hash = map->rows[last].hash;
        map->rows[removed].entry_order = map->rows[last].entry_order;
        map->rows[plan.last_bucket].bucket = entry_id;
        map->rows[map->rows[removed].entry_order].order = entry_id;
    }
    map->rows[last].key = NULL;
    if (retired_value) map->rows[last].value_owner = NULL;
    else map->rows[last].value = 0;
    map->rows[last].hash = 0; map->rows[last].entry_order = 0;
    if (!--map->length) map->order_count = 0;
    return owned;
}
static void map_clear_publish(XrtMapBacking *map, bool owns_values) {
    size_t length = map->length;
    map->length = map->order_count = 0;
    for (size_t i = 0; i < map->capacity; ++i)
        map->rows[i].bucket = map->rows[i].order = map->rows[i].rank = 0;
    for (size_t i = 0; i < length; ++i) {
        XrtStringBacking *owned = map->rows[i].key;
        XrtManagedHeader *retired = owns_values ? map->rows[i].value_owner : NULL;
        map->rows[i].key = NULL;
        if (owns_values) map->rows[i].value_owner = NULL;
        else map->rows[i].value = 0;
        map->rows[i].hash = 0; map->rows[i].entry_order = 0;
        xrt_managed_drop(&owned->managed);
        if (owns_values) xrt_managed_drop(retired);
    }
}
XR_UNUSED static bool map_keys_present(XrtStringBacking *const *keys, size_t count) {
    for (size_t i = 0; i < count; ++i) if (!keys[i]) return false;
    return true;
}
XR_FUNCDEF XrtManagedStatus xrt_map_backing_create(
    const XrtBackingTypes *types, XrtStringBacking *const *keys, const int64_t *values, size_t count, XrtManagedHeader **empty) {
    XRT_PROVEN(types && xrt_map_scalar_ops_match(types->map), "a scalar Map construction names its Map type");
    size_t capacity = 0;
    XrtManagedStatus status = map_capacity(0, count, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(!count || (keys && values && map_keys_present(keys, count)),
        "a scalar Map construction names live String keys and their values");
    XrtMapBacking *map = NULL;
    MapDestination destination = {.types=types, .empty=empty};
    status = map_prepare(&destination, capacity, &map);
    if (status != XRT_MANAGED_OK) return status;
    for (size_t i = 0; i < count; ++i) {
        MapProbe probe;
        status = map_probe(map, keys[i], &probe);
        if (status != XRT_MANAGED_OK) break;
        if (probe.entry_id) map->rows[probe.entry_id - 1].value = values[i];
        else status = map_append(map, keys[i], values[i], probe.hash);
        if (status != XRT_MANAGED_OK) break;
    }
    return map_finish(&destination, status);
}
static XrtManagedStatus map_owned_publish(XrtMapBacking *map, const XrtStringBacking *key,
    XrtManagedHeader *value, MapProbe probe) {
    if (!xrt_managed_retain(value)) return XRT_MANAGED_REFCOUNT;
    if (probe.entry_id) {
        XrtMapBackingRow *row = &map->rows[probe.entry_id - 1];
        XrtManagedHeader *retired = row->value_owner;
        row->value_owner = value;
        xrt_managed_drop(retired);
        return XRT_MANAGED_OK;
    }
    XrtStringBacking *owned_key = (XrtStringBacking *)key;
    if (!xrt_managed_retain(&owned_key->managed)) {
        xrt_managed_drop(value);
        return XRT_MANAGED_REFCOUNT;
    }
    map->rows[map->length].value_owner = value;
    map_publish(map, owned_key, probe.hash, probe.bucket);
    return XRT_MANAGED_OK;
}
typedef struct MapStringConstruction {
    XrtStringBacking *const *keys;
    XrtStringBacking *const *values;
    size_t pinned;
} MapStringConstruction;

static XrtManagedStatus map_string_insert(XrtMapBacking *map, const XrtStringBacking *key,
    const XrtStringBacking *value) {
    MapProbe probe;
    XrtManagedStatus status = map_probe(map, key, &probe);
    return status == XRT_MANAGED_OK ?
        map_owned_publish(map, key, (XrtManagedHeader *)&value->managed, probe) : status;
}

static XrtManagedStatus map_string_initialize(XrtManagedHeader *pending, void *context) {
    const MapStringConstruction *construction = context;
    XrtMapBacking *map = (XrtMapBacking *)pending;
    for (size_t index = 0; index < construction->pinned; ++index) {
        XrtManagedStatus status = map_string_insert(map, construction->keys[index], construction->values[index]);
        if (status != XRT_MANAGED_OK) return status;
    }
    return XRT_MANAGED_OK;
}
static void map_string_finish(void *context) {
    MapStringConstruction *construction = context;
    while (construction->pinned) {
        size_t index = --construction->pinned;
        xrt_managed_drop(&construction->values[index]->managed);
        xrt_managed_drop(&construction->keys[index]->managed);
    }
}
XR_FUNCDEF XrtManagedStatus xrt_map_string_create(
    XrtManagedOps *map_ops, XrtStringBacking *const *keys, XrtStringBacking *const *values, size_t count, XrtManagedHeader **empty) {
    XRT_PROVEN(xrt_map_string_ops_match(map_ops) && (!count || (keys && values)),
        "a String Map construction names its keys and values");
    size_t capacity = 0;
    XrtManagedStatus status = map_capacity(0, count, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    MapStringConstruction inputs = {keys, values, 0};
    for (; inputs.pinned < count; ++inputs.pinned) {
        XrtStringBacking *key = keys[inputs.pinned], *value = values[inputs.pinned];
        XRT_PROVEN(key && value && xrt_backing_string_matches(&key->managed) &&
            xrt_backing_string_matches(&value->managed), "String Map entries are live Strings");
        if (!xrt_managed_retain(&key->managed)) { status = XRT_MANAGED_REFCOUNT; break; }
        if (!xrt_managed_retain(&value->managed)) {
            xrt_managed_drop(&key->managed);
            status = XRT_MANAGED_REFCOUNT;
            break;
        }
    }
    if (status == XRT_MANAGED_OK) {
        const XrtManagedSlotConstruction construction = {map_string_initialize, map_string_finish, &inputs};
        status = xrt_managed_construct(map_ops,
            sizeof(XrtMapBacking) + capacity * sizeof(XrtMapBackingRow), &construction, empty);
    }
    /* A rejection before entering the receiver ran no allocator callback.
     * Otherwise finish retired every input inside the same Root transaction. */
    map_string_finish(&inputs);
    return status;
}
typedef struct MapArrays {
    const XrtArrayBacking *keys, *values;
    XrtBackingArrayKind kind;
} MapArrays;

static XrtManagedStatus map_scalar_array_insert(XrtMapBacking *map, const XrtStringBacking *key,
    const MapArrays *arrays, size_t index) {
    uint64_t bits = 0;
    XrtManagedStatus status = xrt_array_backing_read_bits(arrays->values, arrays->kind, index, &bits);
    if (status != XRT_MANAGED_OK) return status;
    MapProbe probe;
    status = map_probe(map, key, &probe);
    if (status != XRT_MANAGED_OK) return status;
    int64_t value;
    memcpy(&value, &bits, sizeof(value));
    if (probe.entry_id) map->rows[probe.entry_id - 1].value = value;
    else status = map_append(map, key, value, probe.hash);
    return status;
}

static XrtManagedStatus map_arrays_initialize(XrtManagedHeader *pending, void *context) {
    const MapArrays *arrays = context;
    XrtMapBacking *map = (XrtMapBacking *)pending;
    for (size_t index = 0; index < arrays->keys->length; ++index) {
        const XrtStringBacking *key = NULL;
        XrtManagedStatus status = xrt_array_backing_string_at(arrays->keys, index, &key);
        if (status != XRT_MANAGED_OK) return status;
        if (arrays->kind != XRT_BACKING_ARRAY_STRING) status = map_scalar_array_insert(map, key, arrays, index);
        else {
            const XrtStringBacking *value = NULL;
            status = xrt_array_backing_string_at(arrays->values, index, &value);
            if (status == XRT_MANAGED_OK) status = map_string_insert(map, key, value);
        }
        if (status != XRT_MANAGED_OK) return status;
    }
    return XRT_MANAGED_OK;
}

static void map_arrays_finish(void *context) {
    /* The caller's pins also cover Map ops preparation. */
    (void)context;
}

static XrtManagedStatus map_from_arrays_held(XrtManagedOps *ops, const XrtManagedHeader *keys,
    const XrtManagedHeader *values, XrtBackingArrayKind kind, XrtManagedHeader **empty) {
    XRT_PROVEN(xrt_backing_array_matches(keys, XRT_BACKING_ARRAY_STRING) && xrt_backing_array_matches(values, kind),
        "a Map is built from a String key Array and a value Array of its family");
    MapArrays arrays = {(const XrtArrayBacking *)keys, (const XrtArrayBacking *)values, kind};
    size_t count = arrays.keys->length, capacity = 0;
    XRT_PROVEN(count == arrays.values->length && count <= arrays.keys->capacity && count <= arrays.values->capacity,
        "the decoder pairs every key with one value");
    XrtManagedStatus status = map_capacity(0, count, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    const XrtManagedSlotConstruction construction = {map_arrays_initialize, map_arrays_finish, &arrays};
    return xrt_managed_construct(ops,
        sizeof(XrtMapBacking) + capacity * sizeof(XrtMapBackingRow), &construction, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_map_string_from_arrays_held(XrtManagedOps *ops,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, XrtManagedHeader **empty) {
    XRT_PROVEN(xrt_map_string_ops_match(ops), "a Map construction uses the Ops of its family");
    return map_from_arrays_held(ops, keys, values, XRT_BACKING_ARRAY_STRING, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_map_bool_from_arrays_held(XrtManagedOps *ops,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, XrtManagedHeader **empty) {
    XRT_PROVEN(xrt_map_bool_ops_match(ops), "a Map construction uses the Ops of its family");
    return map_from_arrays_held(ops, keys, values, XRT_BACKING_ARRAY_BOOL, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_map_f64_from_arrays_held(XrtManagedOps *ops,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, XrtManagedHeader **empty) {
    XRT_PROVEN(xrt_map_f64_ops_match(ops), "a Map construction uses the Ops of its family");
    return map_from_arrays_held(ops, keys, values, XRT_BACKING_ARRAY_F64, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_map_string_get(
    const XrtMapBacking *map, const XrtStringBacking *key, bool *found, XrtManagedHeader **empty) {
    XRT_PROVEN(map && xrt_map_string_value_matches(&map->managed) && map_shape(map) &&
        key && xrt_backing_string_matches(&key->managed) && found && empty && !*empty,
        "a String Map read names a whole Map, a String key and a true-empty output");
    const XrtMapBackingRow *match = NULL;
    XrtManagedStatus status = map_find(map, key, NULL, &match);
    bool present = match != NULL;
    if (status == XRT_MANAGED_OK && present) {
        if (!xrt_managed_retain(match->value_owner)) return XRT_MANAGED_REFCOUNT;
        *empty = match->value_owner;
    }
    if (status == XRT_MANAGED_OK) *found = present;
    return status;
}

typedef struct MapStringEdit {
    const XrtStringBacking *key;
    XrtMapBacking *source;
    MapEdit plan;
} MapStringEdit;

static XrtManagedStatus map_string_edit_plan(XrtManagedHeader *owner, void *context) {
    MapStringEdit *edit = context;
    edit->source = (XrtMapBacking *)owner;
    XRT_PROVEN(xrt_map_string_value_matches(owner) && map_shape(edit->source), "a String Map edit names a whole String Map");
    return map_edit_shape(edit->source, XRT_MAP_UPDATE_SET, edit->key, &edit->plan);
}

static XrtManagedStatus map_string_set_copy(MapDestination *destination, XrtManagedOps *ops,
    const MapStringEdit *edit, const XrtStringBacking *value) {
    XrtMapBacking *map = NULL;
    XrtManagedStatus status = map_prepare_ops(destination, ops, edit->plan.capacity, &map);
    if (status != XRT_MANAGED_OK) return status;
    for (size_t ordinal = 0; ordinal < edit->source->length && status == XRT_MANAGED_OK; ++ordinal) {
        size_t entry = map_order_entry(edit->source, ordinal);
        XRT_PROVEN(entry != SIZE_MAX, "every ordinal below the length names a live entry");
        const XrtMapBackingRow *row = &edit->source->rows[entry];
        const XrtStringBacking *stored = entry + 1 == edit->plan.probe.entry_id ? value : row->string_value;
        XRT_PROVEN(xrt_backing_string_matches((const XrtManagedHeader *)stored), "a String Map row holds a String");
        status = map_string_insert(map, row->key, stored);
    }
    if (status == XRT_MANAGED_OK && !edit->plan.probe.entry_id)
        status = map_string_insert(map, edit->key, value);
    return map_finish(destination, status);
}

XR_FUNCDEF XrtManagedStatus xrt_map_string_set_place(XrtPlace place,
    XrtBillingOwner *billing, const XrtStringBacking *key, const XrtStringBacking *value) {
    XRT_PROVEN(billing && xrt_backing_string_matches((const XrtManagedHeader *)key) &&
        xrt_backing_string_matches((const XrtManagedHeader *)value), "a String Map set names its billing, key and value");
    XrtPlaceUpdate held = {0};
    XrtManagedStatus status = xrt_place_update_begin(place, &held);
    if (status != XRT_MANAGED_OK) return status;
    MapStringEdit edit = {.key=key};
    status = map_string_edit_plan(xrt_place_update_owner(&held), &edit);
    if (status == XRT_MANAGED_OK) {
        if (edit.plan.capacity <= edit.source->capacity && xr_signed_rc_unique(&edit.source->managed.references))
            status = map_owned_publish(edit.source, key, (XrtManagedHeader *)&value->managed, edit.plan.probe);
        else {
            XrtManagedHeader *held_key = (XrtManagedHeader *)&key->managed;
            XrtManagedHeader *held_value = (XrtManagedHeader *)&value->managed;
            const bool key_retained = xrt_managed_retain(held_key);
            const bool value_retained = key_retained && xrt_managed_retain(held_value);
            XrtManagedOps *ops = NULL;
            status = value_retained ? xrt_map_string_value_ops(billing, &ops) : XRT_MANAGED_REFCOUNT;
            if (status == XRT_MANAGED_OK) {
                XrtManagedHeader *made = NULL;
                MapDestination destination = {.empty=&made};
                status = map_string_set_copy(&destination, ops, &edit, value);
                if (status == XRT_MANAGED_OK) xrt_place_update_publish(&held, made);
            }
            xrt_managed_ops_drop(ops);
            if (value_retained) xrt_managed_drop(held_value);
            if (key_retained) xrt_managed_drop(held_key);
        }
    }
    xrt_place_update_end(&held);
    return status;
}
#include "xnative_map_json.inc.c"
#include "xnative_map_record.inc.c"
#include "xnative_map_literal.inc.c"
XR_FUNCDEF XrtManagedStatus xrt_map_backing_get(const XrtMapBacking *map,
    const XrtStringBacking *key, int64_t *value, bool *found) {
    XRT_PROVEN(map_scalar_shape(map) && key && value && found, "a read names a whole scalar Map and a key");
    const XrtMapBackingRow *match = NULL;
    if (map->length == 1) {
        /* Publish appends dense entries; removal fills a hole with the last.
         * The sole live key is therefore in row zero, regardless of its bucket. */
        const XrtMapBackingRow *only = map->rows;
        XRT_PROVEN(only->key, "the sole live entry holds its key");
        if (only->hash == xrt_string_backing_hash(key) && map_key_equal(only->key, key))
            match = only;
    } else {
        XrtManagedStatus status = map_find(map, key, NULL, &match);
        if (status != XRT_MANAGED_OK) return status;
    }
    *value = match ? match->value : 0;
    *found = match != NULL;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_bool_get(const XrtMapBacking *map,
    const XrtStringBacking *key, bool *value, bool *found) {
    XRT_PROVEN(xrt_backing_collection_matches((const XrtManagedHeader *)map, XRT_VALUE_MAP_STRING_BOOL) &&
        map_shape(map) && xrt_backing_string_matches((const XrtManagedHeader *)key) && value && found,
        "a read names a whole Bool Map and a key");
    const XrtMapBackingRow *match = NULL;
    XrtManagedStatus status = map_find(map, key, NULL, &match);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(!match || (uint64_t)match->value <= 1, "a Bool Map holds zero or one");
    *value = match && match->value;
    *found = match != NULL;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_f64_get_bits(const XrtMapBacking *map,
    const XrtStringBacking *key, int64_t *value, bool *found) {
    XRT_PROVEN(xrt_backing_collection_matches((const XrtManagedHeader *)map, XRT_VALUE_MAP_STRING_F64) &&
        map_shape(map) && xrt_backing_string_matches((const XrtManagedHeader *)key) && value && found,
        "a read names a whole Float Map and a key");
    const XrtMapBackingRow *match = NULL;
    XrtManagedStatus status = map_find(map, key, NULL, &match);
    if (status != XRT_MANAGED_OK) return status;
    *value = match ? match->value : 0;
    *found = match != NULL;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus map_backing_try_update(XrtMapBacking *map,
    const XrtMapUpdate *update, XrtValueKind kind, bool *applied, bool *removed) {
    XRT_PROVEN(applied && removed, "an update names its outputs");
    *applied = false;
    MapEdit edit;
    XrtManagedStatus status = map_edit(map, update, kind, &edit);
    if (status != XRT_MANAGED_OK) return status;
    if (edit.noop) { *applied = true; *removed = false; return XRT_MANAGED_OK; }
    int32_t references = xr_signed_rc_read(&map->managed.references);
    if ((references != 1 && references != -1) || edit.capacity > map->capacity) return XRT_MANAGED_OK;
    MapDelete deletion = {0};
    if (update->operation == XRT_MAP_UPDATE_REMOVE) {
        status = map_delete_preflight(map, edit.probe.entry_id, edit.probe.bucket, &deletion);
        if (status != XRT_MANAGED_OK) return status;
    }
    XrtStringBacking *owned = NULL;
    if (update->operation == XRT_MAP_UPDATE_SET && !edit.probe.entry_id) {
        owned = (XrtStringBacking *)update->key;
        if (!xrt_managed_retain(&owned->managed)) return XRT_MANAGED_REFCOUNT;
    }
    if (!xr_signed_rc_unique(&map->managed.references)) {
        if (owned) xrt_managed_drop(&owned->managed);
        return XRT_MANAGED_OK;
    }
    if (update->operation == XRT_MAP_UPDATE_SET) {
        if (edit.probe.entry_id) map->rows[edit.probe.entry_id - 1].value = update->value;
        else {
            map->rows[map->length].value = update->value;
            map_publish(map, owned, edit.probe.hash, edit.probe.bucket);
        }
    } else if (update->operation == XRT_MAP_UPDATE_REMOVE) {
        owned = map_delete_publish(map, edit.probe.entry_id, edit.probe.bucket, deletion, NULL);
    } else map_clear_publish(map, false);
    *applied = true; *removed = update->operation == XRT_MAP_UPDATE_REMOVE;
    if (owned && update->operation == XRT_MAP_UPDATE_REMOVE) xrt_managed_drop(&owned->managed);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_backing_try_update(XrtMapBacking *map,
    const XrtMapUpdate *update, bool *applied, bool *removed) {
    return map_backing_try_update(map, update, XRT_VALUE_MAP_STRING_I64, applied, removed);
}
typedef struct MapBindingUpdate {
    const XrtMapUpdate *update;
    XrtMapBacking *source;
    XrtValueKind kind;
    bool applied, removed;
} MapBindingUpdate;
static XrtManagedStatus map_binding_try(XrtManagedHeader *value, void *context) {
    MapBindingUpdate *binding = context;
    binding->source = (XrtMapBacking *)value;
    return map_backing_try_update(binding->source, binding->update, binding->kind,
        &binding->applied, &binding->removed);
}
XR_FUNCDEF XrtManagedStatus xrt_map_try_update_local(XrtManagedFrame *frame,
    size_t binding, const XrtMapUpdate *update, bool *applied, bool *removed) {
    XRT_PROVEN(update && applied && removed, "a local update names its edit and outputs");
    *applied = false;
    MapBindingUpdate edit = {.update=update, .kind=XRT_VALUE_MAP_STRING_I64};
    XrtManagedStatus status = xrt_managed_slot_edit_local(frame, binding, map_binding_try, &edit);
    if (status == XRT_MANAGED_OK && edit.applied) {
        *removed = edit.removed;
        *applied = true;
    }
    return status;
}

/* Scalar Maps of every kind share one row layout; each family names its own
 * ops so the copy keeps its exact Map type. */
XR_UNUSED static bool map_update_ops_match(XrtManagedOps *ops, XrtValueKind kind) {
    return kind == XRT_VALUE_MAP_STRING_BOOL ? xrt_map_bool_ops_match(ops) :
        kind == XRT_VALUE_MAP_STRING_F64 ? xrt_map_f64_ops_match(ops) :
        kind == XRT_VALUE_MAP_STRING_I64 && xrt_map_scalar_ops_match(ops);
}
static XrtManagedStatus map_update_create(MapDestination *destination, XrtManagedOps *ops,
    const XrtMapBacking *source, const XrtMapUpdate *update, XrtValueKind kind, bool *removed) {
    XRT_PROVEN(removed && map_update_ops_match(ops, kind), "a scalar Map replacement names its family and output");
    MapEdit edit;
    XrtManagedStatus status = map_edit(source, update, kind, &edit);
    if (status != XRT_MANAGED_OK) return status;
    XrtMapBacking *map = NULL;
    status = map_prepare_ops(destination, ops, edit.capacity, &map);
    if (status != XRT_MANAGED_OK) return status;
    if (update->operation != XRT_MAP_UPDATE_CLEAR) {
        for (size_t ordinal = 0; ordinal < source->length; ++ordinal) {
            size_t entry = map_order_entry(source, ordinal);
            XRT_PROVEN(entry != SIZE_MAX, "every ordinal below the length names a live entry");
            bool matched = entry + 1 == edit.probe.entry_id;
            if (update->operation == XRT_MAP_UPDATE_REMOVE && matched) continue;
            int64_t value = update->operation == XRT_MAP_UPDATE_SET && matched ?
                update->value : source->rows[entry].value;
            status = map_append(map, source->rows[entry].key, value, source->rows[entry].hash);
            if (status != XRT_MANAGED_OK) break;
        }
        if (status == XRT_MANAGED_OK && update->operation == XRT_MAP_UPDATE_SET && !edit.probe.entry_id)
            status = map_append(map, update->key, update->value, edit.probe.hash);
    }
    bool did_remove = update->operation == XRT_MAP_UPDATE_REMOVE && edit.probe.entry_id;
    status = map_finish(destination, status);
    if (status == XRT_MANAGED_OK) *removed = did_remove;
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_map_backing_update_create(
    const XrtBackingTypes *types, const XrtMapBacking *source, const XrtMapUpdate *update, bool *removed, XrtManagedHeader **empty) {
    XRT_PROVEN(types, "a scalar Map replacement names its families");
    MapDestination destination = {.types=types, .empty=empty};
    return map_update_create(&destination, types->map, source, update, XRT_VALUE_MAP_STRING_I64, removed);
}
XR_FUNCDEF XrtManagedStatus xrt_map_update_place(XrtPlace binding,
    const XrtBackingTypes *types, const XrtMapUpdate *update, bool *removed) {
    XRT_PROVEN(types && xrt_map_scalar_ops_match(types->map) && update && removed,
        "a place update names the scalar Map family and its outputs");
    XrtPlaceUpdate place = {0};
    XrtManagedStatus status = xrt_place_update_begin(binding, &place);
    if (status != XRT_MANAGED_OK) return status;
    MapBindingUpdate edit = {.update=update, .kind=XRT_VALUE_MAP_STRING_I64};
    status = map_binding_try(xrt_place_update_owner(&place), &edit);
    if (status == XRT_MANAGED_OK && !edit.applied) {
        XrtManagedHeader *made = NULL;
        MapDestination destination = {.types=types, .empty=&made};
        status = map_update_create(&destination, types->map, edit.source, update, XRT_VALUE_MAP_STRING_I64, &edit.removed);
        if (status == XRT_MANAGED_OK) xrt_place_update_publish(&place, made);
    }
    xrt_place_update_end(&place);
    if (status == XRT_MANAGED_OK) *removed = edit.removed;
    return status;
}

static XrtManagedStatus map_set_place(XrtPlace place, XrtBillingOwner *billing,
    const XrtStringBacking *key, int64_t value, XrtValueKind kind) {
    XRT_PROVEN(billing && place.nulls == XRT_PLACE_NONNULL, "a Map set names its billing and a non-null place");
    const XrtMapUpdate update = {XRT_MAP_UPDATE_SET, key, value};
    MapBindingUpdate edit = {.update=&update, .kind=kind};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (!place.external) status = xrt_managed_slot_edit_local(place.frame, place.slot, map_binding_try, &edit);
    if (status != XRT_MANAGED_OK || edit.applied) return status;

    XrtPlaceUpdate held = {0};
    status = xrt_place_update_begin(place, &held);
    if (status != XRT_MANAGED_OK) return status;
    status = map_binding_try(xrt_place_update_owner(&held), &edit);
    XrtManagedOps *ops = NULL;
    if (status == XRT_MANAGED_OK && !edit.applied) {
        status = kind == XRT_VALUE_MAP_STRING_BOOL ? xrt_map_bool_value_ops(billing, &ops) :
            xrt_map_f64_value_ops(billing, &ops);
        XrtManagedHeader *made = NULL;
        MapDestination destination = {.empty=&made};
        if (status == XRT_MANAGED_OK)
            status = map_update_create(&destination, ops, edit.source, &update, kind, &edit.removed);
        if (status == XRT_MANAGED_OK) xrt_place_update_publish(&held, made);
    }
    xrt_managed_ops_drop(ops);
    xrt_place_update_end(&held);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_map_bool_set_place(XrtPlace place,
    XrtBillingOwner *billing, const XrtStringBacking *key, bool value) {
    return map_set_place(place, billing, key, value, XRT_VALUE_MAP_STRING_BOOL);
}
XR_FUNCDEF XrtManagedStatus xrt_map_f64_set_bits_place(XrtPlace place,
    XrtBillingOwner *billing, const XrtStringBacking *key, int64_t bits) {
    return map_set_place(place, billing, key, bits, XRT_VALUE_MAP_STRING_F64);
}

#include "xnative_map_json_update.inc.c"
