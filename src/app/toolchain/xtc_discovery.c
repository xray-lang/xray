/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xtc_discovery.c - Search for an executable on PATH
 */

#include "xtc_discovery.h"

#include "xtc_process_internal.h"
#include "../../os/os_fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef XR_OS_WINDOWS
#include "../../shared/xr_win_utf.h"
#if defined(_MSC_VER)
#include <corecrt_io.h>
#else
#include <io.h>
#endif
#else
#include <unistd.h>
#endif

static bool xtc_is_path_like(const char *program) {
    return program && (strchr(program, '/') || strchr(program, '\\'));
}

static bool xtc_is_executable(const char *path) {
    if (!path || !path[0])
        return false;
#ifdef XR_OS_WINDOWS
    int required = xr_win_utf8_to_utf16_required(path, strlen(path));
    if (required == 0)
        return false;
    wchar_t stack[1200];
    wchar_t *wide = stack;
    if ((size_t) required > sizeof(stack) / sizeof(stack[0])) {
        wide = (wchar_t *) malloc((size_t) required * sizeof(wchar_t));  // xr:allow-raw-alloc
        if (!wide)
            return false;
    }
    bool ok = xr_win_utf8_to_utf16(path, strlen(path), wide, (size_t) required) != 0 &&
              _waccess(wide, 0) == 0;
    if (wide != stack)
        free(wide);  // xr:allow-raw-alloc
    return ok;
#else
    return access(path, X_OK) == 0;
#endif
}

static bool xtc_copy_canonical_path(const char *path, char *out, size_t out_size) {
    XrOsIoPolicy policy = xr_os_io_system_policy();
    if (xr_os_io_realpath(&policy, path, out, out_size) == XR_OS_IO_OK)
        return true;
    int written = snprintf(out, out_size, "%s", path);
    return written >= 0 && (size_t) written < out_size;
}

static bool xtc_candidate_in_dir(const char *dir, size_t dir_len, const char *program, char *out,
                                 size_t out_size) {
    char candidate[1200];
    int written;
    if (!dir || !program || dir_len == 0)
        return false;
    written = snprintf(candidate, sizeof(candidate), "%.*s/%s", (int) dir_len, dir, program);
    if (written < 0 || (size_t) written >= sizeof(candidate) || !xtc_is_executable(candidate))
        return false;
    return xtc_copy_canonical_path(candidate, out, out_size);
}

XR_FUNC bool xtc_find_executable(const char *program, char *out, size_t out_size) {
    if (!program || !program[0] || !out || out_size == 0)
        return false;
    if (xtc_is_path_like(program))
        return xtc_is_executable(program) && xtc_copy_canonical_path(program, out, out_size);

    const char *path_env = getenv("PATH");
    if (!path_env || !path_env[0])
        return false;
#ifdef XR_OS_WINDOWS
    const char path_separator = ';';
#else
    const char path_separator = ':';
#endif
    const char *cur = path_env;
    while (*cur) {
        const char *sep = strchr(cur, path_separator);
        size_t len = sep ? (size_t) (sep - cur) : strlen(cur);
        if (len > 0 && xtc_candidate_in_dir(cur, len, program, out, out_size))
            return true;
#ifdef XR_OS_WINDOWS
        if (len > 0) {
            char exe_name[300];
            int written = snprintf(exe_name, sizeof(exe_name), "%s.exe", program);
            if (written >= 0 && (size_t) written < sizeof(exe_name) &&
                xtc_candidate_in_dir(cur, len, exe_name, out, out_size))
                return true;
        }
#endif
        if (!sep)
            break;
        cur = sep + 1;
    }
    return false;
}
