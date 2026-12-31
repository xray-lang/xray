/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_native_exec_fd.c - A real launched child cannot inherit a TCP peer
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "os/os_exec_fd.h"
#include "os/os_net.h"
#include "os/os_net_connect.h"
#include "os/os_proc.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "exec fd %d: %s\n", __LINE__, #c); exit(1); } } while (0)
enum { NET_EXEC_FDS = 1024, NET_EXEC_WAIT_MS = 60000 };
#define NET_EXEC_WAIT UINT64_C(60000000000)

typedef struct NetExecProbe {
    const char *executable;
    int listener, accepted;
    uint16_t listener_port, peer_port;
#if !defined(XR_OS_LINUX)
    xr_mutex_t lock;
    xr_cond_t changed;
    bool at_fork, has_socket, at_guard, release_socket;
#endif
} NetExecProbe;

#if !defined(XR_OS_LINUX)
static NetExecProbe *exec_probe;
static _Thread_local unsigned spawn_locks;

static void wait_for(NetExecProbe *probe, const bool *flag) {
    while (!*flag) CHECK(xr_cond_wait_for_ns(&probe->changed, &probe->lock, NET_EXEC_WAIT));
}

static int observed_accept(int socket, struct sockaddr *address, socklen_t *length) {
    int peer = accept(socket, address, length);
    NetExecProbe *probe = exec_probe;
    if (!probe || peer < 0) return peer;
    CHECK(peer >= 3 && peer < NET_EXEC_FDS);
    xr_mutex_lock(&probe->lock);
    probe->has_socket = true;
    xr_cond_broadcast(&probe->changed);
    wait_for(probe, &probe->release_socket);
    xr_mutex_unlock(&probe->lock);
    return peer;
}

static int observed_guard_lock(pthread_mutex_t *guard) {
    if (spawn_locks && ++spawn_locks == 3) {
        NetExecProbe *probe = exec_probe;
        xr_mutex_lock(&probe->lock);
        probe->at_fork = true;
        xr_cond_broadcast(&probe->changed);
        wait_for(probe, &probe->has_socket);
        CHECK(pthread_mutex_trylock(guard) == EBUSY);
        probe->at_guard = true;
        xr_cond_broadcast(&probe->changed);
        xr_mutex_unlock(&probe->lock);
    }
    return pthread_mutex_lock(guard);
}

/* Only the test intercepts the two boundaries. The child is spawned and
 * execs through the production launcher, with a real accepted descriptor. */
#define accept observed_accept
#define pthread_mutex_lock observed_guard_lock
#include "os/unix/exec_fd_unix.c"
#undef pthread_mutex_lock
#undef accept
#endif

static uint16_t socket_port(int owner, bool remote) {
    struct sockaddr_in address = {0};
    socklen_t length = sizeof(address);
    int result = remote ? getpeername(owner, (struct sockaddr *)&address, &length) :
        getsockname(owner, (struct sockaddr *)&address, &length);
    return result == 0 && address.sin_family == AF_INET ? ntohs(address.sin_port) : 0;
}

/* connect() can complete before a nonblocking accept is ready. A transient
 * refusal must never arm the fork barrier with an invalid descriptor. */
static int accept_probe_peer(int listener) {
    const uint64_t start = xr_time_monotonic_ms();
    for (;;) {
        const uint64_t elapsed = xr_time_monotonic_ms() - start;
        CHECK(elapsed < NET_EXEC_WAIT_MS);
        struct pollfd readiness = {.fd=listener,.events=POLLIN};
        const int ready = xr_os_connect_poll(&readiness, 1, NET_EXEC_WAIT_MS - (int)elapsed);
        if (ready == 0) continue;
        CHECK(ready == 1);
        CHECK((readiness.revents & POLLIN) != 0);
        const int peer = xr_os_exec_accept(listener);
        if (peer >= 0) return peer;
        CHECK(errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK);
    }
}

