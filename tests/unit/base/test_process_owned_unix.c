/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#include "os/os_process_owned.h"
#include "os/os_exec_fd.h"
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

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

/* Prepares and, when that succeeds, starts a request that the host refuses. */
static XrOsProcessRefusal refusal_of(const XrOsProcessRequest *request) {
    Memory tracker = {0};
    XrOsIoPolicy memory = {&tracker, allocate, release};
    XrOsProcessOwner owner = {0};
    XrOsProcessRefusal refusal = XR_OS_PROCESS_REFUSED;
    CHECK(xr_os_io_process_prepare(&memory, NULL, request, &owner, &refusal) == XR_OS_IO_OK);
    if (!refusal) CHECK(xr_os_io_process_start(&owner, &refusal) == XR_OS_IO_OK);
    XrOsProcessProgress progress = {true, 77, 0};
    if (refusal) {
        XrOsProcessRefusal again = XR_OS_PROCESS_ACCEPTED;
        CHECK(xr_os_io_process_start(&owner, &again) == XR_OS_IO_BAD_ARGUMENT && !again);
        CHECK(xr_os_io_process_poll(&owner, &progress) == XR_OS_IO_BAD_ARGUMENT);
        CHECK(progress.exited && progress.code == 77);
    }
    close_owner(&owner);
    CHECK(!tracker.live);
    return refusal;
}

static void write_file(const char *path, const char *text, mode_t mode) {
    FILE *file = fopen(path, "w");
    CHECK(file && fputs(text, file) >= 0 && fclose(file) == 0 && chmod(path, mode) == 0);
}

