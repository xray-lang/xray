/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Duplicate diagnostics own fixed String storage after the Map guard unwinds. */
#include "xnative_execution.h"
#include "shared/xr_literal_quote_core.h"
#include "shared/xr_utf8_core.h"

typedef struct MapLiteralMessage { char *bytes; size_t count, capacity; } MapLiteralMessage;
static int map_literal_message_write(void *context, const void *bytes, size_t count) {
    MapLiteralMessage *message = context;
    if (count > SIZE_MAX - message->count) return 0;
    if (message->bytes) {
        if (message->count > message->capacity || count > message->capacity - message->count) return 0;
        if (count) memcpy(message->bytes + message->count, bytes, count);
    }
    message->count += count;
    return 1;
}
static bool map_literal_message_format(MapLiteralMessage *message, const XrtMapLiteral *literal,
    const XrtStringBacking *key, XrtMapLiteralDuplicate duplicate) {
    XR_CHECK(duplicate.first < literal->count && duplicate.second < literal->count &&
        !literal->items[duplicate.first].kind && !literal->items[duplicate.second].kind,
        "duplicate ordinals name two explicit Map literal inputs");
    XrtMapLiteralOrigin first = literal->items[duplicate.first], second = literal->items[duplicate.second];
    char left[32], right[32];
    int a = snprintf(left, sizeof(left), "%s%u:%u and ", literal->path_length ? ":" : "", first.line, first.column);
    int b = snprintf(right, sizeof(right), "%s%u:%u)", literal->path_length ? ":" : "", second.line, second.column);
    if (a < 0 || (size_t)a >= sizeof(left) || b < 0 || (size_t)b >= sizeof(right)) return false;
    XrValueFormatSink sink = {message, map_literal_message_write};
    return xr_value_format_text(sink, "duplicate key ") && xr_literal_quote_bytes(sink, key->bytes, key->length) &&
        xr_value_format_text(sink, " in Map literal (entries at ") &&
        xr_value_format_write(sink, literal->path, literal->path_length) &&
        xr_value_format_write(sink, left, (size_t)a) &&
        xr_value_format_write(sink, literal->path, literal->path_length) &&
        xr_value_format_write(sink, right, (size_t)b);
}
static XrtManagedStatus map_literal_message_create(XrtManagedFrame *parent, const XrtBackingTypes *types,
    const XrtMapLiteral *literal, const XrtStringBacking *key, XrtMapLiteralDuplicate duplicate,
    XrtManagedHeader **owned) {
    MapLiteralMessage message = {0};
    if (!map_literal_message_format(&message, literal, key, duplicate) ||
        message.count > SIZE_MAX - sizeof(XrtStringBacking) - 1) return XRT_MANAGED_OVERFLOW;
    message.capacity = message.count;
    XrtManagedRoot *root = xrt_managed_frame_root(parent);
    XrtManagedFrame *frame = NULL;
    XrtManagedStatus status = xrt_managed_frame_enter(root, 1, &frame);
    if (status != XRT_MANAGED_OK) return status;
    XrtStringBacking *text = NULL;
    status = xrt_string_backing_prepare(frame, 0, types->string,
        sizeof(XrtStringBacking) + message.capacity + 1, &text);
    if (status == XRT_MANAGED_OK) {
        message.bytes = text->bytes; message.count = 0;
        if (!map_literal_message_format(&message, literal, key, duplicate) || message.count != message.capacity)
            status = XRT_MANAGED_OVERFLOW;
        if (status == XRT_MANAGED_OK) {
            XrUtf8ScanResult scan = xr_utf8_core_scan_strict((const uint8_t *)text->bytes, message.count);
            status = scan.error == XR_UTF8_OK ? XRT_MANAGED_OK : XRT_MANAGED_BAD_UTF8;
            text->length = message.count; text->runes = scan.rune_count; text->bytes[message.count] = 0;
        }
        if (status == XRT_MANAGED_OK) status = xrt_managed_slot_commit(frame, 0);
        else XR_CHECK(xrt_managed_slot_abort(frame, 0) == XRT_MANAGED_OK,
            "an incomplete duplicate message retires its actual pending String");
        if (status == XRT_MANAGED_OK) status = xrt_managed_slot_take(frame, 0, owned);
    }
    XR_CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK,
        "the ordinary diagnostic frame retires before the message leaves execution");
    return status;
}
static void map_literal_release_inputs(XrtManagedSlotLocation guard,
    const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs) {
    XR_CHECK(xrt_managed_domain_enter(guard) == XRT_MANAGED_OK,
        "literal pin retirement uses the same live caller Root domain");
    xrt_map_literal_inputs_drop(literal, inputs);
    xrt_managed_domain_leave(guard);
}
static void native_scalar_map_literal_create(XrtManagedFrame *frame, size_t slot,
    const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs, XrtValueKind kind, uint32_t source_id) {
    bool boolean = kind == XRT_VALUE_MAP_STRING_BOOL;
    bool floating = kind == XRT_VALUE_MAP_STRING_F64;
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    XrtManagedSlotLocation guard = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_managed_slot_location(frame, slot, &guard);
    bool entered = false, held = false;
    size_t capacity = 0;
    if (status == XRT_MANAGED_OK) {
        status = xrt_managed_domain_enter(guard); entered = status == XRT_MANAGED_OK;
    }
    if (status == XRT_MANAGED_OK) {
        status = boolean ? xrt_map_bool_literal_inputs_retain(literal, inputs, &capacity) :
            floating ? xrt_map_f64_literal_inputs_retain(literal, inputs, &capacity) :
            xrt_map_literal_inputs_retain(literal, inputs, &capacity);
        held = status == XRT_MANAGED_OK;
    }
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    XrtBillingOwner *billing = NULL;
    XrtManagedOps *ops = NULL;
    if (status == XRT_MANAGED_OK && (boolean || floating)) {
        status = xrt_native_values_prepare(owner, &billing);
        if (status == XRT_MANAGED_OK)
            status = floating ? xrt_map_f64_value_ops(billing, &ops) : xrt_map_bool_value_ops(billing, &ops);
    }
    if (status != XRT_MANAGED_OK && held) { xrt_map_literal_inputs_drop(literal, inputs); held = false; }
    if (entered) xrt_managed_domain_leave(guard);
    XrtMapLiteralDuplicate duplicate = {0};
    if (status == XRT_MANAGED_OK)
        status = boolean ? xrt_map_bool_literal_create(frame, slot, ops, literal, inputs, &duplicate) :
            floating ? xrt_map_f64_literal_create(frame, slot, ops, literal, inputs, &duplicate) :
            xrt_map_backing_literal_create(frame, slot, types, literal, inputs, &duplicate);
    XrtManagedHeader *message = NULL;
    if (status == XRT_MANAGED_DUPLICATE_KEY)
        status = map_literal_message_create(frame, types, literal, inputs[duplicate.second].source.key, duplicate, &message);
    if (held) map_literal_release_inputs(guard, literal, inputs);
    xrt_managed_ops_drop(ops);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    if (message) xrt_message_panic_take(&message, 434, source_id);
}

