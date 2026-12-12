/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * exec_fd_unix.c - Set CLOEXEC before a descriptor can reach a launched child
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "os/os_exec_fd.h"
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#if !defined(XR_OS_LINUX)
#include "base/xchecks.h"
#include <pthread.h>

/* Darwin lacks atomic socket and pipe creation flags. The same guard
 * covers creation through fcntl and the parent's real fork. */
static pthread_mutex_t exec_fd_guard = PTHREAD_MUTEX_INITIALIZER;

static void exec_fd_lock(void) {
    XR_CHECK(pthread_mutex_lock(&exec_fd_guard) == 0, "acquire the fork descriptor guard");
}

static void exec_fd_unlock(void) {
    int error = errno;
    XR_CHECK(pthread_mutex_unlock(&exec_fd_guard) == 0, "release the fork descriptor guard");
    errno = error;
}

static bool exec_fd_configure(int fd, bool nonblocking) {
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) return false;
    if (!nonblocking) return true;
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static void exec_fd_discard(int fd) {
    int error = errno;
    (void)close(fd);
    errno = error;
}

static int exec_socket_finish(int socket) {
    if (socket >= 0 && !exec_fd_configure(socket, true)) {
        exec_fd_discard(socket);
        socket = -1;
    }
    exec_fd_unlock();
    return socket;
}
#endif

XR_FUNC int xr_os_exec_stream_socket(int family) {
#if defined(XR_OS_LINUX)
    return socket(family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, IPPROTO_TCP);
#else
    exec_fd_lock();
    return exec_socket_finish(socket(family, SOCK_STREAM, IPPROTO_TCP));
#endif
}

XR_FUNC int xr_os_exec_datagram_socket(int family) {
#if defined(XR_OS_LINUX)
    return socket(family, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, IPPROTO_UDP);
#else
    exec_fd_lock();
    return exec_socket_finish(socket(family, SOCK_DGRAM, IPPROTO_UDP));
#endif
}

XR_FUNC int xr_os_exec_accept(int listener) {
#if defined(XR_OS_LINUX)
    return accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
#else
    exec_fd_lock();
    return exec_socket_finish(accept(listener, NULL, NULL));
#endif
}

XR_FUNC bool xr_os_exec_pipe(int ends[2], bool nonblocking) {
    int pair[2];
#if defined(XR_OS_LINUX)
    int flags = O_CLOEXEC | (nonblocking ? O_NONBLOCK : 0);
    if (pipe2(pair, flags) != 0) return false;
#else
    exec_fd_lock();
    bool opened = pipe(pair) == 0;
    if (opened && (!exec_fd_configure(pair[0], nonblocking) || !exec_fd_configure(pair[1], nonblocking))) {
        exec_fd_discard(pair[0]);
        exec_fd_discard(pair[1]);
        opened = false;
    }
    exec_fd_unlock();
    if (!opened) return false;
#endif
    ends[0] = pair[0];
    ends[1] = pair[1];
    return true;
}

XR_FUNC pid_t xr_os_exec_fork(void) {
#if defined(XR_OS_LINUX)
    return fork();
#else
    exec_fd_lock();
    pid_t pid = fork();
    /* The child keeps its private copy locked until exec or exit. */
    if (pid != 0) exec_fd_unlock();
    return pid;
#endif
}
