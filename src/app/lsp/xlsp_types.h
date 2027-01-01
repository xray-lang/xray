/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_types.h - Places and numbers as the protocol has them
 */
#ifndef XLSP_TYPES_H
#define XLSP_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Lines and UTF-16 units, both counted from zero. */
typedef struct XrLspPosition {
    uint32_t line;
    uint32_t character;
} XrLspPosition;
typedef struct XrLspRange {
    XrLspPosition start;
    XrLspPosition end;
} XrLspRange;

/* The values that the server sends or looks at. The protocol has more. */
#define LSP_FILE_CHANGE_DELETED 3 // FileChangeType
#define LSP_WATCH_ALL 7           // WatchKind: created, changed and deleted

// SymbolKind
typedef enum XrLspSymbolKind {
    XR_SYMBOL_MODULE = 2,
    XR_SYMBOL_CLASS = 5,
    XR_SYMBOL_METHOD = 6,
    XR_SYMBOL_FIELD = 8,
    XR_SYMBOL_CONSTRUCTOR = 9,
    XR_SYMBOL_ENUM = 10,
    XR_SYMBOL_INTERFACE = 11,
    XR_SYMBOL_FUNCTION = 12,
    XR_SYMBOL_VARIABLE = 13,
    XR_SYMBOL_CONSTANT = 14,
    XR_SYMBOL_ENUM_MEMBER = 22,
    XR_SYMBOL_STRUCT = 23,
    XR_SYMBOL_TYPE_PARAMETER = 26,
} XrLspSymbolKind;

#endif  // XLSP_TYPES_H
