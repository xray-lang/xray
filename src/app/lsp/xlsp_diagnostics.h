/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_diagnostics.h - When the open documents are checked and what the client shows
 *
 * KEY CONCEPT:
 *   There is one check for the whole server, because a change in one file can
 *   make or remove mistakes in every other one. The client is told about the
 *   files whose list changed and about nothing else.
 */
#ifndef XLSP_DIAGNOSTICS_H
#define XLSP_DIAGNOSTICS_H
#include "xlsp_protocol_message.h"
#include "xlsp_source_fixes.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct XrLspServer XrLspServer;
typedef struct XlspPublishedDiagnostics XlspPublishedDiagnostics;

typedef struct XlspDiagnostics {
    bool due;                            // A check must start at the deadline
    uint64_t deadline;                   // Monotonic milliseconds
    uint64_t task_id;                    // The check on the worker, or 0
    XlspPublishedDiagnostics *published; // What the client shows now
    XlspSourceFixes fixes;               // Of these mistakes
    uint64_t fixed_revision;             // The state of the texts that the fixes belong to
} XlspDiagnostics;

typedef enum XlspCheckTime {
    XLSP_CHECK_NOW,         // As soon as no message waits
    XLSP_CHECK_AFTER_TYPING // After the configured pause
} XlspCheckTime;

/* Also drops a check that is still running. */
XR_FUNC void xlsp_diagnostics_schedule(XrLspServer *server, XlspCheckTime when);
/* Nanoseconds until a check is due, or XLSP_WAIT_FOREVER. */
XR_FUNC uint64_t xlsp_diagnostics_delay(const XrLspServer *server);
/* Starts the check whose time has come. */
XR_FUNC void xlsp_diagnostics_start_due(XrLspServer *server);
/* Takes back everything that the client shows. */
XR_FUNC void xlsp_diagnostics_clear(XrLspServer *server);
XR_FUNC void xlsp_diagnostics_free(XlspDiagnostics *diagnostics);
/* Answers `textDocument/codeAction` at once. While the mistakes are not known
 * yet there is no action; the client asks again when it gets them. */
XR_FUNC void xlsp_diagnostics_actions(XrLspServer *server, const XlspRequestId *id, const XrJsonValue *params);
#endif // XLSP_DIAGNOSTICS_H
