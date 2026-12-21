/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xwindows_utf8.h - Strict owned UTF-16 locators for Windows filesystem calls
 */
#ifndef XR_WINDOWS_UTF8_H
#define XR_WINDOWS_UTF8_H
#include "xmalloc.h"
#include "xio_policy.inc.h"
#include "../shared/xr_win_utf.h"
#include "../shared/xr_wtf8_core.h"
typedef enum XrWinPathStatus {
    XR_WIN_PATH_OK, XR_WIN_PATH_INVALID, XR_WIN_PATH_LIMIT, XR_WIN_PATH_OOM
} XrWinPathStatus;
static inline XrOsIoStatus io_windows_status(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: return XR_OS_IO_NOT_FOUND;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return XR_OS_IO_EXISTS;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: return XR_OS_IO_OUT_OF_MEMORY;
    case ERROR_FILENAME_EXCED_RANGE: case ERROR_BUFFER_OVERFLOW: return XR_OS_IO_OVERFLOW;
    case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME: case ERROR_INVALID_PARAMETER:
    case ERROR_NO_UNICODE_TRANSLATION: return XR_OS_IO_BAD_ARGUMENT;
    default: return XR_OS_IO_IO;
    }
}
/* Only concrete path/API refusals set this cause; conversion and allocator
 * errors retain their original typed status. */
static inline bool xr_win_path_error_refused(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME: case ERROR_INVALID_DRIVE: case ERROR_BAD_NETPATH:
    case ERROR_BAD_NET_NAME: case ERROR_FILENAME_EXCED_RANGE: case ERROR_BUFFER_OVERFLOW:
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION:
    case ERROR_DIRECTORY: case ERROR_NOT_READY: case ERROR_WRITE_PROTECT:
        return true;
    default: return false;
    }
}
static inline int64_t io_windows_refusal(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NETPATH: case ERROR_BAD_NET_NAME: return XR_IO_NOT_FOUND;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION:
    case ERROR_PRIVILEGE_NOT_HELD: return XR_IO_PERMISSION_DENIED;
    case ERROR_DIRECTORY: return XR_IO_NOT_DIRECTORY;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return XR_IO_ALREADY_EXISTS;
    case ERROR_DIR_NOT_EMPTY: return XR_IO_DIRECTORY_NOT_EMPTY;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: return XR_IO_NO_SPACE;
    case ERROR_DISK_QUOTA_EXCEEDED: return XR_IO_QUOTA_EXCEEDED;
    case ERROR_TOO_MANY_OPEN_FILES: return XR_IO_TOO_MANY_OPEN_FILES;
    case ERROR_WRITE_PROTECT: return XR_IO_READ_ONLY_FILE_SYSTEM;
    case ERROR_NOT_SAME_DEVICE: return XR_IO_DIFFERENT_FILE_SYSTEMS;
    case ERROR_BUSY: case ERROR_DELETE_PENDING: return XR_IO_IN_USE;
    case ERROR_CANT_RESOLVE_FILENAME: return XR_IO_TOO_MANY_LINKS;
    case ERROR_FILENAME_EXCED_RANGE: case ERROR_BUFFER_OVERFLOW: return XR_IO_NAME_TOO_LONG;
    case ERROR_BROKEN_PIPE: case ERROR_NO_DATA: case ERROR_PIPE_NOT_CONNECTED: return XR_IO_BROKEN_PIPE;
    case ERROR_NOT_READY: case ERROR_CRC: case ERROR_GEN_FAILURE: case ERROR_IO_DEVICE: return XR_IO_DEVICE_ERROR;
    case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME: case ERROR_INVALID_PARAMETER: return XR_IO_INVALID_ARGUMENT;
    case ERROR_NOT_A_REPARSE_POINT: return XR_IO_NOT_A_LINK;
    case ERROR_INVALID_HANDLE: return XR_IO_FILE_CLOSED;
    case ERROR_NOT_SUPPORTED: case ERROR_INVALID_FUNCTION: return XR_IO_NOT_SUPPORTED;
    case ERROR_FILE_TOO_LARGE: return XR_IO_FILE_TOO_LARGE;
    default: return XR_IO_SYSTEM_ERROR | error;
    }
}
/* Memory of this process running out and cancellation end a file request;
 * every other error is a refusal, which the caller publishes with OK. */
