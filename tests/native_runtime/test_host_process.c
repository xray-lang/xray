/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_host_process.c - Real Windows children behind Root process tokens
 */
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_execution.h"
#include "slot_support.h"
#include "runtime/native/xnative_host_nullable.h"
#include "runtime/native/xnative_host_process.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_entries.h"
#include "xray_native_runtime.h"
#include "xray_native_values.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include "../vm/vm_death.h"
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "process %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
#define PROCESS_TEXT(value) {(value), sizeof(value) - 1}

static const uint8_t input_bytes[] = {0, 128, 255};
static const uint8_t output_bytes[] = {255, 0, 128};
static const uint8_t error_bytes[] = {128, 255, 0};
static const XrtLocationOwner *locations;

typedef struct ProcessProbe {
    XrOsProcessText executable;
    HANDLE child;
    int64_t token;
    unsigned polls, spawn_polls, revoke;
    bool kill;
} ProcessProbe;

static int child_argv_stdio(int argc, char **argv) {
    CHECK(argc == 4 && strcmp(argv[2], "space and \"quote\"\\") == 0 && !argv[3][0]);
    wchar_t cwd[4096], windows[4096];
    DWORD cwd_length = GetCurrentDirectoryW(sizeof(cwd) / sizeof(*cwd), cwd);
    UINT windows_length = GetWindowsDirectoryW(windows, sizeof(windows) / sizeof(*windows));
    CHECK(cwd_length && cwd_length < sizeof(cwd) / sizeof(*cwd));
    CHECK(windows_length && windows_length < sizeof(windows) / sizeof(*windows) && !_wcsicmp(cwd, windows));
    const char *environment = getenv("XRAY_OWNED_PROCESS_ARGV_VALUE");
    CHECK(environment && strcmp(environment, "with spaces = value") == 0);
    CHECK(_setmode(_fileno(stdin), _O_BINARY) >= 0);
    CHECK(_setmode(_fileno(stdout), _O_BINARY) >= 0);
    CHECK(_setmode(_fileno(stderr), _O_BINARY) >= 0);
    uint8_t input[sizeof(input_bytes)];
    CHECK(fread(input, 1, sizeof(input), stdin) == sizeof(input));
    CHECK(fgetc(stdin) == EOF && feof(stdin) && !memcmp(input, input_bytes, sizeof(input)));
    CHECK(fwrite(output_bytes, 1, sizeof(output_bytes), stdout) == sizeof(output_bytes));
    CHECK(fwrite(error_bytes, 1, sizeof(error_bytes), stderr) == sizeof(error_bytes));
    return 23;
}

static void child_hold(void) {
    CHECK(_setmode(_fileno(stdout), _O_BINARY) >= 0);
    DWORD pid = GetCurrentProcessId();
    CHECK(fwrite(&pid, 1, sizeof(pid), stdout) == sizeof(pid) && fflush(stdout) == 0);
    Sleep(INFINITE);
}

static const size_t offsets[] = {offsetof(XrtHostNullableOwner, owner),
    sizeof(XrtHostNullableOwner) + offsetof(XrtHostNullableOwner, owner)};
static const XrtManagedFrameSpec frame_spec = {.slot_count=2,
    .payload_size=2 * sizeof(XrtHostNullableOwner), .payload_alignment=_Alignof(XrtHostNullableOwner),
    .owned_offsets=offsets};

static XrtManagedFrame *open_frame(XrtManagedRoot *root, const XrtBackingTypes **types) {
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter_layout(root, &frame_spec, &frame) == XRT_MANAGED_OK);
    CHECK(xrt_native_values_backings(xrt_value_root_current(1), types) == XRT_MANAGED_OK);
    return frame;
}

static void await_transfer(XrtNativeWait *wait) {
    XrtTaskResult wake = {0};
    CHECK(wait->ready && xrt_sched_await(xrt_execution_tasks(), wait->ready, &wake) == XRT_MANAGED_OK);
    xrt_native_wait_resume(wait, wake);
    while (wait->ready) {
        xr_thread_yield();
        xrt_native_wait_resume(wait, wake);
    }
}

/* Both ends of a new pipe. A refused open leaves them as they were. */
static bool pipe_open_ends(int64_t *read, int64_t *write, uint32_t source) {
    const int64_t first = xrt_os_pipe_open(source);
    if (!first) return false;
    *read = first;
    *write = first + 1;
    return true;
}

