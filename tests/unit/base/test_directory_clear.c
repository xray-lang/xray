/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_directory_clear.c - Removal below a directory while others move it
 *
 * KEY CONCEPT:
 *   A step of the removal names one entry. The test moves a directory away and
 *   puts a link in its place right before a chosen step, so a removal that
 *   looks a path up again reaches the other tree every time, not by luck.
 */
/* Reuse the exercised policy and the real junction fixture. Its original
 * driver remains compiled but is not executed by this focused gate. */
#define main metadata_fixture_main
#include "test_file_metadata.c"
#undef main
#include "os/os_directory_owned.h"
#include <stdlib.h>

typedef enum ClearStep { STEP_OPEN, STEP_REMOVE } ClearStep;
static struct {
    ClearStep step;
    const char *name;
    void (*act)(void);
} interruption;
static size_t open_handles;

static void reached(ClearStep step, const char *name) {
    if (!interruption.act || interruption.step != step || strcmp(interruption.name, name)) return;
    void (*act)(void) = interruption.act;
    interruption.act = NULL;
    act();
}
#define NEED(condition) do { if (!(condition)) { \
    fprintf(stderr, "directory clear fixture %d: %s\n", __LINE__, #condition); exit(1); \
} } while (0)

#if defined(XR_OS_WINDOWS)
#include <direct.h>
#define rmdir _rmdir
#include <winternl.h>
#define SEPARATOR "\\"
typedef NTSTATUS (NTAPI *ClearCreate)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
    PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
static ClearCreate clear_create;
static NTSTATUS NTAPI relative_create(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
    PIO_STATUS_BLOCK result, PLARGE_INTEGER size, ULONG flags, ULONG sharing, ULONG disposition, ULONG options,
    PVOID extra, ULONG extra_length) {
    char name[64] = {0};
    const UNICODE_STRING *text = attributes->ObjectName;
    for (size_t n = 0; n < text->Length / sizeof(WCHAR) && n + 1 < sizeof(name); ++n) name[n] = (char)text->Buffer[n];
    reached(access & DELETE ? STEP_REMOVE : STEP_OPEN, name);
    const NTSTATUS status = clear_create(handle, access, attributes, result, size, flags, sharing, disposition,
        options, extra, extra_length);
    if (status >= 0) ++open_handles;
    return status;
}
static FARPROC WINAPI clear_lookup(HMODULE module, LPCSTR name) {
    FARPROC actual = GetProcAddress(module, name);
    if (strcmp(name, "NtCreateFile")) return actual;
    memcpy(&clear_create, &actual, sizeof(actual));
    ClearCreate replaced = relative_create;
    memcpy(&actual, &replaced, sizeof(actual));
    return actual;
}
static HANDLE WINAPI clear_create_path(LPCWSTR path, DWORD access, DWORD sharing, LPSECURITY_ATTRIBUTES security,
    DWORD creation, DWORD flags, HANDLE template_file) {
    HANDLE handle = CreateFileW(path, access, sharing, security, creation, flags, template_file);
    if (handle != INVALID_HANDLE_VALUE) ++open_handles;
    return handle;
}
static BOOL WINAPI clear_close_handle(HANDLE handle) {
    --open_handles;
    return CloseHandle(handle);
}
#define GetProcAddress clear_lookup
#define CreateFileW clear_create_path
#define CloseHandle clear_close_handle
#include "os/win/directory_clear_win.c"
#undef CloseHandle
#undef CreateFileW
#undef GetProcAddress

static void make_directory(const char *path) { NEED(_mkdir(path) == 0); }
static void move(const char *from, const char *to) { NEED(MoveFileExA(from, to, 0)); }
static bool there(const char *path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }
static void make_link(const char *link, const char *target) {
    char from[1024], to[1024];
    wchar_t wide_from[1024], wide_to[1024];
    make_directory(link);
    NEED(_fullpath(from, link, sizeof(from)) && _fullpath(to, target, sizeof(to)));
    NEED(MultiByteToWideChar(CP_ACP, 0, from, -1, wide_from, 1024) && MultiByteToWideChar(CP_ACP, 0, to, -1, wide_to, 1024));
    NEED(make_junction(wide_from, wide_to));
}
#else
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#define SEPARATOR "/"
static int clear_openat(int directory, const char *name, int flags) {
    reached(STEP_OPEN, name);
    const int descriptor = openat(directory, name, flags);
    if (descriptor >= 0) ++open_handles;
    return descriptor;
}
static int clear_unlinkat(int directory, const char *name, int flags) {
    reached(STEP_REMOVE, name);
    return unlinkat(directory, name, flags);
}
static int clear_close_descriptor(int descriptor) {
    --open_handles;
    return close(descriptor);
}
#define openat clear_openat
#define unlinkat clear_unlinkat
#define close clear_close_descriptor
#include "os/unix/directory_clear_unix.c"
#undef close
#undef unlinkat
#undef openat

