/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xjson.h - Pure C JSON parser, builder, and serializer (L0)
 *
 * KEY CONCEPT:
 *   RFC 8259-compliant JSON parser with DOM-style representation.
 *   Zero runtime dependencies — usable from any layer.
 *   Provides parse, build, query, and serialize functionality.
 *
 * NAMING:
 *   Type:     XrJsonValue, XrJsonType, XrJsonMember
 *   Function: xjson_*
 *   Macro:    XJSON_*
 */

#ifndef XJSON_DOM_H
#define XJSON_DOM_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "xdefs.h"

/* ========== Types ========== */

typedef enum {
    XR_JSON_NULL,
    XR_JSON_BOOL,
    XR_JSON_NUMBER,
    XR_JSON_STRING,
    XR_JSON_ARRAY,
    XR_JSON_OBJECT
} XrJsonType;

typedef struct XrJsonValue XrJsonValue;

typedef struct XrJsonMember {
    char *key;
    size_t key_len;
    XrJsonValue *value;
} XrJsonMember;

struct XrJsonValue {
    XrJsonType type;
    bool is_integer;   /* true when number was parsed without '.' or 'e/E' */
    size_t string_len; /* valid when type==XR_JSON_STRING; byte length of string */
    union {
        bool boolean;
        double number;
        int64_t integer; /* valid when type==XR_JSON_NUMBER && is_integer */
        char *string;
        struct {
            XrJsonValue **items;
            int count;
            int capacity;
        } array;
        struct {
            XrJsonMember *members;
            int count;
            int capacity;
        } object;
    } as;
};

/* ========== Limits ========== */

#define XJSON_MAX_DEPTH 256

/* ========== Parsing ========== */

XR_FUNC XrJsonValue *xjson_parse(const char *json, size_t len);
XR_FUNC void xjson_free(XrJsonValue *value);

/* ========== Object Accessors ========== */

XR_FUNC XrJsonValue *xjson_get(XrJsonValue *obj, const char *key);
XR_FUNC const char *xjson_get_string(XrJsonValue *obj, const char *key);
XR_FUNC int64_t xjson_get_int(XrJsonValue *obj, const char *key);
XR_FUNC int64_t xjson_get_int_or(XrJsonValue *obj, const char *key, int64_t default_val);
XR_FUNC bool xjson_get_bool(XrJsonValue *obj, const char *key);
XR_FUNC XrJsonValue *xjson_get_array(XrJsonValue *obj, const char *key);
XR_FUNC XrJsonValue *xjson_get_object(XrJsonValue *obj, const char *key);

/* ========== Array Accessors ========== */

XR_FUNC int xjson_array_len(XrJsonValue *arr);
XR_FUNC XrJsonValue *xjson_array_get(XrJsonValue *arr, int index);

/* ========== Type Checks ========== */

XR_FUNC bool xjson_is_null(XrJsonValue *v);
XR_FUNC bool xjson_is_string(XrJsonValue *v);
XR_FUNC bool xjson_is_number(XrJsonValue *v);
XR_FUNC bool xjson_is_bool(XrJsonValue *v);
XR_FUNC bool xjson_is_array(XrJsonValue *v);
XR_FUNC bool xjson_is_object(XrJsonValue *v);

/* ========== Builder ========== */

XR_FUNC XrJsonValue *xjson_new_null(void);
XR_FUNC XrJsonValue *xjson_new_bool(bool value);
XR_FUNC XrJsonValue *xjson_new_number(double value);
XR_FUNC XrJsonValue *xjson_new_string(const char *value);
XR_FUNC XrJsonValue *xjson_new_string_n(const char *value, size_t len);
XR_FUNC XrJsonValue *xjson_new_array(void);
XR_FUNC XrJsonValue *xjson_new_object(void);

/* A successful append transfers value. On failure, count and ownership stay unchanged. */
XR_FUNC bool xjson_array_push(XrJsonValue *arr, XrJsonValue *value);
XR_FUNC bool xjson_object_set(XrJsonValue *obj, const char *key, XrJsonValue *value);

/* Append without key deduplication. Failure retains the caller's value. */
XR_FUNC bool xjson_object_set_new(XrJsonValue *obj, const char *key, XrJsonValue *value);

/* ========== Serialization ========== */

XR_FUNC char *xjson_stringify(XrJsonValue *value, size_t *out_len);

#endif  // XJSON_DOM_H
