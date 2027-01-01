/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hostfault.c - A host that refuses threads and holds name lookups back
 *
 * KEY CONCEPT:
 *   The program under test is the released one. This library is loaded before
 *   it, with DYLD_INSERT_LIBRARIES on macOS and LD_PRELOAD on Linux, and
 *   stands in for two functions of the system.
 *
 *   HOSTFAULT_THREADS=n   the first n threads start, later ones get EAGAIN.
 *   HOSTFAULT_REFUSALS=n  after n refusals threads start again.
 *   HOSTFAULT_GATE=fd     a lookup of a name that starts with "held" waits
 *                         until nobody has the other end of this pipe open,
 *                         and then finds the addresses of localhost.
 *   HOSTFAULT_HELD=fd     gets a line with the name for each lookup that waits.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static atomic_int started, refused;

/* A setting of the test, or OTHERWISE. */
static int setting(const char *name, int otherwise) {
    const char *text = getenv(name);
    return text && *text ? atoi(text) : otherwise;
}

/* True when this start is one that the system refuses. */
static int refuses(void) {
    int allowed = setting("HOSTFAULT_THREADS", -1);
    if (allowed < 0 || atomic_load(&started) < allowed) return 0;
    int limit = setting("HOSTFAULT_REFUSALS", -1);
    if (limit >= 0 && atomic_load(&refused) >= limit) return 0;
    atomic_fetch_add(&refused, 1);
    return 1;
}

static void wait_at_the_gate(const char *name) {
    struct pollfd gate = {.fd = setting("HOSTFAULT_GATE", -1), .events = POLLIN};
    if (gate.fd < 0) return;
    char line[300];
    int length = snprintf(line, sizeof(line), "%s\n", name);
    /* One short write to a pipe is never mixed with another. */
    if (length <= 0 || (size_t)length >= sizeof(line) ||
        write(setting("HOSTFAULT_HELD", -1), line, (size_t)length) != length) abort();
    while (poll(&gate, 1, -1) < 0 && errno == EINTR) {}
}

#ifdef __APPLE__
/* The loader leaves the calls of this library itself alone. */
#define SYSTEM(name) name
#define STANDS_IN(own, name) __attribute__((used, section("__DATA,__interpose"))) \
    static const struct { const void *own_, *name_; } name##_entry = {(const void *)own, (const void *)name}
#else
#define SYSTEM(name) ((__typeof__(&name))dlsym(RTLD_NEXT, #name))
#endif

static int start_thread(pthread_t *thread, const pthread_attr_t *attributes, void *(*body)(void *), void *context) {
    if (refuses()) return EAGAIN;
    int status = SYSTEM(pthread_create)(thread, attributes, body, context);
    if (!status) atomic_fetch_add(&started, 1);
    return status;
}

static int look_up(const char *host, const char *service, const struct addrinfo *hints, struct addrinfo **found) {
    if (host && !strncmp(host, "held", 4)) {
        wait_at_the_gate(host);
        host = "localhost";
    }
    return SYSTEM(getaddrinfo)(host, service, hints, found);
}

#ifdef __APPLE__
STANDS_IN(start_thread, pthread_create);
STANDS_IN(look_up, getaddrinfo);
#else
int pthread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*body)(void *), void *context) {
    return start_thread(thread, attributes, body, context);
}

int getaddrinfo(const char *host, const char *service, const struct addrinfo *hints, struct addrinfo **found) {
    return look_up(host, service, hints, found);
}
#endif
