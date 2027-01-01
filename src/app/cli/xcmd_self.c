/*
 * xray - Lightweight typed scripting with native concurrency
 * xcmd_self.c - Say how this installation is updated or removed
 *
 * Xray is unpacked from a release or built from its source, both by hand. These
 * commands therefore change nothing and only say what to do.
 */

#include "xcli_spec.h"
#include "xcli_diag.h"
#include "xcli_installation.h"
#include "../../base/xchecks.h"

#include <stdio.h>
#include <string.h>

#define XR_SELF_GUIDE "https://xray-lang.org/docs/getting-started/install"

typedef struct XrSelfAdvice {
    const char *update, *uninstall;
} XrSelfAdvice;

/* The folder of an installation may hold other programs, as /usr/local does. */
static const XrSelfAdvice self_installed = {
    "uninstall it and unpack a newer release, see " XR_SELF_GUIDE ", or install it again from its source",
    "delete its folder, or only bin/xray, lib/xray and share/xray in it if it holds other programs"};

static const XrSelfAdvice self_source = {
    "update the source and build it again, or install a release, see " XR_SELF_GUIDE,
    "delete the build folder or the copied file"};

static void self_print_json_text(const char *name, const char *text) {
    printf(",\"%s\":", name);
    if (text)
        xr_cli_print_json_string(stdout, text);
    else
        fputs("null", stdout);
}

XR_FUNC int cmd_self(const XrCliInvocation *inv) {
    XR_DCHECK(inv != NULL, "inv is NULL");
    if (inv->positional_count != 1 || (strcmp(inv->positionals[0], "update") != 0 &&
                                       strcmp(inv->positionals[0], "uninstall") != 0)) {
        xr_cli_error("self", "expected 'update' or 'uninstall'");
        return XR_CLI_EXIT_USAGE;
    }
    const char *action = inv->positionals[0];
    XrInstallationInfo installation;
    xr_cli_installation_detect(&installation);
    if (!installation.executable_known) {
        xr_cli_error("self", "cannot resolve the active Xray executable");
        return XR_CLI_EXIT_FAIL;
    }
    const XrSelfAdvice *advices = installation.installed ? &self_installed : &self_source;
    const char *advice = strcmp(action, "update") == 0 ? advices->update : advices->uninstall;
    bool json = inv->ctx->json_output || xr_cli_opt_bool(&inv->options, "json");
    const char *kind = xr_cli_installation_kind(&installation, json);
    if (json) {
        fputs("{\"schema\":1", stdout);
        self_print_json_text("installation", kind);
        self_print_json_text("action", action);
        self_print_json_text("executable", installation.executable);
        self_print_json_text("root", installation.installed ? installation.root : NULL);
        self_print_json_text("advice", advice);
        fputs("}\n", stdout);
    } else {
        printf("Installation: %s\nExecutable: %s\n", kind, installation.executable);
        if (installation.installed)
            printf("Folder: %s\n", installation.root);
        printf("To %s it, %s\n", action, advice);
    }
    return XR_CLI_EXIT_BY_HAND;
}

XR_FUNC int cmd_doctor(const XrCliInvocation *inv) {
    XR_DCHECK(inv != NULL, "inv is NULL");
    if (inv->positional_count != 1 || strcmp(inv->positionals[0], "installation") != 0) {
        xr_cli_error("doctor", "expected subcommand 'installation'");
        return XR_CLI_EXIT_USAGE;
    }
    return xr_cli_print_installation_info(inv->ctx->json_output ||
                                          xr_cli_opt_bool(&inv->options, "json"));
}
