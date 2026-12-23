/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_toolchain_config.h - Owned toolchain preference snapshots
 */
#ifndef XCLI_TOOLCHAIN_CONFIG_H
#define XCLI_TOOLCHAIN_CONFIG_H
#include "../../base/xcompile_state.h"
#include "../toolchain/xtc_model.h"

typedef struct XrCliToolchainConfig XrCliToolchainConfig;
typedef struct XrCliToolchainPreference {
    const char *target, *compiler, *zig;
    XrToolchainSelector selector;
} XrCliToolchainPreference;
typedef struct XrCliToolchainConfigView {
    const char *path;
    bool exists, allow_fallback, prefer_external_native, auto_probe;
    const XrCliToolchainPreference *preferences;
    size_t count;
} XrCliToolchainConfigView;

typedef struct XrCliToolchainChoice {
    XrToolchainSelector selector;
    const char *compiler;
} XrCliToolchainChoice;
typedef enum XrCliToolchainConfigStatus {
    XR_CLI_TOOLCHAIN_CONFIG_OK, XR_CLI_TOOLCHAIN_CONFIG_INVALID,
    XR_CLI_TOOLCHAIN_CONFIG_BUDGET, XR_CLI_TOOLCHAIN_CONFIG_OUT_OF_MEMORY,
    XR_CLI_TOOLCHAIN_CONFIG_IO, XR_CLI_TOOLCHAIN_CONFIG_UNRESOLVED,
    XR_CLI_TOOLCHAIN_CONFIG_MEMORY_LIMIT, XR_CLI_TOOLCHAIN_CONFIG_OVERFLOW
} XrCliToolchainConfigStatus;

/* Read one bounded regular-file snapshot on the required original memory state.
 * NULL path selects the actual platform preference path. Missing files are an
 * empty configuration; malformed files never become an automatic selection.
 * Failure preserves output. All request borrows end on return. A snapshot
 * outlives its input bytes and the caller's memory-state references. Preferences are
 * configuration facts, not provider readiness or execution authority. Fatal
 * resource errors latch in the caller's state even if construction fails;
 * subsequent entries on that state perform no allocation. */
XR_FUNC XrCliToolchainConfigStatus xr_cli_toolchain_config_open(
    XrCompileState *state, const char *path, XrCliToolchainConfig **output);
/* Resolve the same preference locator without reading its contents. This lets
 * an explicit reset repair a corrupt configuration. Output must be NULL; the
 * returned string owns its original memory owner and uses resources_free. */
XR_FUNC XrCliToolchainConfigStatus xr_cli_toolchain_config_path(
    XrCompileState *state, const char *path, char **output);
/* Immutable borrows remain valid until free and do not allocate. */
XR_FUNC const XrCliToolchainConfigView *xr_cli_toolchain_config_view(const XrCliToolchainConfig *owner);
XR_FUNC void xr_cli_toolchain_config_free(XrCliToolchainConfig *owner);
/* Choose the compiler of a build for this host. The stored entry is the one for
 * the host triple, or else the one saved as "native". A compiler path from the
 * caller replaces the whole entry: its provider is the one that the compiler
 * itself reports, unless the caller names a provider too.
 * Result strings borrow the supplied snapshot or explicit arguments. */
XR_FUNC XrCliToolchainConfigStatus xr_cli_toolchain_choose(
    const XrCliToolchainConfigView *preferences, const char *host,
    const char *provider, const char *compiler, XrCliToolchainChoice *output);
#endif // XCLI_TOOLCHAIN_CONFIG_H
