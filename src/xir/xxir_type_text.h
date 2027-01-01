/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_type_text.h - A type as a program writes it
 */
#ifndef XXIR_TYPE_TEXT_H
#define XXIR_TYPE_TEXT_H
#include "../base/xdefs.h"
#include "../shared/xr_value_format_core.h"
#include "../types/xty_interface.h"
#include "../types/xty_nominal.h"
#include "../types/xty_pool.h"

/* Diagnostics and the editor show types, and both show the same text. */
typedef struct XrXirTypeText {
    const XrXirTypes *types; /* NULL for a program with scalar types only */
    const XrXirNominalTable *nominals;
    XrValueFormatSink sink;
    /* A type of the standard library gets its module in front: mem.Buffer. */
    bool qualify;
    void *context;
    /* False ends the text. NULL never does. */
    bool (*proceed)(void *context);
    /* The name of a type parameter, or NULL when it is not known. */
    const char *(*parameter)(void *context, uint32_t ordinal);
} XrXirTypeText;

/* False when the sink refuses or the type is not one that can be written. */
XR_FUNC bool xr_xir_type_text(const XrXirTypeText *text, XrXirType type);
/* What a type parameter asks for: Copyable & Hashable. Writes nothing when it
 * asks for nothing. */
XR_FUNC bool xr_xir_constraint_text(const XrXirTypeText *text, const XrXirConstraint *constraint);
/* The bit of a name that the language has for such a demand, or zero. */
XR_FUNC uint32_t xr_xir_constraint_marker(const char *name);
/* NULL for a type that is made of others. */
XR_FUNC const char *xr_xir_type_scalar_name(XrXirType type);
/* What stands before the name of a type that belongs to another one, or "". */
XR_FUNC const char *xr_xir_type_space(const XrXirNominalDeclaration *declaration);
#endif // XXIR_TYPE_TEXT_H