XRAY_API void xrt_native_map_literal_create(XrtManagedFrame *frame, size_t slot,
    const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs, uint32_t source_id) {
    native_scalar_map_literal_create(frame, slot, literal, inputs, XRT_VALUE_MAP_STRING_I64, source_id);
}
XRAY_API void xrt_native_map_bool_literal_create(XrtManagedFrame *frame, size_t slot,
    const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs, uint32_t source_id) {
    native_scalar_map_literal_create(frame, slot, literal, inputs, XRT_VALUE_MAP_STRING_BOOL, source_id);
}
XRAY_API void xrt_native_map_f64_literal_create(XrtManagedFrame *frame, size_t slot,
    const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs, uint32_t source_id) {
    native_scalar_map_literal_create(frame, slot, literal, inputs, XRT_VALUE_MAP_STRING_F64, source_id);
}
static void native_map_from_arrays(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, XrtValueKind kind, uint32_t source_id) {
    bool boolean = kind == XRT_VALUE_MAP_STRING_BOOL;
    bool floating = kind == XRT_VALUE_MAP_STRING_F64;
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    XrtManagedRoot *root = xrt_native_values_existing_root(owner);
    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = root && xrt_managed_frame_root(frame) == root && keys && values ?
        xrt_managed_slot_location(frame, slot, &guard) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);

    /* The pair is read only after the input owners are pinned across allocation. */
    XrtManagedHeader *key_pin = (XrtManagedHeader *)keys, *value_pin = (XrtManagedHeader *)values;
    bool keys_held = xrt_managed_retain(key_pin);
    bool values_held = keys_held && xrt_managed_retain(value_pin);
    XrtBillingOwner *billing = NULL;
    XrtManagedOps *ops = NULL;
    status = values_held ? xrt_native_values_prepare(owner, &billing) : XRT_MANAGED_REFCOUNT;
    if (status == XRT_MANAGED_OK)
        status = boolean ? xrt_map_bool_value_ops(billing, &ops) :
            floating ? xrt_map_f64_value_ops(billing, &ops) : xrt_map_string_value_ops(billing, &ops);
    xrt_managed_domain_leave(guard);
    if (status == XRT_MANAGED_OK)
        status = boolean ? xrt_map_bool_from_arrays_held(frame, slot, ops, keys, values) :
            floating ? xrt_map_f64_from_arrays_held(frame, slot, ops, keys, values) :
            xrt_map_string_from_arrays_held(frame, slot, ops, keys, values);

    XR_CHECK(xrt_managed_domain_enter(guard) == XRT_MANAGED_OK,
        "Map construction retires both input pins inside its live caller domain");
    if (values_held) xrt_managed_drop(value_pin);
    if (keys_held) xrt_managed_drop(key_pin);
    xrt_managed_ops_drop(ops);
    xrt_managed_domain_leave(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

XRAY_API void xrt_native_map_string_from_arrays(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source_id) {
    native_map_from_arrays(frame, slot, keys, values, XRT_VALUE_MAP_STRING_STRING, source_id);
}
XRAY_API void xrt_native_map_bool_from_arrays(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source_id) {
    native_map_from_arrays(frame, slot, keys, values, XRT_VALUE_MAP_STRING_BOOL, source_id);
}
XRAY_API void xrt_native_map_f64_from_arrays(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source_id) {
    native_map_from_arrays(frame, slot, keys, values, XRT_VALUE_MAP_STRING_F64, source_id);
}

XRAY_API void xrt_native_map_string_literal_create(XrtManagedFrame *frame, size_t slot,
    const XrtMapLiteral *literal, const XrtMapStringLiteralInput *inputs, uint32_t source_id) {
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    XrtManagedRoot *root = xrt_native_values_existing_root(owner);
    if (!root || xrt_managed_frame_root(frame) != root)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = xrt_managed_slot_location(frame, slot, &guard);
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    size_t capacity = 0;
    status = xrt_map_string_literal_inputs_retain(literal, inputs, &capacity);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_domain_leave(guard);
        xrt_native_managed_failure(status, source_id);
    }
    XrtBillingOwner *billing = NULL;
    XrtManagedOps *ops = NULL;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_prepare(owner, &billing);
    if (status == XRT_MANAGED_OK) status = xrt_map_string_value_ops(billing, &ops);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    xrt_managed_domain_leave(guard);
    XrtMapLiteralDuplicate duplicate = {0};
    if (status == XRT_MANAGED_OK)
        status = xrt_map_string_literal_create(frame, slot, ops, literal, inputs, &duplicate);
    XrtManagedHeader *message = NULL;
    if (status == XRT_MANAGED_DUPLICATE_KEY)
        status = map_literal_message_create(frame, types, literal, inputs[duplicate.second].source.key, duplicate, &message);
    XR_CHECK(xrt_managed_domain_enter(guard) == XRT_MANAGED_OK, "Map preparation owns its caller domain through input retirement");
    xrt_map_string_literal_inputs_drop(literal, inputs);
    xrt_managed_ops_drop(ops);
    xrt_managed_domain_leave(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
    if (message) xrt_message_panic_take(&message, 434, source_id);
}

XR_FUNCDEF XrtManagedStatus xrt_map_string_get_publish(const XrtHostNullableSlots *output,
    XrtManagedRoot *root, const XrtMapBacking *map, const XrtStringBacking *key) {
    if (!root) return XRT_MANAGED_ARGUMENT;
    XrtHostNullablePlaces places;
    XrtManagedStatus status = xrt_host_nullable_prepare(output, root, &places);
    if (status != XRT_MANAGED_OK) return status;
    if (places.current && !xrt_backing_string_matches(places.current)) return XRT_MANAGED_ARGUMENT;
    bool found = false;
    status = xrt_map_string_get(output->frame, output->temporary, map, key, &found);
    return status == XRT_MANAGED_OK ? xrt_host_nullable_publish(&places, found) : status;
}
XRAY_API void xrt_native_map_string_get(const XrtNativeMapStringGet *call, uint32_t source_id) {
    if (!call) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source_id);
    const XrtHostNullableSlots output = {call->frame, call->destination, call->temporary,
        call->offset, call->temporary_owner_offset};
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_current(source_id));
    XrtManagedStatus status = xrt_map_string_get_publish(&output, root,
        (const XrtMapBacking *)call->map, call->key);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source_id);
}

