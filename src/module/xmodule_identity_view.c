/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xmodule_identity_view.c - Shared identity grammar and explicitly metered traversal
 */
#include "xmodule_identity_internal.h"
#include "../shared/xr_path_limit.h"
#include <ctype.h>
#include <stdint.h>
#include <string.h>

XR_FUNC bool xr_module_identity_length(XrModuleIdentityScan *work, const char *text, size_t *output) {
    if (!text) return false;
    size_t length = 0;
    for (;;) {
        if (!((work)->status == XR_MODULE_OK)) return false;
        if (!text[length]) { *output = length; return true; }
        if (length == SIZE_MAX-1) { work->status = XR_MODULE_BUDGET; return false; }
        ++length;
    }
}
XR_FUNC bool xr_module_identity_absolute(XrModuleIdentityScan *work, const char *path) {
    if (!((work)->status == XR_MODULE_OK) || !path || !path[0]) return false;
    if ((path[0] == '/' && path[1] == '/') || (path[0] == '\\' && path[1] == '\\'))
        return path[2] && path[2] != '?' && path[2] != '.';
    if (path[0] == '/') return true;
    return isalpha((unsigned char)path[0]) && path[1] == ':' && (path[2] == '/' || path[2] == '\\');
}
static bool namespace_segment(XrModuleIdentityScan *work, const char *text, size_t length, bool version) {
    if (!((work)->status == XR_MODULE_OK) || !text || !length ||
        (length == 1 && text[0] == '.') || (length == 2 && text[0] == '.' && text[1] == '.')) return false;
    for (size_t i = 0; i < length; ++i) {
        if (!((work)->status == XR_MODULE_OK)) return false;
        unsigned char ch = (unsigned char)text[i];
        if (!isalnum(ch) && ch != '_' && ch != '-' && ch != '.' && !(version && ch == '+')) return false;
    }
    return true;
}
static const char *find_char(XrModuleIdentityScan *work, const char *text, size_t length, char needle) {
    for (size_t i = 0; i < length; ++i) {
        if (!((work)->status == XR_MODULE_OK)) return NULL;
        if (text[i] == needle) return text+i;
    }
    return NULL;
}
static bool namespace_value(XrModuleIdentityScan *work, XrModuleIdentityKind kind,
    const char *value, size_t length) {
    if (!((work)->status == XR_MODULE_OK)) return false;
    if (kind == XR_MODULE_IDENTITY_SCRIPT) return length == 0;
    if (!value || !length) return false;
    if (kind == XR_MODULE_IDENTITY_PROJECT || kind == XR_MODULE_IDENTITY_STDLIB || kind == XR_MODULE_IDENTITY_MEMORY)
        return namespace_segment(work,value,length,false);
    if (kind != XR_MODULE_IDENTITY_PACKAGE) return false;
    const char *slash = find_char(work,value,length,'/');
    size_t slash_offset = slash ? (size_t)(slash-value) : 0;
    const char *at = slash ? find_char(work,slash+1,length-slash_offset-1,'@') : NULL;
    size_t at_offset = at ? (size_t)(at-value) : 0;
    return slash && at && !find_char(work,slash+1,(size_t)(at-slash-1),'/') &&
        !find_char(work,at+1,length-at_offset-1,'@') &&
        namespace_segment(work,value,slash_offset,false) &&
        namespace_segment(work,slash+1,(size_t)(at-slash-1),false) &&
        namespace_segment(work,at+1,length-at_offset-1,true);
}
XR_FUNC bool xr_module_identity_authority_walk(XrModuleIdentityScan *work, const XrModuleIdentityAuthority *authority) {
    if (!((work)->status == XR_MODULE_OK) || !authority) return false;
    const char *value = authority->namespace_id;
    size_t length = 0;
    if (value && !xr_module_identity_length(work,value,&length)) return false;
    if (!namespace_value(work,authority->kind,value,length)) return false;
    if (authority->kind == XR_MODULE_IDENTITY_MEMORY) return !authority->physical_root || !authority->physical_root[0];
    if (authority->kind == XR_MODULE_IDENTITY_STDLIB && authority->physical_root && authority->physical_root[0])
        return xr_module_identity_absolute(work,authority->physical_root);
    return true;
}
XR_FUNC bool xr_module_identity_stdlib_source(const char *owner, size_t owner_length,
    const char *logical, size_t length) {
    if (!owner || !owner_length || !logical || length >= XR_PATH_LIMIT_MAX_PATH || owner_length > length ||
        length - owner_length < 5 || memcmp(logical, owner, owner_length) ||
        logical[owner_length] != '/' || memcmp(logical + length - 3, ".xr", 3)) return false;
    /* The JSON namespace owns private files such as number-decoding.xr. */
    bool private_json = owner_length == 4 && !memcmp(owner, "json", 4);
    bool first = true;
    size_t end = length - 3;
    for (size_t i = owner_length + 1; i < end; ++i) {
        char c = logical[i];
        if (c == '/') {
            if (first) return false;
            first = true;
            continue;
        }
        if (private_json && c == '-' && !first && i + 1 < end &&
            logical[i + 1] != '/' && logical[i + 1] != '-') continue;
        bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (!letter && (first || c < '0' || c > '9')) return false;
        first = false;
    }
    return !first;
}