static inline XrOsIoStatus io_windows_refused(DWORD error) {
    switch (error) {
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: return XR_OS_IO_OUT_OF_MEMORY;
    case ERROR_NOT_ENOUGH_QUOTA: case ERROR_MAX_THRDS_REACHED: return XR_OS_IO_MEMORY_LIMIT;
    case ERROR_OPERATION_ABORTED: return XR_OS_IO_CANCELLED;
    default: xr_io_refuse(io_windows_refusal(error)); return XR_OS_IO_OK;
    }
}
/* Marks a path this platform cannot name, for a caller that reports it. */
static inline void xr_win_path_refuse(bool *platform_refusal, int64_t reason) {
    if (!platform_refusal) return;
    *platform_refusal = true;
    xr_io_refuse(reason);
}
static inline XrOsIoStatus xr_win_utf8_owned_classified(const XrOsIoPolicy *policy,
    const char *text, wchar_t **output, size_t *units, bool *platform_refusal) {
    if (!io_policy_valid(policy) || !text || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    size_t length = 0;
    if (!io_length(&io, text, &length)) return io.status;
    if (length > INT_MAX) return XR_OS_IO_OVERFLOW;
    int count = 0;
    if (length) {
        if (!((&io)->status == XR_OS_IO_OK)) return io.status;
        count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, (int)length, NULL, 0);
        if (!count) return io_windows_status(GetLastError());
    }
    if (count >= 32768) {
        xr_win_path_refuse(platform_refusal, XR_IO_NAME_TOO_LONG);
        return XR_OS_IO_OVERFLOW;
    }
    size_t bytes = ((size_t)count + 1) * sizeof(wchar_t);
    wchar_t *wide = io_alloc(&io, bytes);
    if (!wide) return io.status;
    if (length && ((&io)->status == XR_OS_IO_OK) &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, (int)length, wide, count) != count)
        io_status(&io, io_windows_status(GetLastError()));
    if ((&io)->status == XR_OS_IO_OK) wide[count] = 0;
    if (io.status != XR_OS_IO_OK) io_free(&io, wide);
    else { *output = wide; if (units) *units = (size_t)count; }
    return io.status;
}
static inline XrOsIoStatus xr_win_utf8_owned(const XrOsIoPolicy *policy,
    const char *text, wchar_t **output, size_t *units) {
    return xr_win_utf8_owned_classified(policy, text, output, units, NULL);
}
static inline XrOsIoStatus xr_win_utf8_text_owned(const XrOsIoPolicy *policy,
    const char *text, wchar_t **output) {
    return xr_win_utf8_owned(policy, text, output, NULL);
}
/* Extended locators must not turn ordinary DOS device or trimmed names into
 * different filesystem objects. Already explicit device locators are unchanged. */
