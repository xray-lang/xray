/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#ifndef MCP_JSON_ARGUMENTS_H
#define MCP_JSON_ARGUMENTS_H
#include "base/xjson.h"

static inline void set_string(XrJsonValue *object, const char *key, const char *value) {
    xjson_object_set(object, key, xjson_new_string(value));
}
static inline void set_int(XrJsonValue *object, const char *key, int value) {
    xjson_object_set(object, key, xjson_new_number((double) value));
}
#endif  // MCP_JSON_ARGUMENTS_H
