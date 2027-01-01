/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_net_tls_present.c - The net library reports that the product has TLS
 *
 * KEY CONCEPT:
 *   A file of its own, so that a program can ask without linking the provider.
 */
#include "xray_native_entries.h"

XRAY_API bool xrt_net_has_tls(uint32_t source) {
    (void)source;
    return true;
}
