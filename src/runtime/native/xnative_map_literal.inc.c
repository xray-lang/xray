/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Literal provenance is temporary scalar construction data, not Map ownership. */
#include "shared/xr_utf8_core.h"

XR_UNUSED static bool map_literal_key(const XrtStringBacking *key) {
    return xrt_backing_string_matches((const XrtManagedHeader *)key);
}
typedef struct MapLiteralInputs {
    const XrtMapLiteralInput *scalar;
    const XrtMapStringLiteralInput *strings;
    const XrtMapRecordValueInput *record_values;
    const XrtMapJsonLiteralInput *json;
    const XrtMapJsonValueInput *json_values;
    XrtManagedOps *json_box_ops;
    XrtManagedOps *record_boxes;
    const XrtValuePlan *json_plan;
    const XrtValuePlan *record_plan;
    XrtValueKind scalar_kind;
    bool uses_strings, json_raw;
} MapLiteralInputs;

static bool map_literal_owns_value(MapLiteralInputs inputs) {
    return inputs.uses_strings || inputs.json_plan || inputs.record_plan;
}
XR_UNUSED static bool map_literal_value_matches(MapLiteralInputs inputs, const XrtManagedHeader *owner) {
    if (inputs.json_plan) return map_json_box_matches(owner, inputs.json_plan);
    if (inputs.record_plan) return map_record_box_matches(owner, inputs.record_plan);
    return xrt_backing_string_matches(owner);
}
XR_UNUSED static bool map_literal_spread(const XrtMapBacking *map, MapLiteralInputs inputs) {
    const XrtManagedHeader *owner = (const XrtManagedHeader *)map;
    if (inputs.json_raw && !inputs.json_plan) {
        inputs.json_plan = xrt_map_json_value_plan(owner);
        if (!inputs.json_plan) return false;
    }
    bool matches = inputs.record_plan ? xrt_map_record_value_plan(owner) == inputs.record_plan :
        inputs.json_plan ? xrt_map_json_value_matches(owner, inputs.json_plan) :
        inputs.uses_strings ? xrt_map_string_value_matches(owner) :
        xrt_backing_collection_matches(owner, inputs.scalar_kind);
    if (!matches || !map_shape(map) || map->capacity > (SIZE_MAX - sizeof(*map)) / sizeof(XrtMapBackingRow))
        return false;
    for (size_t ordinal = 0; ordinal < map->length; ++ordinal) {
        size_t entry = map_order_entry(map, ordinal);
        if (entry == SIZE_MAX || !map_literal_key(map->rows[entry].key) ||
            (inputs.scalar_kind == XRT_VALUE_MAP_STRING_BOOL && (uint64_t)map->rows[entry].value > 1) ||
            (map_literal_owns_value(inputs) && !map_literal_value_matches(inputs, map->rows[entry].value_owner)))
            return false;
    }
    return true;
}

static XrtMapLiteralSource map_literal_source(MapLiteralInputs inputs, size_t n) {
    if (inputs.json_raw) return inputs.json_values[n].source;
    if (inputs.json_plan) return inputs.json[n].source;
    if (inputs.record_plan) return inputs.record_values[n].source;
    if (inputs.uses_strings) return inputs.strings[n].source;
    return inputs.scalar[n].source;
}
static XrtManagedHeader *map_literal_value_owner(MapLiteralInputs inputs, size_t n) {
    if (inputs.json_raw) return map_json_input_owner(inputs.json_values[n].value);
    if (inputs.json_plan) return inputs.json[n].value;
    if (inputs.uses_strings) return (XrtManagedHeader *)inputs.strings[n].value;
    return NULL;
}
static XrtManagedHeader *map_literal_owner(const XrtMapLiteralOrigin *origin, XrtMapLiteralSource source) {
    return (XrtManagedHeader *)(origin->kind ? &source.spread->managed : &source.key->managed);
}
static void map_literal_drop_prefix(const XrtMapLiteral *literal, MapLiteralInputs inputs, size_t count) {
    while (count) {
        --count;
        if (!literal->items[count].kind)
            xrt_managed_drop(map_literal_value_owner(inputs, count));
        xrt_managed_drop(map_literal_owner(&literal->items[count], map_literal_source(inputs, count)));
    }
}
XR_FUNCDEF void xrt_map_literal_inputs_drop(const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs) {
    map_literal_drop_prefix(literal, (MapLiteralInputs){.scalar=inputs}, literal->count);
}
/* This proves address-space representability, not that arbitrary pointer bytes
 * name a live array. The caller still supplies complete synchronous borrows. */
