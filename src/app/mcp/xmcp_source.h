/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xmcp_source.h - Check a text that a client sent, or ask what its names mean
 *
 * KEY CONCEPT:
 *   A check says whether the program is correct. A query answers for a program
 *   with mistakes as well, because it stops after the names.
 */
#ifndef XMCP_SOURCE_H
#define XMCP_SOURCE_H
#include "../../xir/xxir_source.h"
#include "../../xir/xxir_tree_facts.h"
#include "../../base/xcompile_request.h"

typedef struct XmcpSourceRequest {
    const char *text;
    size_t length;
    const char *module_id;
    const XrXirCompileContext *context;
    XrCompileRequestControl *control; /* Borrowed for the call; no result keeps it. */
} XmcpSourceRequest;
typedef struct XmcpSourceOwner {
    XrXirSourceResult result;
    XrXirSourceFailure failure;
} XmcpSourceOwner;

XR_FUNC XrCompileResourceLimits xmcp_source_default_limits(void);
XR_FUNC XrXirStatus xmcp_source_resource_status(XrCompileResourceStatus status);
/* The caller supplies an empty owner. Valid checks retain failure diagnostics
 * until free; a result outlives the temporary Session and input bytes. */
XR_FUNC XrXirStatus xmcp_source_check(const XmcpSourceRequest *request, XmcpSourceOwner *output);
/* The caller frees the facts; a failure writes none. `text` is the number of
 * the module that the text is, among the modules of the facts. */
XR_FUNC XrXirStatus xmcp_source_query(const XmcpSourceRequest *request, XrXirTreeFacts **facts, uint32_t *text);
XR_FUNC void xmcp_source_free(XmcpSourceOwner *owner);
#endif // XMCP_SOURCE_H
