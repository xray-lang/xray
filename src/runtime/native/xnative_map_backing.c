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
typedef struct MapDestination {
    XrtManagedFrame *frame;
    size_t slot;
    const XrtBackingTypes *types;
    const XrtManagedSlotReservation *reservation;
} MapDestination;

static bool map_shape(const XrtMapBacking *map) {
    return map && ((!map->capacity && !map->length && !map->order_count) ||
        (map->capacity >= 8 && !(map->capacity & (map->capacity - 1)) &&
         map->length <= map->capacity / 2 && map->length <= map->order_count && map->order_count <= map->capacity));
}
static bool map_scalar_shape(const XrtMapBacking *map) {
    return xrt_backing_collection_matches((const XrtManagedHeader *)map, XRT_VALUE_MAP_STRING_I64) && map_shape(map);
}
static XrtManagedStatus map_snapshot_fill(XrtArrayBacking *array, const XrtMapBacking *map,
    XrtBackingArrayKind kind, bool keys) {
    size_t count = 0;
    for (size_t i = 0; i < map->order_count; ++i) {
        size_t ordinal = map->rows[i].order;
        if (!ordinal) continue;
        if (ordinal > map->length || count == array->capacity) return XRT_MANAGED_ARGUMENT;
        const XrtMapBackingRow *entry = &map->rows[ordinal - 1];
        if (!entry->key || entry->entry_order != i) return XRT_MANAGED_ARGUMENT;
        if (kind == XRT_BACKING_ARRAY_STRING) {
            XrtStringBacking *string = keys ? entry->key : entry->string_value;
            if (!string) return XRT_MANAGED_ARGUMENT;
            XrtManagedHeader *owner = &string->managed;
            if (!xrt_managed_retain(owner)) return XRT_MANAGED_REFCOUNT;
            memcpy(array->elements + count * sizeof(owner), &owner, sizeof(owner));
        } else if (kind == XRT_BACKING_ARRAY_BOOL) {
            if ((uint64_t)entry->value > 1) return XRT_MANAGED_ARGUMENT;
            array->elements[count] = (uint8_t)entry->value;
        } else memcpy(array->elements + count * sizeof(entry->value), &entry->value, sizeof(entry->value));
        array->length = ++count;
    }
    if (count != array->capacity) return XRT_MANAGED_ARGUMENT;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_backing_snapshot_held(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const XrtMapBacking *map, bool keys) {
    const XrtManagedHeader *owner = (const XrtManagedHeader *)map;
    bool integer = xrt_backing_collection_matches(owner, XRT_VALUE_MAP_STRING_I64);
    bool boolean = !integer && xrt_backing_collection_matches(owner, XRT_VALUE_MAP_STRING_BOOL);
    bool floating = !integer && !boolean && xrt_backing_collection_matches(owner, XRT_VALUE_MAP_STRING_F64);
    bool strings = xrt_map_string_value_matches(owner);
    XrtBackingArrayKind kind = keys || strings ? XRT_BACKING_ARRAY_STRING : boolean ? XRT_BACKING_ARRAY_BOOL :
        floating ? XRT_BACKING_ARRAY_F64 : XRT_BACKING_ARRAY_I64;
    if (!types || !types->arrays[kind] ||
        !(integer || boolean || floating || strings ||
          (keys && (xrt_map_json_value_plan(owner) || xrt_map_record_value_plan(owner)))) ||
        !map_shape(map))
        return XRT_MANAGED_ARGUMENT;
    size_t stride = xrt_backing_array_stride(kind);
    if (map->length > (SIZE_MAX - sizeof(XrtArrayBacking)) / stride) return XRT_MANAGED_OVERFLOW;
    XrtManagedHeader *pending = NULL;
    size_t bytes = sizeof(XrtArrayBacking) + map->length * stride;
    XrtManagedStatus status = xrt_managed_slot_prepare(frame, slot, types->arrays[kind], bytes, &pending);
    if (status == XRT_MANAGED_OK) {
        status = map_snapshot_fill((XrtArrayBacking *)pending, map, kind, keys);
        if (status == XRT_MANAGED_OK) status = xrt_managed_slot_commit(frame, slot);
        if (status != XRT_MANAGED_OK)
            XR_CHECK(xrt_managed_slot_abort(frame, slot) == XRT_MANAGED_OK,
                "a failed Map snapshot retires every retained string owner");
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
    if (!key) return XRT_MANAGED_ARGUMENT;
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
            if (index > map->length) return XRT_MANAGED_ARGUMENT;
            const XrtMapBackingRow *entry = &map->rows[index - 1];
            if (!entry->key) return XRT_MANAGED_ARGUMENT;
            if (entry->hash == hash && map_key_equal(entry->key, key)) {
                found = index;
                match = entry;
                break;
            }
        }
        if (!remaining) return XRT_MANAGED_ARGUMENT;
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

XR_FUNCDEF XrtManagedStatus xrt_map_backing_display_held(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const XrtMapBacking *map) {
    if (!map_scalar_shape(map)) return XRT_MANAGED_ARGUMENT;
    if (map->length > INT64_MAX) return XRT_MANAGED_OVERFLOW;
    XrValueFormatReader reader = {map, map_format_read, map_format_child};
    return xrt_string_backing_format_create(frame, slot, types, reader, (XrValueFormatNode){map, MAP_FORMAT_ROOT});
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
    size_t mask = map->capacity - 1, bucket = (size_t)hash & mask;
    for (size_t n = 0; n < map->capacity; ++n, bucket = (bucket + 1) & mask) {
        if (map->rows[bucket].bucket) continue;
        XrtStringBacking *owned = (XrtStringBacking *)key;
        if (!owned) return XRT_MANAGED_ARGUMENT;
        if (!xrt_managed_retain(&owned->managed)) return XRT_MANAGED_REFCOUNT;
        map->rows[map->length].value = value;
        map_publish(map, owned, hash, bucket);
        return XRT_MANAGED_OK;
    }
    return XRT_MANAGED_ARGUMENT;
}
static XrtManagedStatus map_prepare_ops(const MapDestination *destination, XrtManagedOps *ops,
    size_t capacity, XrtMapBacking **output) {
    XrtManagedHeader *payload = NULL;
    size_t bytes = sizeof(XrtMapBacking) + capacity * sizeof(XrtMapBackingRow);
    XrtManagedStatus status = destination->reservation ?
        xrt_managed_slot_reserved_prepare(destination->reservation, ops, bytes, &payload) :
        xrt_managed_slot_prepare(destination->frame, destination->slot, ops, bytes, &payload);
    if (status == XRT_MANAGED_OK) *output = (XrtMapBacking *)payload;
    return status;
}
static XrtManagedStatus map_prepare(const MapDestination *destination, size_t capacity, XrtMapBacking **output) {
    const XrtBackingTypes *types = destination->types;
    if (!types || !xrt_map_scalar_ops_match(types->map)) return XRT_MANAGED_ARGUMENT;
    return map_prepare_ops(destination,types->map,capacity,output);
}
static XrtManagedStatus map_finish(const MapDestination *destination, XrtManagedStatus status) {
    const XrtManagedSlotReservation *reservation = destination->reservation;
    if (status == XRT_MANAGED_OK) status = reservation ? xrt_managed_slot_reserved_commit(reservation) :
        xrt_managed_slot_commit(destination->frame, destination->slot);
    if (status != XRT_MANAGED_OK) {
        XrtManagedStatus cleanup = reservation ? xrt_managed_slot_reserved_abort(reservation) :
            xrt_managed_slot_abort(destination->frame, destination->slot);
        XR_CHECK(cleanup == XRT_MANAGED_OK, "only this call's prepared Map is aborted");
    }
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
    if (operation != XRT_MAP_UPDATE_SET && operation != XRT_MAP_UPDATE_REMOVE)
        return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = map_find(map, key, &edit->probe, NULL);
    if (status != XRT_MANAGED_OK) return status;
    edit->noop = operation == XRT_MAP_UPDATE_REMOVE && !edit->probe.entry_id;
    if (operation == XRT_MAP_UPDATE_SET)
        return map_capacity(map->capacity, map->length + !edit->probe.entry_id, &edit->capacity);
    edit->capacity = map->capacity;
    return XRT_MANAGED_OK;
}
static XR_AINLINE XrtManagedStatus map_edit(const XrtMapBacking *map, const XrtMapUpdate *update,
    XrtValueKind kind, MapEdit *edit) {
    if (!update) return XRT_MANAGED_ARGUMENT;
    if (kind == XRT_VALUE_MAP_STRING_I64) {
        if (!map_scalar_shape(map)) return XRT_MANAGED_ARGUMENT;
    } else if ((kind != XRT_VALUE_MAP_STRING_BOOL && kind != XRT_VALUE_MAP_STRING_F64) ||
        update->operation != XRT_MAP_UPDATE_SET ||
        (kind == XRT_VALUE_MAP_STRING_BOOL && (uint64_t)update->value > 1) ||
        !xrt_backing_string_matches((const XrtManagedHeader *)update->key) ||
        !xrt_backing_collection_matches((const XrtManagedHeader *)map, kind) || !map_shape(map))
        return XRT_MANAGED_ARGUMENT;
    return map_edit_shape(map,update->operation,update->key,edit);
}
static XrtManagedStatus map_delete_preflight(const XrtMapBacking *map,
    size_t entry_id, size_t hit_bucket, MapDelete *output) {
    MapDelete plan = {0};
    size_t last = map->length - 1, mask = map->capacity - 1;
    size_t entry = entry_id - 1;
    size_t position = map->rows[entry].entry_order;
    if (position >= map->order_count || map->rows[position].order != entry_id) return XRT_MANAGED_ARGUMENT;
    for (size_t p = position; p < map->capacity; p |= p + 1)
        if (!map->rows[p].rank || map->rows[p].rank > map->length) return XRT_MANAGED_ARGUMENT;
    if (entry != last) {
        size_t bucket = (size_t)map->rows[last].hash & mask;
        bool found = false;
        for (size_t n = 0; n < map->capacity; ++n, bucket = (bucket + 1) & mask) {
            size_t candidate = map->rows[bucket].bucket;
            if (!candidate || candidate > map->length) return XRT_MANAGED_ARGUMENT;
            if (candidate == last + 1) { plan.last_bucket = bucket; found = true; break; }
        }
        if (!found) return XRT_MANAGED_ARGUMENT;
    }
    size_t bucket = (hit_bucket + 1) & mask;
    for (size_t n = 0; n < map->capacity; ++n, bucket = (bucket + 1) & mask) {
        if (!map->rows[bucket].bucket) { plan.end = bucket; *output = plan; return XRT_MANAGED_OK; }
        if (map->rows[bucket].bucket > map->length) return XRT_MANAGED_ARGUMENT;
    }
    return XRT_MANAGED_ARGUMENT;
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
XR_FUNCDEF XrtManagedStatus xrt_map_backing_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, XrtStringBacking *const *keys, const int64_t *values, size_t count) {
    if (!types || (count && (!keys || !values)))
        return XRT_MANAGED_ARGUMENT;
    size_t capacity = 0;
    XrtManagedStatus status = map_capacity(0, count, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    for (size_t i = 0; i < count; ++i) if (!keys[i]) return XRT_MANAGED_ARGUMENT;
    XrtMapBacking *map = NULL;
    MapDestination destination = {frame, slot, types, NULL};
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
XR_FUNCDEF XrtManagedStatus xrt_map_string_create(XrtManagedFrame *frame, size_t slot,
    XrtManagedOps *map_ops, XrtStringBacking *const *keys, XrtStringBacking *const *values, size_t count) {
    if (!xrt_map_string_ops_match(map_ops) || (count && (!keys || !values))) return XRT_MANAGED_ARGUMENT;
    size_t capacity = 0;
    XrtManagedStatus status = map_capacity(0, count, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    MapStringConstruction inputs = {keys, values, 0};
    for (; inputs.pinned < count; ++inputs.pinned) {
        XrtStringBacking *key = keys[inputs.pinned], *value = values[inputs.pinned];
        if (!key || !value || !xrt_backing_string_matches(&key->managed) ||
            !xrt_backing_string_matches(&value->managed)) { status = XRT_MANAGED_ARGUMENT; break; }
        if (!xrt_managed_retain(&key->managed)) { status = XRT_MANAGED_REFCOUNT; break; }
        if (!xrt_managed_retain(&value->managed)) {
            xrt_managed_drop(&key->managed);
            status = XRT_MANAGED_REFCOUNT;
            break;
        }
    }
    if (status == XRT_MANAGED_OK) {
        const XrtManagedSlotConstruction construction = {map_string_initialize, map_string_finish, &inputs};
        status = xrt_managed_slot_construct(frame, slot, map_ops,
            sizeof(XrtMapBacking) + capacity * sizeof(XrtMapBackingRow), &construction);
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

static XrtManagedStatus map_from_arrays_held(XrtManagedFrame *frame, size_t slot,
    XrtManagedOps *ops, const XrtManagedHeader *keys, const XrtManagedHeader *values, XrtBackingArrayKind kind) {
    if (!xrt_backing_array_matches(keys, XRT_BACKING_ARRAY_STRING) || !xrt_backing_array_matches(values, kind))
        return XRT_MANAGED_ARGUMENT;
    MapArrays arrays = {(const XrtArrayBacking *)keys, (const XrtArrayBacking *)values, kind};
    size_t count = arrays.keys->length, capacity = 0;
    if (count != arrays.values->length || count > arrays.keys->capacity || count > arrays.values->capacity)
        return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = map_capacity(0, count, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    const XrtManagedSlotConstruction construction = {map_arrays_initialize, map_arrays_finish, &arrays};
    return xrt_managed_slot_construct(frame, slot, ops,
        sizeof(XrtMapBacking) + capacity * sizeof(XrtMapBackingRow), &construction);
}

XR_FUNCDEF XrtManagedStatus xrt_map_string_from_arrays_held(XrtManagedFrame *frame, size_t slot,
    XrtManagedOps *ops, const XrtManagedHeader *keys, const XrtManagedHeader *values) {
    if (!xrt_map_string_ops_match(ops)) return XRT_MANAGED_ARGUMENT;
    return map_from_arrays_held(frame, slot, ops, keys, values, XRT_BACKING_ARRAY_STRING);
}

XR_FUNCDEF XrtManagedStatus xrt_map_bool_from_arrays_held(XrtManagedFrame *frame, size_t slot,
    XrtManagedOps *ops, const XrtManagedHeader *keys, const XrtManagedHeader *values) {
    if (!xrt_map_bool_ops_match(ops)) return XRT_MANAGED_ARGUMENT;
    return map_from_arrays_held(frame, slot, ops, keys, values, XRT_BACKING_ARRAY_BOOL);
}

XR_FUNCDEF XrtManagedStatus xrt_map_f64_from_arrays_held(XrtManagedFrame *frame, size_t slot,
    XrtManagedOps *ops, const XrtManagedHeader *keys, const XrtManagedHeader *values) {
    if (!xrt_map_f64_ops_match(ops)) return XRT_MANAGED_ARGUMENT;
    return map_from_arrays_held(frame, slot, ops, keys, values, XRT_BACKING_ARRAY_F64);
}

XR_FUNCDEF XrtManagedStatus xrt_map_string_get(XrtManagedFrame *frame, size_t slot,
    const XrtMapBacking *map, const XrtStringBacking *key, bool *found) {
    if (!map || !xrt_map_string_value_matches(&map->managed) || !map_shape(map) ||
        !key || !xrt_backing_string_matches(&key->managed) || !found) return XRT_MANAGED_ARGUMENT;
    const XrtMapBackingRow *match = NULL;
    XrtManagedStatus status = map_find(map, key, NULL, &match);
    bool present = match != NULL;
    if (status == XRT_MANAGED_OK && present)
        status = xrt_backing_slot_copy(frame, slot, match->value_owner);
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
    if (!xrt_map_string_value_matches(owner) || !map_shape(edit->source)) return XRT_MANAGED_ARGUMENT;
    return map_edit_shape(edit->source, XRT_MAP_UPDATE_SET, edit->key, &edit->plan);
}

static XrtManagedStatus map_string_set_copy(const MapDestination *destination, XrtManagedOps *ops,
    const MapStringEdit *edit, const XrtStringBacking *value) {
    XrtMapBacking *map = NULL;
    XrtManagedStatus status = map_prepare_ops(destination, ops, edit->plan.capacity, &map);
    if (status != XRT_MANAGED_OK) return status;
    for (size_t ordinal = 0; ordinal < edit->source->length && status == XRT_MANAGED_OK; ++ordinal) {
        size_t entry = map_order_entry(edit->source, ordinal);
        if (entry == SIZE_MAX) { status = XRT_MANAGED_ARGUMENT; break; }
        const XrtMapBackingRow *row = &edit->source->rows[entry];
        const XrtStringBacking *stored = entry + 1 == edit->plan.probe.entry_id ? value : row->string_value;
        if (!xrt_backing_string_matches((const XrtManagedHeader *)stored)) {
            status = XRT_MANAGED_ARGUMENT;
            break;
        }
        status = map_string_insert(map, row->key, stored);
    }
    if (status == XRT_MANAGED_OK && !edit->plan.probe.entry_id)
        status = map_string_insert(map, edit->key, value);
    return map_finish(destination, status);
}

XR_FUNCDEF XrtManagedStatus xrt_map_string_set_place(XrtPlace place, XrtManagedFrame *frame, size_t workspace,
    XrtBillingOwner *billing, const XrtStringBacking *key, const XrtStringBacking *value) {
    if (!billing || !xrt_backing_string_matches((const XrtManagedHeader *)key) ||
        !xrt_backing_string_matches((const XrtManagedHeader *)value)) return XRT_MANAGED_ARGUMENT;
    XrtPlaceReplacement replacement = {0};
    XrtManagedStatus status = xrt_place_replacement_begin(place, frame, workspace, &replacement);
    if (status != XRT_MANAGED_OK) return status;
    MapStringEdit edit = {.key=key};
    status = xrt_managed_slot_reserved_apply(&replacement, map_string_edit_plan, &edit);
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
                const MapDestination destination = {frame, workspace, NULL, &replacement};
                status = map_string_set_copy(&destination, ops, &edit, value);
                if (status == XRT_MANAGED_OK) status = xrt_place_replacement_publish(&replacement);
            }
            xrt_managed_ops_drop(ops);
            if (value_retained) xrt_managed_drop(held_value);
            if (key_retained) xrt_managed_drop(held_key);
        }
    }
    XR_CHECK(xrt_place_replacement_end(&replacement) == XRT_MANAGED_OK,
        "a String Map set releases its actual binding after cleanup");
    return status;
}
#include "xnative_map_json.inc.c"
#include "xnative_map_record.inc.c"
#include "xnative_map_literal.inc.c"
XR_FUNCDEF XrtManagedStatus xrt_map_backing_get(const XrtMapBacking *map,
    const XrtStringBacking *key, int64_t *value, bool *found) {
    if (!map_scalar_shape(map) || !key || !value || !found) return XRT_MANAGED_ARGUMENT;
    const XrtMapBackingRow *match = NULL;
    if (map->length == 1) {
        /* Publish appends dense entries; removal fills a hole with the last.
         * The sole live key is therefore in row zero, regardless of its bucket. */
        const XrtMapBackingRow *only = map->rows;
        if (!only->key) return XRT_MANAGED_ARGUMENT;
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
    if (!xrt_backing_collection_matches((const XrtManagedHeader *)map, XRT_VALUE_MAP_STRING_BOOL) ||
        !map_shape(map) || !xrt_backing_string_matches((const XrtManagedHeader *)key) || !value || !found)
        return XRT_MANAGED_ARGUMENT;
    const XrtMapBackingRow *match = NULL;
    XrtManagedStatus status = map_find(map, key, NULL, &match);
    if (status != XRT_MANAGED_OK) return status;
    if (match && (uint64_t)match->value > 1) return XRT_MANAGED_ARGUMENT;
    *value = match && match->value;
    *found = match != NULL;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_f64_get_bits(const XrtMapBacking *map,
    const XrtStringBacking *key, int64_t *value, bool *found) {
    if (!xrt_backing_collection_matches((const XrtManagedHeader *)map, XRT_VALUE_MAP_STRING_F64) ||
        !map_shape(map) || !xrt_backing_string_matches((const XrtManagedHeader *)key) || !value || !found)
        return XRT_MANAGED_ARGUMENT;
    const XrtMapBackingRow *match = NULL;
    XrtManagedStatus status = map_find(map, key, NULL, &match);
    if (status != XRT_MANAGED_OK) return status;
    *value = match ? match->value : 0;
    *found = match != NULL;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus map_backing_try_update(XrtMapBacking *map,
    const XrtMapUpdate *update, XrtValueKind kind, bool *applied, bool *removed) {
    if (!applied || !removed) return XRT_MANAGED_ARGUMENT;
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
    size_t binding, size_t workspace, const XrtMapUpdate *update, bool *applied, bool *removed) {
    if (!update || !applied || !removed) return XRT_MANAGED_ARGUMENT;
    *applied = false;
    MapBindingUpdate edit = {.update=update, .kind=XRT_VALUE_MAP_STRING_I64};
    XrtManagedStatus status = xrt_managed_slot_edit_local(frame, binding, workspace, map_binding_try, &edit);
    if (status == XRT_MANAGED_OK && edit.applied) {
        *removed = edit.removed;
        *applied = true;
    }
    return status;
}

static XrtManagedStatus map_update_create(const MapDestination *destination, XrtManagedOps *ops,
    const XrtMapBacking *source, const XrtMapUpdate *update, XrtValueKind kind, bool *removed) {
    bool matches = kind == XRT_VALUE_MAP_STRING_BOOL ? xrt_map_bool_ops_match(ops) :
        kind == XRT_VALUE_MAP_STRING_F64 ? xrt_map_f64_ops_match(ops) :
        kind == XRT_VALUE_MAP_STRING_I64 && xrt_map_scalar_ops_match(ops);
    if (!removed || !matches) return XRT_MANAGED_ARGUMENT;
    MapEdit edit;
    XrtManagedStatus status = map_edit(source, update, kind, &edit);
    if (status != XRT_MANAGED_OK) return status;
    XrtMapBacking *map = NULL;
    status = map_prepare_ops(destination, ops, edit.capacity, &map);
    if (status != XRT_MANAGED_OK) return status;
    if (update->operation != XRT_MAP_UPDATE_CLEAR) {
        for (size_t ordinal = 0; ordinal < source->length; ++ordinal) {
            size_t entry = map_order_entry(source, ordinal);
            if (entry == SIZE_MAX) { status = XRT_MANAGED_ARGUMENT; break; }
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
XR_FUNCDEF XrtManagedStatus xrt_map_backing_update_create(XrtManagedFrame *frame, size_t slot,
    const XrtBackingTypes *types, const XrtMapBacking *source, const XrtMapUpdate *update, bool *removed) {
    MapDestination destination = {frame, slot, types, NULL};
    return map_update_create(&destination, types ? types->map : NULL, source, update, XRT_VALUE_MAP_STRING_I64, removed);
}
XR_FUNCDEF XrtManagedStatus xrt_map_update_place(XrtPlace binding, XrtManagedFrame *frame, size_t workspace,
    const XrtBackingTypes *types, const XrtMapUpdate *update, bool *removed) {
    if (!types || !xrt_map_scalar_ops_match(types->map) || !update || !removed)
        return XRT_MANAGED_ARGUMENT;
    XrtPlaceReplacement replacement = {0};
    XrtManagedStatus status = xrt_place_replacement_begin(binding, frame, workspace, &replacement);
    if (status != XRT_MANAGED_OK) return status;
    MapBindingUpdate edit = {.update=update, .kind=XRT_VALUE_MAP_STRING_I64};
    status = xrt_managed_slot_reserved_apply(&replacement, map_binding_try, &edit);
    if (status == XRT_MANAGED_OK && !edit.applied) {
        MapDestination destination = {frame, workspace, types, &replacement};
        status = map_update_create(&destination, types->map, edit.source, update, XRT_VALUE_MAP_STRING_I64, &edit.removed);
        if (status == XRT_MANAGED_OK) status = xrt_place_replacement_publish(&replacement);
    }
    XR_CHECK(xrt_place_replacement_end(&replacement) == XRT_MANAGED_OK,
        "every registered Map update releases its actual domains after cleanup");
    if (status == XRT_MANAGED_OK) *removed = edit.removed;
    return status;
}

static XrtManagedStatus map_set_local(XrtManagedFrame *frame, size_t binding, size_t workspace,
    XrtBillingOwner *billing, const XrtStringBacking *key, int64_t value, XrtValueKind kind) {
    if (!billing) return XRT_MANAGED_ARGUMENT;
    const XrtMapUpdate update = {XRT_MAP_UPDATE_SET, key, value};
    MapBindingUpdate edit = {.update=&update, .kind=kind};
    XrtManagedStatus status = xrt_managed_slot_edit_local(frame, binding, workspace, map_binding_try, &edit);
    if (status != XRT_MANAGED_OK || edit.applied) return status;

    const XrtPlace place = {.frame=frame, .slot=binding, .nulls=XRT_PLACE_NONNULL};
    XrtPlaceReplacement replacement = {0};
    status = xrt_place_replacement_begin(place, frame, workspace, &replacement);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_managed_slot_reserved_apply(&replacement, map_binding_try, &edit);
    XrtManagedOps *ops = NULL;
    if (status == XRT_MANAGED_OK && !edit.applied) {
        status = kind == XRT_VALUE_MAP_STRING_BOOL ? xrt_map_bool_value_ops(billing, &ops) :
            xrt_map_f64_value_ops(billing, &ops);
        const MapDestination destination = {frame, workspace, NULL, &replacement};
        if (status == XRT_MANAGED_OK)
            status = map_update_create(&destination, ops, edit.source, &update, kind, &edit.removed);
        if (status == XRT_MANAGED_OK) status = xrt_place_replacement_publish(&replacement);
    }
    xrt_managed_ops_drop(ops);
    XR_CHECK(xrt_place_replacement_end(&replacement) == XRT_MANAGED_OK,
        "every scalar Map set releases its actual domain after cleanup");
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_map_bool_set_local(XrtManagedFrame *frame, size_t binding, size_t workspace,
    XrtBillingOwner *billing, const XrtStringBacking *key, bool value) {
    return map_set_local(frame, binding, workspace, billing, key, value, XRT_VALUE_MAP_STRING_BOOL);
}
XR_FUNCDEF XrtManagedStatus xrt_map_f64_set_bits_local(XrtManagedFrame *frame, size_t binding, size_t workspace,
    XrtBillingOwner *billing, const XrtStringBacking *key, int64_t bits) {
    return map_set_local(frame, binding, workspace, billing, key, bits, XRT_VALUE_MAP_STRING_F64);
}

#include "xnative_map_json_update.inc.c"
