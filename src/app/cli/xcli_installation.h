/*
 * xcli_installation.h - Installed payload discovery and reporting.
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
    bool payload_manifest_present;
    char executable[XR_PATH_MAX];
    char root[XR_PATH_MAX];
    char marker[XR_PATH_MAX];
    char payload_manifest[XR_PATH_MAX];
} XrInstallationInfo;

/* Find the running executable and the payload that it belongs to, if any. */
XR_FUNC void xr_cli_installation_detect(XrInstallationInfo *info);

XR_FUNC void xr_cli_print_json_string(FILE *out, const char *value);

/* Print the installation identity used by installer/update delegation. */
XR_FUNC int xr_cli_print_installation_info(bool json);

#endif  // XCLI_INSTALLATION_H