XRAY_API void xrt_native_map_string_index(XrtManagedFrame *frame, size_t slot,
    const XrtManagedHeader *map, const XrtStringBacking *key, uint32_t source) {
    bool found = false;
    XrtManagedStatus status = xrt_map_string_get(frame, slot, (const XrtMapBacking *)map, key, &found);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (!found) xrt_typed_panic(431, source);
}

static XrtManagedStatus native_json_map_binding(struct XrtNativeValues *values,
    const XrtValueImage *image, uint32_t type, bool cold, XrtBoundJsonMap *binding) {
    if (!values || !image) return XRT_MANAGED_ARGUMENT;
    if (values->state && values->state_image == image)
        return xrt_module_state_json_map(values->state, type, binding);
    XrtManagedLease code = {0};
    const XrtValueImagePlans *plans = NULL;
    if (cold) {
        XrtManagedStatus status = native_image_plans(values,image,code,&plans);
        if (status != XRT_MANAGED_OK) return status;
    } else {
        NativeEnvironmentImage *ready = find_environment_image(
            atomic_load_explicit(&values->images,memory_order_acquire),image,code);
        if (!ready) return XRT_MANAGED_ARGUMENT;
        plans = ready->plans;
    }
    return xrt_value_image_json_map(plans,type,binding);
}

