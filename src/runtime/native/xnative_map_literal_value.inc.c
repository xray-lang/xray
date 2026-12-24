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
/* The key word of a table with its type, or a String key without one. */
typedef struct MapLiteralKey { const XrtValuePlan *type; uint64_t word; const XrtStringBacking *text; } MapLiteralKey;
static bool hash_key_format(XrValueFormatSink sink, const XrtValuePlan *type, uint64_t key);
static bool map_literal_message_format(MapLiteralMessage *message, const XrtMapLiteral *literal,
    MapLiteralKey key, XrtMapLiteralDuplicate duplicate) {
    XR_CHECK(duplicate.first < literal->count && duplicate.second < literal->count &&
        !literal->items[duplicate.first].kind && !literal->items[duplicate.second].kind,
        "duplicate ordinals name two explicit Map literal inputs");
    XrtMapLiteralOrigin first = literal->items[duplicate.first], second = literal->items[duplicate.second];
    char left[32], right[32];
    int a = snprintf(left, sizeof(left), "%s%u:%u and ", literal->path_length ? ":" : "", first.line, first.column);
    int b = snprintf(right, sizeof(right), "%s%u:%u)", literal->path_length ? ":" : "", second.line, second.column);
    if (a < 0 || (size_t)a >= sizeof(left) || b < 0 || (size_t)b >= sizeof(right)) return false;
    XrValueFormatSink sink = {message, map_literal_message_write};
    return xr_value_format_text(sink, "duplicate key ") &&
        (key.type ? hash_key_format(sink, key.type, key.word) :
            xr_literal_quote_bytes(sink, key.text->bytes, key.text->length)) &&
        xr_value_format_text(sink, " in Map literal (entries at ") &&
        xr_value_format_write(sink, literal->path, literal->path_length) &&
        xr_value_format_write(sink, left, (size_t)a) &&
        xr_value_format_write(sink, literal->path, literal->path_length) &&
        xr_value_format_write(sink, right, (size_t)b);
}
static XrtManagedStatus map_literal_message_create(const XrtBackingTypes *types,
    const XrtMapLiteral *literal, MapLiteralKey key, XrtMapLiteralDuplicate duplicate,
    XrtManagedHeader **owned) {
    MapLiteralMessage message = {0};
    if (!map_literal_message_format(&message, literal, key, duplicate) ||
        message.count > SIZE_MAX - sizeof(XrtStringBacking) - 1) return XRT_MANAGED_OVERFLOW;
    message.capacity = message.count;
    XrtManagedPending pending = {0};
    XrtStringBacking *text = NULL;
    XrtManagedStatus status = xrt_string_backing_prepare(types->string,
        sizeof(XrtStringBacking) + message.capacity + 1, &pending, &text);
    if (status == XRT_MANAGED_OK) {
        message.bytes = text->bytes; message.count = 0;
        if (!map_literal_message_format(&message, literal, key, duplicate) || message.count != message.capacity)
            status = XRT_MANAGED_OVERFLOW;
        if (status == XRT_MANAGED_OK) {
            XrUtf8ScanResult scan = xr_utf8_core_scan_strict((const uint8_t *)text->bytes, message.count);
            status = scan.error == XR_UTF8_OK ? XRT_MANAGED_OK : XRT_MANAGED_BAD_UTF8;
            text->length = message.count; text->runes = scan.rune_count; text->bytes[message.count] = 0;
        }
        if (status == XRT_MANAGED_OK) status = xrt_string_backing_publish(&pending, owned);
        else xrt_managed_abort(&pending);
    }
    return status;
}
/* Report a literal failure or its duplicate message on the current execution. */
static XrtManagedHeader *map_literal_deliver(XrtManagedStatus status, XrtManagedHeader *made,
    XrtManagedHeader *message, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(exec, status, source_id);
    else if (message) xrt_fatal_message_take(exec, &message, 434, source_id);
    return made;
}
static XrtManagedHeader *native_scalar_map_literal_create(const XrtMapLiteral *literal,
    const XrtMapLiteralInput *inputs, XrtValueKind kind, uint32_t source_id) {
    bool boolean = kind == XRT_VALUE_MAP_STRING_BOOL;
    bool floating = kind == XRT_VALUE_MAP_STRING_F64;
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    const XrtBackingTypes *types = NULL;
    size_t capacity = 0;
    XrtManagedStatus status = boolean ? xrt_map_bool_literal_inputs_retain(literal, inputs, &capacity) :
        floating ? xrt_map_f64_literal_inputs_retain(literal, inputs, &capacity) :
        xrt_map_literal_inputs_retain(literal, inputs, &capacity);
    bool held = status == XRT_MANAGED_OK;
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    XrtBillingOwner *billing = NULL;
    XrtManagedOps *ops = NULL;
    if (status == XRT_MANAGED_OK && (boolean || floating)) {
        status = xrt_native_values_prepare(owner, &billing);
        if (status == XRT_MANAGED_OK)
            status = floating ? xrt_map_f64_value_ops(billing, &ops) : xrt_map_bool_value_ops(billing, &ops);
    }
    XrtMapLiteralDuplicate duplicate = {0};
    XrtManagedHeader *made = NULL, *message = NULL;
    if (status == XRT_MANAGED_OK)
        status = boolean ? xrt_map_bool_literal_create(ops, literal, inputs, &duplicate, &made) :
            floating ? xrt_map_f64_literal_create(ops, literal, inputs, &duplicate, &made) :
            xrt_map_backing_literal_create(types, literal, inputs, &duplicate, &made);
    if (status == XRT_MANAGED_DUPLICATE_KEY)
        status = map_literal_message_create(types, literal,
            (MapLiteralKey){.text = inputs[duplicate.second].source.key}, duplicate, &message);
    if (held) xrt_map_literal_inputs_drop(literal, inputs);
    xrt_managed_ops_drop(ops);
    return map_literal_deliver(status, made, message, source_id);
}

