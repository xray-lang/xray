/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_observed.h - What checking decided about the written program
 *
 * KEY CONCEPT:
 *   The program tree answers every question about a name or a type. A test
 *   compares it with what checking found at the same place. Only that test
 *   asks for these rows; an ordinary check keeps none of them.
 */
#ifndef XXIR_SOURCE_OBSERVED_H
#define XXIR_SOURCE_OBSERVED_H
#include "xxir_source_query.h"

/* A written name and the declaration that it stands for. */
typedef struct XrXirObservedName {
    XrXirSourceRange at;
    uint32_t target;
} XrXirObservedName;
/* An expression and its type after the conversion that its place asks for. */
typedef struct XrXirObservedValue {
    uint32_t origin; /* syntax node */
    XrXirSourceRange range;
    XrXirType type;
} XrXirObservedValue;
/* A call, placed at the name that is called. */
typedef struct XrXirObservedCall {
    XrXirSourceRange at;
    uint32_t target;         /* zero for a value and for a member that the program does not declare */
    uint32_t receiver_count; /* parameters before the first argument */
    uint32_t argument_count;
    /* Zero-based parameter of each written argument; UINT32_MAX for a spread that fills several. */
    const uint32_t *formals;
} XrXirObservedCall;
typedef struct XrXirSourceObserved {
    const XrXirObservedName *names;
    uint32_t name_count;
    const XrXirObservedValue *values;
    uint32_t value_count;
    const XrXirObservedCall *calls;
    uint32_t call_count;
} XrXirSourceObserved;
/* Empty unless the check was asked to observe. */
XR_FUNC const XrXirSourceObserved *xr_xir_compile_source_snapshot_observed(const XrXirSourceSnapshot *snapshot);
#endif // XXIR_SOURCE_OBSERVED_H
