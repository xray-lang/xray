/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Native Map and Set operations over the types of a compiled image.
 */
typedef struct NativeHashType {
    const XrtValueImage *image;
    uint32_t type;
} NativeHashType;
static XrtManagedStatus native_hash_resolve(void *context, XrtManagedOps **ops) {
    const NativeHashType *address = context;
    XrtValueRoot *owner = xrt_value_root_active();
    struct XrtNativeValues *values = owner ? owner->managed : NULL;
    XRT_PROVEN(values && address->image, "a Map or Set type resolves inside a prepared execution");
    if (values->state && values->state_image == address->image)
        return xrt_module_state_hash(values->state, address->type, ops);
    const XrtValueImagePlans *plans = NULL;
    XrtManagedLease code = {0};
    NativeEnvironmentImage *ready =
        find_environment_image(atomic_load_explicit(&values->images, memory_order_acquire), address->image, code);
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (ready) plans = ready->plans;
    else status = native_image_plans(values, address->image, code, &plans);
    return status == XRT_MANAGED_OK ? xrt_value_image_hash(plans, address->type, ops) : status;
}

/* The key as the compile-time duplicate message writes it. An enum without
 * payloads has no name here, so its variant is shown by position. */
static bool hash_key_format(XrValueFormatSink sink, const XrtValuePlan *type, uint64_t key) {
    char buffer[64];
    int count;
    const XrtValueKind kind = xrt_value_plan_hash_layout(type)->key;
    switch (kind) {
    case XRT_VALUE_STRING: {
        const XrtStringBacking *text = (const XrtStringBacking *)(uintptr_t)key;
        return xr_literal_quote_bytes(sink, text->bytes, text->length);
    }
    case XRT_VALUE_BOOL: return xr_value_format_text(sink, key ? "true" : "false");
    case XRT_VALUE_RUNE: count = snprintf(buffer, sizeof(buffer), "U+%04" PRIX64, key); break;
    case XRT_VALUE_U64: count = snprintf(buffer, sizeof(buffer), "%" PRIu64, key); break;
    case XRT_VALUE_SUM: count = snprintf(buffer, sizeof(buffer), "variant %" PRIu64, key); break;
    case XRT_VALUE_F64: {
        double number;
        memcpy(&number, &key, sizeof(number));
        count = snprintf(buffer, sizeof(buffer), "%.17g", number);
        break;
    }
    case XRT_VALUE_F32: {
        uint32_t bits = (uint32_t)key;
        float number;
        memcpy(&number, &bits, sizeof(number));
        count = snprintf(buffer, sizeof(buffer), "%.17g", (double)number);
        break;
    }
    default: count = snprintf(buffer, sizeof(buffer), "%" PRId64, (int64_t)key); break;
    }
    return count > 0 && (size_t)count < sizeof(buffer) && xr_value_format_write(sink, buffer, (size_t)count);
}