XRAY_API XrtManagedHeader *xrt_native_map_literal_create(
    const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs, uint32_t source_id) {
    return native_scalar_map_literal_create(literal, inputs, XRT_VALUE_MAP_STRING_I64, source_id);
}
XRAY_API XrtManagedHeader *xrt_native_map_bool_literal_create(
    const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs, uint32_t source_id) {
    return native_scalar_map_literal_create(literal, inputs, XRT_VALUE_MAP_STRING_BOOL, source_id);
}
XRAY_API XrtManagedHeader *xrt_native_map_f64_literal_create(
    const XrtMapLiteral *literal, const XrtMapLiteralInput *inputs, uint32_t source_id) {
    return native_scalar_map_literal_create(literal, inputs, XRT_VALUE_MAP_STRING_F64, source_id);
}
static XrtManagedHeader *native_map_from_arrays(const XrtManagedHeader *keys, const XrtManagedHeader *values,
    XrtValueKind kind, uint32_t source_id) {
    bool boolean = kind == XRT_VALUE_MAP_STRING_BOOL;
    bool floating = kind == XRT_VALUE_MAP_STRING_F64;
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    XRT_PROVEN(keys && values, "generated Map construction passes both Arrays");
    /* The pair is read only after the input owners are pinned across allocation. */
    XrtManagedHeader *key_pin = (XrtManagedHeader *)keys, *value_pin = (XrtManagedHeader *)values;
    bool keys_held = xrt_managed_retain(key_pin);
    bool values_held = keys_held && xrt_managed_retain(value_pin);
    XrtBillingOwner *billing = NULL;
    XrtManagedOps *ops = NULL;
    XrtManagedStatus status = values_held ? xrt_native_values_prepare(owner, &billing) : XRT_MANAGED_REFCOUNT;
    if (status == XRT_MANAGED_OK)
        status = boolean ? xrt_map_bool_value_ops(billing, &ops) :
            floating ? xrt_map_f64_value_ops(billing, &ops) : xrt_map_string_value_ops(billing, &ops);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK)
        status = boolean ? xrt_map_bool_from_arrays_held(ops, keys, values, &made) :
            floating ? xrt_map_f64_from_arrays_held(ops, keys, values, &made) :
            xrt_map_string_from_arrays_held(ops, keys, values, &made);
    if (values_held) xrt_managed_drop(value_pin);
    if (keys_held) xrt_managed_drop(key_pin);
    xrt_managed_ops_drop(ops);
    native_status_failure(status, source_id);
    return made;
}