static inline bool xr_win_path_component_classified(XrIoContext *io, const wchar_t *text,
    size_t length, bool *platform_refusal) {
    if (!length) return true;
    if (!((io)->status == XR_OS_IO_OK)) return false;
    if (text[length - 1] == L'.' || text[length - 1] == L' ') {
        xr_win_path_refuse(platform_refusal, XR_IO_INVALID_ARGUMENT);
        return io_status(io, XR_OS_IO_BAD_ARGUMENT);
    }
    wchar_t stem[8]; size_t count = 0;
    while (count < length && count < 8) {
        if (!((io)->status == XR_OS_IO_OK)) return false;
        wchar_t c = text[count];
        if (c == L'.' || c == L':') break;
        stem[count++] = c >= L'a' && c <= L'z' ? c - (L'a' - L'A') : c;
    }
    bool device = (count == 3 && ((stem[0] == L'C' && stem[1] == L'O' && stem[2] == L'N') ||
        (stem[0] == L'P' && stem[1] == L'R' && stem[2] == L'N') ||
        (stem[0] == L'A' && stem[1] == L'U' && stem[2] == L'X') ||
        (stem[0] == L'N' && stem[1] == L'U' && stem[2] == L'L'))) ||
        (count == 4 && ((stem[0] == L'C' && stem[1] == L'O' && stem[2] == L'M') ||
        (stem[0] == L'L' && stem[1] == L'P' && stem[2] == L'T')) &&
        ((stem[3] >= L'1' && stem[3] <= L'9') || stem[3] == 0xB9 || stem[3] == 0xB2 || stem[3] == 0xB3));
    if (count == 6 || count == 7) {
        if (!((io)->status == XR_OS_IO_OK)) return false;
        device = device || (count == 6 && !memcmp(stem, L"CONIN$", 6 * sizeof(wchar_t))) ||
            (count == 7 && !memcmp(stem, L"CONOUT$", 7 * sizeof(wchar_t)));
    }
    if (!device) return true;
    xr_win_path_refuse(platform_refusal, XR_IO_INVALID_ARGUMENT);
    return io_status(io, XR_OS_IO_BAD_ARGUMENT);
}
static inline bool xr_win_path_component(XrIoContext *io, const wchar_t *text, size_t length) {
    return xr_win_path_component_classified(io, text, length, NULL);
}
static inline bool xr_win_path_components_classified(XrIoContext *io, const wchar_t *wide,
    size_t count, bool *platform_refusal) {
    if (!((io)->status == XR_OS_IO_OK)) return false;
    bool unc = count >= 2 && (wide[0] == L'\\' || wide[0] == L'/') &&
        (wide[1] == L'\\' || wide[1] == L'/');
    size_t start = unc ? 2 : count >= 2 && wide[1] == L':' ? 2 : 0;
    unsigned unc_parts = unc ? 2 : 0;
    size_t segment = start;
    for (size_t i = start; i <= count; ++i) {
        if (!((io)->status == XR_OS_IO_OK)) return false;
        if (wide[i] != L'\\' && wide[i] != L'/' && wide[i]) continue;
        size_t length = i - segment;
        if (unc_parts && length) --unc_parts;
        else if (length) {
            if (!((io)->status == XR_OS_IO_OK)) return false;
            bool dot = (length == 1 && wide[segment] == L'.') ||
                (length == 2 && wide[segment] == L'.' && wide[segment + 1] == L'.');
            if (!dot && !xr_win_path_component_classified(io, wide + segment, length, platform_refusal)) return false;
        }
        segment = i + 1;
    }
    return true;
}
static inline bool xr_win_path_components(XrIoContext *io, const wchar_t *wide, size_t count) {
    return xr_win_path_components_classified(io, wide, count, NULL);
}
static inline bool xr_win_drive_rooted(const wchar_t *wide, size_t count) {
    return count >= 3 && ((wide[0] >= L'A' && wide[0] <= L'Z') ||
        (wide[0] >= L'a' && wide[0] <= L'z')) && wide[1] == L':' &&
        (wide[2] == L'\\' || wide[2] == L'/');
}

/* The server and share root are not DOS path components. */
static inline bool xr_win_has_unc_root(const wchar_t *wide, size_t count) {
    size_t position = 0;
    for (unsigned n = 0; n < 2; ++n) {
        size_t begin = position;
        while (position < count && wide[position] != L'\\') {
            if (wide[position] == L'/') return false;
            ++position;
        }
        if (position == begin || (!n && position == count)) return false;
        if (position < count) ++position;
    }
    return true;
}

/* The caller owns any scratch allocation even if Win32 cannot select a path. */
static inline const wchar_t *xr_win_full_path(XrIoContext *io, const wchar_t *wide,
    wchar_t local[MAX_PATH], wchar_t **scratch, DWORD *length, bool *platform_refusal) {
    /* Only a successful absolute result is authoritative. An insufficient
     * buffer may have observed a different process directory from the refill. */
    wchar_t *absolute = local;
    DWORD capacity = MAX_PATH;
    DWORD count = GetFullPathNameW(wide, capacity, absolute, NULL);
    if (count >= capacity && count <= 32768) {
        capacity = 32768;
        *scratch = io_alloc(io, (size_t)capacity * sizeof(**scratch));
        if (*scratch) {
            absolute = *scratch;
            count = GetFullPathNameW(wide, capacity, absolute, NULL);
        } else if (io->status == XR_OS_IO_OK) io_status(io, XR_OS_IO_BAD_ARGUMENT);
    }
    if (io->status == XR_OS_IO_OK && !count) {
        DWORD error = GetLastError();
        if (xr_win_path_error_refused(error)) xr_win_path_refuse(platform_refusal, io_windows_refusal(error));
        io_status(io, io_windows_status(error));
    } else if (io->status == XR_OS_IO_OK && count >= capacity) {
        xr_win_path_refuse(platform_refusal, XR_IO_NAME_TOO_LONG);
        io_status(io, XR_OS_IO_OVERFLOW);
    }
    if (io->status == XR_OS_IO_OK && absolute[count])
        io_status(io, XR_OS_IO_BAD_ARGUMENT);
    if (io->status != XR_OS_IO_OK) return NULL;
    if (length) *length = count;
    return absolute;
}

