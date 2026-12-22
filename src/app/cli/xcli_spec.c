/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_spec.c - Command/option specs, option map accessors, command registry
 *
 * KEY CONCEPT:
 *   Single source of truth for all CLI commands and their options.
 *   Every command is a static spec; help text, parsing, and dispatch
 *   all derive from these specs.
 */

#include "xcli_spec.h"
#include "xcli_diag.h"
#include "../../base/xchecks.h"
#include "../../shared/xr_overflow_checks.h"
#include <string.h>

/* ========== Option Specs per Command ========== */

static const XrCliOptionSpec repl_options[] = {
    {"module-id",0,XR_CLI_VALUE_STRING,false,false,"NAMESPACE","Explicit interactive MEMORY namespace"},
    XR_CLI_OPT_END};

static const XrCliOptionSpec run_options[] = {
    {"sandbox", 0, XR_CLI_VALUE_NONE, false, false, NULL,
     "Temporarily unavailable"},
    {"overflow-checks", 0, XR_CLI_VALUE_STRING, false, false, "MODE",
     "Integer overflow at run time: off, report each position once, or panic"},
    XR_CLI_OPT_END};

static const XrCliOptionSpec test_options[] = {
    {"sandbox", 0, XR_CLI_VALUE_NONE, false, false, NULL,
     "Temporarily unavailable"},
    {"verbose", 'v', XR_CLI_VALUE_NONE, false, false, NULL, "Verbose output"},
    {"fail-fast", 'F', XR_CLI_VALUE_NONE, false, false, NULL, "Stop on first failure"},
    {"filter", 'f', XR_CLI_VALUE_STRING, false, false, "PATTERN", "Only run matching tests"},
    {"quiet", 'q', XR_CLI_VALUE_NONE, false, false, NULL, "Suppress the runner's results and diagnostics"},
    {"jobs", 'j', XR_CLI_VALUE_INT, false, false, "N", "Maximum number of test files to run concurrently"},
    {"report", 0, XR_CLI_VALUE_STRING, false, false, "FILE",
     "Write serial test outcomes as JSON to FILE"},
    {"overflow-checks", 0, XR_CLI_VALUE_STRING, false, false, "MODE",
     "Integer overflow at run time: off, report each position once, or panic"},
    XR_CLI_OPT_END};

static const XrCliOptionSpec check_options[] = {
    {"verbose", 'v', XR_CLI_VALUE_NONE, false, false, NULL, "Show all checked files"},
    {"quiet", 'q', XR_CLI_VALUE_NONE, false, false, NULL, "Show errors only"},
    {"syntax-only", 'S', XR_CLI_VALUE_NONE, false, false, NULL,
     "Skip semantic analysis (parse only)"},
    XR_CLI_OPT_END};

static const XrCliOptionSpec fmt_options[] = {
    {"check", 'c', XR_CLI_VALUE_NONE, false, false, NULL, "Check only, do not modify"},
    {"verbose", 'v', XR_CLI_VALUE_NONE, false, false, NULL, "Show all processed files"},
    {"tabs", 't', XR_CLI_VALUE_NONE, false, false, NULL, "Use tab indent"},
    {"indent", 'i', XR_CLI_VALUE_INT, false, false, "N", "Indent spaces (default 4)"},
    {"line-length", 'L', XR_CLI_VALUE_INT, false, false, "N",
     "Max line length hint when wrapping (default 100)"},
    {"align-branch-arrows", 0, XR_CLI_VALUE_NONE, false, false, NULL,
     "Column-align `=>` of match/select branch arms (default)"},
    {"no-align-branch-arrows", 0, XR_CLI_VALUE_NONE, false, false, NULL,
     "Do not column-align `=>` of match/select branch arms"},
    {"align-enum", 0, XR_CLI_VALUE_NONE, false, false, NULL, "Column-align `=` of enum members"},
    {"align-fields", 0, XR_CLI_VALUE_NONE, false, false, NULL,
     "Column-align `:` of class/struct/interface fields"},
    {"align-comments", 0, XR_CLI_VALUE_NONE, false, false, NULL,
     "Column-align `//` of consecutive trailing line comments"},
    {"wrap", 0, XR_CLI_VALUE_NONE, false, false, NULL,
     "Wrap long literals/calls exceeding --line-length"},
    {"no-trailing-comma", 0, XR_CLI_VALUE_NONE, false, false, NULL,
     "Omit trailing `,` when wrapping to multi-line (default: keep)"},
    XR_CLI_OPT_END};

