/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_random_windows.c - OS request widths and fail-stop random filling
 */
#include "os/os_random.h"
#include <windows.h>
#include <bcrypt.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <string.h>

#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static uintptr_t expected_address;
static size_t remaining;
static unsigned calls, fail_at;
static volatile sig_atomic_t rejected;

static NTSTATUS WINAPI checked_random(BCRYPT_ALG_HANDLE algorithm, PUCHAR buffer, ULONG count, ULONG flags) {
    REQUIRE(algorithm == NULL && flags == BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    REQUIRE((uintptr_t)buffer == expected_address);
    REQUIRE(count == (remaining > ULONG_MAX ? ULONG_MAX : (ULONG)remaining));
    REQUIRE(count != 0u);
    ++calls;
    if (calls == fail_at) {
        REQUIRE(remaining != 0u);
        rejected = 1;
        return (NTSTATUS)-1;
    }
    REQUIRE(!rejected);
    expected_address += count;
    remaining -= count;
    return 0;
}

/* Inject only the OS result. The child must reach the production abort. */
#define BCryptGenRandom checked_random
#define xr_random_bytes checked_fill
#include "../../../src/os/win/random_win.c"
#undef xr_random_bytes
#undef BCryptGenRandom

#if UINTPTR_MAX > UINT32_MAX
enum { RANDOM_ABORT = 73 };
static void on_abort(int signal_number) {
    _Exit(signal_number == SIGABRT && rejected ? RANDOM_ABORT : 2);
}
static void verify_failure(unsigned failure) {
    wchar_t path[32768], command[] = L"test_random_windows 1";
    DWORD size = GetModuleFileNameW(NULL, path, 32768);
    REQUIRE(size && size < 32768);
    command[sizeof(command) / sizeof(*command) - 2] = (wchar_t)(L'0' + failure);
    SECURITY_ATTRIBUTES attributes = {sizeof(attributes), NULL, TRUE};
    HANDLE input = NULL, output = NULL;
    REQUIRE(CreatePipe(&input, &output, &attributes, 0));
    REQUIRE(SetHandleInformation(input, HANDLE_FLAG_INHERIT, 0));
    STARTUPINFOW startup = {0};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdError = startup.hStdOutput = output;
    PROCESS_INFORMATION child = {0};
    REQUIRE(CreateProcessW(path, command, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &startup, &child));
    REQUIRE(CloseHandle(output) && CloseHandle(child.hThread));
    DWORD wait = WaitForSingleObject(child.hProcess, 10000);
    if (wait == WAIT_TIMEOUT) (void)TerminateProcess(child.hProcess, 2);
    DWORD status = 0;
    REQUIRE(wait == WAIT_OBJECT_0 && GetExitCodeProcess(child.hProcess, &status) && status == RANDOM_ABORT);
    REQUIRE(CloseHandle(child.hProcess));
    static const char expected[] = "xray: CSPRNG failure (BCryptGenRandom); aborting to avoid biased output\r\n";
    char actual[sizeof(expected)];
    DWORD length = 0;
    REQUIRE(ReadFile(input, actual, sizeof(actual), &length, NULL));
    REQUIRE(length == sizeof(expected) - 1 && !memcmp(actual, expected, length));
    REQUIRE(!ReadFile(input, actual, sizeof(actual), &length, NULL) && GetLastError() == ERROR_BROKEN_PIPE);
    REQUIRE(CloseHandle(input));
}
#endif

int main(int argc, char **argv) {
    size_t sizes[] = {0u, 1u, (size_t)ULONG_MAX - 1u, ULONG_MAX
#if UINTPTR_MAX > UINT32_MAX
        , (size_t)ULONG_MAX + 1u, (size_t)ULONG_MAX * 2u + 17u
#endif
    };
    size_t capacity = sizes[sizeof(sizes) / sizeof(sizes[0]) - 1u];
    unsigned char *reserved = VirtualAlloc(NULL, capacity, MEM_RESERVE, PAGE_NOACCESS);
    REQUIRE(reserved != NULL);
#if UINTPTR_MAX > UINT32_MAX
    if (argc == 2) {
        fail_at = (unsigned)strtoul(argv[1], NULL, 10);
        REQUIRE(fail_at >= 1 && fail_at <= 3);
        remaining = capacity;
        expected_address = (uintptr_t)reserved;
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        REQUIRE(signal(SIGABRT, on_abort) != SIG_ERR);
        checked_fill(reserved, capacity);
        return 2;
    }
#endif
    (void)argv;
    REQUIRE(argc == 1);
    for (size_t i = 0u; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        remaining = sizes[i];
        expected_address = (uintptr_t)reserved;
        calls = fail_at = 0u;
        checked_fill(reserved, remaining);
        REQUIRE(remaining == 0u);
        REQUIRE(expected_address == (uintptr_t)reserved + sizes[i]);
        REQUIRE(calls == sizes[i] / ULONG_MAX + (sizes[i] % ULONG_MAX != 0u));
    }
#if UINTPTR_MAX > UINT32_MAX
    for (unsigned failure = 1u; failure <= 3u; ++failure) verify_failure(failure);
#endif
    REQUIRE(VirtualFree(reserved, 0u, MEM_RELEASE));
    unsigned char real[66] = {0};
    real[0] = 0x5au;
    real[65] = 0xa5u;
    xr_random_bytes(NULL, 0u);
    xr_random_bytes(real + 1u, 64u);
    REQUIRE(real[0] == 0x5au && real[65] == 0xa5u);
    return 0;
}