XRAY_API XrtManagedHeader *xrt_native_map_string_from_arrays(
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source_id) {
    return native_map_from_arrays(keys, values, XRT_VALUE_MAP_STRING_STRING, source_id);
}
XRAY_API XrtManagedHeader *xrt_native_map_bool_from_arrays(
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source_id) {
    return native_map_from_arrays(keys, values, XRT_VALUE_MAP_STRING_BOOL, source_id);
}
XRAY_API XrtManagedHeader *xrt_native_map_f64_from_arrays(
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source_id) {
    return native_map_from_arrays(keys, values, XRT_VALUE_MAP_STRING_F64, source_id);
}

XRAY_API XrtManagedHeader *xrt_native_map_string_literal_create(
    const XrtMapLiteral *literal, const XrtMapStringLiteralInput *inputs, uint32_t source_id) {
    XrtValueRoot *owner = xrt_value_root_current(source_id);
    size_t capacity = 0;
    XrtManagedStatus status = xrt_map_string_literal_inputs_retain(literal, inputs, &capacity);
    if (status != XRT_MANAGED_OK) {
        native_status_failure(status, source_id);
        return NULL;
    }
    XrtBillingOwner *billing = NULL;
    XrtManagedOps *ops = NULL;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_prepare(owner, &billing);
    if (status == XRT_MANAGED_OK) status = xrt_map_string_value_ops(billing, &ops);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    XrtMapLiteralDuplicate duplicate = {0};
    XrtManagedHeader *made = NULL, *message = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_map_string_literal_create(ops, literal, inputs, &duplicate, &made);
    if (status == XRT_MANAGED_DUPLICATE_KEY)
        status = map_literal_message_create(types, literal,
            (MapLiteralKey){.text = inputs[duplicate.second].source.key}, duplicate, &message);
    xrt_map_string_literal_inputs_drop(literal, inputs);
    xrt_managed_ops_drop(ops);
    return map_literal_deliver(status, made, message, source_id);
}

XRAY_API XrtManagedHeader *xrt_native_map_string_get(const XrtManagedHeader *map, const XrtStringBacking *key,
    uint32_t source_id) {
    bool found = false;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_map_string_get((const XrtMapBacking *)map, key, &found, &made);
    native_status_failure(status, source_id);
    return made;
}

XRAY_API XrtManagedHeader *xrt_native_map_string_index(const XrtManagedHeader *map, const XrtStringBacking *key,
    uint32_t source) {
    bool found = false;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_map_string_get((const XrtMapBacking *)map, key, &found, &made);
    native_status_failure(status, source);
    if (status == XRT_MANAGED_OK && !found) xrt_fatal_typed(xrt_exec_current(), 431, source);
    return made;
}

