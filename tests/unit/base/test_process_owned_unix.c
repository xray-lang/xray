/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#include "os/os_process_owned.h"
#include "os/os_exec_fd.h"
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr,"%d: %s\n",__LINE__,#test); exit(1); } } while (0)
#define TEXT(value) {(value), sizeof(value) - 1}

typedef struct Memory {
    size_t calls, fail_at, live;
} Memory;
static XrOsIoStatus allocate(void *context, size_t bytes, void **output) {
    Memory *memory = context;
    if (++memory->calls == memory->fail_at) return XR_OS_IO_OUT_OF_MEMORY;
    void *result = malloc(bytes);
    if (!result) return XR_OS_IO_OUT_OF_MEMORY;
    ++memory->live;
    *output = result;
    return XR_OS_IO_OK;
}
static void release(void *context, void *storage) {
    Memory *memory = context;
    CHECK(storage && memory->live);
    --memory->live;
    free(storage);
}

static void pause_for_poll(void) {
    const struct timespec until_next = {0, 1000000};
    (void)nanosleep(&until_next, NULL);
}

static void close_owner(XrOsProcessOwner *owner) {
    for (int i = 0; i < 3000; ++i) {
        bool closed = false;
        CHECK(xr_os_io_process_close(owner, &closed) == XR_OS_IO_OK);
        if (closed) { CHECK(!owner->state && !owner->busy); return; }
        pause_for_poll();
    }
    CHECK(false);
}

static void await_code(XrOsProcessOwner *owner, int64_t expected) {
    for (int i = 0; i < 3000; ++i) {
        XrOsProcessProgress progress;
        CHECK(xr_os_io_process_poll(owner, &progress) == XR_OS_IO_OK);
        if (progress.exited) { CHECK(progress.code == expected); return; }
        pause_for_poll();
    }
    CHECK(false);
}

static ssize_t pipe_read(int fd, char *buffer, size_t size) {
    struct pollfd pending = {fd, POLLIN, 0};
    CHECK(poll(&pending, 1, 3000) == 1);
    ssize_t count = read(fd, buffer, size);
    CHECK(count >= 0);
    return count;
}

static void expect_pipe_text(int fd, const char *expected) {
    char actual[128];
    const size_t length = strlen(expected);
    CHECK(length <= sizeof(actual));
    size_t used = 0;
    while (used < length) {
        const ssize_t count = pipe_read(fd, actual + used, length - used);
        CHECK(count > 0);
        used += (size_t)count;
    }
    CHECK(memcmp(actual, expected, length) == 0);
}

static bool cancel(void *context) { (void)context; return false; }

