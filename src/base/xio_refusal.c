/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xio_refusal.c - The calling thread's last refused file request
 */
#include "xio_refusal.h"

static XR_THREAD_LOCAL int64_t last_refusal;

XR_FUNC void xr_io_refuse(int64_t reason) {
    last_refusal = reason;
}
XR_FUNC int64_t xr_io_refusal(void) {
    return last_refusal;
}