XR_FUNCDEF void xrt_map_json_literal_values_publish(XrtManagedFrame *frame, size_t slot,
    const XrtMapLiteral *literal, const XrtMapJsonValueInput *inputs, XrtMapJsonResolve resolve,
    void *context, uint32_t source) {
    XrtValueRoot *owner = xrt_value_root_current(source);
    XrtManagedRoot *root = xrt_native_values_existing_root(owner);
    if (!root || xrt_managed_frame_root(frame) != root)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = xrt_managed_slot_location(frame, slot, &guard);
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    /* Metadata allocation can run provider callbacks before exact plan
     * identity is known. Pin the incoming String keys and spread owners
     * first; the constructor checks their exact plans before publication. */
    status = xrt_map_json_literal_values_retain(literal, inputs, NULL);
    bool held = status == XRT_MANAGED_OK;
    XrtBoundJsonMap binding = {0};
    if (held) status = resolve ? resolve(context,&binding) : XRT_MANAGED_ARGUMENT;
    const XrtBackingTypes *types = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    xrt_managed_domain_leave(guard);

    XrtMapLiteralDuplicate duplicate = {0};
    if (status == XRT_MANAGED_OK)
        status = xrt_map_json_literal_values_create(frame, slot, &binding, literal, inputs, &duplicate);
    XrtManagedHeader *message = NULL;
    if (status == XRT_MANAGED_DUPLICATE_KEY)
        status = map_literal_message_create(frame, types, literal, inputs[duplicate.second].source.key, duplicate, &message);
    if (held) {
        XR_CHECK(xrt_managed_domain_enter(guard) == XRT_MANAGED_OK, "literal input pins retire in the receiving Root");
        xrt_map_json_literal_values_drop(literal, inputs, NULL);
        xrt_managed_domain_leave(guard);
    }
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (message) xrt_message_panic_take(&message, 434, source);
}