static const XrCliOptionSpec build_options[] = {
    {"output", 'o', XR_CLI_VALUE_STRING, false, false, "FILE", "Output file path"},
    {"c-only", 'c', XR_CLI_VALUE_NONE, false, false, NULL, "Emit portable C11 source instead of a native executable"},
    {"cc", 'C', XR_CLI_VALUE_STRING, false, false, "CC", "Native compiler path; incompatible with --c-only"},
    {"native", 'N', XR_CLI_VALUE_NONE, false, false, NULL, "Select native output (default); --c-only emits its C source"},
    {"verbose", 'v', XR_CLI_VALUE_NONE, false, false, NULL, "Report Checked suspension classifications and the selected native compiler"},
    {"overflow-checks", 0, XR_CLI_VALUE_STRING, false, false, "MODE",
     "Integer overflow at run time: off, report each position once, or panic"},
    XR_CLI_OPT_END};

static const XrCliOptionSpec deps_options[] = {
    {"output", 'o', XR_CLI_VALUE_STRING, false, false, "FILE", "Output file path"},
    {"shell", 's', XR_CLI_VALUE_NONE, false, false, NULL, "Shell script format (default)"},
    {"json", 'j', XR_CLI_VALUE_NONE, false, false, NULL, "JSON format"},
    {"list", 'l', XR_CLI_VALUE_NONE, false, false, NULL, "Simple list format"},
    XR_CLI_OPT_END};

static const XrCliOptionSpec dap_options[] = {
    {"stdio",0,XR_CLI_VALUE_NONE,false,false,NULL,"Serve current DAP on stdin/stdout"},
    {"port",0,XR_CLI_VALUE_INT,false,false,"PORT","Serve current DAP on loopback TCP (0 chooses a port)"},
    XR_CLI_OPT_END};
static const XrCliOptionSpec empty_options[] = {XR_CLI_OPT_END};
static const XrCliOptionSpec toolchain_options[] = {
    {"provider", 0, XR_CLI_VALUE_STRING, false, false, "PROVIDER", "Probe provider selector"},
    {"profile", 0, XR_CLI_VALUE_STRING, false, false, "PROFILE", "Probe target profile"},
    {"refresh", 0, XR_CLI_VALUE_NONE, false, false, NULL, "Run a fresh readiness probe"},
    {"target", 0, XR_CLI_VALUE_STRING, false, false, "TARGET", "Preference target or native"},
    {"cc", 0, XR_CLI_VALUE_STRING, false, false, "PATH", "Compiler path to store for use"},
    {"zig", 0, XR_CLI_VALUE_STRING, false, false, "PATH", "Zig path to store for use"},
    {"json", 'j', XR_CLI_VALUE_NONE, false, false, NULL, "Emit preference facts as JSON"},
    XR_CLI_OPT_END};

static const XrCliOptionSpec info_options[] = {
    {"installation", 0, XR_CLI_VALUE_NONE, false, false, NULL,
     "Report installed payload identity and ownership paths"},
    {"json", 'j', XR_CLI_VALUE_NONE, false, false, NULL, "Emit machine-readable JSON"},
    XR_CLI_OPT_END};

static const XrCliOptionSpec self_options[] = {
    {"json", 'j', XR_CLI_VALUE_NONE, false, false, NULL, "Emit machine-readable delegation"},
    XR_CLI_OPT_END};

static const XrCliCommandSpec self_subcommands[] = {
    {"update", "Update through the active installation provider", NULL, empty_options, 0, 0, false,
     false, NULL, NULL, 0},
    {"uninstall", "Uninstall through the active installation provider", NULL, empty_options, 0, 0,
     false, false, NULL, NULL, 0},
    {NULL, NULL, NULL, NULL, 0, 0, false, false, NULL, NULL, 0}};

static const XrCliCommandSpec doctor_subcommands[] = {
    {"installation", "Diagnose active installation ownership", NULL, empty_options, 0, 0, false,
     false, NULL, NULL, 0},
    {NULL, NULL, NULL, NULL, 0, 0, false, false, NULL, NULL, 0}};

#ifdef XR_HAS_MCP
static const XrCliOptionSpec mcp_options[] = {
    {"enable-runner", 0, XR_CLI_VALUE_NONE, false, false, NULL, "Enable bounded source execution"},
    {"log-level", 0, XR_CLI_VALUE_STRING, false, false, "LEVEL", "Logging: error, warn, info, debug"},
    {"log-file", 0, XR_CLI_VALUE_STRING, false, false, "FILE", "Append diagnostics to this log file"},
    XR_CLI_OPT_END};
#endif

/* ========== Top-level Command Table ========== */

