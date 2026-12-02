/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * model.c - Synchronous calls under four physical calling conventions.
 *
 * A runtime trip value keeps the suspension branch live. A trip reifies
 * caller frames and unwinds the synchronous stack. The allocation and saved
 * values are checked separately from the timed, never-suspending workload.
 */
#ifndef BENCH_WINDOWS
#define _POSIX_C_SOURCE 200809L
#endif
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef BENCH_WINDOWS
#include <windows.h>
#else
#include <time.h>
#endif

#define PLAIN 0
#define OUT_PARAM 1
#define CONTEXT_FLAG 2
#define STRUCT_RETURN 3

enum { ARRAY_SIZE = 65536 };
static uint64_t data[ARRAY_SIZE], trip;
static const uint64_t bias = 12345;

/* In a separate object so varying its size moves the subsequent text without
 * inserting any instructions in the timed functions. */
void abi_layout_pad(void);

typedef struct Frame {
    struct Frame *child;
    unsigned pc;
    uint64_t index, partial;
} Frame;

typedef struct {
    Frame *frames;
    bool pending;
} Context;

#ifdef _MSC_VER
#define COLD_SAVE __declspec(noinline)
#else
#define COLD_SAVE __attribute__((noinline, cold))
#endif

static COLD_SAVE void save(Context *ctx, unsigned pc, uint64_t index, uint64_t partial) {
    Frame *f = malloc(sizeof(*f));
    if (!f)
        abort();
    *f = (Frame){ctx->frames, pc, index, partial};
    ctx->frames = f;
}

/* fib has unrestricted inlining in all builds, including the ordinary C
 * control. Artificially suppressing recursive inlining changes that control. */
#if ABI == PLAIN
typedef uint64_t (*Handler)(const uint64_t *, uint64_t);

static uint64_t handler(const uint64_t *env, uint64_t x) {
    return x + *env;
}

static uint64_t fib(uint64_t n) {
    if (n < 2)
        return n;
    uint64_t left = fib(n - 1);
    return left + fib(n - 2);
}
#elif ABI == OUT_PARAM
typedef bool (*Handler)(Context *, const uint64_t *, uint64_t, uint64_t *);

static bool handler(Context *ctx, const uint64_t *env, uint64_t x, uint64_t *out) {
    (void)ctx;
    if (x == trip)
        return true;
    *out = x + *env;
    return false;
}

static bool fib(Context *ctx, uint64_t n, uint64_t *out) {
    if (n < 2) {
        if (n == trip)
            return true;
        *out = n;
        return false;
    }
    uint64_t left, right;
    if (fib(ctx, n - 1, &left)) {
        save(ctx, 1, n, 0);
        return true;
    }
    if (fib(ctx, n - 2, &right)) {
        save(ctx, 2, n, left);
        return true;
    }
    *out = left + right;
    return false;
}
#elif ABI == CONTEXT_FLAG
typedef uint64_t (*Handler)(Context *, const uint64_t *, uint64_t);

static uint64_t handler(Context *ctx, const uint64_t *env, uint64_t x) {
    if (x == trip) {
        ctx->pending = true;
        return 0;
    }
    return x + *env;
}

static uint64_t fib(Context *ctx, uint64_t n) {
    if (n < 2) {
        if (n == trip) {
            ctx->pending = true;
            return 0;
        }
        return n;
    }
    uint64_t left = fib(ctx, n - 1);
    if (ctx->pending) {
        save(ctx, 1, n, 0);
        return 0;
    }
    uint64_t right = fib(ctx, n - 2);
    if (ctx->pending) {
        save(ctx, 2, n, left);
        return 0;
    }
    return left + right;
}
#elif ABI == STRUCT_RETURN
typedef struct {
    uint64_t value, pending;
} Result;
typedef Result (*Handler)(Context *, const uint64_t *, uint64_t);

static Result handler(Context *ctx, const uint64_t *env, uint64_t x) {
    (void)ctx;
    if (x == trip)
        return (Result){0, 1};
    return (Result){x + *env, 0};
}

static Result fib(Context *ctx, uint64_t n) {
    if (n < 2)
        return n == trip ? (Result){0, 1} : (Result){n, 0};
    Result left = fib(ctx, n - 1);
    if (left.pending) {
        save(ctx, 1, n, 0);
        return left;
    }
    Result right = fib(ctx, n - 2);
    if (right.pending) {
        save(ctx, 2, n, left.value);
        return right;
    }
    return (Result){left.value + right.value, 0};
}
#else
#error Unknown call ABI
#endif

