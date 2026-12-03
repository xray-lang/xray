/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_vm_package.h - Bind a source-authorized C unit to register code
 */
#ifndef XCLI_VM_PACKAGE_H
#define XCLI_VM_PACKAGE_H
#include "xcli_lir.h"
#include "vm/register/xrbc_lir.h"

/* The caller owns the checked project and its exact VM target opt-in. On
 * success Program owns the resulting provider independently of the project. */
XR_FUNC XrRbcCompileStatus xr_cli_lir_compile_vm_package(XrCompileResources *,
    const XrCliNativeOptions *, XrLirFunction, XrRbcProgram **, XrRbcCompileDiagnostic *);
#endif // XCLI_VM_PACKAGE_H