static void test_failure(void) {
    XrOsProcessOwner owner = {0};
    Memory tracker = {.fail_at = 1};
    XrOsIoPolicy memory = {&tracker, allocate, release};
    XrOsProcessRequest request = {.program = TEXT("/bin/true")};
    bool created = true;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_OUT_OF_MEMORY);
    CHECK(created && !owner.state && !owner.busy);
    tracker.fail_at = 3;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_OUT_OF_MEMORY);
    CHECK(created && owner.state && tracker.live == 1);
    close_owner(&owner);
    CHECK(!tracker.live);

    const XrOsProcessQuery stopped = {NULL, cancel};
    CHECK(xr_os_io_process_prepare(&memory, &stopped, &request, &owner, &created) == XR_OS_IO_CANCELLED);
    CHECK(created && !owner.state && !tracker.live);
    const XrOsProcessText nul = TEXT("/bin/true\0suffix");
    request.program = nul;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(created);
    close_owner(&owner);

    const XrOsProcessText missing = TEXT("/dev/null/xray-missing");
    request.program = missing;
    created = false;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_OK && created);
    CHECK(xr_os_io_process_start(&owner) == XR_OS_IO_NOT_FOUND);
    CHECK(xr_os_io_process_start(&owner) == XR_OS_IO_BAD_ARGUMENT);
    XrOsProcessProgress progress = {true, 77};
    CHECK(xr_os_io_process_poll(&owner, &progress) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(progress.exited && progress.code == 77);
    close_owner(&owner);

    request.detached = true;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_UNSUPPORTED);
    CHECK(created && !owner.state && !tracker.live);
    request.detached = false;
    const XrOsProcessText path_search = TEXT("true");
    request.program = path_search;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_UNSUPPORTED);
    CHECK(created);
    close_owner(&owner);
    CHECK(!tracker.live);

    const XrOsProcessText program = TEXT("/bin/true");
    request.program = program;
    struct sigaction ignored = {.sa_handler = SIG_IGN}, previous;
    CHECK(sigemptyset(&ignored.sa_mask) == 0 && sigaction(SIGCHLD, &ignored, &previous) == 0);
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_OK && created);
    CHECK(xr_os_io_process_start(&owner) == XR_OS_IO_UNSUPPORTED);
    CHECK(sigaction(SIGCHLD, &previous, NULL) == 0);
    close_owner(&owner);
    CHECK(!tracker.live);

    close_owner(&owner);
    bool closed = false;
    CHECK(xr_os_io_process_close(NULL,&closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
    CHECK(xr_os_io_process_close(&owner,NULL) == XR_OS_IO_BAD_ARGUMENT);
    owner.busy = true;
    CHECK(xr_os_io_process_close(&owner,&closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
    CHECK(owner.busy && !owner.state);
}

static void test_stdio(void) {
    int input[2], output[2], error[2];
    CHECK(xr_os_exec_pipe(input, false) && xr_os_exec_pipe(output, false) && xr_os_exec_pipe(error, false));
    CHECK(setenv("XRAY_OWNED_TEST_KEEP", "frozen", 1) == 0);
    char spaced[] = "arg with spaces";
    const XrOsProcessText args[] = {
        TEXT("-c"), TEXT("test \"$1\" = 'arg with spaces' && test -z \"$2\" && "
        "test \"$XRAY_OWNED_TEST_ENV\" = second && test \"$XRAY_OWNED_TEST_KEEP\" = frozen && "
        "test \"$PWD\" = / || exit 42; IFS= read -r line || exit 43; "
        "printf 'out:%s\\n' \"$line\"; printf 'err:%s\\n' \"$1\" >&2; exit 23"),
        TEXT("sh"), TEXT(spaced), TEXT("")
    };
    const XrOsProcessText cwd = TEXT("/");
    const XrOsProcessText keys[] = {TEXT("XRAY_OWNED_TEST_ENV"), TEXT("XRAY_OWNED_TEST_ENV")};
    const XrOsProcessText values[] = {TEXT("first"), TEXT("second")};
    XrOsProcessRequest request = {
        .program = TEXT("/bin/sh"), .arguments = args, .argument_count = sizeof(args) / sizeof(*args),
        .cwd = &cwd, .env_keys = keys, .env_values = values, .environment_count = 2,
        .streams = {input[0], output[1], error[1]}, .redirected = {true, true, true}
    };
    Memory tracker = {0};
    XrOsIoPolicy memory = {&tracker, allocate, release};
    XrOsProcessOwner owner = {0};
    bool created = false;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_OK && created);
    XrOsProcessProgress progress = {true, 77};
    CHECK(xr_os_io_process_poll(&owner, &progress) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(progress.exited && progress.code == 77);
    XrOsProcessOwner copy = owner;
    bool closed = false;
    CHECK(xr_os_io_process_start(&copy) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_process_close(&copy, &closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
    struct pollfd before_start = {output[0], POLLIN, 0};
    CHECK(poll(&before_start, 1, 0) == 0);

    CHECK(close(input[0]) == 0 && close(output[1]) == 0 && close(error[1]) == 0);
    CHECK(setenv("XRAY_OWNED_TEST_KEEP", "changed", 1) == 0);
    spaced[0] = '?';
    CHECK(write(input[1], "from parent\n", 12) == 12 && close(input[1]) == 0);
    size_t allocations = tracker.calls;
    CHECK(xr_os_io_process_start(&owner) == XR_OS_IO_OK);
    CHECK(tracker.calls == allocations);
    await_code(&owner, 23);
    expect_pipe_text(output[0], "out:from parent\n");
    expect_pipe_text(error[0], "err:arg with spaces\n");
    char next;
    CHECK(pipe_read(output[0], &next, 1) == 0 && pipe_read(error[0], &next, 1) == 0);
    CHECK(close(output[0]) == 0 && close(error[0]) == 0);
    close_owner(&owner);
    CHECK(tracker.calls == allocations && !tracker.live);
}

static void test_group_retirement(void) {
    int output[2];
    CHECK(xr_os_exec_pipe(output, false));
    const XrOsProcessText args[] = {TEXT("-c"), TEXT("/bin/sleep 10 & printf 'leader-ready\\n'; exit 29")};
    const XrOsProcessText sibling_args[] = {TEXT("-c"), TEXT("exec /bin/sleep 10")};
    XrOsProcessRequest request = {
        .program = TEXT("/bin/sh"), .arguments = args, .argument_count = 2,
        .streams = {0, output[1], 0}, .redirected = {false, true, false}
    };
    Memory tracker = {0};
    XrOsIoPolicy memory = {&tracker, allocate, release};
    XrOsProcessOwner owner = {0}, sibling = {0};
    bool created = false;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_OK && created);
    CHECK(close(output[1]) == 0);
    request.arguments = sibling_args;
    request.redirected[1] = false;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &sibling, &created) == XR_OS_IO_OK && created);
    CHECK(xr_os_io_process_start(&sibling) == XR_OS_IO_OK);
    CHECK(xr_os_io_process_start(&owner) == XR_OS_IO_OK);
    await_code(&owner, 29);
    expect_pipe_text(output[0], "leader-ready\n");
    struct pollfd waiting_for_eof = {output[0], POLLIN, 0};
    CHECK(poll(&waiting_for_eof, 1, 0) == 0);
    close_owner(&owner);
    char next;
    CHECK(pipe_read(output[0], &next, 1) == 0);
    CHECK(close(output[0]) == 0);
    XrOsProcessProgress progress = {true, 77};
    CHECK(xr_os_io_process_poll(&sibling, &progress) == XR_OS_IO_OK && !progress.exited);
    bool sent = true;
    CHECK(xr_os_io_process_kill(&sibling, 0, &sent) == XR_OS_IO_OK && !sent);
    CHECK(xr_os_io_process_kill(&sibling, SIGTERM, &sent) == XR_OS_IO_OK && sent);
    await_code(&sibling, -1);
    close_owner(&sibling);
    CHECK(!tracker.live);
}

static void test_closed_stdio_report(void) {
    /* If both low slots are available the exec report must move out of the
     * standard descriptor range before installing the saved stdout. */
    int output[2];
    CHECK(xr_os_exec_pipe(output, false));
    const XrOsProcessRequest request = {
        .program = TEXT("/dev/null/xray-missing"), .streams = {0, output[1], 0},
        .redirected = {false, true, false}
    };
    Memory tracker = {0};
    XrOsIoPolicy memory = {&tracker, allocate, release};
    XrOsProcessOwner owner = {0};
    bool created = false;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &created) == XR_OS_IO_OK && created);
    CHECK(close(STDIN_FILENO) == 0 && close(STDOUT_FILENO) == 0);
    CHECK(xr_os_io_process_start(&owner) == XR_OS_IO_NOT_FOUND);
    close_owner(&owner);
    CHECK(!tracker.live);
    CHECK(close(output[1]) == 0);
    char next;
    CHECK(pipe_read(output[0], &next, 1) == 0);
    CHECK(close(output[0]) == 0);
}

int main(void) {
    test_failure();
    test_stdio();
    test_group_retirement();
    test_closed_stdio_report();
    return 0;
}