static Handler volatile stored = handler;

static inline bool invoke(Handler fn, Context *ctx, uint64_t x, uint64_t *out) {
#if ABI == PLAIN
    (void)ctx;
    *out = fn(&bias, x);
    return false;
#elif ABI == OUT_PARAM
    return fn(ctx, &bias, x, out);
#elif ABI == CONTEXT_FLAG
    *out = fn(ctx, &bias, x);
    return ctx->pending;
#else
    Result result = fn(ctx, &bias, x);
    *out = result.value;
    return result.pending != 0;
#endif
}

static uint64_t run_fib(Context *ctx, uint64_t n) {
#if ABI == PLAIN
    (void)ctx;
    return fib(n);
#elif ABI == OUT_PARAM
    uint64_t value;
    return fib(ctx, n, &value) ? 0 : value;
#elif ABI == CONTEXT_FLAG
    return fib(ctx, n);
#else
    return fib(ctx, n).value;
#endif
}

static uint64_t run_stored(Context *ctx, uint64_t n) {
    Handler fn = stored;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < n; ++i) {
        uint64_t value;
        if (invoke(fn, ctx, i, &value)) {
            save(ctx, 3, i, sum);
            return 0;
        }
        sum += value;
    }
    return sum;
}

static uint64_t run_rare(Context *ctx, uint64_t passes) {
    Handler fn = stored;
    uint64_t sum = 0;
    for (uint64_t pass = 0; pass < passes; ++pass) {
        for (unsigned i = 0; i < ARRAY_SIZE; ++i) {
            uint64_t x = data[i];
            if ((x & 4095) == 0) {
                uint64_t value;
                if (invoke(fn, ctx, x, &value)) {
                    save(ctx, 4, pass * ARRAY_SIZE + i, sum);
                    return 0;
                }
                sum += value;
            }
            sum += x * 31 + (x >> 7);
        }
    }
    return sum;
}

typedef uint64_t (*Workload)(Context *, uint64_t);
static Workload volatile workloads[] = {run_fib, run_stored, run_rare};

static uint64_t ticks(void) {
#ifdef BENCH_WINDOWS
    LARGE_INTEGER t;
    if (!QueryPerformanceCounter(&t))
        abort();
    return (uint64_t)t.QuadPart;
#else
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t))
        abort();
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
#endif
}

static uint64_t nanoseconds(uint64_t elapsed) {
#ifdef BENCH_WINDOWS
    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency))
        abort();
    return (uint64_t)((double)elapsed * 1e9 / (double)frequency.QuadPart);
#else
    return elapsed;
#endif
}

int main(int argc, char **argv) {
    if (argc != 4)
        return 2;
    unsigned k;
    if (!strcmp(argv[1], "fib"))
        k = 0;
    else if (!strcmp(argv[1], "stored"))
        k = 1;
    else if (!strcmp(argv[1], "rare"))
        k = 2;
    else
        return 2;
    uint64_t n = strtoull(argv[2], NULL, 10);
    trip = strtoull(argv[3], NULL, 10);
    if (!n || (k == 0 && n > 44))
        return 2;
    if (k == 2) {
        uint64_t seed = UINT64_C(88172645463325252);
        for (unsigned i = 0; i < ARRAY_SIZE; ++i) {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            data[i] = seed >> 8;
        }
    }

    abi_layout_pad();
    Context ctx = {0};
    Workload work = workloads[k];
    uint64_t start = ticks();
    uint64_t value = work(&ctx, n);
    uint64_t elapsed = nanoseconds(ticks() - start);

    unsigned frames = 0;
    uint64_t digest = 0;
    while (ctx.frames) {
        Frame *f = ctx.frames;
        ctx.frames = f->child;
        digest = ((digest * 31 + f->pc) * 31 + f->index) * 31 + f->partial;
        ++frames;
        free(f);
    }
    printf("%" PRIu64 " %" PRIu64 " %u %" PRIu64 " %" PRIuPTR " %" PRIuPTR "\n",
           elapsed, value, frames, digest, (uintptr_t)work % 4096,
           (k == 0 ? (uintptr_t)fib : (uintptr_t)work) % 4096);
    return 0;
}
