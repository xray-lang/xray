/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xchecks.h - Assertion and check macros (zero overhead in Release)
 *
 * KEY CONCEPT:
 *   Debug assertions (XR_DCHECK) compile to no-op in Release.
 *   Production checks (XR_CHECK) always execute.
 */

#ifndef XCHECKS_H
#define XCHECKS_H

#include "xdefs.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#if !defined(NDEBUG)
#define XR_DEBUG 1
#else
#define XR_DEBUG 0
#endif

#define XR_DCHECK_IS_ON() XR_DEBUG

// XR_CHECK - Always-on check (Debug + Release)
#define XR_CHECK(cond, msg)                                                                        \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "[FATAL] %s:%d: Check failed: %s\n", __FILE__, __LINE__, msg);         \
            abort();                                                                               \
        }                                                                                          \
    } while (0)

// XR_CHECK_FMT - Always-on check with printf-style formatted message.
// Useful when the failure context needs to embed runtime values (an
// out-of-range index, the offending opcode name, etc.). The format
// string is concatenated with a fixed prefix at the call site, so the
// caller writes only the message portion. The GCC/Clang ##__VA_ARGS__
// extension is required so the macro works with zero variadic args.
#define XR_CHECK_FMT(cond, fmt, ...)                                                               \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "[FATAL] %s:%d: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__);        \
            abort();                                                                               \
        }                                                                                          \
    } while (0)

// XR_DCHECK - Debug-only check (removed in Release)
#if XR_DEBUG
#define XR_DCHECK(cond, msg) XR_CHECK(cond, msg)
#define XR_DCHECK_FMT(cond, fmt, ...) XR_CHECK_FMT(cond, fmt, ##__VA_ARGS__)
#else
#define XR_DCHECK(cond, msg) ((void) 0)
#define XR_DCHECK_FMT(cond, fmt, ...) ((void) 0)
#endif

// Comparison check macros
#if XR_DEBUG
#define XR_DCHECK_EQ(a, b, msg) XR_CHECK((a) == (b), msg)
#define XR_DCHECK_NE(a, b, msg) XR_CHECK((a) != (b), msg)
#define XR_DCHECK_LT(a, b, msg) XR_CHECK((a) < (b), msg)
#define XR_DCHECK_LE(a, b, msg) XR_CHECK((a) <= (b), msg)
#define XR_DCHECK_GT(a, b, msg) XR_CHECK((a) > (b), msg)
#define XR_DCHECK_GE(a, b, msg) XR_CHECK((a) >= (b), msg)
#else
#define XR_DCHECK_EQ(a, b, msg) ((void) 0)
#define XR_DCHECK_NE(a, b, msg) ((void) 0)
#define XR_DCHECK_LT(a, b, msg) ((void) 0)
#define XR_DCHECK_LE(a, b, msg) ((void) 0)
#define XR_DCHECK_GT(a, b, msg) ((void) 0)
#define XR_DCHECK_GE(a, b, msg) ((void) 0)
#endif

// Bounds check: 0 <= index < limit
#define XR_CHECK_BOUNDS(index, limit, msg)                                                         \
    XR_CHECK((int64_t) (index) >= 0 && (uint64_t) (index) < (uint64_t) (limit), msg)

#if XR_DEBUG
#define XR_DCHECK_BOUNDS(index, limit, msg) XR_CHECK_BOUNDS(index, limit, msg)
#else
#define XR_DCHECK_BOUNDS(index, limit, msg) ((void) 0)
#endif

// Compile-time assertions
#if defined(__cplusplus) && __cplusplus >= 201103L
#define XR_STATIC_ASSERT(expr, msg) static_assert(expr, msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#include <assert.h>
#define XR_STATIC_ASSERT(expr, msg) static_assert(expr, msg)
#else
#define XR_STATIC_ASSERT_CONCAT_(a, b) a##b
#define XR_STATIC_ASSERT_CONCAT(a, b) XR_STATIC_ASSERT_CONCAT_(a, b)
#define XR_STATIC_ASSERT(expr, msg)                                                                \
    typedef char XR_STATIC_ASSERT_CONCAT(static_assertion_failed_, __LINE__)[(expr) ? 1 : -1]
#endif

// Unreachable code marker
#ifdef __GNUC__
#define XR_UNREACHABLE() __builtin_unreachable()
#elif defined(_MSC_VER)
#define XR_UNREACHABLE() __assume(0)
#else
#define XR_UNREACHABLE() abort()
#endif

#endif  // XCHECKS_H