static void make_directory(const char *path) { NEED(mkdir(path, 0700) == 0); }
static void move(const char *from, const char *to) { NEED(rename(from, to) == 0); }
static bool there(const char *path) {
    struct stat found;
    return lstat(path, &found) == 0;
}
static void make_link(const char *link, const char *target) {
    char absolute[PATH_MAX];
    NEED(realpath(target, absolute) && symlink(absolute, link) == 0);
}
#endif

static void make_file(const char *path) {
    FILE *file = fopen(path, "wb");
    NEED(file && fputs("x", file) >= 0 && fclose(file) == 0);
}

/* Clears a directory and compares the result: the reason and the entry that stayed. */
static int cleared(const char *path, int64_t reason, const char *left) {
    reset_memory();
    XrOsIoPolicy policy = test_policy();
    XrOsDirectoryText text = {0};
    CHECK(xr_os_io_directory_clear(&policy, (XrOsPathSpan){path, strlen(path)}, test_current, &text) == XR_OS_IO_OK);
    const int64_t refused = xr_io_refusal();
    const bool same = left ? text.bytes && text.length == strlen(text.bytes) && !strcmp(text.bytes, left) : !text.bytes;
    if (refused != reason || !same)
        fprintf(stderr, "refusal %lld about %s\n", (long long)refused, text.bytes ? text.bytes : "the directory");
    test_free(&metadata_memory, text.bytes);
    CHECK(refused == reason && same && !open_handles && !metadata_memory.live && !metadata_memory.held);
    return 1;
}

static void make_trees(void) {
    make_directory("outside");
    make_file("outside/a");
    make_file("outside/keep");
    make_directory("tree");
    make_file("tree/first");
    make_directory("tree/sub");
    make_file("tree/sub/a");
    make_directory("tree/sub/inner");
    make_file("tree/sub/inner/b");
    make_directory("tree/zero");
}
static int outside_is_whole(void) {
    CHECK(there("outside/a") && there("outside/keep"));
    return 1;
}
/* Everything that a case left, once it has shown that nothing else is touched. */
static int removed_trees(void) {
    interruption.act = NULL;
    return cleared(".", XR_IO_DONE, NULL);
}

static int links_are_entries(void) {
    make_trees();
    make_link("tree/link", "outside");
    make_link("tree/sub/inner/link", "outside");
    make_directory("gone");
    make_link("tree/dangling", "gone");
    CHECK(cleared("gone", XR_IO_DONE, NULL));
    NEED(rmdir("gone") == 0);
    CHECK(cleared("tree", XR_IO_DONE, NULL));
    CHECK(there("tree") && !there("tree/first") && !there("tree/sub") && !there("tree/link") && !there("tree/dangling"));
    return outside_is_whole() && removed_trees();
}

static int the_start_is_a_directory(void) {
    make_trees();
    make_link("link", "outside");
    CHECK(cleared("link", XR_IO_NOT_DIRECTORY, NULL) && there("link") && outside_is_whole());
    CHECK(cleared("tree/first", XR_IO_NOT_DIRECTORY, NULL) && there("tree/first"));
    CHECK(cleared("absent", XR_IO_NOT_FOUND, NULL) && cleared("", XR_IO_NOT_FOUND, NULL));
    return removed_trees();
}

static void swap_for_link(void) {
    move("tree/sub", "moved");
    make_link("tree/sub", "outside");
}
/* The entry was a directory when it was looked at and is a link when it is opened. */
static int link_before_open(void) {
    make_trees();
    interruption.step = STEP_OPEN;
    interruption.name = "sub";
    interruption.act = swap_for_link;
    CHECK(cleared("tree", XR_IO_DONE, NULL) && !interruption.act && outside_is_whole());
    CHECK(!there("tree/sub") && !there("tree/first") && there("moved/a") && there("moved/inner/b"));
    return removed_trees();
}
/* The directory is open when a link takes its name. Its own content goes, and
 * the entry of the same name in the other directory stays. */
static int link_after_open(void) {
    make_trees();
    interruption.step = STEP_REMOVE;
    interruption.name = "a";
    interruption.act = swap_for_link;
#if defined(XR_OS_WINDOWS)
    CHECK(cleared("tree", XR_IO_DONE, NULL) && !there("tree/sub"));
#else
    CHECK(cleared("tree", XR_IO_NOT_DIRECTORY, "sub") && there("tree/sub"));
#endif
    CHECK(!interruption.act && outside_is_whole());
    CHECK(there("moved") && !there("moved/a") && !there("moved/inner") && !there("tree/zero"));
    return removed_trees();
}

