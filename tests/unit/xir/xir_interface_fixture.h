/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_interface_fixture.h - Check and copy one raw table of interfaces
 */
#ifndef XIR_INTERFACE_FIXTURE_H
#define XIR_INTERFACE_FIXTURE_H
#include "types/xty_interface.h"

static inline XrXirStatus xir_fixture_interfaces_copy(const XrXirCompileContext *context,
    const XrXirInterfaceTable *table, const XrXirTypes *types, XrXirInterfaceTable **output) {
    XrXirStatus status = xr_xir_compile_interfaces_verify_structure(context, table, types);
    return status == XR_XIR_OK ? xr_xir_compile_interfaces_copy_verified(context, table, NULL, output) : status;
}
#endif // XIR_INTERFACE_FIXTURE_H
