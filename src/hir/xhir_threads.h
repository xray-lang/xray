/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_threads.h - Which code may call a function that asks for a thread
 */
#ifndef XHIR_THREADS_H
#define XHIR_THREADS_H

#include "xhir_tree.h"

/* What code knows of its thread. Code that knows more may call whatever asks
 * for less. */
typedef enum XrHirThreadLevel {
    XR_HIR_THREAD_ANY,    /* it can run on any thread and move between them */
    XR_HIR_THREAD_PINNED, /* it stays on one thread */
    XR_HIR_THREAD_MAIN    /* it stays on the main thread of the program */
} XrHirThreadLevel;

typedef enum XrHirThreadRule {
    XR_HIR_THREAD_CALL,  /* a call, or a function lent to one, asks for more than the code around it has */
    XR_HIR_THREAD_START, /* only the main thread starts go(main) */
    XR_HIR_THREAD_VALUE, /* the place of a function value does not keep what the function asks for */
    XR_HIR_THREAD_VARIABLE, /* a variable of a library file belongs to the main thread */
    XR_HIR_THREAD_ENTRY  /* '@entry(main)' in a file that a program does not start with */
} XrHirThreadRule;

typedef struct XrHirThreadFault {
    XrHirThreadRule rule;
    XrHirThreadLevel level; /* what is asked for */
    XrHirId node;
    XrHirDefId named;       /* the function or variable that asks, or zero for a value without a name */
    XrHirDefId around;      /* the function or type that `node` stands in, or zero for a statement of the file */
    bool task;              /* the `go` that starts the code here gives it no such thread */
} XrHirThreadFault;

typedef struct XrHirThreadFaults {
    XrHirThreadFault *rows; /* free with xr_compile_resources_free */
    uint32_t count;
} XrHirThreadFaults;

/* What a declaration asks its callers for. */
static inline XrHirThreadLevel xr_hir_thread_level(uint32_t definition_flags) {
    return definition_flags & XR_HIR_DEF_MAIN ? XR_HIR_THREAD_MAIN :
        definition_flags & XR_HIR_DEF_PINNED ? XR_HIR_THREAD_PINNED : XR_HIR_THREAD_ANY;
}

/* Read one module of a program that starts with ENTRY. SCRIPTS has one entry
 * for each module and marks the ones with statements that run as a script, and
 * not only declarations. Every answer comes from a declaration, a written type
 * and the place of an expression, so the body of one function never changes
 * what is said of another. */
XR_FUNC XrCompileResourceStatus xr_hir_threads_check(const XrHirTreeView *view, XrCompileResources *resources,
    XrCompileRequestControl *control, uint32_t module, uint32_t entry, const bool *scripts,
    XrHirThreadFaults *output);

#endif // XHIR_THREADS_H
