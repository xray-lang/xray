/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * vm_death.h - Run a selected fatal VM invocation in a fresh process.
 */
#ifndef XR_TEST_VM_DEATH_H
#define XR_TEST_VM_DEATH_H

#include "os/os_proc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VM_VALUE_FAILURE(status, where) "XR_RUN_6002: value operation rejected (status " #status ") at " where "\n"
#define VM_PROBE_BAD "[Uncaught Panic] E0446: try! failed: ProbeErr.Bad(23)\n"
#define VM_DIV_ZERO "[Uncaught Panic] E0420: division by zero\n"
#define VM_REM_ZERO "[Uncaught Panic] E0421: modulo by zero\n"
#define VM_OUT_OF_RANGE "[Uncaught Panic] E0422: numeric conversion is out of range\n"
#define VM_UNINITIALIZED "[Uncaught Panic] E0505: module value read before its initializer ran\n"

static const char *vm_death_name, *vm_death_site, *vm_death_argument;

static bool vm_death_child(int argc, char **argv) {
    if (argc != 5 || strcmp(argv[1], "--vm-death")) return false;
    vm_death_name = argv[2];
    vm_death_site = argv[3];
    vm_death_argument = argv[4];
    return true;
}

#define VM_REPLAY(call) do { \
    size_t length_ = strlen(vm_death_name); \
    if (!strncmp(#call, vm_death_name, length_) && (#call)[length_] == '(') { call; return 2; } \
} while (0)

typedef struct VmDeathReport {
    char error[8192], output[4096];
    size_t length, written;
    int status;
} VmDeathReport;

static void vm_death_capture(const char *name, const char *site, const char *argument, VmDeathReport *report) {
    char program[4096];
    XrPipe out, err;
    XrPipeOptions options = {.write_inheritable=true};
    if (xr_proc_self_exe_path(program, sizeof(program)) ||
        xr_pipe_create(&out, &options) || xr_pipe_create(&err, &options)) exit(2);
    const char *args[] = {program, "--vm-death", name, site, argument, NULL};
    XrProcSpawnOptions spawn = {.memory=xr_proc_system_memory(), .has_stdout=true, .stdout_write=out.write,
        .has_stderr=true, .stderr_write=err.write, .no_console_window=true};
    XrProcId child = XR_PROC_INVALID;
    XrOsProcStatus started = xr_proc_spawn(program, args, &spawn, &child);
    if (started != XR_PROC_OK) {
        fprintf(stderr, "Cannot launch %s:%s (spawn status %u)\n", name, site, (unsigned)started);
        exit(2);
    }
    if (xr_pipe_close(out.write) || xr_pipe_close(err.write)) exit(2);
    char *text = report->error, *output = report->output;
    size_t length = 0;
    for (;;) {
        int64_t size = xr_pipe_read(err.read, text + length, sizeof(report->error) - length);
        if (size < 0) exit(2);
        if (!size) break;
        length += (size_t)size;
        if (length == sizeof(report->error)) exit(2);
    }
    int status = -1;
    size_t written = 0;
    for (;;) {
        int64_t size = xr_pipe_read(out.read, output + written, sizeof(report->output) - written);
        if (size < 0) exit(2);
        if (!size) break;
        written += (size_t)size;
        if (written == sizeof(report->output)) exit(2);
    }
    if (xr_pipe_close(out.read) ||
        xr_pipe_close(err.read) || xr_proc_wait(child, &status)) exit(2);
    report->length = length;
    report->written = written;
    report->status = status;
}

/* The parent and child construct the same inputs. The ordinal identifies
 * the exact loop iteration at a given call site. An unexpected return, an
 * assertion in the fixture, or a crash cannot satisfy the expected report. */
static bool vm_death_enter_report(const char *name, int line, unsigned iteration,
    const char *argument, const char *expected, size_t expected_length,
    int exit_code, const char *stdout_text) {
    char site[64];
    snprintf(site, sizeof(site), "%d-%u", line, strcmp(argument, "-") ? 1u : iteration);
    if (vm_death_name) return !strcmp(name, vm_death_name) && !strcmp(site, vm_death_site);

    VmDeathReport report;
    vm_death_capture(name, site, argument, &report);
    const char *text = report.error, *output = report.output;
    size_t length = report.length, written = report.written;
    int status = report.status;
    if (status != exit_code || written != strlen(stdout_text) || memcmp(output, stdout_text, written) ||
        length != expected_length || memcmp(text, expected, length)) {
        fprintf(stderr, "%s:%s exit %d\nexpected: ", name, site, status);
        fwrite(expected, 1, expected_length, stderr);
        fputs("received: ", stderr);
        fwrite(text, 1, length, stderr);
        fprintf(stderr, "expected stdout: %s\nreceived stdout: ", stdout_text);
        fwrite(output, 1, written, stderr);
        exit(2);
    }
    return false;
}

static inline bool vm_death_enter_bytes(const char *name, int line, unsigned iteration,
    const char *argument, const char *expected, size_t expected_length) {
    return vm_death_enter_report(name, line, iteration, argument, expected, expected_length, 1, "");
}

static inline bool vm_death_enter(const char *name, int line, unsigned iteration,
    const char *argument, const char *expected) {
    return vm_death_enter_bytes(name, line, iteration, argument, expected, strlen(expected));
}

#define VM_FATAL_ARG(action, expected, argument) do { \
    static unsigned iteration_; \
    if (vm_death_enter(__func__, __LINE__, ++iteration_, (argument), (expected))) { \
        (void)(action); exit(2); \
    } \
} while (0)
#define VM_FATAL(action, expected) VM_FATAL_ARG(action, expected, "-")

#endif
