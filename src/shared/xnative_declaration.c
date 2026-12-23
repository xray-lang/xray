/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_declaration.c - Canonical native value declaration lookup
 *
 * KEY CONCEPT:
 *   Every compiler consumer projects the same generated declaration rows.
 */
#include "xnative_declaration.h"
#include <string.h>
#include "xnative_declarations.inc.c"

XR_FUNC const XrInternalStorageType *xr_internal_storage_table(uint32_t *count) {
    if (count) *count = (uint32_t) (sizeof(xr_internal_storage_types) / sizeof(*xr_internal_storage_types));
    return xr_internal_storage_types;
}
XR_FUNC const XrNativeCallableDeclaration *xr_native_callable_by_id(uint32_t id) {
    for (size_t i = 0; i < sizeof(xr_native_callables) / sizeof(*xr_native_callables); ++i)
        if (id && xr_native_callables[i].id == id) return &xr_native_callables[i];
    return NULL;
}
XR_FUNC const XrNativeIntrinsicDeclaration *xr_native_intrinsic_by_id(uint32_t id) {
    if (!id) return NULL;
    for (size_t i = 0; i < sizeof(xr_native_intrinsics) / sizeof(*xr_native_intrinsics); ++i)
        if (xr_native_intrinsics[i].id == id) return &xr_native_intrinsics[i];
    return NULL;
}
XR_FUNC const XrNativeIntrinsicDeclaration *xr_native_intrinsic_for_member(
    const XrNativeTypeDeclaration *owner, const XrNativeMemberDeclaration *member) {
    if (!owner || !member) return NULL;
    for (size_t i = 0; i < sizeof(xr_native_intrinsics) / sizeof(*xr_native_intrinsics); ++i)
        if (xr_native_intrinsics[i].owner == owner && xr_native_intrinsics[i].member == member)
            return &xr_native_intrinsics[i];
    return NULL;
}

const XrNativeTypeDeclaration *xr_native_declaration_by_id(uint32_t id) {
    return id == xr_native_array.id ? &xr_native_array :
        id == xr_native_string.id ? &xr_native_string :
        id == xr_native_atomic.id ? &xr_native_atomic :
        id == xr_native_ordering.id ? &xr_native_ordering :
        id == xr_native_task.id ? &xr_native_task :
        id == xr_native_thread.id ? &xr_native_thread :
        id == xr_native_channel.id ? &xr_native_channel :
        id == xr_native_sender.id ? &xr_native_sender :
        id == xr_native_receiver.id ? &xr_native_receiver :
        id == xr_native_recv.id ? &xr_native_recv :
        id == xr_native_send_result.id ? &xr_native_send_result :
        id == xr_native_iterator.id ? &xr_native_iterator :
        id == xr_native_i64.id ? &xr_native_i64 :
        id == xr_native_f64.id ? &xr_native_f64 :
        id == xr_native_bool.id ? &xr_native_bool :
        id == xr_native_rune.id ? &xr_native_rune :
        id == xr_native_map.id ? &xr_native_map :
        id == xr_native_set.id ? &xr_native_set :
        id == xr_native_utf8_error.id ? &xr_native_utf8_error :
        id == xr_native_cancelled.id ? &xr_native_cancelled :
        id == xr_native_task_result.id ? &xr_native_task_result :
        id == xr_native_net_conn_storage.id ? &xr_native_net_conn_storage :
        id == xr_native_net_listener_storage.id ? &xr_native_net_listener_storage :
        id == xr_native_tls_context_storage.id ? &xr_native_tls_context_storage :
        id == xr_native_file_storage.id ? &xr_native_file_storage :
        id == xr_native_protected_slot_storage.id ? &xr_native_protected_slot_storage : NULL;
}
static bool native_text_equal(const char *left, const char *right) {
    return left && right && strcmp(left, right) == 0;
}
XR_FUNC const XrNativeTypeDeclaration *xr_native_declaration_by_name(const char *name) {
    if (!name) return NULL;
    const XrNativeTypeDeclaration *const declarations[] = {&xr_native_array,
        &xr_native_string, &xr_native_atomic, &xr_native_ordering, &xr_native_task, &xr_native_thread,
        &xr_native_channel, &xr_native_sender, &xr_native_receiver, &xr_native_recv, &xr_native_send_result, &xr_native_iterator,
        &xr_native_map, &xr_native_set, &xr_native_i64, &xr_native_f64,
        &xr_native_bool, &xr_native_rune, &xr_native_utf8_error, &xr_native_cancelled,
        &xr_native_task_result, &xr_native_net_conn_storage,
        &xr_native_net_listener_storage, &xr_native_tls_context_storage, &xr_native_file_storage, &xr_native_protected_slot_storage};
    for (size_t i = 0; i < sizeof(declarations) / sizeof(*declarations); ++i) {
        if (native_text_equal(name, declarations[i]->name)) return declarations[i];
    }
    return NULL;
}
XR_FUNC const XrNativeMemberDeclaration *xr_native_declaration_member(
    const XrNativeTypeDeclaration *declaration, const char *name) {
    if (!declaration || !name || !declaration->members || declaration->member_count > 64)
        return NULL;
    for (uint32_t i = 0; i < declaration->member_count; ++i) {
        if (native_text_equal(declaration->members[i].name, name))
            return &declaration->members[i];
    }
    return NULL;
}
XR_FUNC bool xr_native_declaration_validate(const XrNativeTypeDeclaration *declaration) {
    return declaration && declaration == xr_native_declaration_by_id(declaration->id);
}
XR_FUNC const XrNativeShape *xr_native_shape(uint32_t type) {
    return &native_shapes[type < sizeof(native_shapes) / sizeof(*native_shapes) ? type : 0];
}
