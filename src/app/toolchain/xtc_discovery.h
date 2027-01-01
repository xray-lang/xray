/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xtc_discovery.h - Search for an executable on PATH
 */

#ifndef XTC_DISCOVERY_H
#define XTC_DISCOVERY_H

#include "xtc_model.h"
#include "xtc_process.h"

XR_FUNC bool xtc_find_executable(const char *program, char *out, size_t out_size);

#endif /* XTC_DISCOVERY_H */
