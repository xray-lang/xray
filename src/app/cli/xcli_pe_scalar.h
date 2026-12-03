/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_pe_scalar.h - Bounded COFF and PE text admission for a scalar bridge
 */
#ifndef XCLI_PE_SCALAR_H
#define XCLI_PE_SCALAR_H
#include "base/xdefs.h"

typedef struct XrCliPeTextRange {
    size_t offset;
    size_t length;
} XrCliPeTextRange;

/* Verify the raw AMD64 object before linking. The expected function is the
 * only external symbol and its exact text has no relocations. Any other code
 * contribution must be a byte-identical duplicate of it. */
XR_FUNC bool xr_cli_pe_scalar_coff(const uint8_t *bytes, size_t size,
    const char *name, size_t name_length, XrCliPeTextRange *text);

/* Verify the direct export and exact linked text of a leaf AMD64 DLL. The
 * caller separately establishes source, compiler and full image identity.
 * Both functions preserve the output on failure and allocate no memory. */
XR_FUNC bool xr_cli_pe_scalar_image(const uint8_t *bytes, size_t size,
    const char *name, size_t name_length, const uint8_t *code, size_t code_length,
    XrCliPeTextRange *text);
#endif