XR_FUNCDEF XrtManagedHeader *xrt_hash_literal_publish(const XrtMapLiteral *literal,
    const XrtHashLiteralInput *inputs, const XrtHashResolver *resolver, uint32_t source) {
    XrtValueRoot *owner = xrt_value_root_current(source);
    const XrtBackingTypes *types = NULL;
    XrtManagedOps *ops = NULL;
    XrtManagedStatus status = resolver->resolve(resolver->context, &ops);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(owner, &types);
    XrtMapLiteralDuplicate duplicate = {0};
    XrtManagedHeader *made = NULL, *message = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_hash_literal_create(ops, literal, inputs, &duplicate, &made);
    if (status == XRT_MANAGED_DUPLICATE_KEY) {
        const MapLiteralKey key = {.type = xrt_hash_ops_type(ops), .word = inputs[duplicate.second].source.key};
        status = map_literal_message_create(types, literal, key, duplicate, &message);
    }
    return map_literal_deliver(status, made, message, source);
}
XRAY_API XrtManagedHeader *xrt_native_hash_literal_create(const XrtValueImage *image, uint32_t type,
    const XrtMapLiteral *literal, const XrtHashLiteralInput *inputs, uint32_t source) {
    NativeHashType address = {image, type};
    const XrtHashResolver resolver = {native_hash_resolve, &address};
    return xrt_hash_literal_publish(literal, inputs, &resolver, source);
}
XRAY_API XrtManagedHeader *xrt_native_hash_from_arrays(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source) {
    NativeHashType address = {image, type};
    XrtManagedOps *ops = NULL;
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = native_hash_resolve(&address, &ops);
    if (status == XRT_MANAGED_OK) status = xrt_hash_from_arrays(ops, keys, values, &made);
    native_status_failure(status, source);
    return made;
}
XRAY_API const void *xrt_native_hash_find(const XrtManagedHeader *owner, uint64_t key) {
    return xrt_hash_find(owner, key);
}
XRAY_API const void *xrt_native_hash_index(const XrtManagedHeader *owner, uint64_t key, uint32_t source) {
    const void *value = xrt_hash_find(owner, key);
    if (!value) xrt_fatal_typed(xrt_exec_current(), 431, source);
    return value;
}
XRAY_API const void *xrt_native_hash_at(const XrtManagedHeader *owner, int64_t ordinal, uint64_t *key, uint32_t source) {
    if (ordinal < 0 || (uint64_t)ordinal >= ((const XrtHashBacking *)owner)->length)
        native_status_failure(XRT_MANAGED_BOUNDS, source);
    return xrt_hash_at(owner, (size_t)ordinal, key);
}
/* A held source stays the same through a callback of the allocator. */
static XrtManagedStatus native_hash_format(const XrtValueImage *image, uint32_t type, const XrtManagedHeader *owner,
    XrtManagedHeader **made) {
    XrtManagedHeader *held = (XrtManagedHeader *)(uintptr_t)owner;
    if (!xrt_managed_retain(held)) return XRT_MANAGED_REFCOUNT;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_active(), &types);
    if (status == XRT_MANAGED_OK) status = xrt_value_format_create(types, image, type, &held, made);
    xrt_managed_drop(held);
    return status;
}
XRAY_API XrtManagedHeader *xrt_native_hash_display(const XrtValueImage *image, uint32_t type,
    const XrtManagedHeader *owner, uint32_t source) {
    XrtManagedHeader *made = NULL;
    native_status_failure(native_hash_format(image, type, owner, &made), source);
    return made;
}
static const XrtMapBackingRow *native_map_row(const XrtManagedHeader *owner, int64_t ordinal, uint32_t source) {
    const XrtMapBacking *map = (const XrtMapBacking *)owner;
    if (ordinal < 0 || (uint64_t)ordinal >= map->length) native_status_failure(XRT_MANAGED_BOUNDS, source);
    return xrt_map_backing_at(map, (size_t)ordinal);
}
XRAY_API XrtManagedHeader *xrt_native_map_key_at(const XrtManagedHeader *owner, int64_t ordinal, uint32_t source) {
    XrtManagedHeader *key = &native_map_row(owner, ordinal, source)->key->managed;
    if (!xrt_managed_retain(key)) native_status_failure(XRT_MANAGED_REFCOUNT, source);
    return key;
}
XRAY_API int64_t xrt_native_map_value_at(const XrtManagedHeader *owner, int64_t ordinal, uint32_t source) {
    return native_map_row(owner, ordinal, source)->value;
}
XRAY_API XrtManagedHeader *xrt_native_hash_column(const XrtValueImage *image, uint32_t array_type,
    const XrtManagedHeader *owner, bool keys, uint32_t source) {
    XrtValueRoot *root = xrt_value_root_current(source);
    const XrtValueKind kind = image->types[array_type - 1].kind;
    XrtHashColumn column = {.keys = keys, .kind = xrt_backing_array_kind_from_value(kind)};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (column.kind == XRT_BACKING_ARRAY_COUNT)
        column.inline_ops = native_inline_array(xrt_exec_current(), image, array_type, source).ops;
    else status = xrt_native_values_backings(root, &column.types);
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_hash_column_create(owner, &column, &made);
    native_status_failure(status, source);
    return made;
}
XRAY_API bool xrt_native_hash_update_place(XrtPlace place, const XrtValueImage *image, uint32_t type,
    const XrtHashUpdate *update, uint32_t source) {
    NativeHashType address = {image, type};
    const XrtHashResolver resolver = {native_hash_resolve, &address};
    bool removed = false;
    native_status_failure(xrt_hash_update_place(place, update, &resolver, &removed), source);
    return removed;
}
