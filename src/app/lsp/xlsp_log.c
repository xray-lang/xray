/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_log.c - Whole lines to one file that stays open for the process
 */
#include "xlsp_log.h"
#include "../../base/xchecks.h"
#include "../../base/xfileio.h"
#include "../../base/xmalloc.h"
#include "../../os/os_proc.h"
#include "../../os/os_time.h"
#include <stdarg.h>
#include <string.h>

/* The file is the only state that the whole process shares. It is set before
 * the threads start and cleared after they ended. */
static FILE *log_file;

XR_FUNC void xlsp_log_open(void) {
    XR_DCHECK(!log_file, "the log is opened once");
    XrOsIoPolicy policy = xr_os_io_system_policy();
    char *path = NULL;
    if (xr_os_io_environment_get(&policy, "XRAY_LSP_LOG", &path) == XR_OS_IO_OK && path[0]) {
        log_file = xr_file_open(path, "a");
        if (!log_file) fprintf(stderr, "xray lsp: cannot open the log file '%s'\n", path);
    }
    xr_free(path);
}
XR_FUNC void xlsp_log_close(void) {
    if (log_file) fclose(log_file);
    log_file = NULL;
}
XR_FUNC void lsp_log(const char *format, ...) {
    if (!log_file) return;
    char line[1024];
    uint64_t now = xr_time_realtime_ns() / 1000000u, seconds = now / 1000u;
    int prefix = snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u] ", (unsigned)(seconds / 3600u % 24u),
        (unsigned)(seconds / 60u % 60u), (unsigned)(seconds % 60u), (unsigned)(now % 1000u));
    if (prefix < 0) return;
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(line + prefix, sizeof(line) - (size_t)prefix, format, arguments);
    va_end(arguments);
    if (written < 0) return;
    size_t length = strlen(line);
    if (length == sizeof(line) - 1) --length;
    line[length++] = '\n';
    /* One call for the line, so that lines of two threads never mix. */
    fwrite(line, 1, length, log_file);
    fflush(log_file);
}