static void test_refusal(void) {
    char root[] = "/tmp/xray-owned-XXXXXX";
    CHECK(mkdtemp(root));
    char plain[64], broken[64], tool[64], shadow[64], search[128];
    snprintf(plain, sizeof(plain), "%s/plain", root);
    snprintf(broken, sizeof(broken), "%s/broken", root);
    snprintf(tool, sizeof(tool), "%s/xray-owned-tool", root);
    snprintf(shadow, sizeof(shadow), "%s/bin", root);
    write_file(plain, "text\n", 0644);
    write_file(broken, "\x01\x02\x03\x04", 0755);
    write_file(tool, "#!/bin/sh\nexit 0\n", 0755);
#define REFUSES(expected, ...) CHECK(refusal_of(&(XrOsProcessRequest){__VA_ARGS__}) == (expected))
    REFUSES(XR_OS_PROCESS_NOT_FOUND, .program = TEXT("/dev/null/xray-missing"));
    REFUSES(XR_OS_PROCESS_NOT_FOUND, .program = TEXT("xray-owned-no-such-program"));
    REFUSES(XR_OS_PROCESS_NOT_FOUND, .program = TEXT(""));
    REFUSES(XR_OS_PROCESS_NOT_PERMITTED, .program = {plain, strlen(plain)});
    REFUSES(XR_OS_PROCESS_NOT_EXECUTABLE, .program = {broken, strlen(broken)});
    REFUSES(XR_OS_PROCESS_BAD_TEXT, .program = TEXT("/bin/sh\0suffix"));
    const XrOsProcessText nul = TEXT("a\0b"), missing = TEXT("/dev/null/xray"), text = TEXT("x");
    REFUSES(XR_OS_PROCESS_BAD_TEXT, .program = TEXT("/bin/sh"), .arguments = &nul, .argument_count = 1);
    REFUSES(XR_OS_PROCESS_BAD_DIRECTORY, .program = TEXT("/bin/sh"), .cwd = &missing);
    const XrOsProcessText equals = TEXT("A=B");
    REFUSES(XR_OS_PROCESS_BAD_TEXT, .program = TEXT("/bin/sh"), .env_keys = &equals, .env_values = &text,
        .environment_count = 1);

    /* Only absolute PATH entries are searched, so the current directory never
     * supplies a program, and an unusable match is reported as such. */
    const char *previous = getenv("PATH");
    char saved[4096];
    snprintf(saved, sizeof(saved), "%s", previous ? previous : "");
    CHECK(mkdir(shadow, 0700) == 0 && chdir(root) == 0);
    CHECK(setenv("PATH", ":.:bin", 1) == 0);
    REFUSES(XR_OS_PROCESS_NOT_FOUND, .program = TEXT("xray-owned-tool"));
    snprintf(search, sizeof(search), ".:/dev/null:%s:%s", shadow, root);
    CHECK(setenv("PATH", search, 1) == 0);
    REFUSES(XR_OS_PROCESS_ACCEPTED, .program = TEXT("xray-owned-tool"));
    REFUSES(XR_OS_PROCESS_NOT_PERMITTED, .program = TEXT("plain"));
    /* The PATH of the request replaces the caller's, also when it is empty. */
    const XrOsProcessText path_name = TEXT("PATH"), only_shadow = {shadow, strlen(shadow)}, nothing = TEXT("");
    const XrOsProcessText whole = {search, strlen(search)};
    REFUSES(XR_OS_PROCESS_NOT_FOUND, .program = TEXT("xray-owned-tool"), .env_keys = &path_name,
        .env_values = &only_shadow, .environment_count = 1);
    REFUSES(XR_OS_PROCESS_NOT_FOUND, .program = TEXT("xray-owned-tool"), .env_keys = &path_name,
        .env_values = &nothing, .environment_count = 1);
    CHECK(setenv("PATH", shadow, 1) == 0);
    REFUSES(XR_OS_PROCESS_NOT_FOUND, .program = TEXT("xray-owned-tool"));
    REFUSES(XR_OS_PROCESS_ACCEPTED, .program = TEXT("xray-owned-tool"), .env_keys = &path_name,
        .env_values = &whole, .environment_count = 1);
    /* A host can hold PATH twice. The child reads the first one. */
    char with_tool[160], without_tool[160];
    snprintf(with_tool, sizeof(with_tool), "PATH=%s", root);
    snprintf(without_tool, sizeof(without_tool), "PATH=%s", shadow);
    char **const inherited = environ;
    environ = (char *[]){with_tool, without_tool, NULL};
    REFUSES(XR_OS_PROCESS_ACCEPTED, .program = TEXT("xray-owned-tool"));
    environ = (char *[]){without_tool, with_tool, NULL};
    REFUSES(XR_OS_PROCESS_NOT_FOUND, .program = TEXT("xray-owned-tool"));
    environ = inherited;
    /* The child's directory does not change which relative program is meant. */
    const XrOsProcessText elsewhere = TEXT("/");
    REFUSES(XR_OS_PROCESS_ACCEPTED, .program = TEXT("./xray-owned-tool"), .cwd = &elsewhere);
#undef REFUSES
    CHECK(setenv("PATH", saved, 1) == 0 && chdir("/") == 0);
    CHECK(unlink(plain) == 0 && unlink(broken) == 0 && unlink(tool) == 0 && rmdir(shadow) == 0 && rmdir(root) == 0);
}

