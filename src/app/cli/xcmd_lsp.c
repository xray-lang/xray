/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcmd_lsp.c - CLI entry for `xray lsp`
 *
 * KEY CONCEPT:
 *   An editor starts this command and talks to it over the standard streams.
 *   The language server knows nothing about the CLI.
 */
#include "xcli.h"
#include "xcli_diag.h"
#include "xcli_spec.h"
#include "../lsp/xlsp_log.h"
#include "../lsp/xlsp_server.h"

XR_FUNC int cmd_lsp(const XrCliInvocation *inv) {
    (void) inv;
    xlsp_log_open();
    XrLspServer *server = xlsp_server_new();
    if (!server) {
        xr_cli_error("lsp", "the language server cannot start");
        xlsp_log_close();
        return XR_CLI_EXIT_INTERNAL;
    }
    int code = xlsp_server_run(server);
    xlsp_server_free(server);
    xlsp_log_close();
    return code ? XR_CLI_EXIT_FAIL : XR_CLI_EXIT_OK;
}