static XrCliCommandSpec cli_commands[] = {
    /* Execution commands */
    {"run", "Run one exact .xr source entry", NULL, run_options, 1, 1, true, false, NULL, NULL, 0},
    {"repl", "Temporarily unavailable", NULL, repl_options, 0, 0, false, false, NULL, NULL, 0},
    {"test", "Run selected tests serially in each entry module",
     "FILE|DIR... [-v] [-q] [-f PATTERN] [-F] [-j 1]",
     test_options, 0, -1, false, false, NULL, NULL, 0},
    {"check", "Syntax check", NULL, check_options, 0, -1, false, false, NULL, NULL, 0},
    {"fmt", "Format source code", NULL, fmt_options, 0, -1, false, false, NULL, NULL, 0},
    {"dap","Temporarily unavailable",NULL,dap_options,0,0,false,false,NULL,NULL,0},
    /* Artifact commands */
    {"build", "Compile to a native binary", NULL, build_options, 1, 1, false, false, NULL, NULL, 0},

#ifdef XR_HAS_MCP
    {"mcp-server", "Serve Xray tools over stdio", NULL, mcp_options, 0, 0, false, false, NULL, NULL, 0},
#endif

    /* Utility commands */
    {"deps", "Analyze source dependencies", NULL, deps_options, 1, 1, false, false, NULL, NULL, 0},
    {"toolchain", "Probe and manage native toolchains",
     "probe [--target TARGET] [--provider PROVIDER]; list [--target TARGET]; config-path; use --target TARGET PROVIDER [--cc PATH | --zig PATH]; reset [--target TARGET]",
     toolchain_options, 1, 2, false,
     false, NULL, NULL, 0},
    {"info", "Environment and installation info", NULL, info_options, 0, 0, false, false, NULL,
     NULL, 0},
    {"doctor", "Diagnose Xray installation state", NULL, info_options, 0, 1, false, false, NULL,
     doctor_subcommands, 1},
    {"self", "Update or uninstall through the active provider", NULL, self_options, 0, 1, false,
     false, NULL, self_subcommands, 2},
    {"help", "Show help for a command", NULL, empty_options, 0, 1, false, false, NULL, NULL, 0},

    /* Sentinel */
    {NULL, NULL, NULL, NULL, 0, 0, false, false, NULL, NULL, 0}};

/* ========== Handler Registration ========== */

void xr_cli_register_handler(const char *name, XrCliHandler handler) {
    XR_DCHECK(name != NULL, "name is NULL");
    XR_DCHECK(handler != NULL, "handler is NULL");
    for (int i = 0; cli_commands[i].name != NULL; i++) {
        if (strcmp(cli_commands[i].name, name) == 0) {
            cli_commands[i].handler = handler;
            return;
        }
    }
    XR_DCHECK(false, "unknown command for registration");
}

/* ========== Option Map Accessors ========== */

/* Find option index by long_name. Returns -1 if not found. */
static int find_option_index(const XrCliOptionMap *map, const char *name) {
    XR_DCHECK(map != NULL, "option map is NULL");
    XR_DCHECK(name != NULL, "option name is NULL");
    for (int i = 0; i < map->count; i++) {
        if (map->spec[i].long_name && strcmp(map->spec[i].long_name, name) == 0) {
            return i;
        }
    }
    return -1;
}

bool xr_cli_opt_present(const XrCliOptionMap *map, const char *name) {
    int idx = find_option_index(map, name);
    if (idx < 0)
        return false;
    return map->present[idx];
}

const char *xr_cli_opt_string(const XrCliOptionMap *map, const char *name,
                              const char *default_val) {
    int idx = find_option_index(map, name);
    if (idx < 0 || !map->present[idx])
        return default_val;
    return map->values[idx] ? map->values[idx] : default_val;
}

int xr_cli_opt_int(const XrCliOptionMap *map, const char *name, int default_val) {
    const char *s = xr_cli_opt_string(map, name, NULL);
    if (!s)
        return default_val;
    /* Simple atoi; real validation is done in parser. */
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0')
        return default_val;
    return (int) v;
}

bool xr_cli_opt_bool(const XrCliOptionMap *map, const char *name) {
    return xr_cli_opt_present(map, name);
}

XR_FUNC bool xr_cli_overflow_option(const XrCliInvocation *inv, const char *command, const char **mode) {
    XrOverflowChecks checks;
    *mode = xr_cli_opt_string(&inv->options, "overflow-checks", NULL);
    if (!*mode || xr_overflow_checks_parse(*mode, &checks)) return true;
    xr_cli_error(command, "overflow-checks must be off, report or panic");
    return false;
}

/* ========== Command Registry ========== */

const XrCliCommandSpec *xr_cli_get_commands(void) {
    return cli_commands;
}

const XrCliCommandSpec *xr_cli_find_command(const char *name) {
    XR_DCHECK(name != NULL, "command name is NULL");
    for (int i = 0; cli_commands[i].name != NULL; i++) {
        if (strcmp(cli_commands[i].name, name) == 0) {
            return &cli_commands[i];
        }
    }
    return NULL;
}

int xr_cli_option_count(const XrCliOptionSpec *opts) {
    if (!opts)
        return 0;
    int n = 0;
    while (opts[n].long_name != NULL) {
        n++;
    }
    return n;
}