static bool map_literal_span(const void *base, size_t count, size_t stride) {
    if (count > SIZE_MAX / stride) return false;
    size_t bytes = count * stride;
    return (uintptr_t)base <= UINTPTR_MAX - bytes;
}
/* Literal metadata is emitted beside the call: one origin per item with a
 * real source position, a strict UTF-8 path, and live sources of its kind. */
XR_UNUSED static bool map_literal_items_valid(const XrtMapLiteral *literal, MapLiteralInputs inputs) {
    if (literal->path_length &&
        (memchr(literal->path, 0, literal->path_length) ||
         xr_utf8_core_scan_strict((const uint8_t *)literal->path, literal->path_length).error != XR_UTF8_OK))
        return false;
    for (size_t n = 0; n < literal->count; ++n) {
        const XrtMapLiteralOrigin *origin = &literal->items[n];
        if (origin->kind > 1 || !origin->line || !origin->column) return false;
        XrtMapLiteralSource source = map_literal_source(inputs, n);
        if (origin->kind) {
            if (!map_literal_spread(source.spread, inputs)) return false;
            continue;
        }
        if (!map_literal_key(source.key) ||
            (inputs.scalar_kind == XRT_VALUE_MAP_STRING_BOOL && (uint64_t)inputs.scalar[n].value > 1))
            return false;
        if (inputs.json_raw && !xrt_value_json_input_valid(inputs.json_plan, inputs.json_values[n].value))
            return false;
        if (inputs.json_box_ops) {
            MapJsonBoxInput snapshot;
            if (!map_json_box_input(inputs.json_box_ops, inputs.json_values[n].value, &snapshot)) return false;
        } else if (!inputs.record_plan && map_literal_owns_value(inputs) &&
            !map_literal_value_matches(inputs, map_literal_value_owner(inputs, n))) return false;
    }
    return true;
}
static XrtManagedStatus map_literal_inputs_pin(const XrtMapLiteral *literal,
    MapLiteralInputs inputs, size_t *capacity) {
    const void *base = inputs.uses_strings ? (const void *)inputs.strings : (const void *)inputs.scalar;
    size_t stride = inputs.uses_strings ? sizeof(*inputs.strings) : sizeof(*inputs.scalar);
    if (inputs.json_raw) {
        base = inputs.json_values;
        stride = sizeof(*inputs.json_values);
    } else if (inputs.json_plan) {
        base = inputs.json;
        stride = sizeof(*inputs.json);
    } else if (inputs.record_plan) {
        base = inputs.record_values;
        stride = sizeof(*inputs.record_values);
    }
    XRT_PROVEN(literal && capacity && (literal->path_length != 0) == (literal->path != NULL) &&
        literal->path_length != SIZE_MAX && (!literal->count || (literal->items && base)),
        "a Map literal names its items, inputs and path");
    if (!map_literal_span(literal->items, literal->count, sizeof(*literal->items)) ||
        !map_literal_span(base, literal->count, stride) ||
        !map_literal_span(literal->path, literal->path_length, 1)) return XRT_MANAGED_OVERFLOW;
    XRT_PROVEN(map_literal_items_valid(literal, inputs), "Map literal items are live sources of their kinds");
    size_t entries = 0, reserved = 0;
    for (size_t n = 0; n < literal->count; ++n) {
        XrtMapLiteralSource source = map_literal_source(inputs, n);
        size_t count = literal->items[n].kind ? source.spread->length : 1;
        if (count > SIZE_MAX - entries) return XRT_MANAGED_OVERFLOW;
        entries += count;
    }
    XrtManagedStatus status = map_capacity(0, entries, &reserved);
    if (status != XRT_MANAGED_OK) return status;
    for (size_t n = 0; n < literal->count; ++n) {
        XrtManagedHeader *owner = map_literal_owner(&literal->items[n], map_literal_source(inputs, n));
        if (!xrt_managed_retain(owner)) {
            map_literal_drop_prefix(literal, inputs, n);
            return XRT_MANAGED_REFCOUNT;
        }
        XrtManagedHeader *value = literal->items[n].kind ? NULL : map_literal_value_owner(inputs, n);
        if (value && !xrt_managed_retain(value)) {
            xrt_managed_drop(owner);
            map_literal_drop_prefix(literal, inputs, n);
            return XRT_MANAGED_REFCOUNT;
        }
    }
    *capacity = reserved;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_literal_inputs_retain(const XrtMapLiteral *literal,
    const XrtMapLiteralInput *inputs, size_t *capacity) {
    return map_literal_inputs_pin(literal, (MapLiteralInputs){.scalar=inputs,.scalar_kind=XRT_VALUE_MAP_STRING_I64}, capacity);
}

XR_FUNCDEF XrtManagedStatus xrt_map_bool_literal_inputs_retain(const XrtMapLiteral *literal,
    const XrtMapLiteralInput *inputs, size_t *capacity) {
    return map_literal_inputs_pin(literal, (MapLiteralInputs){.scalar=inputs,.scalar_kind=XRT_VALUE_MAP_STRING_BOOL}, capacity);
}
XR_FUNCDEF XrtManagedStatus xrt_map_f64_literal_inputs_retain(const XrtMapLiteral *literal,
    const XrtMapLiteralInput *inputs, size_t *capacity) {
    return map_literal_inputs_pin(literal, (MapLiteralInputs){.scalar=inputs,.scalar_kind=XRT_VALUE_MAP_STRING_F64}, capacity);
}
XR_FUNCDEF XrtManagedStatus xrt_map_string_literal_inputs_retain(const XrtMapLiteral *literal,
    const XrtMapStringLiteralInput *inputs, size_t *capacity) {
    return map_literal_inputs_pin(literal, (MapLiteralInputs){.strings=inputs,.uses_strings=true}, capacity);
}
XR_FUNCDEF void xrt_map_string_literal_inputs_drop(const XrtMapLiteral *literal, const XrtMapStringLiteralInput *inputs) {
    map_literal_drop_prefix(literal, (MapLiteralInputs){.strings=inputs,.uses_strings=true}, literal->count);
}

typedef struct MapLiteralConstruction {
    const XrtMapLiteral *literal;
    MapLiteralInputs inputs;
    XrtMapLiteralDuplicate duplicate;
    size_t record_pins;
    bool pinned;
} MapLiteralConstruction;

static XrtManagedStatus map_literal_entry(XrtMapBacking *map, const XrtStringBacking *key,
    int64_t value, XrtManagedHeader *owned_value, bool explicit_entry,
    size_t ordinal, MapLiteralConstruction *construction) {
    MapProbe probe;
    XrtManagedStatus status = map_probe(map, key, &probe);
    if (status != XRT_MANAGED_OK) return status;
    size_t entry = probe.entry_id ? probe.entry_id - 1 : map->length;
    XR_CHECK(entry < map->capacity / 2, "literal input extent reserves every possible distinct key");
    /* Dense owners occupy at most half the rows. Their unused upper-half
     * entry_order scalars track first explicit ordinals until publication.
     * Spreads can overwrite values but cannot erase this separate provenance. */
    size_t *first = &map->rows[map->capacity / 2 + entry].entry_order;
    if (explicit_entry && *first) {
        construction->duplicate = (XrtMapLiteralDuplicate){*first - 1, ordinal};
        return XRT_MANAGED_DUPLICATE_KEY;
    }
    if (explicit_entry && construction->inputs.json_box_ops) {
        XrtManagedHeader *box = NULL;
        status = map_json_box_owned(construction->inputs.json_box_ops,
            construction->inputs.json_values[ordinal].value, &box);
        if (status == XRT_MANAGED_OK) status = map_owned_publish(map, key, box, probe);
        xrt_managed_drop(box);
    } else if (explicit_entry && construction->inputs.record_plan) {
        MapLiteralInputs inputs = construction->inputs;
        XrtManagedHeader *box = NULL;
        status = map_record_box_copy(inputs.record_boxes, inputs.record_plan, inputs.record_values[ordinal].row, &box);
        if (status == XRT_MANAGED_OK) status = map_owned_publish(map, key, box, probe);
        xrt_managed_drop(box);
    } else if (owned_value) status = map_owned_publish(map, key, owned_value, probe);
    else if (probe.entry_id) map->rows[entry].value = value;
    else status = map_append(map, key, value, probe.hash);
    if (status == XRT_MANAGED_OK && explicit_entry) *first = ordinal + 1;
    return status;
}
static XrtManagedStatus map_literal_initialize(XrtManagedHeader *value, void *context) {
    MapLiteralConstruction *construction = context;
    XrtMapBacking *map = (XrtMapBacking *)value;
    for (size_t n = 0; n < construction->literal->count; ++n) {
        MapLiteralInputs inputs = construction->inputs;
        XrtMapLiteralSource original = map_literal_source(inputs, n);
        if (!construction->literal->items[n].kind) {
            XrtManagedStatus status = map_literal_entry(map, original.key,
                map_literal_owns_value(inputs) ? 0 : inputs.scalar[n].value,
                map_literal_value_owner(inputs, n), true, n, construction);
            if (status != XRT_MANAGED_OK) return status;
        } else {
            const XrtMapBacking *source = original.spread;
            for (size_t ordinal = 0; ordinal < source->length; ++ordinal) {
                size_t entry = map_order_entry(source, ordinal);
                XRT_PROVEN(entry != SIZE_MAX, "every ordinal below the length names a live entry");
                const XrtMapBackingRow *row = &source->rows[entry];
                XrtManagedStatus status = map_literal_entry(map, row->key,
                    map_literal_owns_value(inputs) ? 0 : row->value,
                    map_literal_owns_value(inputs) ? row->value_owner : NULL,
                    false, n, construction);
                if (status != XRT_MANAGED_OK) return status;
            }
        }
    }
    for (size_t n = map->capacity / 2; n < map->capacity; ++n) map->rows[n].entry_order = 0;
    return XRT_MANAGED_OK;
}
static void map_literal_finish(void *context) {
    MapLiteralConstruction *construction = context;
    if (!construction->pinned) return;
    construction->pinned = false;
    for (size_t i = 0; i < construction->literal->count && construction->record_pins; ++i) {
        if (!construction->literal->items[i].kind)
            xrt_value_unpin_prefix(construction->inputs.record_plan,
                construction->inputs.record_values[i].row, &construction->record_pins);
    }
    XR_CHECK(!construction->record_pins, "literal cleanup retires every pinned record owner");
    map_literal_drop_prefix(construction->literal, construction->inputs, construction->literal->count);
}
static XrtManagedStatus map_literal_create(
    XrtManagedOps *ops, const XrtMapLiteral *literal, MapLiteralInputs inputs,
    XrtMapLiteralDuplicate *duplicate, XrtManagedHeader **empty) {
    XRT_PROVEN(ops && duplicate, "a Map literal names its family and duplicate output");
    size_t capacity = 0;
    XrtManagedStatus status = map_literal_inputs_pin(literal, inputs, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    MapLiteralConstruction context = {.literal=literal, .inputs=inputs, .pinned=true};
    if (inputs.record_plan) {
        for (size_t i = 0; i < literal->count && status == XRT_MANAGED_OK; ++i) {
            if (!literal->items[i].kind)
                status = xrt_value_pin_owners(inputs.record_plan, inputs.record_values[i].row, &context.record_pins);
        }
    }
    XrtManagedSlotConstruction construction = {map_literal_initialize, map_literal_finish, &context};
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_construct(ops,
            sizeof(XrtMapBacking) + capacity * sizeof(XrtMapBackingRow), &construction, empty);
    /* A rejected construction entry ran no allocator callback, so the caller's
     * original borrows still own every pin that was not finished inside it. */
    map_literal_finish(&context);
    if (status == XRT_MANAGED_DUPLICATE_KEY) *duplicate = context.duplicate;
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_map_backing_literal_create(
    const XrtBackingTypes *types, const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs,
    XrtMapLiteralDuplicate *duplicate, XrtManagedHeader **empty) {
    XRT_PROVEN(types && xrt_map_scalar_ops_match(types->map), "a scalar Map literal uses the scalar Map Ops");
    return map_literal_create(types->map, literal,
        (MapLiteralInputs){.scalar=inputs,.scalar_kind=XRT_VALUE_MAP_STRING_I64}, duplicate, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_map_bool_literal_create(
    XrtManagedOps *ops, const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs,
    XrtMapLiteralDuplicate *duplicate, XrtManagedHeader **empty) {
    XRT_PROVEN(xrt_map_bool_ops_match(ops), "a Bool Map literal uses the Ops of its family");
    return map_literal_create(ops, literal,
        (MapLiteralInputs){.scalar=inputs,.scalar_kind=XRT_VALUE_MAP_STRING_BOOL}, duplicate, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_map_f64_literal_create(
    XrtManagedOps *ops, const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs,
    XrtMapLiteralDuplicate *duplicate, XrtManagedHeader **empty) {
    XRT_PROVEN(xrt_map_f64_ops_match(ops), "a Float Map literal uses the Ops of its family");
    return map_literal_create(ops, literal,
        (MapLiteralInputs){.scalar=inputs,.scalar_kind=XRT_VALUE_MAP_STRING_F64}, duplicate, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_map_string_literal_create(
    XrtManagedOps *ops, const XrtMapLiteral *literal, const XrtMapStringLiteralInput *inputs,
    XrtMapLiteralDuplicate *duplicate, XrtManagedHeader **empty) {
    XRT_PROVEN(xrt_map_string_ops_match(ops), "a String Map literal uses the Ops of its family");
    return map_literal_create(ops, literal,
        (MapLiteralInputs){.strings=inputs,.uses_strings=true}, duplicate, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_map_record_literal_values_create(
    const XrtBoundRecordMap *binding, const XrtMapLiteral *literal, const XrtMapRecordValueInput *inputs,
    XrtMapLiteralDuplicate *duplicate, XrtManagedHeader **empty) {
    XRT_PROVEN(binding && binding->element && xrt_map_record_ops_plan(binding->ops) == binding->element &&
        map_record_box_ops(binding->boxes, binding->element), "a record Map literal names Ops and boxes of its element");
    return map_literal_create(binding->ops, literal,
        (MapLiteralInputs){.record_values=inputs, .record_plan=binding->element, .record_boxes=binding->boxes},
        duplicate, empty);
}

XR_FUNCDEF XrtManagedStatus xrt_map_json_literal_create(
    XrtManagedOps *ops, const XrtMapLiteral *literal, const XrtMapJsonLiteralInput *inputs,
    XrtMapLiteralDuplicate *duplicate, XrtManagedHeader **empty) {
    const XrtValuePlan *plan = xrt_map_json_ops_plan(ops);
    XRT_PROVEN(plan, "a JSON Map literal uses JSON Map Ops");
    return map_literal_create(ops, literal,
        (MapLiteralInputs){.json=inputs,.json_plan=plan}, duplicate, empty);
}

XR_UNUSED static bool map_json_binding_valid(const XrtBoundJsonMap *binding) {
    return binding && binding->element && xrt_map_json_ops_plan(binding->ops) == binding->element &&
        map_json_box_ops_match(binding->boxes,binding->element);
}
static MapLiteralInputs map_json_value_inputs(const XrtMapJsonValueInput *inputs,
    const XrtBoundJsonMap *binding) {
    return (MapLiteralInputs){.json_values=inputs,.json_raw=true,
        .json_box_ops=binding ? binding->boxes : NULL,.json_plan=binding ? binding->element : NULL};
}
XR_FUNCDEF XrtManagedStatus xrt_map_json_literal_values_retain(const XrtMapLiteral *literal,
    const XrtMapJsonValueInput *inputs, const XrtBoundJsonMap *binding) {
    XRT_PROVEN(!binding || map_json_binding_valid(binding), "a bound JSON Map names Ops and boxes of its element");
    size_t capacity = 0;
    return map_literal_inputs_pin(literal, map_json_value_inputs(inputs, binding), &capacity);
}
XR_FUNCDEF void xrt_map_json_literal_values_drop(const XrtMapLiteral *literal,
    const XrtMapJsonValueInput *inputs, const XrtBoundJsonMap *binding) {
    map_literal_drop_prefix(literal, map_json_value_inputs(inputs, binding), literal->count);
}
XR_FUNCDEF XrtManagedStatus xrt_map_json_literal_values_create(
    const XrtBoundJsonMap *binding, const XrtMapLiteral *literal, const XrtMapJsonValueInput *inputs,
    XrtMapLiteralDuplicate *duplicate, XrtManagedHeader **empty) {
    XRT_PROVEN(map_json_binding_valid(binding), "a bound JSON Map names Ops and boxes of its element");
    return map_literal_create(binding->ops, literal, map_json_value_inputs(inputs, binding), duplicate, empty);
}