static void pipe_write(XrtManagedFrame *frame, const XrtBackingTypes *types, int64_t token) {
    CHECK(SLOT_INTO(frame, 1, xrt_array_backing_u8_create(types, input_bytes,
        sizeof(input_bytes), sizeof(input_bytes), &slot_out)) == XRT_MANAGED_OK);
    XrtManagedHeader *bytes = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 1, &bytes) == XRT_MANAGED_OK);
    XrtNativeWait wait = {0};
    CHECK(xrt_os_pipe_write(&wait, token, bytes, 1) == -1);
    CHECK(xrt_managed_slot_drop(frame, 1) == XRT_MANAGED_OK);
    await_transfer(&wait);
    CHECK(xrt_os_pipe_write(&wait, 0, NULL, 1) == sizeof(input_bytes));
    CHECK(xrt_os_pipe_close(token, 1));
}

static void pipe_read(XrtManagedFrame *frame, int64_t token, void *output, size_t expected) {
    (void)frame;
    size_t actual = 0;
    do {
        XrtNativeWait wait = {0};
        CHECK(!xrt_os_pipe_read(&wait, token, 31, 1));
        await_transfer(&wait);
        XrtManagedHeader *owner = xrt_os_pipe_read(&wait, 0, 0, 1);
        CHECK(owner);
        const XrtArrayBacking *bytes = (const XrtArrayBacking *)owner;
        CHECK(bytes->length <= expected - actual);
        if (bytes->length) memcpy((uint8_t *)output + actual, bytes->elements, bytes->length);
        else CHECK(!expected);
        actual += bytes->length;
        xrt_managed_drop(owner);
    } while (actual < expected);
}

static void check_pipe(XrtManagedFrame *frame, int64_t token, const void *expected, size_t count) {
    uint8_t actual[32];
    CHECK(count <= sizeof(actual));
    pipe_read(frame, token, actual, count);
    CHECK(!memcmp(actual, expected, count));
    pipe_read(frame, token, NULL, 0);
    CHECK(xrt_os_pipe_close(token, 1));
}

static void await_exit(int64_t token, int64_t expected) {
    for (unsigned retry = 0; retry < 3000; ++retry) {
        XrOsProcessProgress progress = {0};
        CHECK(xrt_host_process_poll(token, &progress, 1) == XR_OS_IO_OK);
        if (progress.exited) { CHECK(progress.code == expected); return; }
        xr_time_sleep_ms(1);
    }
    CHECK(false);
}

static void close_process(int64_t token) {
    for (unsigned retry = 0; retry < 3000; ++retry) {
        bool closed = false;
        CHECK(xrt_host_process_close(token, &closed, 1) == XR_OS_IO_OK);
        if (closed) return;
        xr_time_sleep_ms(1);
    }
    CHECK(false);
}

static void invalid_process(void *context) {
    const int64_t token = *(const int64_t *)context;
    XrOsProcessProgress sentinel = {.exited = true, .code = 99, .signal = 7};
    CHECK(xrt_host_process_poll(token, &sentinel, 1) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(sentinel.exited && sentinel.code == 99 && sentinel.signal == 7);
    bool closed = false;
    CHECK(xrt_host_process_close(token, &closed, 1) == XR_OS_IO_BAD_ARGUMENT && !closed);
    CHECK(xrt_os_process_poll(token, 1) == -1);
}

static XrtManagedHeader *borrow_argument(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, slot, &owner) == XRT_MANAGED_OK && owner);
    return owner;
}

static const XrtStringBacking *borrow_text(XrtManagedFrame *frame, size_t slot) {
    return (const XrtStringBacking *)borrow_argument(frame, slot);
}

