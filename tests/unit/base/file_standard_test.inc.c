/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * file_standard_test.inc.c - Transfers through the child process's real pipes
 */
typedef struct StreamWitness {
    unsigned calls, peer_waits;
    bool active;
} StreamWitness;

static void stream_started(void *context, XrOsBlockingWait reason) {
    StreamWitness *witness = context;
    CHECK(!witness->active && (reason == XR_OS_WAIT_STORAGE || reason == XR_OS_WAIT_PEER));
    witness->active = true;
    ++witness->calls;
    if (reason == XR_OS_WAIT_PEER) ++witness->peer_waits;
}

static void stream_ended(void *context) {
    StreamWitness *witness = context;
    CHECK(witness->active);
    witness->active = false;
    /* The transfer must have saved any platform failure before invoking us. */
#if defined(XR_OS_WINDOWS)
    SetLastError(ERROR_OPERATION_ABORTED);
#else
    errno = ECANCELED;
#endif
}

static int file_standard_test(const char *mode) {
    StreamWitness witness = {0};
    XrOsBlockingObserver observer = {&witness, stream_started, stream_ended};
    XrOsBlockingObserver partial = {&witness, stream_started, NULL};
    uint8_t buffer[128] = {0};
    size_t count = 42;
    CHECK(xr_os_io_stream_read_observed(-1, NULL, 0, &count, &observer) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_stream_write_observed(3, NULL, 0, &count, &observer) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_stream_flush_observed(-1, &observer) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_stream_read_observed(0, NULL, 1, &count, &observer) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_stream_write_observed(1, buffer, 1, NULL, &observer) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_stream_flush_observed(1, &partial) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_stream_read_observed(0, buffer, 1, &count, &partial) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_stream_write_observed(1, buffer, 1, &count, &partial) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xr_os_io_stream_write_observed(0, buffer, 1, &count, &observer) == XR_OS_IO_IO);
    CHECK(xr_os_io_stream_read_observed(1, buffer, 1, &count, &observer) == XR_OS_IO_IO);
    CHECK(xr_os_io_stream_read_observed(2, buffer, 1, &count, &observer) == XR_OS_IO_IO);
    CHECK(count == 42);
    CHECK(xr_os_io_stream_flush_observed(0, &observer) == XR_OS_IO_OK);
    for (int stream = 0; stream < 3; ++stream) {
        count = 42;
        CHECK(xr_os_io_stream_write_observed(stream, NULL, 0, &count, &observer) == XR_OS_IO_OK && !count);
        count = 42;
        CHECK(xr_os_io_stream_read_observed(stream, NULL, 0, &count, &observer) == XR_OS_IO_OK && !count);
    }
    CHECK(!witness.calls && !witness.active);
#if defined(XR_OS_WINDOWS)
    CHECK(owned_file_transfer_length(SIZE_MAX) == MAXDWORD);
    CHECK(owned_file_transfer_length(7) == 7);
#else
    CHECK(owned_file_transfer_limit() > 0 && owned_file_transfer_limit() <= (size_t)SSIZE_MAX);
#endif
    if (!strcmp(mode, "broken")) {
        count = 42;
        CHECK(xr_os_io_stream_write_observed(1, buffer, 1, &count, &observer) == XR_OS_IO_IO);
        CHECK(count == 42 && witness.calls == 1 && !witness.active);
        return 0;
    }
    const uint8_t expected[] = {'A', '\r', '\n', 0, 26, 255, 'B', '\n'};
    memset(buffer, 0xaa, sizeof(buffer));
    CHECK(xr_os_io_stream_read_observed(0, buffer, 2, &count, &observer) == XR_OS_IO_OK && count == 2);
    CHECK(xr_os_io_stream_read_observed(0, buffer + 2, sizeof(buffer) - 2, &count, &observer) == XR_OS_IO_OK);
    CHECK(count == sizeof(expected) - 2 && buffer[sizeof(expected)] == 0xaa);
    CHECK(!memcmp(buffer, expected, sizeof(expected)));
    CHECK(witness.calls == 2 && !witness.active);
    if (!strcmp(mode, "eof")) {
        CHECK(xr_os_io_stream_read_observed(0, buffer, sizeof(buffer), &count, NULL) == XR_OS_IO_OK && !count);
        CHECK(xr_os_io_stream_read_observed(0, buffer, sizeof(buffer), &count, NULL) == XR_OS_IO_OK && !count);
    } else CHECK(!strcmp(mode, "short") && !witness.peer_waits);
    CHECK(fputs("crt", stdout) >= 0);
    for (int stream = 1; stream <= 2; ++stream) {
        CHECK(xr_os_io_stream_flush_observed(stream, &observer) == XR_OS_IO_OK);
        CHECK(xr_os_io_stream_write_observed(stream, buffer, 2, &count, &observer) == XR_OS_IO_OK && count == 2);
        CHECK(xr_os_io_stream_write_observed(stream, buffer + 2, sizeof(expected) - 2, &count, &observer) == XR_OS_IO_OK);
        CHECK(count == sizeof(expected) - 2 && !witness.active);
    }
    CHECK(witness.calls == 8);
    return 0;
}
