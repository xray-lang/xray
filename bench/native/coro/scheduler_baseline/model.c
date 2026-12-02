/* Single-worker stackless scheduling model. A ready task goes into the LIFO
 * slot and displaces its predecessor into the FIFO. The model has no RC,
 * cancellation, cross-worker synchronization or native coroutine ABI. */
#ifndef XR_OS_WINDOWS
#define _POSIX_C_SOURCE 200809L
#endif
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef XR_OS_WINDOWS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

enum {
    DONE = 0,
    PENDING = 1
};
typedef struct Task Task;
typedef int (*Resume)(Task *);
typedef struct Chan {
    Task *recv_waiter, *send_waiter;
    int64_t send_val;
} Chan;
struct Task {
    Resume resume;
    int pc, done;
    /* Keep the worker state word in the original measured allocation layout. */
    uint32_t state_reserved;
    int64_t i, n, acc, v, result;
    Chan *a, *b;
    Task *joiner;
};

#define QCAP (1u << 21)
static Task *q[QCAP];
static size_t qh, qt;
static Task *lifo;

static inline void push(Task *t) {
    if (qt - qh == QCAP) {
        fputs("run queue overflow\n", stderr);
        exit(1);
    }
    q[qt++ & (QCAP - 1)] = t;
}
static inline void wake(Task *t) {
    if (lifo)
        push(lifo);
    lifo = t;
}
static inline Task *next(void) {
    Task *t = lifo;
    if (t) {
        lifo = NULL;
        return t;
    }
    return qh == qt ? NULL : q[qh++ & (QCAP - 1)];
}
static void run(void) {
    Task *t;
    while ((t = next())) {
        t->resume(t);
    }
}
static inline int chan_send(Chan *c, Task *self, int64_t v) {
    Task *r = c->recv_waiter;
    if (r) {
        c->recv_waiter = NULL;
        r->v = v;
        wake(r);
        return 1;
    }
    if (c->send_waiter != NULL) {
        fputs("multiple waiting senders\n", stderr);
        exit(1);
    }
    c->send_waiter = self;
    c->send_val = v;
    return 0;
}
static inline int chan_recv(Chan *c, Task *self, int64_t *out) {
    Task *s = c->send_waiter;
    if (s) {
        c->send_waiter = NULL;
        *out = c->send_val;
        wake(s);
        return 1;
    }
    if (c->recv_waiter != NULL) {
        fputs("multiple waiting receivers\n", stderr);
        exit(1);
    }
    c->recv_waiter = self;
    return 0;
}

static int task_a(Task *t) {
    int64_t v;
    switch (t->pc) {
        case 0:
            t->i = 0;
        loop:
            if (t->i >= t->n) {
                t->done = 1;
                return DONE;
            }
            if (!chan_send(t->a, t, t->i)) {
                t->pc = 1;
                return PENDING;
            }
        case 1:
            if (!chan_recv(t->b, t, &v)) {
                t->pc = 2;
                return PENDING;
            }
            t->acc += v;
            t->i++;
            goto loop;
        case 2:
            t->acc += t->v;
            t->i++;
            goto loop;
    }
    return DONE;
}
static int task_b(Task *t) {
    int64_t v;
    switch (t->pc) {
        case 0:
            t->i = 0;
        loop:
            if (t->i >= t->n) {
                t->done = 1;
                return DONE;
            }
            if (!chan_recv(t->a, t, &v)) {
                t->pc = 1;
                return PENDING;
            }
            t->v = v;
        case 1:
            if (!chan_send(t->b, t, t->v + 1)) {
                t->pc = 2;
                return PENDING;
            }
        case 2:
            t->i++;
            goto loop;
    }
    return DONE;
}

static int child(Task *t) {
    t->result = t->i + 1;
    t->done = 1;
    if (t->joiner) {
        Task *j = t->joiner;
        t->joiner = NULL;
        wake(j);
    }
    return DONE;
}
static Task **kids;
static int spawner(Task *t) {
    switch (t->pc) {
        case 0:
            for (int64_t k = 0; k < t->n; k++) {
                Task *c = calloc(1, sizeof(Task));
                if (c == NULL) {
                    perror("task allocation");
                    exit(1);
                }
                c->resume = child;
                c->i = k;
                kids[k] = c;
                push(c);
            }
            t->i = 0;
        loop:
            if (t->i >= t->n) {
                t->done = 1;
                return DONE;
            }
            if (!kids[t->i]->done) {
                kids[t->i]->joiner = t;
                t->pc = 1;
                return PENDING;
            }
        case 1:
            t->acc += kids[t->i]->result;
            free(kids[t->i]);
            t->i++;
            goto loop;
    }
    return DONE;
}

static double now_ns(void) {
#ifdef XR_OS_WINDOWS
    LARGE_INTEGER value, frequency;
    if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&value))
        exit(1);
    return (double) value.QuadPart * 1.0e9 / frequency.QuadPart;
#else
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0)
        exit(1);
    return (double) t.tv_sec * 1.0e9 + t.tv_nsec;
#endif
}

int main(int argc, char **argv) {
    if (argc != 3)
        return 2;
    char *end = NULL;
    int64_t n = strtoll(argv[2], &end, 10);
    if (!*argv[2] || *end || n < 1 || n > QCAP - 2)
        return 2;
    int64_t sum = 0;
    const char *unit;
    double start;
    if (strcmp(argv[1], "spawn") == 0) {
        Task root = {.resume = spawner, .n = n};
        start = now_ns();
        kids = calloc((size_t) n, sizeof(*kids));
        if (kids == NULL)
            return 1;
        push(&root);
        run();
        if (!root.done)
            return 1;
        sum = root.acc;
        free(kids);
        unit = "ns/task";
    } else if (strcmp(argv[1], "ping") == 0) {
        Chan requests = {0}, replies = {0};
        Task initiator = {.resume = task_a, .n = n, .a = &requests, .b = &replies};
        Task responder = {.resume = task_b, .n = n, .a = &requests, .b = &replies};
        start = now_ns();
        push(&initiator);
        push(&responder);
        run();
        if (!initiator.done || !responder.done || requests.send_waiter || requests.recv_waiter ||
            replies.send_waiter || replies.recv_waiter)
            return 1;
        sum = initiator.acc;
        unit = "ns/roundtrip";
    } else
        return 2;
    double elapsed = now_ns() - start;
    if (sum != n * (n + 1) / 2 || elapsed <= 0)
        return 1;
    printf("{\"value\":%.9g,\"unit\":\"%s\",\"checksum\":%" PRId64
           ",\"details\":{\"model_task_record_bytes\":%zu}}\n",
           elapsed / (double) n, unit, sum, sizeof(Task));
    return 0;
}