static int64_t spawn_argv_frame(const ProcessProbe *probe, int64_t stdin_token, const int64_t output[2],
    int64_t stderr_token) {
    enum { PROGRAM, CWD, FIRST, SECOND, THIRD, KEY, VALUE, ARGV, ENV_KEYS, ENV_VALUES, SLOTS };
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    const XrtBackingTypes *types = NULL;
    CHECK(xrt_managed_frame_enter(root, SLOTS, &frame) == XRT_MANAGED_OK);
    CHECK(xrt_native_values_backings(xrt_value_root_current(1), &types) == XRT_MANAGED_OK);
    slot_keep(frame, PROGRAM, xrt_native_string_create(probe->executable.text, probe->executable.length, 1));
    wchar_t windows[4096];
    char cwd[4096];
    UINT length = GetWindowsDirectoryW(windows, sizeof(windows) / sizeof(*windows));
    CHECK(length && length < sizeof(windows) / sizeof(*windows));
    const int cwd_length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, windows, (int)length,
        cwd, sizeof(cwd), NULL, NULL);
    CHECK(cwd_length > 0);
    slot_keep(frame, CWD, xrt_native_string_create(cwd, (size_t)cwd_length, 1));
    static const XrOsProcessText strings[] = {
        PROCESS_TEXT("--owned-child"), PROCESS_TEXT("space and \"quote\"\\"), PROCESS_TEXT(""),
        PROCESS_TEXT("XRAY_OWNED_PROCESS_ARGV_VALUE"), PROCESS_TEXT("with spaces = value")
    };
    for (size_t i = 0; i < sizeof(strings) / sizeof(*strings); ++i)
        slot_keep(frame, FIRST + i, xrt_native_string_create(strings[i].text, strings[i].length, 1));
    XrtStringBacking *argv[] = {(XrtStringBacking *)borrow_argument(frame, FIRST),
        (XrtStringBacking *)borrow_argument(frame, SECOND), (XrtStringBacking *)borrow_argument(frame, THIRD)};
    XrtStringBacking *keys[] = {(XrtStringBacking *)borrow_argument(frame, KEY)};
    XrtStringBacking *values[] = {(XrtStringBacking *)borrow_argument(frame, VALUE)};
    CHECK(SLOT_INTO(frame, ARGV, xrt_array_backing_string_create(types, argv, 3, 3, &slot_out)) == XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, ENV_KEYS, xrt_array_backing_string_create(types, keys, 1, 1, &slot_out)) == XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, ENV_VALUES, xrt_array_backing_string_create(types, values, 1, 1, &slot_out)) == XRT_MANAGED_OK);
    const XrtStringBacking *program = borrow_text(frame, PROGRAM), *directory = borrow_text(frame, CWD);
    const XrtManagedHeader *arguments = borrow_argument(frame, ARGV), *env_keys = borrow_argument(frame, ENV_KEYS),
        *env_values = borrow_argument(frame, ENV_VALUES);
    /* One value for each key, and an output that accepts bytes. */
    CHECK(xrt_os_process_spawn(program, arguments, directory, env_keys, arguments,
        stdin_token, output[0], stderr_token, XRT_PROCESS_PROGRAM, 1) == -XR_OS_PROCESS_BAD_TEXT);
    CHECK(xrt_os_process_spawn(program, arguments, directory, env_keys, env_values,
        stdin_token, output[0], stderr_token, XRT_PROCESS_PROGRAM, 1) == -XR_OS_PROCESS_BAD_STDIO);
    VM_FATAL(xrt_os_process_spawn(program, arguments, directory, env_keys, env_values,
        stdin_token, output[1], stderr_token, XRT_PROCESS_SHELL + 1, 1), VM_VALUE_FAILURE(1, "process.xr:1:1-1:1"));
    const int64_t token = xrt_os_process_spawn(program, arguments, directory, env_keys, env_values,
        stdin_token, output[1], stderr_token, XRT_PROCESS_PROGRAM, 1);
    CHECK(token > 0 && xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    return token;
}

static void argv_stdio(void *context) {
    const ProcessProbe *probe = context;
    int64_t input[2], output[2], error[2];
    CHECK(pipe_open_ends(input, input + 1, 1));
    CHECK(pipe_open_ends(output, output + 1, 1));
    CHECK(pipe_open_ends(error, error + 1, 1));
    int64_t token = spawn_argv_frame(probe, input[0], output, error[1]);
    CHECK(!xrt_os_pipe_close(token, 1));
    invalid_process(&output[0]);
    XrtValueRoot foreign = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(locations, &failure, invalid_process, &token, &foreign) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&foreign));
    CHECK(xrt_os_pipe_close(input[0], 1) && xrt_os_pipe_close(output[1], 1) && xrt_os_pipe_close(error[1], 1));
    XrtManagedRoot *root = xrt_native_managed_root(1);
    const XrtBackingTypes *types = NULL;
    XrtManagedFrame *frame = open_frame(root, &types);
    pipe_write(frame, types, input[1]);
    await_exit(token, 23);
    check_pipe(frame, output[0], output_bytes, sizeof(output_bytes));
    check_pipe(frame, error[0], error_bytes, sizeof(error_bytes));
    close_process(token);
    invalid_process(&token);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static void system_shell(void *context) {
    (void)context;
    static const char command[] = "echo shell-out&echo shell-err>&2&exit /b 17";
    int64_t output[2], error[2];
    CHECK(pipe_open_ends(output, output + 1, 1));
    CHECK(pipe_open_ends(error, error + 1, 1));
    XrtManagedRoot *root = xrt_native_managed_root(1);
    const XrtBackingTypes *types = NULL;
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 3, &frame) == XRT_MANAGED_OK);
    CHECK(xrt_native_values_backings(xrt_value_root_current(1), &types) == XRT_MANAGED_OK);
    slot_keep(frame, 1, xrt_native_string_create(command, sizeof(command) - 1, 1));
    CHECK(SLOT_INTO(frame, 0, xrt_array_backing_string_create(types, NULL, 0, 0, &slot_out)) == XRT_MANAGED_OK);
    slot_keep(frame, 2, xrt_native_string_create("", 0, 1));
    const XrtManagedHeader *none = borrow_argument(frame, 0);
    int64_t token = xrt_os_process_spawn(borrow_text(frame, 1), none, borrow_text(frame, 2), none, none,
        0, output[1], error[1], XRT_PROCESS_SHELL, 1);
    CHECK(token > 0 && xrt_managed_slot_drop(frame, 0) == XRT_MANAGED_OK &&
        xrt_managed_slot_drop(frame, 1) == XRT_MANAGED_OK);
    CHECK(xrt_os_pipe_close(output[1], 1) && xrt_os_pipe_close(error[1], 1));
    await_exit(token, 17);
    CHECK(xrt_os_process_poll(token, 1) == 17);
    /* An observed exit retires the token. */
    invalid_process(&token);
    check_pipe(frame, output[0], "shell-out\r\n", sizeof("shell-out\r\n") - 1);
    check_pipe(frame, error[0], "shell-err\r\n", sizeof("shell-err\r\n") - 1);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static bool request_current(void *context) {
    ProcessProbe *probe = context;
    ++probe->polls;
    return !probe->revoke || probe->polls < probe->revoke;
}

