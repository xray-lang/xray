/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_source_words.h - What a program can write, whichever tree holds it
 *
 * KEY CONCEPT:
 *   The syntax tree keeps these words as they are written and the program
 *   tree keeps them as they are, so neither has to include the other.
 */

#ifndef XR_SOURCE_WORDS_H
#define XR_SOURCE_WORDS_H

/* Exact source position of one identifier token. The identifier spelling
 * supplies the length, so a separate end position would duplicate data. */
typedef struct XrNameSpan {
    int line;
    int column;
} XrNameSpan;

typedef enum XrThrowsSyntax {
    XR_THROWS_OMITTED,
    XR_THROWS_ERASED,
    XR_THROWS_TYPED
} XrThrowsSyntax;

typedef enum XrSelectArmKind {
    XR_SELECT_RECV,
    XR_SELECT_SEND,
    XR_SELECT_CLOSED,
    XR_SELECT_DEFAULT,
    XR_SELECT_TIMEOUT
} XrSelectArmKind;

/* Value one is the retired linked mode and must never alias isolated. */
typedef enum XrSourceScopeMode {
    XR_SOURCE_SCOPE_NORMAL = 0, XR_SOURCE_SCOPE_ISOLATED = 2
} XrSourceScopeMode;

typedef enum XrCallableRootSyntax {
    XR_CALLABLE_ROOT_OMITTED,
    XR_CALLABLE_ROOT_MAIN,
    XR_CALLABLE_ROOT_SENDABLE,
    XR_CALLABLE_ROOT_PINNED
} XrCallableRootSyntax;

typedef enum XrExternFunctionFlags {
    XR_EXTERN_UNSAFE_BLOCK = 1u,
    XR_EXTERN_SAFE = 2u,
    XR_EXTERN_MAIN = 4u,
    XR_EXTERN_BLOCKS = 8u,
    XR_EXTERN_REENTERS = 16u,
    /* Runs only on the thread of a pinned task, the root or a main task. */
    XR_EXTERN_PINNED = 32u
} XrExternFunctionFlags;

typedef enum AttributeKind {
    ATTR_NONE = 0,
    ATTR_TEST,          /* @test */
    ATTR_TEST_SKIP,     /* @test(skip) */
    ATTR_TEST_TIMEOUT,  /* @test(timeout: N) */
    ATTR_TEST_PANICS,   /* @test(panics: "E0430") */
    ATTR_BEFORE_EACH,   /* @before_each */
    ATTR_AFTER_EACH,    /* @after_each */
    ATTR_BEFORE_ALL,    /* @before_all */
    ATTR_AFTER_ALL,     /* @after_all */
    ATTR_DEPRECATED,    /* @deprecated or @deprecated("message") */
    ATTR_DERIVE,        /* @derive(...) — opt-in generated capability metadata */
    ATTR_INLINE,        /* @inline — request native call-boundary expansion */
    ATTR_NOINLINE,      /* @noinline — preserve a native function boundary */
    ATTR_NATIVE,        /* @native("c_symbol") — library function implemented in C; not a public attribute */
    ATTR_BY_TYPE,       /* @by_type — library function chosen by its type arguments, or @by_type(name, T...)
                         * for what it is when they have this form; not a public attribute */
} AttributeKind;

#endif  // XR_SOURCE_WORDS_H