XR_FUNC bool xr_module_identity_logical_walk(XrModuleIdentityScan *work, const char *text, size_t length) {
    if (!((work)->status == XR_MODULE_OK) || !text || !length || text[0] == '/') return false;
    size_t start = 0;
    for (size_t i = 0; i <= length; ++i) {
        if (!((work)->status == XR_MODULE_OK)) return false;
        if (i < length && text[i] == '\\') return false;
        if (i < length && text[i] != '/') continue;
        size_t count = i-start;
        if (!count || (count == 1 && text[start] == '.') || (count == 2 && text[start] == '.' && text[start+1] == '.')) return false;
        if (i == length) return true;
        start = i+1;
    }
    return true;
}

static bool identity_prefix(const char *text, size_t length, const char *prefix) {
    size_t prefix_length = strlen(prefix);
    return length >= prefix_length && !memcmp(text, prefix, prefix_length);
}

static bool framed_component(const char **cursor, size_t *remaining, const char *prefix,
    const char **value, size_t *size) {
    const char *text = *cursor;
    if (!identity_prefix(text, *remaining, prefix)) return false;
    size_t prefix_length = strlen(prefix);
    text += prefix_length;
    size_t available = *remaining - prefix_length;
    size_t digits = 0, length = 0;
    while (digits < available && (unsigned char)text[digits] >= '0' &&
        (unsigned char)text[digits] <= '9') {
        unsigned digit = (unsigned)(text[digits++] - '0');
        if (length > (SIZE_MAX - digit) / 10) return false;
        length = length * 10 + digit;
    }
    if (!digits || digits == available || (digits > 1 && text[0] == '0') ||
        text[digits++] != ':' || length > available - digits ||
        memchr(text + digits, 0, length)) return false;
    *value = text + digits;
    *size = length;
    *cursor = text + digits + length;
    *remaining = available - digits - length;
    return true;
}

static bool exact_text(const char *text, size_t length, const char *expected) {
    return strlen(expected) == length && !memcmp(text, expected, length);
}

XR_FUNC bool xr_module_identity_origin_view(const char *identity, size_t length,
    XrModuleIdentityOriginView *view) {
    if (!identity || !length || !view) return false;
    XrModuleIdentityScan work = {XR_MODULE_OK};
    const char *cursor = identity, *first = NULL, *second = NULL, *third = NULL;
    size_t a = 0, b = 0, c = 0, remaining = length;
    XrModuleIdentityKind kind;
    if (identity_prefix(identity, length, "memory-module-v1:")) {
        if (!framed_component(&cursor, &remaining, "memory-module-v1:id=", &first, &a) ||
            remaining || !namespace_value(&work, XR_MODULE_IDENTITY_MEMORY, first, a)) return false;
        kind = XR_MODULE_IDENTITY_MEMORY;
        second = first;
        b = a;
    } else if (identity_prefix(identity, length, "stdlib-module-v1:")) {
        if (!framed_component(&cursor, &remaining, "stdlib-module-v1:module=", &first, &a) ||
            !framed_component(&cursor, &remaining, ":path=", &second, &b) || remaining ||
            !namespace_value(&work, XR_MODULE_IDENTITY_STDLIB, first, a) ||
            !xr_module_identity_logical_walk(&work, second, b)) return false;
        kind = XR_MODULE_IDENTITY_STDLIB;
        second = first;
        b = a;
    } else {
        if (!framed_component(&cursor, &remaining, "module-id-v1:kind=", &first, &a) ||
            !framed_component(&cursor, &remaining, ":namespace=", &second, &b) ||
            !framed_component(&cursor, &remaining, ":path=", &third, &c) || remaining) return false;
        if (exact_text(first, a, "project")) kind = XR_MODULE_IDENTITY_PROJECT;
        else if (exact_text(first, a, "script")) kind = XR_MODULE_IDENTITY_SCRIPT;
        else if (exact_text(first, a, "package")) kind = XR_MODULE_IDENTITY_PACKAGE;
        else return false;
        if (!namespace_value(&work, kind, second, b) ||
            !xr_module_identity_logical_walk(&work, third, c)) return false;
    }
    if (work.status != XR_MODULE_OK) return false;
    *view = (XrModuleIdentityOriginView){kind, second, b};
    return true;
}

XR_FUNC bool xr_module_identity_authority_valid(const XrModuleIdentityAuthority *authority) {
    XrModuleIdentityScan work = {XR_MODULE_OK};
    return xr_module_identity_authority_walk(&work,authority);
}
XR_FUNC bool xr_module_identity_valid(const char *identity, XrModuleIdentityKind *kind_out) {
    if (kind_out) *kind_out = 0;
    XrModuleIdentityOriginView view;
    if (!identity || !xr_module_identity_origin_view(identity, strlen(identity), &view)) return false;
    if (kind_out) *kind_out = view.kind;
    return true;
}
XR_FUNC bool xr_module_identity_stdlib_namespace(const char *identity, const char **namespace_out, size_t *length_out) {
    if (namespace_out) *namespace_out = NULL;
    if (length_out) *length_out = 0;
    if (!namespace_out || !length_out) return false;
    XrModuleIdentityOriginView view;
    if (!identity || !xr_module_identity_origin_view(identity, strlen(identity), &view) ||
        view.kind != XR_MODULE_IDENTITY_STDLIB) return false;
    *namespace_out = view.namespace_id; *length_out = view.namespace_length; return true;
}
