/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * proc_self_unix.c - Current-process queries without spawning dependencies
 */
#include "../os_proc.h"
#include "../../base/xfileio.h"
#include "../../base/xio_policy.inc.h"
#include "../../shared/xr_utf8_core.h"
#include "../../shared/xr_path_limit.h"
#include <errno.h>
#include <pthread.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(XR_OS_MACOS)
#include <crt_externs.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#else
extern char **environ;
#endif

static int proc_self_utf8_read(void *context, const uint8_t *address, uint8_t *output) {
    XrIoContext *io = context;
    if (!((io)->status == XR_OS_IO_OK)) return 0;
    *output = *address;
    return 1;
}
static bool proc_self_utf8(XrIoContext *io, const char *text, size_t *length) {
    if (!io_length(io, text, length)) return false;
    XrUtf8ScanResult result = {0};
    if (!xr_utf8_core_scan_strict_read((const uint8_t *)text, *length, proc_self_utf8_read, io, &result))
        return false;
    return result.error == XR_UTF8_OK || io_status(io, XR_OS_IO_BAD_ARGUMENT);
}

static XrOsIoStatus proc_self_executable(char *buffer, size_t capacity) {
#if defined(XR_OS_MACOS)
    if (capacity > UINT32_MAX) return XR_OS_IO_OVERFLOW;
    uint32_t size = (uint32_t)capacity;
    return _NSGetExecutablePath(buffer, &size) == 0 ? XR_OS_IO_OK : XR_OS_IO_OVERFLOW;
#elif defined(XR_OS_LINUX)
    ssize_t count = readlink("/proc/self/exe", buffer, capacity);
    if (count < 0) return io_errno_status(errno);
    if (!count) return XR_OS_IO_IO;
    if ((size_t)count >= capacity) return XR_OS_IO_OVERFLOW;
    buffer[count] = 0;
    return XR_OS_IO_OK;
#else
    (void)buffer; (void)capacity;
    return XR_OS_IO_UNSUPPORTED;
#endif
}

