/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_type_selection.h - Library functions chosen by their type arguments
 *
 * KEY CONCEPT:
 *   A row says which function a call runs when its type arguments have a
 *   given form. The first row of the function that fits is the choice, and
 *   without one the declared body stays. Specialization, its check and the
 *   effect equations ask the same question here.
 */
#ifndef XXIR_TYPE_SELECTION_H
#define XXIR_TYPE_SELECTION_H
#include "xxir.h"
#include "../types/xcompile_status.h"
#include "../base/xcompile_request.h"

enum { XIR_TYPE_SELECTION_BINDERS = 32 };

/* A type, read through the closed types that stand for its parameters. */
typedef struct XirTypeView {
    const XrXirTypes *types;
    XrXirType type;
    const XrXirTypes *argument_types;
    const XrXirType *arguments;
    uint32_t argument_count;
} XirTypeView;

typedef struct XirTypeSelected {
    const XrXirTypeSelection *row; /* NULL when the declared body stays */
    XirTypeView arguments[XIR_TYPE_SELECTION_BINDERS]; /* of the implementation */
    uint32_t count;
} XirTypeSelected;

/* Whether calls of the function are chosen by type. */
XR_FUNC bool xir_type_selection_applies(const XrXirDeclarations *declarations, uint32_t function);
/* The choice for closed `arguments`. */
XR_FUNC XrXirStatus xir_type_selection_find(const XrXirDeclarations *declarations, const XrXirTypes *types,
    uint32_t function, const XirTypeView *arguments, uint32_t count, XrCompileRequestControl *control,
    XirTypeSelected *output);
XR_FUNC XrXirStatus xir_type_view_same(XirTypeView left, XirTypeView right, bool *same);
XR_FUNC XrXirStatus xir_type_selections_shape(const XrXirCompileContext *context,
    const XrXirDeclarations *declarations, uint32_t functions, XrCompileRequestControl *control);
/* An implementation has the signature of its function for the row's form. */
XR_FUNC XrXirStatus xir_type_selections_verify(const XrXirCompileContext *context, const XrXirModule *module,
    XrCompileRequestControl *control);
#endif // XXIR_TYPE_SELECTION_H
