/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_lir.h - Shared command compilation and ordinary native publication
 */
#ifndef XCLI_LIR_H
#define XCLI_LIR_H
#include "app/toolchain/xtc_xir_workspace.h"
#include "api/xsource_compile.h"
#include "lir/xlir_test_plan.h"
#include "xcli_spec.h"

/* Package entries retain their source symbol and distinct typed LIR kind. */
XR_FUNC bool xr_cli_lir_package_function(const XrLirModule *, uint32_t ordinal,
    XrLirFunction *, XrLirFunctionView *);
XR_FUNC uint32_t xr_cli_lir_package_function_count(const XrLirModule *);

/* Both outputs must be empty. Success transfers independent owners. */
XR_FUNC int xr_cli_lir_compile(const char *input, XrCompileResources **resources,
    XrLirLowered *output);
struct XrSourceAuthority;
/* The optional authority receiver must be empty and owns the verified project on success. */
XR_FUNC int xr_cli_lir_compile_with_report(const char *input, const char *overflow, XrCompileResources **resources,
    XrLirLowered *output, XrLirSuspendReport *report, struct XrSourceAuthority **authority);
typedef struct XrCliTestCompileFailure {
    XrCompileResources *resources;
    XrSourceCompileStatus status;
    XrSourceCompileStage stage;
    char *text;
} XrCliTestCompileFailure;
/* A requested failure owns its rendered text; release it with xr_compile_resources_free. */
XR_FUNC int xr_cli_lir_compile_test_plan(const char *input, const char *overflow, XrLirTestSelection selection, bool quiet,
    XrLirTestPlan **output, XrCliTestCompileFailure *cause);
XR_FUNC int xr_cli_lir_publish(XrCompileResources *resources, const char *path,
    const void *bytes, size_t length, bool executable);
typedef struct XrCliNativeOptions {
    const char *compiler, *provider;
    bool verbose;
    /* The C compiler does not optimize. Building the tests spends most time there. */
    bool unoptimized;
    const XrLirModule *module;
    const struct XrNativePackagePlan *package;
} XrCliNativeOptions;
#if defined(XR_OS_MACOS) && defined(XR_ARCH_ARM64) && !defined(__arm64e__)
#define XR_CLI_NATIVE_VM_MACHO 1
#endif
#if defined(XR_OS_WINDOWS) && defined(XR_ARCH_X86_64)
#define XR_CLI_NATIVE_VM_PE 1
#endif
#if XR_CLI_NATIVE_VM_MACHO || XR_CLI_NATIVE_VM_PE
typedef struct XrCliVmImageText {
    size_t mapping_size, offset, length, entry;
} XrCliVmImageText;
/* Own the manifest-hashed image after the typed build and structural checks.
 * The caller establishes the lifetime of its verified text before binding. */
XR_FUNC bool xr_cli_lir_vm_image(XrCompileResources *, const XrCliNativeOptions *,
    uint8_t **, XrCliVmImageText *);
#endif
/* Returns false on a cleaned workspace with a hard error and reports the first
 * diagnosis. Exits internally if the bounded close still owns the workspace. */
XR_FUNC bool xr_cli_lir_workspace_close(XtcXirWorkspace **workspace, const char *subject);
XR_FUNC int xr_cli_lir_native(XrCompileResources *resources, const XrCliNativeOptions *options,
    const void *source, size_t length, const char *output);
#endif // XCLI_LIR_H