XR_FUNC XrOsIoStatus xr_os_io_self_exe_path(const XrOsIoPolicy *policy, char **output) {
    if (!io_policy_valid(policy) || !output || *output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    char *raw = io_alloc(&io, XR_PATH_LIMIT_MAX_PATH), *result = NULL;
    if (raw && ((&io)->status == XR_OS_IO_OK))
        io_status(&io, proc_self_executable(raw, XR_PATH_LIMIT_MAX_PATH));
    size_t length = 0;
    if (io.status == XR_OS_IO_OK) (void)proc_self_utf8(&io, raw, &length);
    if (io.status == XR_OS_IO_OK) {
#if defined(XR_OS_MACOS)
        io_status(&io, xr_realpath_owned(policy, raw, &result));
        if (io.status == XR_OS_IO_OK) (void)proc_self_utf8(&io, result, &length);
#else
        result = raw; raw = NULL;
#endif
    }
    io_free(&io, raw);
    if (io.status == XR_OS_IO_OK) *output = result;
    else io_free(&io, result);
    return io.status;
}

XR_FUNC XrOsIoStatus xr_os_io_hostname(const XrOsIoPolicy *policy, char **output) {
    if (!io_policy_valid(policy) || !output || *output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    for (size_t capacity = 256;; capacity *= 2) {
        char *text = io_alloc(&io, capacity);
        if (!text) return io.status;
        /* A successful result that fills the buffer may have been truncated. */
        memset(text, 255, capacity);
        errno = 0;
        int rc = gethostname(text, capacity);
        const int error = rc ? errno : 0;
        if ((!rc && !memchr(text, 0, capacity - 1)) || error == ENAMETOOLONG) {
            io_free(&io, text);
            if (capacity > SIZE_MAX / 2) return XR_OS_IO_OVERFLOW;
            continue;
        }
        if (rc) io_status(&io, error ? io_errno_status(error) : XR_OS_IO_IO);
        size_t length = 0;
        if (io.status == XR_OS_IO_OK && proc_self_utf8(&io, text, &length) && !length)
            io_status(&io, XR_OS_IO_BAD_ARGUMENT);
        if (io.status == XR_OS_IO_OK) *output = text;
        else io_free(&io, text);
        return io.status;
    }
}

static XrOsIoStatus proc_self_account_text(const XrOsIoPolicy *policy, bool home, char **output) {
    if (!io_policy_valid(policy) || !output || *output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    const uid_t uid = geteuid();
    const long recommended = sysconf(_SC_GETPW_R_SIZE_MAX);
    size_t capacity = recommended > 0 ? (size_t)recommended : 1024;
    for (;;) {
        char *buffer = io_alloc(&io, capacity);
        if (!buffer) return io.status;
        struct passwd record = {0}, *found = NULL;
        const int error = getpwuid_r(uid, &record, buffer, capacity, &found);
        if (error == ERANGE) {
            io_free(&io, buffer);
            if (capacity > SIZE_MAX / 2) return XR_OS_IO_OVERFLOW;
            capacity *= 2;
            continue;
        }
        if (error) io_status(&io, error == ENOMEM ? XR_OS_IO_OUT_OF_MEMORY : XR_OS_IO_IO);
        else if (!found) io_status(&io, XR_OS_IO_NOT_FOUND);
        char *result = NULL;
        if (io.status == XR_OS_IO_OK) {
            const char *text = home ? found->pw_dir : found->pw_name;
            size_t length = 0;
            if (io_length(&io, text, &length)) {
                if (home && !length) io_status(&io, XR_OS_IO_BAD_ARGUMENT);
                else {
                    result = io_alloc(&io, length + 1);
                    if (result) (void)io_copy(&io, result, text, length + 1);
                }
            }
        }
        io_free(&io, buffer);
        if (io.status == XR_OS_IO_OK) *output = result;
        else io_free(&io, result);
        return io.status;
    }
}

XR_FUNC XrOsIoStatus xr_os_io_system_username(const XrOsIoPolicy *policy, char **output) {
    return proc_self_account_text(policy, false, output);
}

XR_FUNC XrOsIoStatus xr_os_io_system_homedir(const XrOsIoPolicy *policy, char **output) {
    return proc_self_account_text(policy, true, output);
}

/* The owned POSIX environment provider serializes access to libc storage.
 * Allocation and cancellation callbacks can reenter host queries and run
 * outside this lock. */
static pthread_mutex_t environment_lock = PTHREAD_MUTEX_INITIALIZER;

XR_FUNC XrOsIoStatus xr_os_io_environment_bytes(const XrOsIoPolicy *policy,
    const char *name, char **output) {
    if (!io_policy_valid(policy) || !name || !output || *output) return XR_OS_IO_BAD_ARGUMENT;
    if (!*name || strchr(name, '=')) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    char *result = NULL;
    size_t length = 0, capacity = 0;
    for (;;) {
        if (pthread_mutex_lock(&environment_lock) != 0) {
            io_status(&io, XR_OS_IO_IO);
            break;
        }
        const char *value = getenv(name);
        if (!value) io_status(&io, XR_OS_IO_NOT_FOUND);
        else (void)io_length(&io, value, &length);
        const bool complete = io.status == XR_OS_IO_OK && length < capacity;
        if (complete) memcpy(result, value, length + 1);
        (void)pthread_mutex_unlock(&environment_lock);
        if (complete || io.status != XR_OS_IO_OK) break;
        io_free(&io, result);
        capacity = length + 1;
        result = io_alloc(&io, capacity);
        if (!result) break;
    }
    if (io.status == XR_OS_IO_OK) *output = result;
    else io_free(&io, result);
    return io.status;
}

XR_FUNC XrOsIoStatus xr_os_io_environment_get(const XrOsIoPolicy *policy,
    const char *name, char **output) {
    if (!io_policy_valid(policy) || !name || !output || *output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    size_t length = 0;
    if (!proc_self_utf8(&io, name, &length)) return io.status;
    char *value = NULL;
    io_status(&io, xr_os_io_environment_bytes(policy, name, &value));
    if (io.status == XR_OS_IO_OK && proc_self_utf8(&io, value, &length)) *output = value;
    else io_free(&io, value);
    return io.status;
}

XR_FUNC XrOsIoStatus xr_os_io_environment_set(const XrOsIoPolicy *policy,
    const char *name, const char *value, bool (*current)(void *context), bool *output) {
    if (!io_policy_valid(policy) || !name || !current || !output) return XR_OS_IO_BAD_ARGUMENT;
    if (!*name || strchr(name, '=')) {
        *output = false;
        return XR_OS_IO_OK;
    }
    XrIoContext io = {policy, XR_OS_IO_OK};
    size_t length = 0;
    if (!proc_self_utf8(&io, name, &length) || (value && !proc_self_utf8(&io, value, &length)))
        return io.status;

    /* Recheck admission if a concurrent environment access made us wait.
     * Once admitted, setenv copies the caller's strings into libc storage. */
    for (;;) {
        if (!current(policy->context)) return XR_OS_IO_CANCELLED;
        const int lock_result = pthread_mutex_trylock(&environment_lock);
        if (lock_result == 0) break;
        if (lock_result != EBUSY || pthread_mutex_lock(&environment_lock) != 0) return XR_OS_IO_IO;
        (void)pthread_mutex_unlock(&environment_lock);
    }
    const int result = value ? setenv(name, value, 1) : unsetenv(name);
    const int error = result ? errno : 0;
    (void)pthread_mutex_unlock(&environment_lock);

    if (error == ENOMEM) return XR_OS_IO_OUT_OF_MEMORY;
    *output = result == 0;
    return XR_OS_IO_OK;
}

/* Joins ENTRIES as terminated strings and returns the bytes they need. Nothing
 * is written past CAPACITY, so a short buffer only measures. */
static size_t proc_self_join(char *const *entries, size_t count, char *block, size_t capacity) {
    size_t used = 0;
    for (size_t i = 0; i < count && entries[i]; ++i) {
        const size_t size = strlen(entries[i]) + 1;
        if (used <= capacity && size <= capacity - used) memcpy(block + used, entries[i], size);
        used += size;
    }
    return used;
}

XR_FUNC XrOsIoStatus xr_os_io_environment_block(const XrOsIoPolicy *policy, char **output, size_t *length) {
    if (!io_policy_valid(policy) || !output || *output || !length) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    char *block = NULL;
    size_t capacity = 0;
    for (;;) {
        if (pthread_mutex_lock(&environment_lock) != 0) {
            io_free(&io, block);
            return XR_OS_IO_IO;
        }
#if defined(XR_OS_MACOS)
        char *const *entries = *_NSGetEnviron();
#else
        char *const *entries = environ;
#endif
        const size_t needed = entries ? proc_self_join(entries, SIZE_MAX, block, capacity) : 0;
        (void)pthread_mutex_unlock(&environment_lock);
        if (block && needed <= capacity) {
            block[needed] = '\0';
            *output = block;
            *length = needed;
            return XR_OS_IO_OK;
        }
        io_free(&io, block);
        capacity = needed;
        block = io_alloc(&io, capacity + 1);
        if (!block) return io.status;
    }
}

static int program_argument_count;
static char *const *program_argument_values;

XR_FUNC void xr_os_program_arguments_set(int count, char *const *values) {
    program_argument_count = count > 0 ? count : 0;
    program_argument_values = values;
}

XR_FUNC XrOsIoStatus xr_os_io_program_arguments(const XrOsIoPolicy *policy, char **output, size_t *length) {
    if (!io_policy_valid(policy) || !output || *output || !length) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    const size_t count = (size_t)program_argument_count;
    const size_t needed = proc_self_join(program_argument_values, count, NULL, 0);
    char *block = io_alloc(&io, needed + 1);
    if (!block) return io.status;
    (void)proc_self_join(program_argument_values, count, block, needed);
    block[needed] = '\0';
    *output = block;
    *length = needed;
    return XR_OS_IO_OK;
}

int64_t xr_proc_self_pid(void) {
    return (int64_t) getpid();
}

int xr_proc_self_exe_path(char *buf, size_t size) {
    if (buf == NULL || size == 0) {
        return -1;
    }
#if defined(XR_OS_MACOS)
    char raw[PATH_MAX];
    if (proc_self_executable(raw, sizeof(raw)) != XR_OS_IO_OK) {
        return -1;
    }
    char resolved[PATH_MAX];
    const char *src = realpath(raw, resolved) ? resolved : raw;
    size_t len = strlen(src);
    if (len + 1 > size) {
        return -1;
    }
    memcpy(buf, src, len + 1);
    return 0;
#elif defined(XR_OS_LINUX)
    return proc_self_executable(buf, size) == XR_OS_IO_OK ? 0 : -1;
#else
    /* BSDs vary (sysctl KERN_PROC_PATHNAME vs /proc); no in-tree
     * caller targets them yet, so report unsupported rather than
     * guess a wrong path. */
    return -1;
#endif
}

bool xr_proc_debugger_attached(void) {
#if defined(XR_OS_MACOS)
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    struct kinfo_proc info;
    memset(&info, 0, sizeof(info));
    size_t size = sizeof(info);
    if (sysctl(mib, 4, &info, &size, NULL, 0) != 0) {
        return false;
    }
    return (info.kp_proc.p_flag & P_TRACED) != 0;
#elif defined(XR_OS_LINUX)
    // /proc/self/status has a "TracerPid:\t<n>\n" line; non-zero
    // means a debugger is attached.
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) {
        return false;
    }
    char line[256];
    bool attached = false;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "TracerPid:", 10) == 0) {
            const char *p = line + 10;
            while (*p == ' ' || *p == '\t') {
                p++;
            }
            if (*p && *p != '0') {
                attached = true;
            }
            break;
        }
    }
    fclose(f);
    return attached;
#else
    return false;
#endif
}
