/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_process.h - Process-owned register VM execution
 */
#ifndef XRBC_PROCESS_H
#define XRBC_PROCESS_H

#include "xrbc.h"

/* Only an entry that owns the process may enable blocking exhaustion exit. */
XR_FUNC XrRbcOutcome *xr_rbc_execution_run_process_owned(XrRbcExecution *, bool receives_temp);

#endif
