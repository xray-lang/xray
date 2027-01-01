/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_server.h - State of the language server
 *
 * KEY CONCEPT:
 *   One event thread owns everything in this file. It waits on a single queue,
 *   into which the reading thread puts messages and the worker finished work.
 *   Work for another thread takes copies of the texts that it needs.
 */

#ifndef XLSP_SERVER_H
#define XLSP_SERVER_H

#include "xlsp_async.h"
#include "xlsp_diagnostics.h"
#include "xlsp_document_store.h"
#include "xlsp_log.h"
#include "xlsp_protocol_message.h"
#include "xlsp_reader.h"
#include "xlsp_source_buffer.h"
#include "xlsp_source_query.h"
#include "xlsp_transport.h"
#include "xlsp_types.h"
#include "../../base/xjson.h"
#include <stdbool.h>

typedef struct XrLspServer XrLspServer;
typedef struct XrLspIndexPool XrLspIndexPool;

// An open document. Its text replaces the file in every compilation.
struct XrLspDocument {
    XrLspServer *server;
    char *uri;                       // As the client wrote it
    char *file_uri;                  // As the file index writes the same file
    XlspSourceBuffer *buffer;        // Text, version and line starts
    XlspSourceTokens *source_tokens; // Last semantic tokens that the client got
    uint32_t sem_token_result_id;    // Their number
};

#define MAX_WORKSPACE_FOLDERS 16
#define MAX_PENDING_REQUESTS 64

// A request that the worker has not answered yet
typedef struct XlspPendingRequest {
    XlspRequestId id;     // Owned
    const char *method;   // Static name, for the log
    bool cancelled;
    uint64_t start_time;  // Monotonic milliseconds
    uint64_t source_task_id;
} XlspPendingRequest;

typedef struct XlspPendingRequests {
    XlspPendingRequest requests[MAX_PENDING_REQUESTS];
    int head;   // Next write position
    int count;  // Number of active entries
} XlspPendingRequests;

typedef struct XlspWorkspaceFolder {
    char *uri;
    char *name;
    char *path; // Derived from uri
} XlspWorkspaceFolder;

// Ignore pattern for workspace scanning
typedef struct XlspIgnorePattern {
    char *pattern;     // Pattern string (e.g., "build", "build-*", "*.test.xr")
    bool is_glob;      // true if contains glob wildcards (* or ?)
    bool is_dir_only;  // true if pattern applies only to directories
} XlspIgnorePattern;

/* How the server works. Spaces and tabs are not here: an editor sends them with
 * every request to format. */
typedef struct XlspConfig {
    int diagnostic_debounce_ms;
    bool diagnostics_enabled;

    int format_max_line_length;
    bool format_align_branch_arrows;
    bool format_align_enum_values;
    bool format_align_struct_fields;
    bool format_align_trailing_comments;
    bool format_wrap_long_lines;
    bool format_multiline_trailing_comma;

    bool inlay_types;
    bool inlay_parameters;

    XlspIgnorePattern *ignore_patterns;
    int ignore_pattern_count;
    int ignore_pattern_capacity;
} XlspConfig;

// What the client announced, as far as the server makes a difference
typedef struct XlspClientSupport {
    bool prepare_rename;
    bool work_done_progress;
    bool watched_files;
    bool tokens_server_cancel; // Keeps its colors when the server has none
    bool code_actions;         // Takes an edit as the answer, and not only commands
    /* Asks again when it is told that what it shows is old. */
    bool refreshes_hints, refreshes_lenses, refreshes_tokens;
} XlspClientSupport;

// Ignore pattern API
XR_FUNC void xlsp_config_free_ignores(XlspConfig *config);
XR_FUNC bool xlsp_config_should_ignore(const XlspConfig *config, const char *name, bool is_dir);
XR_FUNC bool xlsp_config_load_from_toml(XlspConfig *config, const char *root_path);

struct XrLspServer {
    XrLspAsync *async;
    XlspReader *reader;
    XlspOutput output;

