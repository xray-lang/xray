/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_handlers_textdoc.h - Notifications that keep the open texts in step
 */

#ifndef XLSP_HANDLERS_TEXTDOC_H
#define XLSP_HANDLERS_TEXTDOC_H

#include "../../base/xjson.h"

typedef struct XrLspServer XrLspServer;

XR_FUNC void xlsp_handle_td_did_open(XrLspServer *server, XrJsonValue *params);
XR_FUNC void xlsp_handle_td_did_change(XrLspServer *server, XrJsonValue *params);
XR_FUNC void xlsp_handle_td_did_close(XrLspServer *server, XrJsonValue *params);

#endif  // XLSP_HANDLERS_TEXTDOC_H
