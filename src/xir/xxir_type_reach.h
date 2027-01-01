/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_type_reach.h - What code may get to from a value, by the type of the value
 *
 * KEY CONCEPT:
 *   Code that has a value has everything that the value leads to. The declared
 *   types alone say what that can be, so the body of a function that is given
 *   a value never matters.
 */
#ifndef XXIR_TYPE_REACH_H
#define XXIR_TYPE_REACH_H
#include "../types/xcompile_memory.h"
#include "../types/xty_pool.h"

#define XIR_REACH_EVERY_CLASS (UINT32_MAX - 1u)
#define XIR_REACH_ITERATOR (UINT32_MAX - 2u)
/* The objects of the class DECLARATION or of every class, or the storage that
 * holds ELEMENT, or the Iterators of the type ELEMENT. */
typedef struct XirReachTarget {
    uint32_t declaration; /* UINT32_MAX asks for ELEMENT. */
    XrXirType element;    /* XR_XIR_NEVER asks for the Iterators of every type. */
    bool place; /* One value of the type ELEMENT counts as well, wherever it is kept. */
    /* A function, or a value of a type parameter, may hold such an Iterator. */
    bool functions, parameters;
} XirReachTarget;

/* What the types and the classes of one pool say about each other. */
typedef struct XirTypeReach XirTypeReach;

/* Returns the relations of TYPES and keeps them in CACHE for the next question. */
XR_FUNC XirTypeReach *xir_type_reach(const XrXirCompileContext *context, const XrXirTypes *types,
    XirTypeReach **cache, XrXirStatus *status);
XR_FUNC void xir_type_reach_free(XirTypeReach *cache);
/* Whether code that has a value of TYPE may get to the target. A type parameter
 * may stand for a container, but hides every object behind it. */
XR_FUNC bool xir_type_reaches(XirTypeReach *reach, XirReachTarget target, XrXirType type);
/* Whether a function in a value of TYPE gets to the target object when it is
 * given what it asks for. Code that cannot see the type of a value can still
 * pass it on. */
XR_FUNC bool xir_type_reaches_by_running(XirTypeReach *reach, XirReachTarget target, XrXirType type);
#endif // XXIR_TYPE_REACH_H