XR_FUNC int test_native_exec_fd_child(const char *local_port, const char *remote_port) {
    const uint16_t local = (uint16_t)strtoul(local_port, NULL, 10);
    const uint16_t remote = (uint16_t)strtoul(remote_port, NULL, 10);
    for (int fd = 3; fd < NET_EXEC_FDS; ++fd)
        if (socket_port(fd, false) == local && socket_port(fd, true) == remote) return 1;
    return 0;
}

static void *spawn_probe_child(void *context) {
    NetExecProbe *probe = context;
    char local[16], remote[16];
    CHECK(snprintf(local, sizeof(local), "%u", (unsigned)probe->listener_port) > 0);
    CHECK(snprintf(remote, sizeof(remote), "%u", (unsigned)probe->peer_port) > 0);
    const char *args[] = {probe->executable, "--check-accepted-fd", local, remote, NULL};
    XrProcSpawnOptions options = {.memory=xr_proc_system_memory()};
    XrProcId child = XR_PROC_INVALID;
#if !defined(XR_OS_LINUX)
    /* This launcher takes the guard once for its blocking report pipe and
     * once at fork. Arrange the race at the second acquisition. */
    spawn_locks = 1;
#endif
    CHECK(xr_proc_spawn(probe->executable, args, &options, &child) == XR_PROC_OK);
    int exit_code = -1;
    CHECK(xr_proc_wait(child, &exit_code) == 0 && exit_code == 0);
    return NULL;
}

#if !defined(XR_OS_LINUX)
static void *drive_probe_accept(void *context) {
    NetExecProbe *probe = context;
    probe->accepted = accept_probe_peer(probe->listener);
    CHECK(probe->accepted >= 0);
    return NULL;
}
#endif

XR_FUNC void test_native_exec_fd(const char *executable) {
    NetExecProbe probe = {.executable=executable,.listener=xr_os_exec_stream_socket(AF_INET),.accepted=-1};
    CHECK(probe.listener >= 0);
    struct sockaddr_in local = {.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    CHECK(bind(probe.listener, (const struct sockaddr *)&local, sizeof(local)) == 0);
    CHECK(listen(probe.listener, 1) == 0);
    probe.listener_port = socket_port(probe.listener, false);
    CHECK(probe.listener_port > 0);
    local.sin_port = htons(probe.listener_port);
    int peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(peer >= 0 && fcntl(peer, F_SETFD, FD_CLOEXEC) == 0);
    CHECK(connect(peer, (const struct sockaddr *)&local, sizeof(local)) == 0);
    probe.peer_port = socket_port(peer, false);
    CHECK(probe.peer_port > 0);
#if defined(XR_OS_LINUX)
    probe.accepted = accept_probe_peer(probe.listener);
    CHECK(probe.accepted >= 3 && probe.accepted < NET_EXEC_FDS);
    (void)spawn_probe_child(&probe);
#else
    xr_mutex_init(&probe.lock);
    xr_cond_init(&probe.changed);
    exec_probe = &probe;
    xr_thread_t launcher, accepter;
    CHECK(xr_thread_create(&launcher, spawn_probe_child, &probe));
    xr_mutex_lock(&probe.lock);
    wait_for(&probe, &probe.at_fork);
    CHECK(xr_thread_create(&accepter, drive_probe_accept, &probe));
    wait_for(&probe, &probe.at_guard);
    probe.release_socket = true;
    xr_cond_broadcast(&probe.changed);
    xr_mutex_unlock(&probe.lock);
    CHECK(xr_thread_join(accepter, NULL) == 0 && xr_thread_join(launcher, NULL) == 0);
    exec_probe = NULL;
    xr_cond_destroy(&probe.changed);
    xr_mutex_destroy(&probe.lock);
#endif
    CHECK(socket_port(probe.accepted, true) == probe.peer_port);
    CHECK((fcntl(probe.accepted, F_GETFD, 0) & FD_CLOEXEC) != 0);
    CHECK((fcntl(probe.accepted, F_GETFL, 0) & O_NONBLOCK) != 0);
    CHECK(close(probe.accepted) == 0 && close(peer) == 0 && close(probe.listener) == 0);
}
