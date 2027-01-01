/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_fs.c - Collection of the source files that a command works on
 *
 * KEY CONCEPT:
 *   Every command that takes a directory skips the same folders.
 */

#include "xcli_fs.h"
#include "../../os/os_dir.h"
#include "../../os/os_fs.h"
#include "../../base/xmalloc.h"
#include "../../base/xchecks.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========== Default Ignore Rules ========== */

/* Directories always skipped during recursive traversal.
 * This is the single source of truth for CLI ignore behavior. */
static const char *const s_default_ignore_dirs[] = {
    ".git", ".svn", ".hg", "build", "build-asan", "build-release", "node_modules", ".xray", NULL};

static bool is_ignored_dir(const char *name, const XrCliWalkOpts *opts) {
    XR_DCHECK(name != NULL, "name must not be NULL");
    XR_DCHECK(opts != NULL, "opts must not be NULL");

    /* Hidden directories (starting with .) */
    if (opts->skip_hidden && name[0] == '.')
        return true;

    /* Underscore-prefixed directories */
    if (opts->skip_underscore && name[0] == '_')
        return true;

    /* Check hardcoded ignore list */
    for (const char *const *p = s_default_ignore_dirs; *p; p++) {
        if (strcmp(name, *p) == 0)
            return true;
    }

    /* Check extra ignore patterns (simple name match for now) */
    if (opts->extra_ignore) {
        for (const char *const *p = opts->extra_ignore; *p; p++) {
            if (strcmp(name, *p) == 0)
                return true;
        }
    }

    return false;
}

/* ========== File List ========== */

void xr_cli_filelist_init(XrCliFileList *fl) {
    XR_DCHECK(fl != NULL, "fl must not be NULL");
    fl->paths = NULL;
    fl->count = 0;
    fl->capacity = 0;
}

void xr_cli_filelist_free(XrCliFileList *fl) {
    if (!fl)
        return;
    for (int i = 0; i < fl->count; i++) {
        xr_free(fl->paths[i]);
    }
    xr_free(fl->paths);
    fl->paths = NULL;
    fl->count = 0;
    fl->capacity = 0;
}

void xr_cli_filelist_add(XrCliFileList *fl, const char *path) {
    XR_DCHECK(fl != NULL, "fl must not be NULL");
    XR_DCHECK(path != NULL, "path must not be NULL");

    if (fl->count >= XR_CLI_MAX_FILES)
        return;

    if (fl->count >= fl->capacity) {
        int new_cap = fl->capacity == 0 ? 64 : fl->capacity * 2;
        char **tmp = (char **) xr_realloc(fl->paths, (size_t) new_cap * sizeof(char *));
        if (!tmp)
            return;
        fl->paths = tmp;
        fl->capacity = new_cap;
    }

    size_t len = strlen(path);
    char *copy = (char *) xr_malloc(len + 1);
    if (!copy)
        return;
    memcpy(copy, path, len + 1);
    fl->paths[fl->count++] = copy;
}

static int cmp_strings(const void *a, const void *b) {
    return strcmp(*(const char **) a, *(const char **) b);
}

void xr_cli_filelist_sort(XrCliFileList *fl) {
    XR_DCHECK(fl != NULL, "fl must not be NULL");
    if (fl->count > 1) {
        qsort(fl->paths, (size_t) fl->count, sizeof(char *), cmp_strings);
    }
}

/* ========== Directory Traversal ========== */

XrCliWalkOpts xr_cli_walk_defaults(void) {
    return (XrCliWalkOpts) {
        .xr_only = true,
        .skip_hidden = true,
        .skip_underscore = false,
        .extra_ignore = NULL,
    };
}

static void walk_recursive(const char *dirpath, const XrCliWalkOpts *opts, XrCliFileList *fl) {
    XrOsIoPolicy policy = xr_os_io_system_policy();
    XrDirIter *it = NULL;
    if (xr_os_io_dir_open(&policy, dirpath, &it) != XR_OS_IO_OK)
        return;

    char filepath[XR_CLI_PATH_MAX];
    XrDirEntry e;

    while (xr_os_io_dir_next(it, &e) == XR_OS_IO_OK) {
        int n = snprintf(filepath, sizeof(filepath), "%s/%s", dirpath, e.name);
        if (n < 0 || (size_t) n >= sizeof(filepath))
            continue;

        if (e.is_dir) {
            if (!is_ignored_dir(e.name, opts)) {
                walk_recursive(filepath, opts, fl);
            }
        } else {
            if (opts->xr_only && !xr_cli_is_xr_file(e.name)) {
                continue;
            }
            xr_cli_filelist_add(fl, filepath);
        }
    }

    xr_os_io_dir_close(it);
}

int xr_cli_collect_files(const char *path, const XrCliWalkOpts *opts, XrCliFileList *fl) {
    XR_DCHECK(path != NULL, "path must not be NULL");
    XR_DCHECK(fl != NULL, "fl must not be NULL");

    XrCliWalkOpts defaults = xr_cli_walk_defaults();
    if (!opts)
        opts = &defaults;

    XrOsIoPolicy policy = xr_os_io_system_policy();
    XrFsStat st;
    if (xr_os_io_stat(&policy, path, &st) != XR_OS_IO_OK)
        return -1;

    if (st.kind == XR_FS_FILE) {
        /* Single file 鈥?add directly (ignore xr_only filter for explicit files) */
        xr_cli_filelist_add(fl, path);
        return 0;
    }

    if (st.kind == XR_FS_DIR) {
        walk_recursive(path, opts, fl);
        xr_cli_filelist_sort(fl);
        return 0;
    }

    return -1;
}

/* ========== Path Queries ========== */

bool xr_cli_is_xr_file(const char *filename) {
    if (!filename)
        return false;
    size_t len = strlen(filename);
    if (len < 4)
        return false;
    return strcmp(filename + len - 3, ".xr") == 0;
}
