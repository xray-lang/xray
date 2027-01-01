/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#ifndef XLSP_INITIALIZE_RESULT_H
#define XLSP_INITIALIZE_RESULT_H
#include "xlsp_server.h"
#include "../../base/xjson.h"
/* Names every request that the server answers and no other. Returns a complete
 * owned result or NULL; never a partial tree. */
XR_FUNC XrJsonValue *xlsp_initialize_result(const XlspClientSupport *);
#endif // XLSP_INITIALIZE_RESULT_H