    XrLspDocTable *doc_table;
    /* Grows with every change of a text, a file or a folder. An answer that
     * was computed from an older state is never sent. */
    uint64_t source_revision;

    /* The lifecycle only moves forward. After `shutdown` the process stays and
     * refuses every request; only `exit` or the end of the input stops it. */
    bool initialized;
    bool shutdown_received;
    bool exit_received;

    XlspClientSupport client;

    XlspWorkspaceFolder workspace_folders[MAX_WORKSPACE_FOLDERS];
    int workspace_folder_count;
    XlspConfig config;
    /* What the [lsp] table of an xray.toml and the defaults say. The choices of
     * the editor go on top, and it holds again where the editor takes one back.
     * The ignored names stay with `config`. */
    XlspConfig project;
    bool config_loaded; // An xray.toml has given the configuration
    XlspDiagnostics diagnostics;
    /* A client asks again for the hints, colors and lenses of a text that it
     * edits. True when those of another open text can be old as well. */
    bool views_old;

    // Display facts of the files that are not open: names, kinds and places
    XrCompileResources *index_resources;
    struct XlspSourceIndexStore *source_index;
    XrLspIndexPool *index_pool;
    char *index_progress_token; // Present while the client shows the progress
    int index_percentage;       // What it shows
    int progress_token_counter;

    XlspPendingRequests pending_requests;
    int32_t next_request_id;
};

XR_FUNC XrLspServer *xlsp_server_new(void);
XR_FUNC void xlsp_server_free(XrLspServer *server);
/* Serves the standard streams until the client ends the session. Returns the
 * exit code of the process: 0 only after `shutdown`. */
XR_FUNC int xlsp_server_run(XrLspServer *server);

/* Call after a text, a file or a folder changed. Work on the former state is
 * stopped and the open documents are checked again. */
XR_FUNC void xlsp_server_sources_changed(XrLspServer *server, XlspCheckTime when);
/* Tells the client to ask again for what it shows of the open texts. */
XR_FUNC void xlsp_server_refresh_hints(XrLspServer *server);
XR_FUNC void xlsp_server_refresh_views(XrLspServer *server);
/* The session cannot go on. The reason goes to stderr and to the log. */
XR_FUNC void xlsp_server_fail(XrLspServer *server, const char *what, unsigned status);

// Document management
XR_FUNC XrXirStatus xlsp_document_open(XrLspServer *server, const XlspSourceDocument *input);
XR_FUNC XrXirStatus xlsp_document_apply_changes(XrLspDocument *doc, const XrJsonValue *changes, int version);
XR_FUNC bool xlsp_document_close(XrLspServer *server, const char *uri);
XR_FUNC XrLspDocument *xlsp_document_get(const XrLspServer *server, const char *uri);
/* Borrows the document until its next change. */
XR_FUNC XlspSourceDocument xlsp_document_source(const XrLspDocument *doc);
XR_FUNC void xlsp_document_destroy(XrLspDocument *doc);

// Every message takes its JSON. A failure to send ends the session.
XR_FUNC void xlsp_send_notification(XrLspServer *server, const char *method, XrJsonValue *params);
XR_FUNC void xlsp_send_request(XrLspServer *server, const char *method, XrJsonValue *params);
// The one answer to a request. The code is an XLSP_ERROR_*.
XR_FUNC void xlsp_send_reply(XrLspServer *server, const XlspRequestId *id, XrJsonValue *result);
XR_FUNC void xlsp_send_refusal(XrLspServer *server, const XlspRequestId *id, int code, const char *reason);

// Work done progress. Without support in the client the token is NULL.
XR_FUNC char *xlsp_progress_begin(XrLspServer *server, const char *title, const char *message,
                                  bool cancellable);
XR_FUNC void xlsp_progress_report(XrLspServer *server, const char *token, const char *message,
                                  int percentage);
XR_FUNC void xlsp_progress_end(XrLspServer *server, const char *token, const char *message);

#endif  // XLSP_SERVER_H
