/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_readiness.h"
#include "os/os_thread.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct Waiter {
    XrOsNetPollFd observed[2];
    xr_mutex_t lock;
    xr_cond_t entered;
    bool waiting;
} Waiter;

static void *wait_for_signal(void *context) {
    Waiter *waiter = context;
    xr_mutex_lock(&waiter->lock);
    waiter->waiting = true;
    xr_cond_signal(&waiter->entered);
    xr_mutex_unlock(&waiter->lock);
    CHECK(xr_os_net_poll(waiter->observed, 2, 5000) == 1);
    return NULL;
}

static void check_private(xr_socket_t socket) {
#ifdef XR_OS_WINDOWS
    DWORD flags = 0;
    CHECK(GetHandleInformation((HANDLE)socket, &flags) && !(flags & HANDLE_FLAG_INHERIT));
#else
    int flags = fcntl(socket, F_GETFD);
    CHECK(flags >= 0 && (flags & FD_CLOEXEC));
#endif
}

int main(void) {
    XrOsNetWake signalled = XR_OS_NET_WAKE_EMPTY, idle = XR_OS_NET_WAKE_EMPTY;
    CHECK(!xr_os_net_wake_signal(&signalled) && !xr_os_net_wake_drain(&signalled));
    CHECK(xr_os_net_wake_open(&signalled) && xr_os_net_wake_open(&idle));
    xr_socket_t read_socket = signalled.reader, write_socket = signalled.writer;
    CHECK(!xr_os_net_wake_open(&signalled) && signalled.reader == read_socket && signalled.writer == write_socket);
    check_private(signalled.reader);
    check_private(signalled.writer);
    check_private(idle.reader);
    check_private(idle.writer);
    XrOsNetPollFd output = {.fd=signalled.writer,.events=XR_OS_NET_POLL_WRITE};
    CHECK(xr_os_net_poll(&output, 1, 0) == 1 && (output.revents & XR_OS_NET_POLL_WRITE));
    Waiter waiter = {.observed={
        {.fd=signalled.reader,.events=XR_OS_NET_POLL_READ},
        {.fd=idle.reader,.events=XR_OS_NET_POLL_READ}}};
    CHECK(xr_os_net_poll(waiter.observed, 2, 0) == 0);
    xr_mutex_init(&waiter.lock);
    xr_cond_init(&waiter.entered);
    xr_thread_t worker;
    CHECK(xr_thread_create(&worker, wait_for_signal, &waiter));
    xr_mutex_lock(&waiter.lock);
    while (!waiter.waiting) xr_cond_wait(&waiter.entered, &waiter.lock);
    xr_mutex_unlock(&waiter.lock);
    CHECK(xr_os_net_wake_signal(&signalled));
    CHECK(xr_thread_join(worker, NULL) == 0);
    CHECK(waiter.observed[0].fd == read_socket && (waiter.observed[0].revents & XR_OS_NET_POLL_READ));
    CHECK(waiter.observed[1].fd == idle.reader && !waiter.observed[1].revents);
    xr_cond_destroy(&waiter.entered);
    xr_mutex_destroy(&waiter.lock);
    CHECK(xr_os_net_wake_drain(&signalled) && xr_os_net_wake_drain(&idle));
    CHECK(xr_os_net_poll(waiter.observed, 2, 0) == 0);
    xr_os_net_wake_close(&signalled);
    xr_os_net_wake_close(&signalled);
    CHECK(signalled.reader == XR_INVALID_SOCKET && signalled.writer == XR_INVALID_SOCKET);
    CHECK(!xr_os_net_wake_signal(&signalled) && !xr_os_net_wake_drain(&signalled));
    /* Closing one owner leaves the other provider acquisition intact. */
    CHECK(xr_os_net_wake_signal(&idle));
    CHECK(xr_os_net_poll(&waiter.observed[1], 1, 1000) == 1);
    CHECK(xr_os_net_wake_drain(&idle));
    xr_os_net_wake_close(&idle);
    CHECK(idle.reader == XR_INVALID_SOCKET && idle.writer == XR_INVALID_SOCKET);
    return 0;
}
