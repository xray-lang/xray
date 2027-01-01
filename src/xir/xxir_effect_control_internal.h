/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_control_internal.h - Owned projections of numeric semantic summaries
 *
 * KEY CONCEPT:
 *   Numeric equations produce control facts and causes once.
 *   Retained projections own values independently of all body storage.
 */
#ifndef XXIR_EFFECT_CONTROL_INTERNAL_H
#define XXIR_EFFECT_CONTROL_INTERNAL_H

#include "xxir.h"

struct XrXirEffects;

/* What a function that waits by itself does. */
typedef enum XirWaitCause {
    XIR_WAIT_OPERATION, /* it runs an operation that waits */
    XIR_WAIT_FUNCTION,  /* it calls a function whose type allows a wait */
    XIR_WAIT_ITERATOR   /* it takes from an iterator whose producer is not known */
} XirWaitCause;
/* What a function that takes memory by itself does. */
typedef enum XirMemoryCause {
    XIR_MEMORY_FREE, /* nothing that takes memory */
    XIR_MEMORY_STRING, XIR_MEMORY_CONTAINER, XIR_MEMORY_OBJECT, XIR_MEMORY_ERROR, XIR_MEMORY_ITERATOR, XIR_MEMORY_TASK,
    XIR_MEMORY_COPY,
    XIR_MEMORY_REPLACED,  /* it records an error that a `defer` can still replace with a panic */
    XIR_MEMORY_WRITE,     /* it writes to a container whose storage another value can share */
    XIR_MEMORY_KEY,       /* it finds a key with functions that are not known */
    XIR_MEMORY_CLOSURE,   /* it makes a function value that keeps what it captures */
    XIR_MEMORY_SLICE,     /* it takes a slice of a fixed array */
    XIR_MEMORY_FUNCTION,  /* it calls a function value of which nothing is known */
    XIR_MEMORY_INTERFACE, /* it calls a method of an interface */
    XIR_MEMORY_NATIVE,    /* the runtime implements it, and does not say that it takes none */
    XIR_MEMORY_FOREIGN    /* it is a function of C */
} XirMemoryCause;
typedef struct XirSuspendCauseStep {
    uint32_t function, instruction, callee, parameter;
    bool terminal, parameter_dependency;
    XirWaitCause cause; /* of the last step */
    XirMemoryCause memory; /* of the last step, if the promise is about memory */
} XirSuspendCauseStep;
/* A promise that a call does not wait or takes no memory, and what breaks it.
 * The names below are those of a wait. */
typedef enum XirSyncFailureKind {
    XIR_SYNC_KEPT,
    XIR_SYNC_PROMISE,  /* FUNCTION promises never to wait */
    XIR_SYNC_VALUE,    /* INSTRUCTION gives a type that never waits to a function that may */
    XIR_SYNC_ARGUMENT, /* INSTRUCTION passes such a function for PARAMETER of CALLEE */
    XIR_SYNC_OVERRIDE, /* FUNCTION waits, CALLEE that it overrides does not. PARAMETER names a callback that it waits for */
    XIR_SYNC_OVERRIDE_PARAMETER,       /* FUNCTION takes no waiting callback for PARAMETER, CALLEE takes one */
    XIR_SYNC_IMPLEMENTATION,           /* The same two for method MEMBER of INTERFACE */
    XIR_SYNC_IMPLEMENTATION_PARAMETER
} XirSyncFailureKind;
typedef struct XirSyncFailure {
    XirSyncFailureKind kind;
    uint32_t function, instruction, callee, parameter, interface, member;
    uint32_t cause;  /* private to the effects; see xir_effects_sync_trace */
    uint32_t origin; /* the instruction of CALLEE that asks for a callback that never waits, or UINT32_MAX */
    bool contents;   /* PARAMETER is a captured variable, and what it holds is meant */
    bool memory;     /* The promise is that a call takes no memory. */
} XirSyncFailure;
/* The first broken promise in the program. Its kind is KEPT if there is none. */
XR_FUNC XrXirStatus xir_effects_sync_failure(const struct XrXirEffects *effects, XirSyncFailure *output);

typedef XrXirStatus (*XirSuspendCauseVisitor)(void *, const XirSuspendCauseStep *);
/* Consumers borrow the immutable numeric owner only during this call. The trace
 * starts at one call of the function, or at its nearest cause when INSTRUCTION
 * is UINT32_MAX. An instruction that is not a known suspending call has none. */
XR_FUNC XrXirStatus xir_effects_suspend_trace(const struct XrXirEffects *effects,
    uint32_t function, uint32_t instruction, XirSuspendCauseVisitor visit, void *context, XrCompileRequestControl *control);

/* Explains why the function of the broken promise waits, or takes memory.
 * Nothing is visited if only a type says so. */
XR_FUNC XrXirStatus xir_effects_sync_trace(const struct XrXirEffects *effects, XirSuspendCauseVisitor visit,
    void *context, XrCompileRequestControl *control);

/* What one instruction may do to its task. */
typedef enum XirInstructionEffect {
    XIR_INSTRUCTION_SUSPENDS = 1,
    XIR_INSTRUCTION_SPAWNS = 2
} XirInstructionEffect;

#endif // XXIR_EFFECT_CONTROL_INTERNAL_H
