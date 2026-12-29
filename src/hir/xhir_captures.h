/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_captures.h - What the functions of a script use of its bindings
 *
 * KEY CONCEPT:
 *   A function of the entry file can use the bindings of the script, itself or
 *   through another function that it names. A call also takes the bindings of
 *   just the defaults that it evaluates. Captures decide where a function can
 *   run, when it can first be called and which bindings outlive a statement.
 */
#ifndef XHIR_CAPTURES_H
#define XHIR_CAPTURES_H

#include "xhir_tree.h"

typedef struct XrHirCaptures XrHirCaptures;

typedef enum XrHirCaptureScope {
    XR_HIR_CAPTURE_BODY,
    XR_HIR_CAPTURE_DECLARATION
} XrHirCaptureScope;

typedef enum XrHirCaptureRule {
    XR_HIR_CAPTURE_EARLY,    /* a statement reaches a binding that has no value yet */
    XR_HIR_CAPTURE_TYPE,     /* a member of a type reaches a binding of the script */
    XR_HIR_CAPTURE_EXPORTED  /* a function that other modules can call does */
} XrHirCaptureRule;

/* A use that a rule refuses. `node` names the binding, or the function that
 * leads to it. */
typedef struct XrHirCaptureFault {
    XrHirCaptureRule rule;
    XrHirId node;
    XrHirDefId binding;
    XrHirId origin; /* the body or parameter default used here, zero for a binding */
} XrHirCaptureFault;

/* The rows stand until the next question. */
typedef struct XrHirCaptureFaults {
    const XrHirCaptureFault *rows;
    uint32_t count;
} XrHirCaptureFaults;

/* The captures of one module, whose view must outlive them. */
XR_FUNC XrCompileResourceStatus xr_hir_captures_build(const XrHirTreeView *view, XrCompileResources *resources,
    XrCompileRequestControl *control, uint32_t module, XrHirCaptures **output);
XR_FUNC void xr_hir_captures_free(XrHirCaptures *captures);
/* The first binding after `after` used by a function, or zero. The complete
 * declaration also covers its parameter defaults, which run in the caller. */
XR_FUNC XrHirDefId xr_hir_captures_next(const XrHirCaptures *captures, XrHirId function, XrHirDefId after,
    XrHirCaptureScope scope);
/* Whether a function, a type or an expression that the compiler runs uses the
 * binding. */
XR_FUNC bool xr_hir_captures_held(const XrHirCaptures *captures, XrHirDefId definition);
/* Whether NODE stands in a type and DEFINITION is a binding of the script. */
XR_FUNC bool xr_hir_captures_from_type(const XrHirCaptures *captures, XrHirId node, XrHirDefId definition);
/* The next step on a shortest way from a body or a default to a binding:
 * a reference, a nested function or the parameter whose default runs. A
 * successful search returns zero in `out` when no path exists. */
XR_FUNC XrCompileResourceStatus xr_hir_captures_step(const XrHirCaptures *captures, XrHirId function,
    XrHirDefId binding, XrHirId *out);
/* The statements that use a binding before the statement that gives it its
 * value, themselves or through a function that they name. */
XR_FUNC XrCompileResourceStatus xr_hir_captures_order(XrHirCaptures *captures, XrHirCaptureFaults *output);
/* The types and exported functions that use a binding: they outlive the run of
 * the script. */
XR_FUNC XrCompileResourceStatus xr_hir_captures_boundaries(XrHirCaptures *captures, XrHirCaptureFaults *output);
/* A constant whose value the compiler knows stands in the code, so from here on
 * no function captures it. */
XR_FUNC void xr_hir_captures_exclude(XrHirCaptures *captures, XrHirDefId definition);

#endif // XHIR_CAPTURES_H
