/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_handlers_lifecycle.h - The handshake that begins a session
 */

#ifndef XLSP_HANDLERS_LIFECYCLE_H
#define XLSP_HANDLERS_LIFECYCLE_H

#include "../../base/xjson.h"
#include "../../xir/xxir.h"

typedef struct XrLspServer XrLspServer;

// A failure leaves the server uninitialized, and the client may try again.
XR_FUNC XrXirStatus xlsp_handle_lc_initialize(XrLspServer *server, XrJsonValue *params, XrJsonValue **result);
XR_FUNC void xlsp_handle_lc_initialized(XrLspServer *server, XrJsonValue *params);

#endif  // XLSP_HANDLERS_LIFECYCLE_H
