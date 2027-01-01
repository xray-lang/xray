/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_fs.h - Collection of the source files that a command works on
 *
 * KEY CONCEPT:
 *   check, fmt and test walk directories with identical ignore rules.
 *   The caller may name further folders to skip.
 */

#ifndef XCLI_FS_H
#define XCLI_FS_H

#include <stdbool.h>
#include <stddef.h>
#include "../../base/xdefs.h"
#include "../../base/xio_policy.h"

/* ========== Constants ========== */

#define XR_CLI_PATH_MAX 1024
#define XR_CLI_MAX_FILES 8192

/* ========== File List ========== */

/* Growable list of file paths collected by traversal. */
typedef struct XrCliFileList {
    char **paths; /* Array of heap-allocated paths */
    int count;    /* Number of paths */
    int capacity; /* Allocated slots */
} XrCliFileList;

/* Initialize an empty file list. */
XR_FUNC void xr_cli_filelist_init(XrCliFileList *fl);

/* Free all paths and the array itself. */
XR_FUNC void xr_cli_filelist_free(XrCliFileList *fl);

/* Append a path (takes ownership of a copy). */
XR_FUNC void xr_cli_filelist_add(XrCliFileList *fl, const char *path);

/* Sort paths lexicographically (for deterministic output). */
XR_FUNC void xr_cli_filelist_sort(XrCliFileList *fl);

/* ========== Directory Traversal ========== */

/* Traversal options */
typedef struct XrCliWalkOpts {
    bool xr_only;                    /* Only collect .xr files (default: true) */
    bool skip_hidden;                /* Skip hidden dirs/files (default: true) */
    bool skip_underscore;            /* Skip _prefixed dirs (default: false) */
    const char *const *extra_ignore; /* Extra ignore patterns (NULL-terminated, may be NULL) */
} XrCliWalkOpts;

/* Return default walk options (xr_only=true, skip_hidden=true). */
XR_FUNC XrCliWalkOpts xr_cli_walk_defaults(void);

/* Recursively collect files from path into fl.
 * If path is a file, adds it directly.
 * If path is a directory, walks recursively with ignore rules.
 * Returns 0 on success, -1 on error. */
XR_FUNC int xr_cli_collect_files(const char *path, const XrCliWalkOpts *opts, XrCliFileList *fl);

/* ========== Path Queries ========== */

XR_FUNC bool xr_cli_is_xr_file(const char *filename);

#endif  // XCLI_FS_H
