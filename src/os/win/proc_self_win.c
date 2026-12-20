/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * proc_self_win.c - Current-process queries without spawning dependencies
 */
#include "../os_proc.h"
#include "../../shared/xr_win_utf.h"
#include "../../base/xwindows_utf8.h"
#include "../../shared/xr_utf8_core.h"
#include "../../shared/xr_win_command_line.h"
#include <userenv.h>

/* Both runtime and owned queries read the executable through this one call.
 * The fixed-buffer runtime query does not acquire a compiler resource domain. */
static XrOsIoStatus proc_self_executable(wchar_t *buffer, DWORD capacity, DWORD *length) {
    DWORD count = GetModuleFileNameW(NULL, buffer, capacity);
    if (!count) return io_windows_status(GetLastError());
    if (count >= capacity) return XR_OS_IO_OVERFLOW;
    *length = count;
    return XR_OS_IO_OK;
}
static XrOsIoStatus proc_environment_error(DWORD error) {
    if (error == ERROR_ENVVAR_NOT_FOUND) return XR_OS_IO_NOT_FOUND;
    XrOsIoStatus status = io_windows_status(error);
    return status == XR_OS_IO_NOT_FOUND ? XR_OS_IO_IO : status;
}

XR_FUNC XrOsIoStatus xr_os_io_self_exe_path(const XrOsIoPolicy *policy, char **output) {
    if (!io_policy_valid(policy) || !output || *output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    char *result = NULL;
    for (DWORD capacity = 256; io.status == XR_OS_IO_OK; capacity *= 2) {
        size_t bytes = (size_t)capacity * sizeof(wchar_t);
        wchar_t *wide = io_alloc(&io, bytes);
        DWORD length = 0;
        XrOsIoStatus queried = XR_OS_IO_OK;
        if (wide && ((&io)->status == XR_OS_IO_OK)) queried = proc_self_executable(wide, capacity, &length);
        if (io.status == XR_OS_IO_OK && queried == XR_OS_IO_OVERFLOW && capacity < 32768) {
            io_free(&io, wide);
            continue;
        }
        io_status(&io, queried);
        if (io.status == XR_OS_IO_OK) io_status(&io, xr_win_utf16_text_owned(policy, wide, &result));
        io_free(&io, wide);
        break;
    }
    if (io.status == XR_OS_IO_OK) *output = result;
    return io.status;
}

XR_FUNC XrOsIoStatus xr_os_io_hostname(const XrOsIoPolicy *policy,char **output) {
    if(!io_policy_valid(policy) || !output || *output)return XR_OS_IO_BAD_ARGUMENT;
    DWORD capacity=0;
    BOOL sized=GetComputerNameExW(ComputerNameDnsHostname,NULL,&capacity);
    DWORD sizing_error=sized?ERROR_SUCCESS:GetLastError();
    if(sized)return XR_OS_IO_IO;
    if(sizing_error!=ERROR_MORE_DATA)return io_windows_status(sizing_error);
    if(!capacity)return XR_OS_IO_IO;
    XrIoContext io={policy,XR_OS_IO_OK};
    for(;;) {
        if((uint64_t)capacity>SIZE_MAX/sizeof(wchar_t))return XR_OS_IO_OVERFLOW;
        wchar_t *wide=io_alloc(&io,(size_t)capacity*sizeof(*wide));
        if(!wide)return io.status;
        DWORD used=capacity;
        BOOL read=GetComputerNameExW(ComputerNameDnsHostname,wide,&used);
        DWORD error=read?ERROR_SUCCESS:GetLastError();
        if(!read && error==ERROR_MORE_DATA && used>capacity) {
            io_free(&io,wide);
            DWORD doubled=capacity>UINT32_MAX/2?UINT32_MAX:capacity*2;
            capacity=used>doubled?used:doubled;continue;
        }
        if(!read)io_status(&io,io_windows_status(error));
        else if(!used || used>=capacity || !wide[0] || wide[used])io_status(&io,XR_OS_IO_BAD_ARGUMENT);
        char *text=NULL;
        if(io.status==XR_OS_IO_OK)io_status(&io,xr_win_utf16_text_owned(policy,wide,&text));
        io_free(&io,wide);
        if(io.status==XR_OS_IO_OK)*output=text;
        else io_free(&io,text);
        return io.status;
    }
}

static XrOsIoStatus proc_username_error(DWORD error) {
    if(error==ERROR_NOT_ENOUGH_MEMORY || error==ERROR_OUTOFMEMORY)return XR_OS_IO_OUT_OF_MEMORY;
    return XR_OS_IO_IO;
}
XR_FUNC XrOsIoStatus xr_os_io_system_username(const XrOsIoPolicy *policy,char **output) {
    if(!io_policy_valid(policy) || !output || *output)return XR_OS_IO_BAD_ARGUMENT;
    wchar_t probe[1]={0};DWORD capacity=1;
    BOOL read=GetUserNameW(probe,&capacity);
    DWORD error=read?ERROR_SUCCESS:GetLastError();
    if(read) {
        if(capacity!=1 || probe[0])return XR_OS_IO_IO;
        return xr_win_utf16_bytes_owned(policy,probe,output);
    }
    if(error!=ERROR_INSUFFICIENT_BUFFER)return proc_username_error(error);
    if(capacity<=1)return XR_OS_IO_IO;
    XrIoContext io={policy,XR_OS_IO_OK};
    for(;;) {
        if((uint64_t)capacity>SIZE_MAX/sizeof(wchar_t))return XR_OS_IO_OVERFLOW;
        wchar_t *wide=io_alloc(&io,(size_t)capacity*sizeof(*wide));
        if(!wide)return io.status;
        DWORD used=capacity;
        read=GetUserNameW(wide,&used);error=read?ERROR_SUCCESS:GetLastError();
        if(!read && error==ERROR_INSUFFICIENT_BUFFER && used>capacity) {
            io_free(&io,wide);capacity=used;continue;
        }
        if(!read)io_status(&io,proc_username_error(error));
        else if(!used || used>capacity || wide[used-1] || wmemchr(wide,0,used-1))
            io_status(&io,XR_OS_IO_BAD_ARGUMENT);
        char *text=NULL;
        if(io.status==XR_OS_IO_OK)io_status(&io,xr_win_utf16_bytes_owned(policy,wide,&text));
        io_free(&io,wide);
        if(io.status==XR_OS_IO_OK)*output=text;
        else io_free(&io,text);
        return io.status;
    }
}

XR_FUNC XrOsIoStatus xr_os_io_system_homedir(const XrOsIoPolicy *policy,char **output) {
    if(!io_policy_valid(policy) || !output || *output)return XR_OS_IO_BAD_ARGUMENT;
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= _WIN32_WINNT_WIN8
    HANDLE token=GetCurrentThreadEffectiveToken();DWORD capacity=0;
    BOOL sized=GetUserProfileDirectoryW(token,NULL,&capacity);
    DWORD error=sized?ERROR_SUCCESS:GetLastError();
    if(sized)return XR_OS_IO_IO;
    if(error!=ERROR_INSUFFICIENT_BUFFER)return proc_username_error(error);
    if(capacity<=1)return XR_OS_IO_IO;
    XrIoContext io={policy,XR_OS_IO_OK};
    for(;;) {
        if((uint64_t)capacity>SIZE_MAX/sizeof(wchar_t))return XR_OS_IO_OVERFLOW;
        wchar_t *wide=io_alloc(&io,(size_t)capacity*sizeof(*wide));
        if(!wide)return io.status;
        DWORD used=capacity;
        BOOL read=GetUserProfileDirectoryW(token,wide,&used);error=read?ERROR_SUCCESS:GetLastError();
        if(!read && error==ERROR_INSUFFICIENT_BUFFER && used>capacity) {
            io_free(&io,wide);capacity=used;continue;
        }
        if(!read)io_status(&io,proc_username_error(error));
        else if(used<=1 || used>capacity || wide[used-1] || wmemchr(wide,0,used-1))
            io_status(&io,XR_OS_IO_BAD_ARGUMENT);
        char *text=NULL;
        if(io.status==XR_OS_IO_OK)io_status(&io,xr_win_utf16_bytes_owned(policy,wide,&text));
        io_free(&io,wide);
        if(io.status==XR_OS_IO_OK)*output=text;
        else io_free(&io,text);
        return io.status;
    }
#else
    return XR_OS_IO_UNSUPPORTED;
#endif
}

XR_FUNC XrOsIoStatus xr_os_io_environment_bytes(const XrOsIoPolicy *policy,
    const char *name, char **output) {
    if (!io_policy_valid(policy) || !name || !output || *output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    size_t length = 0;
    if (!io_length(&io, name, &length)) return io.status;
    if (!length) return XR_OS_IO_BAD_ARGUMENT;
    for (size_t i = 0; i < length; ++i) {
        if (!((&io)->status == XR_OS_IO_OK)) return io.status;
        if (name[i] == '=') return XR_OS_IO_BAD_ARGUMENT;
    }
    wchar_t *key = NULL, *value = NULL;
    char *result = NULL;
    io_status(&io, xr_win_utf8_text_owned(policy, name, &key));
    DWORD capacity = 0;
    if ((&io)->status == XR_OS_IO_OK) {
        SetLastError(ERROR_SUCCESS);
        capacity = GetEnvironmentVariableW(key, NULL, 0);
        DWORD error = GetLastError();
        if (!capacity && error != ERROR_SUCCESS)
            io_status(&io, proc_environment_error(error));
    }
    if (io.status == XR_OS_IO_OK) {
        if (capacity > 32768) io_status(&io, XR_OS_IO_OVERFLOW);
        else {
            if (!capacity) capacity = 1;
            value = io_alloc(&io, (size_t)capacity * sizeof(wchar_t));
        }
    }
    if (value && ((&io)->status == XR_OS_IO_OK)) {
        SetLastError(ERROR_SUCCESS);
        DWORD count = GetEnvironmentVariableW(key, value, capacity);
        DWORD error = GetLastError();
        if (!count && error != ERROR_SUCCESS)
            io_status(&io, proc_environment_error(error));
        else if (count >= capacity) io_status(&io, XR_OS_IO_IO);
        else if ((&io)->status == XR_OS_IO_OK) value[count] = 0;
    }
    if (io.status == XR_OS_IO_OK) io_status(&io, xr_win_utf16_bytes_owned(policy, value, &result));
    io_free(&io, value); io_free(&io, key);
    if (io.status == XR_OS_IO_OK) *output = result;
    return io.status;
}

XR_FUNC XrOsIoStatus xr_os_io_environment_get(const XrOsIoPolicy *policy,
    const char *name, char **output) {
    if (!output || *output) return XR_OS_IO_BAD_ARGUMENT;
    char *value = NULL;
    const XrOsIoStatus status = xr_os_io_environment_bytes(policy, name, &value);
    if (status != XR_OS_IO_OK) return status;
    if (xr_utf8_core_scan_strict((const uint8_t *)value, strlen(value)).error != XR_UTF8_OK) {
        policy->free(policy->context, value);
        return XR_OS_IO_BAD_ARGUMENT;
    }
    *output = value;
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_environment_set(const XrOsIoPolicy *policy,
    const char *name,const char *value,bool (*current)(void *context),bool *output) {
    if(!io_policy_valid(policy) || !name || !current || !output)return XR_OS_IO_BAD_ARGUMENT;
    if(!*name || strchr(name,'=')) { *output=false;return XR_OS_IO_OK; }
    XrIoContext io={policy,XR_OS_IO_OK};wchar_t *key=NULL,*text=NULL;
    const char *inputs[2]={name,value};
    for(uint32_t i=0;i<(value?2u:1u);++i) {
        size_t length=0;if(!io_length(&io,inputs[i],&length))return io.status;
        if(length>INT_MAX)return XR_OS_IO_OVERFLOW;
        SetLastError(ERROR_SUCCESS);
        int required=xr_win_utf8_to_utf16_required(inputs[i],length);
        if(!required)return GetLastError()==ERROR_NO_UNICODE_TRANSLATION?XR_OS_IO_BAD_ARGUMENT:
            length==INT_MAX?XR_OS_IO_OVERFLOW:XR_OS_IO_BAD_ARGUMENT;
        /* The count includes NUL. Platform text limits are normal refusals;
         * allocation and arithmetic overflow keep their resource status. */
        if(required>32768) {
            if(!current(policy->context))return XR_OS_IO_CANCELLED;
            *output=false;return XR_OS_IO_OK;
        }
    }
    io_status(&io,xr_win_utf8_text_owned(policy,name,&key));
    if(io.status==XR_OS_IO_OK && value)io_status(&io,xr_win_utf8_text_owned(policy,value,&text));
    if(io.status==XR_OS_IO_OK && !current(policy->context))io_status(&io,XR_OS_IO_CANCELLED);
    if (io.status == XR_OS_IO_OK) {
        SetLastError(ERROR_SUCCESS);
        if (SetEnvironmentVariableW(key, text)) *output = true;
        else {
            const DWORD error = GetLastError();
            const XrOsIoStatus status = io_windows_status(error);
            /* An already absent key satisfies a deletion request. */
            if (!value && error == ERROR_ENVVAR_NOT_FOUND) *output = true;
            else if (status == XR_OS_IO_OUT_OF_MEMORY) io_status(&io, status);
            else if (error == ERROR_SUCCESS || error == ERROR_BAD_ENVIRONMENT)
                io_status(&io, XR_OS_IO_IO);
            else *output = false;
        }
    }
    io_free(&io,text);io_free(&io,key);return io.status;
}

XR_FUNC XrOsIoStatus xr_os_io_environment_block(const XrOsIoPolicy *policy, char **output, size_t *length) {
    if (!io_policy_valid(policy) || !output || *output || !length) return XR_OS_IO_BAD_ARGUMENT;
    wchar_t *entries = GetEnvironmentStringsW();
    if (!entries) return io_windows_status(GetLastError());
    size_t units = 0;
    while (entries[units]) units += wcslen(entries + units) + 1;
    XrIoContext io = {policy, XR_OS_IO_OK};
    /* Entry terminators are units of their own and stay in the result. */
    const size_t size = xr_wtf8_from_utf16((const uint16_t *)entries, units, NULL);
    char *block = io_alloc(&io, size + 1);
    if (block) {
        (void)xr_wtf8_from_utf16((const uint16_t *)entries, units, block);
        block[size] = 0;
    }
    if (!FreeEnvironmentStringsW(entries)) io_status(&io, XR_OS_IO_IO);
    if (io.status != XR_OS_IO_OK) {
        io_free(&io, block);
        return io.status;
    }
    *output = block;
    *length = size;
    return XR_OS_IO_OK;
}

static int program_argument_count;
static char *const *program_argument_values;

XR_FUNC void xr_os_program_arguments_set(int count, char *const *values) {
    program_argument_count = count > 0 ? count : 0;
    program_argument_values = values;
}

/* Arguments a host program chose replace those of the process. */
static void proc_selected_arguments(XrIoContext *io, char **output, size_t *length) {
    size_t size = 0;
    for (int i = 0; i < program_argument_count; ++i) size += strlen(program_argument_values[i]) + 1;
    char *block = io_alloc(io, size + 1);
    if (!block) return;
    char *at = block;
    for (int i = 0; i < program_argument_count; ++i) {
        const size_t bytes = strlen(program_argument_values[i]) + 1;
        memcpy(at, program_argument_values[i], bytes);
        at += bytes;
    }
    *at = 0;
    *output = block;
    *length = size;
}

XR_FUNC XrOsIoStatus xr_os_io_program_arguments(const XrOsIoPolicy *policy, char **output, size_t *length) {
    if (!io_policy_valid(policy) || !output || *output || !length) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK};
    if (program_argument_values) {
        proc_selected_arguments(&io, output, length);
        return io.status;
    }
    const uint16_t *line = (const uint16_t *)GetCommandLineW();
    const size_t units = wcslen((const wchar_t *)line);
    uint16_t *split = io_alloc(&io, (units + 1) * sizeof(*split));
    if (!split) return io.status;
    const size_t used = xr_win_command_line_split(line, units, split);
    const size_t size = xr_wtf8_from_utf16(split, used, NULL);
    char *block = io_alloc(&io, size + 1);
    if (block) {
        (void)xr_wtf8_from_utf16(split, used, block);
        block[size] = 0;
        *output = block;
        *length = size;
    }
    io_free(&io, split);
    return io.status;
}

int64_t xr_proc_self_pid(void) {
    return (int64_t) GetCurrentProcessId();
}

int xr_proc_self_exe_path(char *buf, size_t size) {
    if (buf == NULL || size == 0) {
        return -1;
    }
    wchar_t wide[32768];
    DWORD n = 0;
    /* n == 0 means failure; n == capacity means truncation. */
    if (proc_self_executable(wide, (DWORD)(sizeof(wide) / sizeof(wide[0])), &n) != XR_OS_IO_OK ||
        !xr_win_utf16_to_utf8(wide, (size_t) n, buf, size)) {
        return -1;
    }
    return 0;
}

bool xr_proc_debugger_attached(void) {
    return IsDebuggerPresent() ? true : false;
}