/* The walk goes on past what stays and reports the first of it. */
static int first_refusal(void) {
    make_trees();
#if defined(XR_OS_WINDOWS)
    NEED(SetFileAttributesA("tree/first", FILE_ATTRIBUTE_READONLY));
    HANDLE early = CreateFileA("tree/sub/a", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    HANDLE late = CreateFileA("tree/sub/inner/b", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    NEED(early != INVALID_HANDLE_VALUE && late != INVALID_HANDLE_VALUE);
    const int passed = cleared("tree", XR_IO_PERMISSION_DENIED, "sub" SEPARATOR "a");
    NEED(CloseHandle(early) && CloseHandle(late));
#else
    if (geteuid() == 0) return removed_trees();
    NEED(chmod("tree/sub", 0500) == 0 && chmod("tree/sub/inner", 0500) == 0);
    const int passed = cleared("tree", XR_IO_PERMISSION_DENIED, "sub" SEPARATOR "a");
    NEED(chmod("tree/sub", 0700) == 0 && chmod("tree/sub/inner", 0700) == 0);
#endif
    CHECK(passed && there("tree/sub/a") && there("tree/sub/inner/b") && !there("tree/first") && !there("tree/zero"));
    return removed_trees();
}

/* Ends the request at each allocation and at each question in turn. */
static int unfinished_requests(void) {
    size_t ended = 0;
    for (unsigned kind = 0; kind < 2; ++kind) {
        for (size_t point = kind;; ++point) {
            make_trees();
            reset_memory();
            if (kind) metadata_memory.cancel_poll = point;
            else metadata_memory.fail_at = point;
            XrOsIoPolicy policy = test_policy();
            XrOsDirectoryText text = {0};
            const XrOsIoStatus status = xr_os_io_directory_clear(&policy, (XrOsPathSpan){"tree", 4}, test_current, &text);
            CHECK(!text.bytes && !text.length && !metadata_memory.live && !metadata_memory.held && !open_handles);
            CHECK(outside_is_whole() && there("tree") && removed_trees());
            if (status == XR_OS_IO_OK) break;
            CHECK(status == (kind ? XR_OS_IO_CANCELLED : XR_OS_IO_OUT_OF_MEMORY));
            ++ended;
        }
    }
    CHECK(ended > 20);
    return 1;
}

#if !defined(XR_OS_WINDOWS)
enum { DEEP = 200, MOVED = 100 };
static char *deep_path(unsigned depth, const char *last) {
    static char path[1024];
    size_t end = (size_t)snprintf(path, sizeof(path), "tree");
    for (unsigned n = 0; n < depth; ++n) end += (size_t)snprintf(path + end, sizeof(path) - end, "/d");
    if (last) (void)snprintf(path + end, sizeof(path) - end, "/%s", last);
    return path;
}
static void make_deep_tree(void) {
    make_directory("tree");
    for (unsigned n = 1; n <= DEEP; ++n) {
        make_directory(deep_path(n, NULL));
        make_file(deep_path(n, "z"));
    }
}
static int deeper_than_descriptors(void) {
    make_deep_tree();
    struct rlimit before, few;
    NEED(getrlimit(RLIMIT_NOFILE, &before) == 0);
    few = before;
    few.rlim_cur = 32;
    NEED(setrlimit(RLIMIT_NOFILE, &few) == 0);
    const int passed = cleared("tree", XR_IO_DONE, NULL);
    NEED(setrlimit(RLIMIT_NOFILE, &before) == 0);
    CHECK(passed && there("tree") && !there("tree/d"));
    return removed_trees();
}
static void move_deep_part(void) {
    move(deep_path(MOVED, NULL), "other/moved");
}
/* The way up leads into another directory now, which has entries of the same
 * names. The removal ends there and touches nothing in it. */
static int way_back_is_lost(void) {
    make_deep_tree();
    make_directory("other");
    make_directory("other/d");
    make_file("other/z");
    interruption.step = STEP_REMOVE;
    interruption.name = "z";
    interruption.act = move_deep_part;
    char left[2 * MOVED];
    for (size_t n = 0; n < sizeof(left); ++n) left[n] = n % 2 ? '/' : 'd';
    left[sizeof(left) - 1] = 0;
    CHECK(cleared("tree", XR_IO_NOT_FOUND, left) && !interruption.act);
    CHECK(there("other/d") && there("other/z") && there("other/moved") && !there("other/moved/z"));
    CHECK(there(deep_path(MOVED - 1, "z")));
    return removed_trees();
}
#endif

int main(void) {
#if defined(XR_OS_WINDOWS)
    char temporary[1024], root[1200];
    NEED(GetTempPathA(sizeof(temporary), temporary));
    NEED(snprintf(root, sizeof(root), "%sxray-directory-clear-%lu", temporary, (unsigned long)GetCurrentProcessId()) > 0);
    make_directory(root);
    NEED(_chdir(root) == 0);
#else
    char root[] = "/tmp/xray-directory-clear-XXXXXX";
    NEED(mkdtemp(root) && chdir(root) == 0);
#endif
    int passed = links_are_entries() && the_start_is_a_directory() && link_before_open() && link_after_open() &&
        first_refusal() && unfinished_requests();
#if defined(XR_OS_WINDOWS)
    NEED(_chdir(temporary) == 0);
    if (passed) NEED(_rmdir(root) == 0);
#else
    passed = passed && deeper_than_descriptors() && way_back_is_lost();
    NEED(chdir("/") == 0);
    if (passed) NEED(rmdir(root) == 0);
#endif
    if (!passed) fprintf(stderr, "left for inspection: %s\n", root);
    return passed ? 0 : 1;
}