static void held_child(void *context) {
    ProcessProbe *probe = context;
    const unsigned cancelled_at = probe->revoke;
    probe->revoke = 0;
    int64_t output[2];
    CHECK(pipe_open_ends(output, output + 1, 1));
    const XrOsProcessText args[] = {PROCESS_TEXT("--owned-hold")};
    const XrtHostProcessRequest request = {.launch={.program=probe->executable,.arguments=args,.argument_count=1},
        .stdio={.tokens={0,output[1],0},.redirected={false,true,false}}};
    probe->polls = 0;
    probe->revoke = cancelled_at;
    const XrtHostProcessStart child = xrt_host_process_spawn(&request, 1);
    probe->spawn_polls = probe->polls;
    probe->revoke = 0;
    CHECK(xrt_os_pipe_close(output[1], 1));
    XrtManagedRoot *root = xrt_native_managed_root(1);
    const XrtBackingTypes *types = NULL;
    XrtManagedFrame *frame = open_frame(root, &types);
    if (cancelled_at) {
        CHECK(child.status == XR_OS_IO_CANCELLED && !child.token);
        pipe_read(frame, output[0], NULL, 0);
    } else {
        CHECK(child.status == XR_OS_IO_OK && child.token > 0);
        DWORD pid = 0;
        pipe_read(frame, output[0], &pid, sizeof(pid));
        CHECK(pid);
        probe->child = OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        CHECK(probe->child && WaitForSingleObject(probe->child, 0) == WAIT_TIMEOUT);
        probe->token = child.token;
        CHECK(xrt_os_process_poll(child.token, 1) == -2);
        if (probe->kill) {
            bool sent = false;
            CHECK(xrt_host_process_kill(child.token, 15, &sent, 1) == XR_OS_IO_OK && sent);
            await_exit(child.token, -1);
            close_process(child.token);
        }
    }
    CHECK(xrt_os_pipe_close(output[0], 1));
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static void allocation_failures(void *context) {
    const ProcessProbe *probe = context;
    int64_t output[2];
    CHECK(pipe_open_ends(output, output + 1, 1));
    const XrtHostProcessRequest request = {.launch={.program=probe->executable},
        .stdio={.tokens={0,output[1],0},.redirected={false,true,false}}};
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    const size_t finalizers = xrt_billing_finalizer_count(billing);
    for (size_t admitted = 0; admitted < 3; ++admitted) {
        xrt_billing_owner_fail_after(billing, admitted);
        const XrtHostProcessStart result = xrt_host_process_spawn(&request, 1);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        CHECK(result.status == XR_OS_IO_OUT_OF_MEMORY && !result.token);
        const XrtBillingStats after = xrt_billing_owner_stats(billing);
        CHECK(after.bytes == before.bytes && after.blocks == before.blocks &&
            xrt_billing_finalizer_count(billing) == finalizers);
    }
    CHECK(xrt_os_pipe_close(output[1], 1));
    XrtManagedRoot *root = xrt_native_managed_root(1);
    const XrtBackingTypes *types = NULL;
    XrtManagedFrame *frame = open_frame(root, &types);
    pipe_read(frame, output[0], NULL, 0);
    CHECK(xrt_os_pipe_close(output[0], 1));
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static XrtTaskStep cancel_spawn(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker;
    (void)args;
    CHECK(!count);
    const ProcessProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskHandle running = (XrtTaskHandle)xrt_task_current(scheduler);
    CHECK(running && xrt_sched_cancel(scheduler, running, 1) == XRT_MANAGED_OK);
    const XrOsProcessText args_child[] = {PROCESS_TEXT("--owned-cancel-probe")};
    const XrtHostProcessRequest request = {.launch={.program=probe->executable,
        .arguments=args_child,.argument_count=1}};
    const XrtHostProcessStart child = xrt_host_process_spawn(&request, 1);
    CHECK(child.status == XR_OS_IO_OK && child.token > 0);
    await_exit(child.token, 19);
    CHECK(xrt_os_process_poll(child.token, 1) == 19);
    int64_t retired = child.token;
    invalid_process(&retired);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    CHECK(xrt_native_task_checkpoint_status(1) == XRT_STATUS_CANCEL);
    return (XrtTaskStep){0};
}

static void task_cancellation(void *context) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskHandle worker = NULL;
    CHECK(xrt_sched_spawn(scheduler, cancel_spawn, context, 0, NULL, 0, &worker) == XRT_MANAGED_OK);
    XrtTaskResult terminal = {0};
    CHECK(xrt_sched_await(scheduler, worker, &terminal) == XRT_MANAGED_OK);
    CHECK(terminal.kind == XRT_TASK_CANCELLED && terminal.source_id == 1);
    CHECK(xrt_sched_release(scheduler, worker) == XRT_MANAGED_OK);
}

static void run_case(const char *name, XrtSynchronousRoot run, ProcessProbe *probe, const XrtHostExecutionControl *control) {
    XrtValueRoot root = {0};
    XrtExecutionFailure failure = {0};
    XrtExecutionStatus status = xrt_run_embedded_owned_controlled(locations, &failure, run, probe, &root, control);
    if (status != XRT_EXECUTION_COMPLETED) {
        fprintf(stderr, "%s: execution status %u, failure kind %u\n", name, status, failure.kind);
        if (failure.kind == XRT_FAILURE_VALUE)
            xrt_value_failure_report(failure.detail.value.status,
                xrt_locations_get(locations, failure.detail.value.source_id));
    }
    CHECK(status == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&root));
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--owned-cancel-probe")) return 19;
    if (argc > 1 && !strcmp(argv[1], "--owned-child")) return child_argv_stdio(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "--owned-hold")) { child_hold(); return 99; }
    bool death = vm_death_child(argc, argv);
    CHECK(death || argc == 1);
    wchar_t wide_executable[4096];
    char executable[4096];
    DWORD wide_length = GetModuleFileNameW(NULL, wide_executable, sizeof(wide_executable) / sizeof(*wide_executable));
    CHECK(wide_length && wide_length < sizeof(wide_executable) / sizeof(*wide_executable));
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_executable, (int)wide_length,
        executable, sizeof(executable), NULL, NULL);
    CHECK(length > 0);
    const XrtSourceLocation source = {"process.xr", sizeof("process.xr") - 1, 1, 1, 1, 1};
    XrtLocationOwner *owned = NULL;
    CHECK(xrt_locations_create(&source, 1, &owned) == XRT_LOCATION_OK);
    locations = owned;
    ProcessProbe probe = {.executable={executable,(size_t)length}};
    run_case("argv and stdio", argv_stdio, &probe, NULL);
    if (death) return 2;
    run_case("system shell", system_shell, &probe, NULL);
    run_case("allocation failures", allocation_failures, &probe, NULL);
    run_case("scheduler cancellation", task_cancellation, &probe, NULL);
    const XrtHostExecutionControl control = {request_current, &probe};
    run_case("root retirement", held_child, &probe, &control);
    CHECK(probe.spawn_polls > 1 && probe.token && probe.child);
    CHECK(WaitForSingleObject(probe.child, 0) == WAIT_OBJECT_0 && CloseHandle(probe.child));
    probe.child = NULL;
    probe.revoke = probe.spawn_polls;
    run_case("withdraw before the start", held_child, &probe, &control);
    CHECK(!probe.child);
    probe.kill = true;
    run_case("signal and retirement", held_child, &probe, &control);
    CHECK(probe.child && WaitForSingleObject(probe.child, 0) == WAIT_OBJECT_0 && CloseHandle(probe.child));
    xrt_locations_release(owned);
    return 0;
}
