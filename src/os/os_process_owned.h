/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_process_owned.h - Stable process and job owners without PID authority
 */
#ifndef XR_OS_PROCESS_OWNED_H
#define XR_OS_PROCESS_OWNED_H
#include "../base/xio_policy.h"
#include <stdbool.h>

typedef struct XrOsProcessOwner { void *state; bool busy; } XrOsProcessOwner;
typedef struct XrOsProcessText { const char *text; size_t length; } XrOsProcessText;
typedef struct XrOsProcessQuery { void *context; bool (*current)(void *); } XrOsProcessQuery;
typedef struct XrOsProcessRequest {
    XrOsProcessText program;
    const XrOsProcessText *arguments;
    size_t argument_count;
    const XrOsProcessText *cwd;
    const XrOsProcessText *env_keys,*env_values;
    size_t environment_count;
    intptr_t streams[3];
    bool redirected[3],detached;
} XrOsProcessRequest;
/* signal names the signal that ended the leader, or zero after an exit. */
typedef struct XrOsProcessProgress { bool exited; int64_t code; int32_t signal; } XrOsProcessProgress;

/* Why the host would not run the request. These are ordinary outcomes that a
 * program may handle; an XrOsIoStatus other than OK is not. */
typedef enum XrOsProcessRefusal {
    XR_OS_PROCESS_ACCEPTED,
    XR_OS_PROCESS_NOT_FOUND,       /* no such program */
    XR_OS_PROCESS_NOT_PERMITTED,   /* the program may not be run */
    XR_OS_PROCESS_NOT_EXECUTABLE,  /* the file is not a program for this host */
    XR_OS_PROCESS_BAD_DIRECTORY,   /* the working directory cannot be entered */
    XR_OS_PROCESS_BAD_TEXT,        /* NUL in a text, or a malformed environment name */
    XR_OS_PROCESS_BAD_STDIO,       /* a redirection endpoint is closed or the wrong end */
    XR_OS_PROCESS_TOO_LONG,        /* arguments and environment exceed the host limit */
    XR_OS_PROCESS_EXHAUSTED,       /* no process or descriptor left */
    XR_OS_PROCESS_REFUSED          /* any other host refusal */
} XrOsProcessRefusal;

/* Zero-initialize a stable owner. Copies have no authority. The policy context
 * outlives close; the request, query and all text are borrowed only by prepare.
 * Windows prepares a suspended child; POSIX stages the resolved executable,
 * argv, cwd and environment for start. POSIX callers must serialize
 * operations on the owner and preserve ordinary waitable children. The
 * embedding host must reserve reaping those children for this API. Prepare and
 * start report an ordinary refusal as OK with a reason; typed failures
 * preserve output. Every failure may retain an owner and must be followed by
 * close. A program name without a separator is looked up in the PATH of the
 * child, which is the caller's unless the request sets another. Entries that
 * are not absolute are skipped and no other directory is searched. A relative
 * program path is resolved against the caller's directory, never against the
 * request's cwd. Windows adds .exe to a name without an extension.
 * Redirection handles are borrowed while prepare takes its own copies.
 * Neither this API nor a borrowed handle grants script or Root authority. */
XR_FUNC XrOsIoStatus xr_os_io_process_prepare(const XrOsIoPolicy *memory,
    const XrOsProcessQuery *query,const XrOsProcessRequest *request,
    XrOsProcessOwner *owner,XrOsProcessRefusal *refusal);
/* Runs one command line of the host's system shell. The request supplies
 * environment, cwd and stdio only: program, arguments and detached must be
 * empty. POSIX passes the command to /bin/sh -c; Windows resolves its actual
 * system cmd.exe and passes the strict command span as the raw tail of
 * /D /S /C, outside ordinary argv encoding. Request and command are borrowed
 * synchronously; all owner/start/close rules above apply. */
XR_FUNC XrOsIoStatus xr_os_io_process_prepare_shell(const XrOsIoPolicy *memory,
    const XrOsProcessQuery *query,const XrOsProcessRequest *request,
    const XrOsProcessText *command,XrOsProcessOwner *owner,XrOsProcessRefusal *refusal);
/* C-only commit after result admission. An accepted start is the last fallible
 * publication step; POSIX reports exec refusal here. A detached child becomes
 * independent only on success, and close then only releases its handles. */
XR_FUNC XrOsIoStatus xr_os_io_process_start(XrOsProcessOwner *owner,XrOsProcessRefusal *refusal);
/* The host PID of a started child, or zero. It names a detached child too, and
 * cannot be reused while the owner still holds an unreaped leader. */
XR_FUNC int64_t xr_os_io_process_pid(XrOsProcessOwner *owner);
/* Nonblocking leader query; descendants do not delay an observed leader exit.
 * The process/job remains owned until close or release. */
XR_FUNC XrOsIoStatus xr_os_io_process_poll(XrOsProcessOwner *owner,XrOsProcessProgress *output);
XR_FUNC XrOsIoStatus xr_os_io_process_kill(XrOsProcessOwner *owner,int64_t signal,bool *sent);
/* Nonblocking retirement. Windows confirms job termination; POSIX signals the
 * owned process group and reaps its leader while retaining its identity.
 * Pending is OK/false; failure preserves the exact remaining duties.
 * Already-started detached children are never killed.
 * Closing requires no allocation, request query, or guest execution. */
XR_FUNC XrOsIoStatus xr_os_io_process_close(XrOsProcessOwner *owner,bool *closed);
/* Retirement after an observed exit: reaps the leader and leaves descendants
 * running, so a daemon started through a helper survives it. Otherwise follows
 * close. A leader that is still running stays owned and reports OK/false. */
XR_FUNC XrOsIoStatus xr_os_io_process_release(XrOsProcessOwner *owner,bool *closed);
#endif // XR_OS_PROCESS_OWNED_H
