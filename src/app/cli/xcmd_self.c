/*
 * xray - Lightweight typed scripting with native concurrency
 * xcmd_self.c - Say who updates or removes this installation, and how
 */

#include "xcli_spec.h"
#include "xcli_diag.h"
#include "xcli_installation.h"
#include "../toolchain/xtc_discovery.h"
#include "../toolchain/xtc_process_internal.h"
#include "../../os/os_fs.h"
#include "../../os/os_proc.h"
#include "../../base/xchecks.h"
#include "../../base/xresource_limits.h"

#include <stdio.h>
#include <string.h>

typedef enum XrSelfProvider {
    XR_SELF_PROVIDER_MANAGED = 0,
    XR_SELF_PROVIDER_DEB,
    XR_SELF_PROVIDER_RPM,
    XR_SELF_PROVIDER_MACOS_PKG,
    XR_SELF_PROVIDER_HOMEBREW,
    XR_SELF_PROVIDER_PORTABLE,
    XR_SELF_PROVIDER_SOURCE,
} XrSelfProvider;

/* Everything there is to say about one kind of installation. An action without a command
 * that does all of it has an advice instead. */
typedef struct XrSelfKind {
    const char *name, *title;
    const char *update_command, *update_advice;
    const char *uninstall_command, *uninstall_advice;
} XrSelfKind;

#define XR_SELF_RELEASES "https://github.com/xray-lang/xray/releases/latest"

/* This only ends a question that hangs: every answer waits for the disk, which may be busy. */
#define XR_SELF_QUERY_LIMIT_MS 60000u

static const XrSelfKind self_kinds[] = {
    [XR_SELF_PROVIDER_MANAGED] = {"managed-user", "managed by xrayup", NULL, NULL, NULL, NULL},
    [XR_SELF_PROVIDER_DEB] = {"deb", "Debian package",
                              "sudo apt update && sudo apt install --only-upgrade xray-lang", NULL,
                              "sudo apt remove xray-lang-dev xray-lang-sdk xray-lang", NULL},
    [XR_SELF_PROVIDER_RPM] = {"rpm", "RPM package", "sudo dnf upgrade xray-lang", NULL,
                              "sudo dnf remove xray-lang-full xray-lang-dev xray-lang-sdk xray-lang", NULL},
    [XR_SELF_PROVIDER_MACOS_PKG] = {"macos-pkg", "macOS package", NULL,
                                    "install the macOS package of a newer release from " XR_SELF_RELEASES,
                                    "/Library/Developer/Xray/bin/xray-uninstall", NULL},
    [XR_SELF_PROVIDER_HOMEBREW] = {"homebrew", "Homebrew", "brew upgrade xray-lang", NULL,
                                   "brew uninstall xray-lang", NULL},
    [XR_SELF_PROVIDER_PORTABLE] = {"portable", "unpacked release or installed source build", NULL,
                                   "replace its files with those of a newer release from " XR_SELF_RELEASES
                                   ", or install it again from its source",
                                   NULL, "delete the files that its manifest lists"},
    [XR_SELF_PROVIDER_SOURCE] = {"source-or-standalone", "source build or copied executable", NULL,
                                 "update the source and build it again, or install a release from " XR_SELF_RELEASES,
                                 NULL, "delete the build folder or the copied file"},
};

static bool self_parent(char *path) {
    char *slash = strrchr(path, '/');
    char *backslash = strrchr(path, '\\');
    char *separator = slash;
    if (backslash && (!separator || backslash > separator))
        separator = backslash;
    if (!separator || separator == path)
        return false;
    *separator = '\0';
    return true;
}

static bool self_is_file(const char *path) {
    XrOsIoPolicy policy = xr_os_io_system_policy();
    bool is_file = false;
    return xr_os_io_is_file(&policy, path, &is_file) == XR_OS_IO_OK && is_file;
}

static bool self_join(char *out, size_t out_size, const char *root, const char *relative) {
    int written = snprintf(out, out_size, "%s/%s", root, relative);
    return written >= 0 && (size_t) written < out_size;
}

static bool self_find_managed(const char *executable, char *manager, size_t manager_size) {
    char ancestor[XR_PATH_MAX];
    snprintf(ancestor, sizeof(ancestor), "%s", executable);
    if (!self_parent(ancestor))
        return false;
    for (int depth = 0; depth < 7; depth++) {
        char state[XR_PATH_MAX];
        char candidate[XR_PATH_MAX];
        if (self_join(state, sizeof(state), ancestor, "state/install-state.json") &&
            self_join(candidate, sizeof(candidate), ancestor,
#ifdef XR_OS_WINDOWS
                      "bin/xrayup.exe"
#else
                      "bin/xrayup"
#endif
                      ) &&
            self_is_file(state) && self_is_file(candidate)) {
            snprintf(manager, manager_size, "%s", candidate);
            return true;
        }
        if (!self_parent(ancestor))
            break;
    }
    return false;
}

/* Whether a line of the answer is this text, or only starts with it. */
static bool self_has_line(const XrProcessByteBuffer *answer, const char *text, bool whole) {
    size_t length = strlen(text);
    for (size_t at = 0; at < answer->length;) {
        const uint8_t *line = answer->data + at;
        const uint8_t *end = memchr(line, '\n', answer->length - at);
        size_t size = end ? (size_t) (end - line) : answer->length - at;
        if ((whole ? size == length : size >= length) && memcmp(line, text, length) == 0)
            return true;
        at += size + 1;
    }
    return false;
}

/* Ask a package manager, and look for a line in its answer. One that is not there owns nothing.
 * One that gives no answer leaves the question open, which the context keeps. */