typedef struct NativeJsonMapResolve {
    const XrtValueImage *image;
    uint32_t type;
} NativeJsonMapResolve;
static XrtManagedStatus native_json_map_resolve(void *context, XrtBoundJsonMap *binding) {
    const NativeJsonMapResolve *call = context;
    XrtValueRoot *owner = xrt_value_root_active();
    return native_json_map_binding(owner ? owner->managed : NULL,call->image,call->type,true,binding);
}

XRAY_API void xrt_native_map_json_literal_create(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, const XrtMapLiteral *literal,
    const XrtMapJsonValueInput *inputs, uint32_t source) {
    NativeJsonMapResolve call = {image,type};
    xrt_map_json_literal_values_publish(frame,slot,literal,inputs,native_json_map_resolve,&call,source);
}

XRAY_API bool xrt_native_map_json_lookup(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *map, const XrtStringBacking *key, void *value, uint32_t source) {
    XrtBoundJsonMap binding = {0};
    XrtValueRoot *owner = xrt_value_root_active();
    XrtManagedStatus status = native_json_map_binding(owner ? owner->managed : NULL,image,type,false,&binding);
    bool found = false;
    if (status == XRT_MANAGED_OK)
        status = xrt_map_json_get((const XrtMapBacking *)map, binding.element, key, value, &found);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return found;
}

static XrtManagedStatus native_json_map_at(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *map, int64_t ordinal, XrtManagedHeader **key, void *value) {
    XrtBoundJsonMap binding = {0};
    XrtValueRoot *owner = xrt_value_root_active();
    XrtManagedStatus status = native_json_map_binding(owner ? owner->managed : NULL, image, type, false, &binding);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_map_json_at((const XrtMapBacking *)map, binding.element, ordinal, key, value);
}

XRAY_API void xrt_native_map_json_key_at(XrtManagedFrame *frame, size_t slot, const XrtValueImage *image,
    uint32_t type, const XrtManagedHeader *map, int64_t ordinal, uint32_t source) {
    XrtManagedHeader *key = NULL;
    XrtManagedStatus status = native_json_map_at(image, type, map, ordinal, &key, NULL);
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_replace(frame, slot, &key);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(key);
        xrt_native_managed_failure(status, source);
    }
}