/* The slot owns a policy allocation. Success may replace it; failure leaves
 * the original allocation intact for the caller's unconditional cleanup. */
static inline XrOsIoStatus xr_win_path_locator_owned_classified(const XrOsIoPolicy *policy,
    wchar_t **slot, size_t count, bool *platform_refusal) {
    if (!io_policy_valid(policy) || !slot || !*slot) return XR_OS_IO_BAD_ARGUMENT;
    wchar_t *wide = *slot;
    XrIoContext io = {policy, XR_OS_IO_OK};
    if (count >= 32768) {
        xr_win_path_refuse(platform_refusal, XR_IO_NAME_TOO_LONG);
        return XR_OS_IO_OVERFLOW;
    }
    if (!count || (count >= 4 && wide[0] == L'\\' && wide[1] == L'\\' &&
        (wide[2] == L'?' || wide[2] == L'.') && wide[3] == L'\\')) return XR_OS_IO_OK;
    bool rooted = (count >= 2 && (wide[0] == L'\\' || wide[0] == L'/') &&
        (wide[1] == L'\\' || wide[1] == L'/')) ||
        xr_win_drive_rooted(wide, count);
    if (rooted && count < MAX_PATH - 12) return XR_OS_IO_OK;
    if (count >= MAX_PATH - 12 && !xr_win_path_components_classified(&io, wide, count, platform_refusal))
        return io.status;

    wchar_t local[MAX_PATH], *scratch = NULL;
    DWORD length = 0;
    const wchar_t *absolute = xr_win_full_path(&io, wide, local, &scratch, &length, platform_refusal);

    size_t skip = 0, prefix = 0;
    if (io.status == XR_OS_IO_OK) {
        bool double_slash = length >= 2 && absolute[0] == L'\\' && absolute[1] == L'\\';
        bool namespace = double_slash && length >= 4 && absolute[3] == L'\\' &&
            (absolute[2] == L'?' || absolute[2] == L'.');
        if (namespace) {
            /* Win32 already supplied this qualified spelling in its absolute
             * result. Keep that namespace without applying another prefix. */
            if (length == 4) io_status(&io, XR_OS_IO_BAD_ARGUMENT);
        } else {
            bool drive = xr_win_drive_rooted(absolute, length) && absolute[2] == L'\\';
            bool unc = double_slash && xr_win_has_unc_root(absolute + 2, length - 2);
            if (!drive && !unc) {
                xr_win_path_refuse(platform_refusal, XR_IO_INVALID_ARGUMENT);
                io_status(&io, XR_OS_IO_BAD_ARGUMENT);
            } else if (rooted || length >= MAX_PATH - 12) {
                if (count < MAX_PATH - 12)
                    (void)xr_win_path_components_classified(&io, wide, count, platform_refusal);
                (void)xr_win_path_components_classified(&io, absolute, length, platform_refusal);
                skip = unc ? 2 : 0;
                prefix = unc ? 8 : 4;
            }
        }
    }
    size_t locator_length = prefix + length - skip;
    if (io.status == XR_OS_IO_OK && locator_length >= 32768) {
        xr_win_path_refuse(platform_refusal, XR_IO_NAME_TOO_LONG);
        io_status(&io, XR_OS_IO_OVERFLOW);
    }
    wchar_t *locator = NULL;
    if (io.status == XR_OS_IO_OK) locator = io_alloc(&io, (locator_length + 1) * sizeof(*locator));
    if (!locator && io.status == XR_OS_IO_OK) io_status(&io, XR_OS_IO_BAD_ARGUMENT);
    if (locator && (!prefix || io_copy(&io, locator, skip ? L"\\\\?\\UNC\\" : L"\\\\?\\",
            prefix * sizeof(wchar_t))))
        io_copy(&io, locator + prefix, absolute + skip, (length - skip + 1) * sizeof(wchar_t));
    io_free(&io, scratch);
    if (io.status == XR_OS_IO_OK) { io_free(&io, wide); *slot = locator; }
    else io_free(&io, locator);
    return io.status;
}
static inline XrOsIoStatus xr_win_path_locator_owned(const XrOsIoPolicy *policy,
    wchar_t **slot, size_t count) {
    return xr_win_path_locator_owned_classified(policy, slot, count, NULL);
}
static inline XrOsIoStatus xr_win_utf8_path_owned_classified(const XrOsIoPolicy *policy,
    const char *text, wchar_t **output, bool *platform_refusal) {
    if (platform_refusal) *platform_refusal = false;
    if (!output) return XR_OS_IO_BAD_ARGUMENT;
    wchar_t *wide = NULL; size_t count = 0;
    XrOsIoStatus status = xr_win_utf8_owned_classified(policy, text, &wide, &count, platform_refusal);
    if (status != XR_OS_IO_OK) return status;
    status = xr_win_path_locator_owned_classified(policy, &wide, count, platform_refusal);
    if (status == XR_OS_IO_OK) *output = wide;
    else policy->free(policy->context, wide);
    return status;
}
static inline XrOsIoStatus xr_win_utf8_path_owned(const XrOsIoPolicy *policy,
    const char *text, wchar_t **output) {
    return xr_win_utf8_path_owned_classified(policy, text, output, NULL);
}
static inline XrOsIoStatus xr_win_utf16_text_owned(const XrOsIoPolicy *policy,
    const wchar_t *text, char **output) {
    if (!io_policy_valid(policy) || !text || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    size_t length = 0;
    while ((&io)->status == XR_OS_IO_OK) {
        if (!text[length]) break;
        if (length == INT_MAX) return XR_OS_IO_OVERFLOW;
        ++length;
    }
    if (io.status != XR_OS_IO_OK) return io.status;
    int count = 0;
    if (length) {
        if (!((&io)->status == XR_OS_IO_OK)) return io.status;
        count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, (int)length, NULL, 0, NULL, NULL);
        if (!count) return io_windows_status(GetLastError());
    }
    char *bytes = io_alloc(&io, (size_t)count + 1);
    if (!bytes) return io.status;
    if (length && ((&io)->status == XR_OS_IO_OK) &&
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, (int)length, bytes, count, NULL, NULL) != count)
        io_status(&io, io_windows_status(GetLastError()));
    if ((&io)->status == XR_OS_IO_OK) bytes[count] = 0;
    if (io.status != XR_OS_IO_OK) io_free(&io, bytes);
    else *output = bytes;
    return io.status;
}
/* Host text as bytes: an unpaired surrogate is kept instead of refused. */
static inline XrOsIoStatus xr_win_utf16_bytes_owned(const XrOsIoPolicy *policy,
    const wchar_t *text, char **output) {
    if (!io_policy_valid(policy) || !text || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    const size_t units = wcslen(text);
    if (units > (SIZE_MAX - 1) / 3) return XR_OS_IO_OVERFLOW;
    const size_t size = xr_wtf8_from_utf16((const uint16_t *)text, units, NULL);
    char *bytes = io_alloc(&io, size + 1);
    if (!bytes) return io.status;
    (void)xr_wtf8_from_utf16((const uint16_t *)text, units, bytes);
    bytes[size] = 0;
    *output = bytes;
    return XR_OS_IO_OK;
}
static inline void xr_win_utf8_arguments_free(int count, char **arguments) {
    if (!arguments) return;
    for (int i = 0; i < count; ++i) xr_free(arguments[i]);
    xr_free(arguments);
}
static inline char **xr_win_utf16_arguments(int count, wchar_t **arguments, XrWinPathStatus *status) {
    *status = XR_WIN_PATH_INVALID;
    if (count < 0 || (count && !arguments) || (size_t)count > SIZE_MAX / sizeof(char *) - 1) return NULL;
    char **result = xr_calloc((size_t)count + 1, sizeof(*result));
    if (!result) { *status = XR_WIN_PATH_OOM; return NULL; }
    for (int i = 0; i < count; ++i) {
        XrOsIoPolicy policy = xr_os_io_system_policy();
        XrOsIoStatus converted = xr_win_utf16_bytes_owned(&policy, arguments[i], &result[i]);
        *status = converted == XR_OS_IO_OK ? XR_WIN_PATH_OK : converted == XR_OS_IO_OVERFLOW ? XR_WIN_PATH_LIMIT :
            converted == XR_OS_IO_OUT_OF_MEMORY ? XR_WIN_PATH_OOM : XR_WIN_PATH_INVALID;
        if (!result[i]) { xr_win_utf8_arguments_free(count, result); return NULL; }
    }
    *status = XR_WIN_PATH_OK;
    return result;
}
#endif // XR_WINDOWS_UTF8_H