static XrtManagedStatus native_json_map_binding(struct XrtNativeValues *values,
    const XrtValueImage *image, uint32_t type, bool cold, XrtBoundJsonMap *binding) {
    XRT_PROVEN(values && image, "a JSON Map binding names its image inside a prepared root");
    if (values->state && values->state_image == image)
        return xrt_module_state_json_map(values->state, type, binding);
    XrtManagedLease code = {0};
    const XrtValueImagePlans *plans = NULL;
    /* A read usually finds the image its literal already bound in this root; a Map built in
     * another root reaches here unbound, so the read binds it the same way a literal does. */
    NativeEnvironmentImage *ready = cold ? NULL :
        find_environment_image(atomic_load_explicit(&values->images,memory_order_acquire),image,code);
    if (ready) plans = ready->plans;
    else {
        XrtManagedStatus status = native_image_plans(values,image,code,&plans);
        if (status != XRT_MANAGED_OK) return status;
    }
    return xrt_value_image_json_map(plans,type,binding);
}

XR_FUNCDEF XrtManagedHeader *xrt_map_json_literal_values_publish(
    const XrtMapLiteral *literal, const XrtMapJsonValueInput *inputs, XrtMapJsonResolve resolve,
    void *context, uint32_t source) {
    XrtValueRoot *owner = xrt_value_root_current(source);
    XRT_PROVEN(resolve, "a JSON Map literal names its binding resolver");
    /* Metadata allocation can run provider callbacks before exact plan
     * identity is known. Pin the incoming String keys and spread owners
     * first; the constructor checks their exact plans before publication. */
    XrtManagedStatus status = xrt_map_json_literal_values_retain(literal, inputs, NULL);
    bool held = status == XRT_MANAGED_OK;
    XrtBoundJsonMap binding = {0};
    if (held) status = resolve(context,&binding);
    const XrtBackingTypes *types = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);

    XrtMapLiteralDuplicate duplicate = {0};
    XrtManagedHeader *made = NULL, *message = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_map_json_literal_values_create(&binding, literal, inputs, &duplicate, &made);
    if (status == XRT_MANAGED_DUPLICATE_KEY)
        status = map_literal_message_create(types, literal,
            (MapLiteralKey){.text = inputs[duplicate.second].source.key}, duplicate, &message);
    if (held) xrt_map_json_literal_values_drop(literal, inputs, NULL);
    return map_literal_deliver(status, made, message, source);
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

XRAY_API XrtManagedHeader *xrt_native_map_json_literal_create(
    const XrtValueImage *image, uint32_t type, const XrtMapLiteral *literal,
    const XrtMapJsonValueInput *inputs, uint32_t source) {
    NativeJsonMapResolve call = {image,type};
    return xrt_map_json_literal_values_publish(literal,inputs,native_json_map_resolve,&call,source);
}

