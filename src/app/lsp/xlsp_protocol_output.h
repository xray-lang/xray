/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_protocol_output.h - Owned complete JSON publication to a byte transport
 */
#ifndef XLSP_PROTOCOL_OUTPUT_H
#define XLSP_PROTOCOL_OUTPUT_H
#include "xlsp_server.h"
#include "../../base/xjson.h"
/* All functions consume their JSON argument on every path. Caller owns the
 * event thread and excludes server mutation. Preparation failures preserve
 * server state; a dead/failed transport sets exit_received. A successful write
 * means local transport completion, not a peer acknowledgement. */
XR_FUNC XrXirStatus xlsp_protocol_write_owned(XrLspServer *, XrJsonValue *message);
XR_FUNC XrXirStatus xlsp_protocol_send_request(XrLspServer *, const char *, XrJsonValue *params);
XR_FUNC XrXirStatus xlsp_protocol_send_notification(XrLspServer *, const char *, XrJsonValue *params);
/* The two answers to a request. Without an id a refusal answers a message
 * that could not be read. */
XR_FUNC XrXirStatus xlsp_protocol_reply(XrLspServer *, const XlspRequestId *, XrJsonValue *result);
XR_FUNC XrXirStatus xlsp_protocol_refuse(XrLspServer *, const XlspRequestId *, int code, const char *reason);
enum {
    XLSP_ERROR_PARSE = -32700,
    XLSP_ERROR_INVALID_REQUEST = -32600,
    XLSP_ERROR_METHOD_NOT_FOUND = -32601,
    XLSP_ERROR_INVALID_PARAMS = -32602,
    XLSP_ERROR_INTERNAL = -32603,
    XLSP_ERROR_NOT_INITIALIZED = -32002,
    XLSP_ERROR_REQUEST_FAILED = -32803,   // Correct, but there is no answer
    XLSP_ERROR_SERVER_CANCELLED = -32802, // Only for clients that know it
    XLSP_ERROR_CONTENT_MODIFIED = -32801, // The client can ask again
    XLSP_ERROR_CANCELLED = -32800
};
#endif // XLSP_PROTOCOL_OUTPUT_H
