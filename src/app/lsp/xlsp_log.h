/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_log.h - The log file that XRAY_LSP_LOG names
 */
#ifndef XLSP_LOG_H
#define XLSP_LOG_H
#include "../../base/xdefs.h"

/* Opens the file that the environment names, for appending. Without the
 * variable nothing is opened and nothing is ever written. Call once, before
 * the first thread starts. */
XR_FUNC void xlsp_log_open(void);
XR_FUNC void xlsp_log_close(void);
/* One line with the time of day in UTC. Every thread may call this. */
XR_FUNC void lsp_log(const char *format, ...) XR_PRINTF_FMT(1, 2);
#endif // XLSP_LOG_H
