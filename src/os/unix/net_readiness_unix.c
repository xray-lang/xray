/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_readiness.h"
#include "os/os_net_connect.h"

XR_FUNC bool xr_os_net_wake_open(XrOsNetWake *empty) {
    if (!empty || empty->reader != XR_INVALID_SOCKET || empty->writer != XR_INVALID_SOCKET) return false;
    int ends[2];
    if (!xr_os_connect_interrupt_open(ends)) return false;
    *empty = (XrOsNetWake){.reader=ends[0],.writer=ends[1]};
    return true;
}

XR_FUNC void xr_os_net_wake_close(XrOsNetWake *owned) {
    if (!owned) return;
    xr_os_connect_close(&owned->reader);
    xr_os_connect_close(&owned->writer);
}

XR_FUNC bool xr_os_net_wake_signal(const XrOsNetWake *wake) {
    return wake && wake->writer != XR_INVALID_SOCKET && xr_os_connect_interrupt(wake->writer);
}

XR_FUNC bool xr_os_net_wake_drain(const XrOsNetWake *wake) {
    return wake && wake->reader != XR_INVALID_SOCKET && xr_os_connect_drain(wake->reader);
}

XR_FUNC int xr_os_net_poll(XrOsNetPollFd *fds, size_t count, int timeout_ms) {
    return fds && count ? xr_os_connect_poll(fds, count, timeout_ms) : -1;
}