XRAY_API void xrt_native_map_json_value_at(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *map, int64_t ordinal, void *value, uint32_t source) {
    XrtManagedStatus status = native_json_map_at(image, type, map, ordinal, NULL, value);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API void xrt_native_map_json_update_place(XrtPlace place, XrtManagedFrame *frame, size_t workspace,
    const XrtNativeMapJsonUpdate *input, bool *removed, uint32_t source) {
    if (!input) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    NativeJsonMapResolve call = {input->image,input->type};
    const XrtMapJsonUpdate update = {native_json_map_resolve,&call,input->operation,input->key,input->scalar};
    XrtManagedStatus status = xrt_map_json_update_place(place,frame,workspace,&update,removed);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

typedef struct NativeRecordMap {
    const XrtValueImage *image;
    uint32_t type;
} NativeRecordMap;

static XrtManagedStatus native_record_map_binding(const NativeRecordMap *address, bool cold, XrtBoundRecordMap *binding) {
    XrtValueRoot *owner = xrt_value_root_active();
    struct XrtNativeValues *values = owner ? owner->managed : NULL;
    if (!values || !address->image) return XRT_MANAGED_ARGUMENT;
    if (values->state && values->state_image == address->image)
        return xrt_module_state_record_map(values->state, address->type, binding);
    const XrtValueImagePlans *plans = NULL;
    XrtManagedLease code = {0};
    if (cold) {
        XrtManagedStatus status = native_image_plans(values, address->image, code, &plans);
        if (status != XRT_MANAGED_OK) return status;
    } else {
        NativeEnvironmentImage *ready = find_environment_image(
            atomic_load_explicit(&values->images, memory_order_acquire), address->image, code);
        if (!ready) return XRT_MANAGED_ARGUMENT;
        plans = ready->plans;
    }
    return xrt_value_image_record_map(plans, address->type, binding);
}
static XrtManagedStatus native_record_map_resolve(void *context, XrtBoundRecordMap *binding) {
    return native_record_map_binding(context, true, binding);
}

XR_FUNCDEF void xrt_map_record_literal_values_publish(XrtManagedFrame *frame, size_t slot,
    const XrtMapLiteral *literal, const XrtMapRecordValueInput *inputs, XrtMapRecordResolve resolve,
    void *context, uint32_t source) {
    XrtValueRoot *owner = xrt_value_root_current(source);
    XrtManagedRoot *root = xrt_native_values_existing_root(owner);
    if (!root || xrt_managed_frame_root(frame) != root || !resolve)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtManagedSlotLocation guard = {0};
    XrtManagedStatus status = xrt_managed_slot_location(frame, slot, &guard);
    if (status == XRT_MANAGED_OK) status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    /* The adopted input homes belong to the guarded active Root. */
    XrtBoundRecordMap binding = {0};
    status = resolve(context, &binding);
    const XrtBackingTypes *types = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    xrt_managed_domain_leave(guard);
    XrtMapLiteralDuplicate duplicate = {0};
    if (status == XRT_MANAGED_OK)
        status = xrt_map_record_literal_values_create(frame, slot, &binding, literal, inputs, &duplicate);
    XrtManagedHeader *message = NULL;
    if (status == XRT_MANAGED_DUPLICATE_KEY)
        status = map_literal_message_create(frame, types, literal, inputs[duplicate.second].source.key, duplicate, &message);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (message) xrt_message_panic_take(&message, 434, source);
}

XRAY_API void xrt_native_map_record_literal_create(XrtManagedFrame *frame, size_t slot,
    const XrtValueImage *image, uint32_t type, const XrtMapLiteral *literal,
    const XrtMapRecordValueInput *inputs, uint32_t source) {
    NativeRecordMap address = {image, type};
    xrt_map_record_literal_values_publish(frame, slot, literal, inputs, native_record_map_resolve, &address, source);
}

XRAY_API const void *xrt_native_map_record_index(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *map, const XrtStringBacking *key, uint32_t source) {
    NativeRecordMap address = {image, type};
    XrtBoundRecordMap binding = {0};
    XrtManagedStatus status = native_record_map_binding(&address, false, &binding);
    const void *row = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_map_record_at((const XrtMapBacking *)map, binding.element, key, &row);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (!row) xrt_typed_panic(431, source);
    return row;
}
XRAY_API void xrt_native_map_record_set(XrtPlace place, XrtManagedFrame *frame, size_t workspace,
    const XrtValueImage *image, uint32_t type, const XrtStringBacking *key, const void *row, uint32_t source) {
    NativeRecordMap address = {image, type};
    XrtBoundRecordMap binding = {0};
    XrtManagedStatus status = native_record_map_binding(&address, false, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_map_record_set_value(place, frame, workspace, &binding, key, row);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}
