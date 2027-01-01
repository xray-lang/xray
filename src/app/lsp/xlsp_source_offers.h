/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_offers.h - Completion items
 */
#ifndef XLSP_SOURCE_OFFERS_H
#define XLSP_SOURCE_OFFERS_H
#include "xlsp_source_query.h"

/* The numbers of the protocol. */
typedef enum XrLspCompletionKind {
    XR_COMPLETION_METHOD = 2,
    XR_COMPLETION_FUNCTION = 3,
    XR_COMPLETION_FIELD = 5,
    XR_COMPLETION_VARIABLE = 6,
    XR_COMPLETION_CLASS = 7,
    XR_COMPLETION_INTERFACE = 8,
    XR_COMPLETION_MODULE = 9,
    XR_COMPLETION_PROPERTY = 10,
    XR_COMPLETION_ENUM = 13,
    XR_COMPLETION_KEYWORD = 14,
    XR_COMPLETION_ENUM_MEMBER = 20,
    XR_COMPLETION_CONSTANT = 21,
    XR_COMPLETION_STRUCT = 22,
    XR_COMPLETION_TYPE_PARAMETER = 25
} XrLspCompletionKind;
/* The nearest names come first. Members have a list of their own. */
typedef enum XlspSourceItemOrder {
    XLSP_ITEM_LOCAL = 'a', XLSP_ITEM_MODULE, XLSP_ITEM_IMPORT, XLSP_ITEM_LANGUAGE, XLSP_ITEM_KEYWORD
} XlspSourceItemOrder;
typedef struct XlspSourceItem {
    const char *label, *detail; // The detail may be NULL
    XrLspCompletionKind kind;
    XlspSourceItemOrder order;
} XlspSourceItem;
/* False without the memory for the item. */
XR_FUNC bool xlsp_source_item_json(XrJsonValue *items, const XlspSourceItem *);
/* Adds what the unfinished name of the program can become. */
XR_FUNC XrXirStatus xlsp_source_offers_json(const XlspSourceSnapshot *, XrJsonValue *items);
#endif // XLSP_SOURCE_OFFERS_H
