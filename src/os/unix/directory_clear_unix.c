/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * directory_clear_unix.c - Removal below a directory through descriptors
 */
#include "../os_directory_owned.h"
#include "../file_metadata_path.inc.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

/* A tree can be deeper than a process may hold files, so only this many of
 * the innermost directories stay open. */
enum { CLEAR_OPEN_DIRECTORIES = 16 };
#define CLEAR_SEPARATOR '/'

typedef struct ClearDirectory {
    int descriptor;
    /* Which directory it was, once the descriptor is given back. */
    dev_t device;
    ino_t inode;
} ClearDirectory;

static intptr_t clear_handle(const ClearDirectory *directory) {
    return directory->descriptor;
}

static void clear_close(ClearDirectory *directory) {
    if (directory->descriptor >= 0) (void)close(directory->descriptor);
    directory->descriptor = -1;
}
#include "../directory_clear.inc.h"

static void clear_refused(ClearWork *work, const char *name, int error) {
    if (io_status(&work->io, io_errno_refused(error))) clear_keep(work, name);
}

/* Fails for a link, also when it has just taken the place of a directory. */
static int clear_open(int directory, const char *name) {
    int descriptor;
    do descriptor = openat(directory, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    while (descriptor < 0 && errno == EINTR);
    return descriptor;
}

static void clear_recede(ClearWork *work) {
    if (work->depth <= CLEAR_OPEN_DIRECTORIES) return;
    ClearDirectory *directory = &work->levels[work->depth - 1 - CLEAR_OPEN_DIRECTORIES].directory;
    struct stat found;
    if (directory->descriptor < 0 || fstat(directory->descriptor, &found) != 0) return;
    directory->device = found.st_dev;
    directory->inode = found.st_ino;
    clear_close(directory);
}

/* Opens the directory above the innermost one again. Whoever moved the inner
 * one meanwhile decides what is above it now, so it must be the same one. */
static bool clear_return(ClearWork *work) {
    ClearDirectory *above = &work->levels[work->depth - 2].directory;
    if (above->descriptor >= 0) return true;
    ClearDirectory opened = {.descriptor=clear_open(clear_top(work)->directory.descriptor, "..")};
    struct stat found;
    if (opened.descriptor < 0 || fstat(opened.descriptor, &found) != 0) {
        clear_refused(work, NULL, errno);
    } else if (found.st_dev != above->device || found.st_ino != above->inode) {
        clear_refused(work, NULL, ENOENT);
    } else {
        above->descriptor = opened.descriptor;
        return true;
    }
    clear_close(&opened);
    return false;
}

static void clear_take(ClearWork *work, const char *name) {
    const int directory = clear_top(work)->directory.descriptor;
    struct stat found;
    /* This only saves an open for every file. The open itself decides. */
    if (fstatat(directory, name, &found, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(found.st_mode)) {
        const int inner = clear_open(directory, name);
        if (inner >= 0) {
            clear_push(work, (ClearDirectory){.descriptor=inner}, name);
            clear_recede(work);
            return;
        }
        if (errno != ENOTDIR && errno != ELOOP) {
            clear_refused(work, name, errno);
            (void)unlinkat(directory, name, AT_REMOVEDIR);
            return;
        }
    }
    if (unlinkat(directory, name, 0) != 0) clear_refused(work, name, errno);
}

static void clear_leave(ClearWork *work) {
    if (!clear_return(work)) {
        work->stopped = true;
        return;
    }
    const char *name = clear_top(work)->name;
    clear_pop(work);
    if (unlinkat(clear_top(work)->directory.descriptor, name, AT_REMOVEDIR) != 0) clear_refused(work, name, errno);
}

XR_FUNC XrOsIoStatus xr_os_io_directory_clear(const XrOsIoPolicy *policy,
    XrOsPathSpan path, bool (*current)(void *), XrOsDirectoryText *left) {
    if (!io_policy_valid(policy) || !left || left->bytes || left->length) return XR_OS_IO_BAD_ARGUMENT;
    ClearWork work = {.io={policy, XR_OS_IO_OK}, .current=current};
    char *root = NULL;
    io_status(&work.io, metadata_path_owned(policy, path.text, path.length, current, &root));
    if (clear_current(&work)) {
        const int descriptor = clear_open(AT_FDCWD, root);
        if (descriptor >= 0) clear_push(&work, (ClearDirectory){.descriptor=descriptor}, NULL);
        else clear_refused(&work, NULL, errno == ELOOP ? ENOTDIR : errno);
    }
    io_free(&work.io, root);
    return clear_run(&work, left);
}