XRAY_API bool xrt_native_map_json_lookup(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *map, const XrtStringBacking *key, void *value, uint32_t source) {
    XrtBoundJsonMap binding = {0};
    XrtValueRoot *owner = xrt_value_root_active();
    XrtManagedStatus status = native_json_map_binding(owner ? owner->managed : NULL,image,type,false,&binding);
    bool found = false;
    if (status == XRT_MANAGED_OK)
        status = xrt_map_json_get((const XrtMapBacking *)map, binding.element, key, value, &found);
    native_status_failure(status, source);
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

XRAY_API XrtManagedHeader *xrt_native_map_json_key_at(const XrtValueImage *image,
    uint32_t type, const XrtManagedHeader *map, int64_t ordinal, uint32_t source) {
    XrtManagedHeader *key = NULL;
    XrtManagedStatus status = native_json_map_at(image, type, map, ordinal, &key, NULL);
    native_status_failure(status, source);
    return key;
}

XRAY_API void xrt_native_map_json_value_at(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *map, int64_t ordinal, void *value, uint32_t source) {
    XrtManagedStatus status = native_json_map_at(image, type, map, ordinal, NULL, value);
    native_status_failure(status, source);
}

XRAY_API void xrt_native_map_json_update_place(XrtPlace place,
    const XrtNativeMapJsonUpdate *input, bool *removed, uint32_t source) {
    XRT_PROVEN(input, "generated JSON Map updates pass their input");
    NativeJsonMapResolve call = {input->image,input->type};
    const XrtMapJsonUpdate update = {native_json_map_resolve,&call,input->operation,input->key,input->scalar};
    XrtManagedStatus status = xrt_map_json_update_place(place,&update,removed);
    native_status_failure(status, source);
}

typedef struct NativeRecordMap {
    const XrtValueImage *image;
    uint32_t type;
} NativeRecordMap;

static XrtManagedStatus native_record_map_binding(const NativeRecordMap *address, bool cold, XrtBoundRecordMap *binding) {
    XrtValueRoot *owner = xrt_value_root_active();
    struct XrtNativeValues *values = owner ? owner->managed : NULL;
    XRT_PROVEN(values && address->image, "a record Map binding names its image inside a prepared root");
    if (values->state && values->state_image == address->image)
        return xrt_module_state_record_map(values->state, address->type, binding);
    const XrtValueImagePlans *plans = NULL;
    XrtManagedLease code = {0};
    NativeEnvironmentImage *ready = cold ? NULL :
        find_environment_image(atomic_load_explicit(&values->images, memory_order_acquire), address->image, code);
    if (ready) plans = ready->plans;
    else {
        XrtManagedStatus status = native_image_plans(values, address->image, code, &plans);
        if (status != XRT_MANAGED_OK) return status;
    }
    return xrt_value_image_record_map(plans, address->type, binding);
}
static XrtManagedStatus native_record_map_resolve(void *context, XrtBoundRecordMap *binding) {
    return native_record_map_binding(context, true, binding);
}

XR_FUNCDEF XrtManagedHeader *xrt_map_record_literal_values_publish(
    const XrtMapLiteral *literal, const XrtMapRecordValueInput *inputs, XrtMapRecordResolve resolve,
    void *context, uint32_t source) {
    XrtValueRoot *owner = xrt_value_root_current(source);
    XRT_PROVEN(resolve, "a record Map literal names its binding resolver");
    XrtBoundRecordMap binding = {0};
    XrtManagedStatus status = resolve(context, &binding);
    const XrtBackingTypes *types = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    XrtMapLiteralDuplicate duplicate = {0};
    XrtManagedHeader *made = NULL, *message = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_map_record_literal_values_create(&binding, literal, inputs, &duplicate, &made);
    if (status == XRT_MANAGED_DUPLICATE_KEY)
        status = map_literal_message_create(types, literal,
            (MapLiteralKey){.text = inputs[duplicate.second].source.key}, duplicate, &message);
    return map_literal_deliver(status, made, message, source);
}

XRAY_API XrtManagedHeader *xrt_native_map_record_literal_create(
    const XrtValueImage *image, uint32_t type, const XrtMapLiteral *literal,
    const XrtMapRecordValueInput *inputs, uint32_t source) {
    NativeRecordMap address = {image, type};
    return xrt_map_record_literal_values_publish(literal, inputs, native_record_map_resolve, &address, source);
}

XRAY_API const void *xrt_native_map_record_index(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *map, const XrtStringBacking *key, uint32_t source) {
    NativeRecordMap address = {image, type};
    XrtBoundRecordMap binding = {0};
    XrtManagedStatus status = native_record_map_binding(&address, false, &binding);
    const void *row = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_map_record_at((const XrtMapBacking *)map, binding.element, key, &row);
    native_status_failure(status, source);
    if (status == XRT_MANAGED_OK && !row) xrt_fatal_typed(xrt_exec_current(), 431, source);
    return row;
}
XRAY_API void xrt_native_map_record_set(XrtPlace place,
    const XrtValueImage *image, uint32_t type, const XrtStringBacking *key, const void *row, uint32_t source) {
    NativeRecordMap address = {image, type};
    XrtBoundRecordMap binding = {0};
    XrtManagedStatus status = native_record_map_binding(&address, false, &binding);
    if (status == XRT_MANAGED_OK) status = xrt_map_record_set_value(place, &binding, key, row);
    native_status_failure(status, source);
}
