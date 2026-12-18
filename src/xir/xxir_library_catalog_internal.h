/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_library_catalog_internal.h - Private Checked library owner proof
 *
 * KEY CONCEPT:
 *   Only an original row with its original artifact can reuse admission.
 */
#ifndef XXIR_LIBRARY_CATALOG_INTERNAL_H
#define XXIR_LIBRARY_CATALOG_INTERNAL_H
#include "xxir_library_catalog.h"
/* A copied binding or a borrowed Checked pointer is not a catalog admission. */
XR_FUNC bool xir_library_catalog_owns(const XrXirLibraryCatalog *catalog,
    const XrModuleResourceBinding *binding);
#endif // XXIR_LIBRARY_CATALOG_INTERNAL_H