static bool self_query(XrToolchainProcessContext *process_context, const char *program, const char *const *args,
                       size_t count, const char *text, bool whole) {
    char executable[XR_PATH_MAX];
    char err[256];
    XrProcessSpec spec;
    XrProcessResult result = {0};
    if (process_context->status != XTC_PROCESS_OK || !xtc_find_executable(program, executable, sizeof(executable)))
        return false;
    xtc_process_spec_init(&spec, executable, XR_SELF_QUERY_LIMIT_MS);
    for (size_t i = 0; i < count && i + 2 < XTC_PROCESS_MAX_ARGS; i++)
        spec.argv[i + 1] = args[i];
    spec.argv[count + 1] = NULL;
    spec.output_limit = 1024 * 1024;
    spec.environment_source = XTC_PROCESS_ENV_SNAPSHOT;
    if (xtc_process_request_run(process_context, &spec, &result, err, sizeof(err)) != XTC_PROCESS_OK) {
        xr_cli_error("self", "cannot tell how Xray was installed, since '%s' gave no answer: %s", executable, err);
        return false;
    }
    bool found = result.exit_code == 0 && self_has_line(&result.stdout_bytes, text, whole);
    xtc_process_result_free(&result);
    return found;
}

/* Homebrew keeps every file of a formula or cask in a folder of this name, and the path of
 * the running executable has its links resolved. Asking brew would not work: it answers with
 * the link, and may fetch its index first. */
static bool self_in_homebrew(const char *executable) {
    return strstr(executable, "/Cellar/xray-lang/") || strstr(executable, "/Caskroom/xray-lang/");
}

static XrSelfProvider self_detect_provider(XrToolchainProcessContext *process_context,
                                           const XrInstallationInfo *installation, char *manager,
                                           size_t manager_size) {
    const char *executable = installation->executable;
    /* dpkg-query could also name the owner of a file, but reads the lists of all packages for
     * that, more than a thousand files. */
    const char *dpkg_args[] = {"-L", "xray-lang"};
    const char *rpm_args[] = {"-qf", "--qf", "%{NAME}\n", executable};
    const char *pkg_args[] = {"--file-info", executable};
    if (self_find_managed(executable, manager, manager_size))
        return XR_SELF_PROVIDER_MANAGED;
    if (self_in_homebrew(executable))
        return XR_SELF_PROVIDER_HOMEBREW;
    if (self_query(process_context, "dpkg-query", dpkg_args, 2, executable, true))
        return XR_SELF_PROVIDER_DEB;
    if (self_query(process_context, "rpm", rpm_args, 4, "xray-lang", true))
        return XR_SELF_PROVIDER_RPM;
    if (self_query(process_context, "pkgutil", pkg_args, 2, "pkgid: org.xray-lang.", false))
        return XR_SELF_PROVIDER_MACOS_PKG;
    return installation->installed ? XR_SELF_PROVIDER_PORTABLE : XR_SELF_PROVIDER_SOURCE;
}

static int self_run_manager(const char *manager, const char *action, bool json_output) {
    const char *argv[] = {manager, action, json_output ? "--json" : NULL, NULL};
    XrProcId pid = XR_PROC_INVALID;
    XrProcSpawnOptions pid_options = {0};
    pid_options.memory = xr_proc_system_memory();
    (void)xr_proc_spawn(manager, argv, &pid_options, &pid);
    int code = -1;
    if (pid == XR_PROC_INVALID || xr_proc_wait(pid, &code) != 0) {
        xr_cli_error("self", "failed to start managed installer '%s'", manager);
        return XR_CLI_EXIT_FAIL;
    }
    return code;
}

static void self_print_json_text(const char *name, const char *text) {
    printf(",\"%s\":", name);
    if (text)
        xr_cli_print_json_string(stdout, text);
    else
        fputs("null", stdout);
}

static void self_print(const XrSelfKind *kind, const XrInstallationInfo *installation, const char *action,
                       bool json_output) {
    bool update = strcmp(action, "update") == 0;
    const char *command = update ? kind->update_command : kind->uninstall_command;
    const char *advice = update ? kind->update_advice : kind->uninstall_advice;
    const char *manifest = installation->payload_manifest_present ? installation->payload_manifest : NULL;
    if (json_output) {
        printf("{\"schema\":1,\"provider\":\"%s\",\"action\":\"%s\",\"delegationRequired\":true", kind->name,
               action);
        self_print_json_text("executable", installation->executable);
        self_print_json_text("payloadManifest", manifest);
        self_print_json_text("command", command);
        self_print_json_text("advice", advice);
        fputs("}\n", stdout);
        return;
    }
    printf("Installation: %s\nExecutable: %s\n", kind->title, installation->executable);
    if (manifest)
        printf("Manifest: %s\n", manifest);
    if (command)
        printf("To %s it, run: %s\n", action, command);
    else
        printf("To %s it, %s\n", action, advice);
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
    const XrCompileResourceLimits limits = XR_RESOURCE_DEFAULT_COMPILER_LIMITS;
    XrCompileResources *resources = NULL;
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK) {
        xr_cli_error("self", "cannot initialize process resources");
        return XR_CLI_EXIT_INTERNAL;
    }
    char manager[XR_PATH_MAX] = {0};
    XrToolchainProcessContext process_context = {resources, XTC_PROCESS_OK};
    XrSelfProvider provider = self_detect_provider(&process_context, &installation, manager, sizeof(manager));
    xr_compile_resources_release(resources);
    if (process_context.status != XTC_PROCESS_OK)
        return XR_CLI_EXIT_FAIL;
    bool json_output = inv->ctx->json_output || xr_cli_opt_bool(&inv->options, "json");
    if (provider == XR_SELF_PROVIDER_MANAGED)
        return self_run_manager(manager, action, json_output);
    self_print(&self_kinds[provider], &installation, action, json_output);
    return XR_CLI_EXIT_DELEGATE;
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
