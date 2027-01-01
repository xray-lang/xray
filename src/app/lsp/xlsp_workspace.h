/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_workspace.h - The index of the names in the workspace folders
 *
 * KEY CONCEPT:
 *   The index holds what a file shows without types: its declarations and
 *   their places. Worker threads read the files; the event thread owns the
 *   index and takes their results over.
 */

#ifndef XLSP_WORKSPACE_H
#define XLSP_WORKSPACE_H

#include "xlsp_server.h"

// Reads every source file of the workspace folders in the background.
XR_FUNC void xlsp_workspace_index_folders(XrLspServer *server);
// Reads one file again. A file outside the folders is not indexed.
XR_FUNC void xlsp_workspace_index_file(XrLspServer *server, const char *uri);
// Forgets a file that is gone.
XR_FUNC void xlsp_workspace_forget_file(XrLspServer *server, const char *uri);
// Takes over what the worker threads have finished.
XR_FUNC void xlsp_workspace_receive_index(XrLspServer *server);

#endif  // XLSP_WORKSPACE_H
