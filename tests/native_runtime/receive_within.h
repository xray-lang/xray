/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 *
 * receive_within.h - Receive on a test socket, waiting for a limited time
 */
#ifndef XRAY_TEST_RECEIVE_WITHIN_H
#define XRAY_TEST_RECEIVE_WITHIN_H

#include "os/os_net.h"

enum { RECEIVED_NOTHING = -2 };

/* The size of what arrived, -1 on a socket error, RECEIVED_NOTHING when the time ends first. */
static ssize_t receive_within(xr_socket_t socket, void *bytes, size_t size, int wait_ms) {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(socket, &readable);
    struct timeval wait = {.tv_sec = wait_ms / 1000, .tv_usec = (wait_ms % 1000) * 1000};
    const int ready = select((int)socket + 1, &readable, NULL, NULL, &wait);
    if (ready <= 0) return ready ? -1 : RECEIVED_NOTHING;
    return xr_socket_recv(socket, bytes, size);
}

#endif
