/*
 * xcli_installation.h - Find the installation of the running compiler and report it.
 */

#ifndef XCLI_INSTALLATION_H
#define XCLI_INSTALLATION_H

#include "../../base/xdefs.h"
#include "../../os/os_fs.h"
#include <stdbool.h>
#include <stdio.h>

typedef struct XrInstallationInfo {
    bool executable_known;
    bool installed;
    char executable[XR_PATH_MAX];
    char root[XR_PATH_MAX];
    char marker[XR_PATH_MAX];
} XrInstallationInfo;

/* Find the running executable and the installation that it belongs to, if any. */
XR_FUNC void xr_cli_installation_detect(XrInstallationInfo *info);

XR_FUNC void xr_cli_print_json_string(FILE *out, const char *value);

/* What kind of installation this is, as a word for programs or as a text for people. */
XR_FUNC const char *xr_cli_installation_kind(const XrInstallationInfo *info, bool json);

/* Print the build and the place of the running compiler. */
XR_FUNC int xr_cli_print_installation_info(bool json);

#endif  // XCLI_INSTALLATION_H