static void test_failure(void) {
    XrOsProcessOwner owner = {0};
    Memory tracker = {.fail_at = 1};
    XrOsIoPolicy memory = {&tracker, allocate, release};
    const XrOsProcessRequest request = {.program = TEXT("/bin/sh")};
    XrOsProcessRefusal refusal = XR_OS_PROCESS_REFUSED;
    /* Every allocation of a launch can fail and leaves only a closable owner. */
    for (;; ++tracker.fail_at) {
        tracker.calls = 0;
        const XrOsIoStatus status = xr_os_io_process_prepare(&memory, NULL, &request, &owner, &refusal);
        if (status == XR_OS_IO_OK) break;
        CHECK(status == XR_OS_IO_OUT_OF_MEMORY && refusal == XR_OS_PROCESS_REFUSED && !owner.busy);
        close_owner(&owner);
        CHECK(!tracker.live);
    }
    CHECK(tracker.fail_at > 4 && !refusal);
    close_owner(&owner);

    const XrOsProcessQuery stopped = {NULL, cancel};
    refusal = XR_OS_PROCESS_REFUSED;
    CHECK(xr_os_io_process_prepare(&memory, &stopped, &request, &owner, &refusal) == XR_OS_IO_CANCELLED);
    CHECK(refusal == XR_OS_PROCESS_REFUSED && !owner.state && !tracker.live);

    struct sigaction ignored = {.sa_handler = SIG_IGN}, previous;
    CHECK(sigemptyset(&ignored.sa_mask) == 0 && sigaction(SIGCHLD, &ignored, &previous) == 0);
    CHECK(refusal_of(&request) == XR_OS_PROCESS_REFUSED);
    CHECK(sigaction(SIGCHLD, &previous, NULL) == 0);

    close_owner(&owner);
    bool closed = false;
    CHECK(xr_os_io_process_close(NULL,&closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
    CHECK(xr_os_io_process_close(&owner,NULL) == XR_OS_IO_BAD_ARGUMENT);
    owner.busy = true;
    CHECK(xr_os_io_process_close(&owner,&closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
    CHECK(owner.busy && !owner.state);
}

/* More children at once than any fixed table held, each with its own end. */
static void test_many_children(void) {
    enum { CHILDREN = 200 };
    static XrOsProcessOwner owners[CHILDREN];
    Memory tracker = {0};
    XrOsIoPolicy memory = {&tracker, allocate, release};
    int gate[2];
    CHECK(xr_os_exec_pipe(gate, false));
    for (int i = 0; i < CHILDREN; ++i) {
        char script[64];
        snprintf(script, sizeof(script), "read -r line; exit %d", i);
        const XrOsProcessText args[] = {TEXT("-c"), {script, strlen(script)}};
        const XrOsProcessRequest request = {.program = TEXT("/bin/sh"), .arguments = args, .argument_count = 2,
            .streams = {gate[0]}, .redirected = {true}};
        XrOsProcessRefusal refusal = XR_OS_PROCESS_REFUSED;
        CHECK(xr_os_io_process_prepare(&memory, NULL, &request, owners + i, &refusal) == XR_OS_IO_OK && !refusal);
        CHECK(xr_os_io_process_start(owners + i, &refusal) == XR_OS_IO_OK && !refusal);
    }
    CHECK(close(gate[0]) == 0 && close(gate[1]) == 0);
    for (int i = 0; i < CHILDREN; ++i) await_code(owners + i, i);
    for (int i = 0; i < CHILDREN; ++i) {
        bool closed = false;
        CHECK(xr_os_io_process_release(owners + i, &closed) == XR_OS_IO_OK && closed);
    }
    CHECK(!tracker.live);
}

/* A released leader is reaped while its descendant keeps running, and a
 * detached child is never owned in the first place. */
static void test_release(void) {
    int output[2];
    Memory tracker = {0};
    XrOsIoPolicy memory = {&tracker, allocate, release};
    for (int detached = 0; detached < 2; ++detached) {
        CHECK(xr_os_exec_pipe(output, false));
        const XrOsProcessText args[] = {TEXT("-c"), TEXT("(sleep 0.2; echo survived) & echo started; exit 5")};
        const XrOsProcessRequest request = {.program = TEXT("sh"), .arguments = args, .argument_count = 2,
            .streams = {0, output[1], 0}, .redirected = {false, true, false}, .detached = detached != 0};
        XrOsProcessOwner owner = {0};
        XrOsProcessRefusal refusal = XR_OS_PROCESS_REFUSED;
        CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &refusal) == XR_OS_IO_OK && !refusal);
        CHECK(close(output[1]) == 0 && !xr_os_io_process_pid(&owner));
        CHECK(xr_os_io_process_start(&owner, &refusal) == XR_OS_IO_OK && !refusal);
        const int64_t pid = xr_os_io_process_pid(&owner);
        /* Nobody holds the status of a detached child, so it may be gone. */
        CHECK(pid > 1 && (detached || kill((pid_t)pid, 0) == 0));
        bool closed = false;
        if (detached) {
            XrOsProcessProgress progress = {0};
            CHECK(xr_os_io_process_poll(&owner, &progress) == XR_OS_IO_BAD_ARGUMENT);
            CHECK(xr_os_io_process_close(&owner, &closed) == XR_OS_IO_OK && closed);
        } else {
            await_code(&owner, 5);
            CHECK(xr_os_io_process_release(&owner, &closed) == XR_OS_IO_OK && closed);
        }
        expect_pipe_text(output[0], "started\nsurvived\n");
        CHECK(close(output[0]) == 0 && !tracker.live);
    }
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
    XrOsProcessRefusal refusal = XR_OS_PROCESS_REFUSED;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &refusal) == XR_OS_IO_OK && !refusal);
    XrOsProcessProgress progress = {true, 77, 0};
    CHECK(xr_os_io_process_poll(&owner, &progress) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(progress.exited && progress.code == 77);
    XrOsProcessOwner copy = owner;
    bool closed = false;
    CHECK(xr_os_io_process_start(&copy, &refusal) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_process_close(&copy, &closed) == XR_OS_IO_BAD_ARGUMENT && !closed);
    struct pollfd before_start = {output[0], POLLIN, 0};
    CHECK(poll(&before_start, 1, 0) == 0);

    CHECK(close(input[0]) == 0 && close(output[1]) == 0 && close(error[1]) == 0);
    CHECK(setenv("XRAY_OWNED_TEST_KEEP", "changed", 1) == 0);
    spaced[0] = '?';
    CHECK(write(input[1], "from parent\n", 12) == 12 && close(input[1]) == 0);
    size_t allocations = tracker.calls;
    CHECK(xr_os_io_process_start(&owner, &refusal) == XR_OS_IO_OK && !refusal);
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
    XrOsProcessRefusal refusal = XR_OS_PROCESS_REFUSED;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &refusal) == XR_OS_IO_OK && !refusal);
    CHECK(close(output[1]) == 0);
    request.arguments = sibling_args;
    request.redirected[1] = false;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &sibling, &refusal) == XR_OS_IO_OK && !refusal);
    CHECK(xr_os_io_process_start(&sibling, &refusal) == XR_OS_IO_OK && !refusal);
    CHECK(xr_os_io_process_start(&owner, &refusal) == XR_OS_IO_OK && !refusal);
    await_code(&owner, 29);
    expect_pipe_text(output[0], "leader-ready\n");
    struct pollfd waiting_for_eof = {output[0], POLLIN, 0};
    CHECK(poll(&waiting_for_eof, 1, 0) == 0);
    close_owner(&owner);
    char next;
    CHECK(pipe_read(output[0], &next, 1) == 0);
    CHECK(close(output[0]) == 0);
    XrOsProcessProgress progress = {true, 77, 0};
    CHECK(xr_os_io_process_poll(&sibling, &progress) == XR_OS_IO_OK && !progress.exited);
    bool sent = true;
    CHECK(xr_os_io_process_kill(&sibling, 0, &sent) == XR_OS_IO_OK && !sent);
    CHECK(xr_os_io_process_kill(&sibling, SIGTERM, &sent) == XR_OS_IO_OK && sent);
    await_code(&sibling, -1);
    CHECK(xr_os_io_process_poll(&sibling, &progress) == XR_OS_IO_OK && progress.signal == SIGTERM);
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
    XrOsProcessRefusal refusal = XR_OS_PROCESS_REFUSED;
    CHECK(xr_os_io_process_prepare(&memory, NULL, &request, &owner, &refusal) == XR_OS_IO_OK && !refusal);
    CHECK(close(STDIN_FILENO) == 0 && close(STDOUT_FILENO) == 0);
    CHECK(xr_os_io_process_start(&owner, &refusal) == XR_OS_IO_OK && refusal == XR_OS_PROCESS_NOT_FOUND);
    close_owner(&owner);
    CHECK(!tracker.live);
    CHECK(close(output[1]) == 0);
    char next;
    CHECK(pipe_read(output[0], &next, 1) == 0);
    CHECK(close(output[0]) == 0);
}

int main(void) {
    test_refusal();
    test_failure();
    test_many_children();
    test_release();
    test_stdio();
    test_group_retirement();
    test_closed_stdio_report();
    return 0;
}
