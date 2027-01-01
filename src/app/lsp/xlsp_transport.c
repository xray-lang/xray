/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_transport.c - Blocking reads into one buffer and complete writes
 */
#include "xlsp_transport.h"
#include "xlsp_framing.h"
#include "../../base/xchecks.h"
#include "../../base/xmalloc.h"
#include "../../os/os_fd.h"
#include <errno.h>
#include <limits.h>
#include <string.h>
#ifdef XR_OS_WINDOWS
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#endif

#define INPUT_INITIAL_BYTES 4096u
/* A body may need its whole size. The header before it is bounded too. */
#define INPUT_MAXIMUM_BYTES ((size_t)XLSP_FRAME_MAX_BODY + XLSP_FRAME_MAX_HEADER + 1u)

// ---------------------------------------------------------------------------
// Descriptors
// ---------------------------------------------------------------------------

/* At most this many bytes, 0 at the end of the stream, negative on failure. */
static int64_t descriptor_read(int fd, char *bytes, size_t length) {
    for (;;) {
#ifdef XR_OS_WINDOWS
        int count = _read(fd, bytes, length > INT_MAX ? (unsigned)INT_MAX : (unsigned)length);
#else
        ssize_t count = read(fd, bytes, length);
#endif
        if (count >= 0 || errno != EINTR) return count;
    }
}
static bool descriptor_write(int fd, const char *bytes, size_t length) {
    while (length) {
#ifdef XR_OS_WINDOWS
        int count = _write(fd, bytes, length > INT_MAX ? (unsigned)INT_MAX : (unsigned)length);
#else
        ssize_t count = write(fd, bytes, length);
#endif
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        bytes += count;
        length -= (size_t)count;
    }
    return true;
}
#ifndef XR_OS_WINDOWS
static bool descriptor_wait_for_bytes(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return !(flags & O_NONBLOCK) || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) == 0;
}
#endif
XR_FUNC bool xlsp_transport_prepare_stdio(void) {
#ifdef XR_OS_WINDOWS
    return _setmode(xr_stdin_fd(), _O_BINARY) >= 0 && _setmode(xr_stdout_fd(), _O_BINARY) >= 0;
#else
    /* A client that went away must show up as a failed write. */
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) return false;
    return descriptor_wait_for_bytes(xr_stdin_fd()) && descriptor_wait_for_bytes(xr_stdout_fd());
#endif
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

XR_FUNC void xlsp_input_init(XlspInput *input, int fd) {
    *input = (XlspInput){.fd = fd};
}
XR_FUNC void xlsp_input_free(XlspInput *input) {
    xr_free(input->bytes);
    input->bytes = NULL;
    input->length = input->capacity = 0;
}
/* Room for so many bytes in all, and a terminator behind them. */
static bool input_reserve(XlspInput *input, size_t needed) {
    XR_DCHECK(needed < INPUT_MAXIMUM_BYTES, "a frame is bounded before its bytes are read");
    if (needed < input->capacity) return true;
    size_t capacity = input->capacity ? input->capacity : INPUT_INITIAL_BYTES;
    while (capacity <= needed) capacity = capacity > INPUT_MAXIMUM_BYTES / 2 ? INPUT_MAXIMUM_BYTES : capacity * 2;
    char *bytes = xr_realloc(input->bytes, capacity);
    if (!bytes) return false;
    input->bytes = bytes;
    input->capacity = capacity;
    return true;
}
/* Reads until the buffer holds so many bytes or the stream says less. A read
 * returns what is there, which may already belong to the next message. */
static XlspInputStatus input_fill(XlspInput *input, size_t target) {
    if (!input_reserve(input, target)) return XLSP_INPUT_OUT_OF_MEMORY;
    int64_t count = descriptor_read(input->fd, input->bytes + input->length, target - input->length);
    if (count < 0) return XLSP_INPUT_BROKEN;
    if (!count) return input->length ? XLSP_INPUT_BROKEN : XLSP_INPUT_END;
    input->length += (size_t)count;
    return XLSP_INPUT_MESSAGE;
}
XR_FUNC XlspInputStatus xlsp_input_read(XlspInput *input, char **body, size_t *length) {
    XR_DCHECK(input && body && !*body && length, "a message needs an empty receiver");
    size_t header = 0;
    int content = -1;
    while (content < 0) {
        XlspFrameStatus frame = input->length ?
            xlsp_frame_read(input->bytes, input->length, &header, &content) : XLSP_FRAME_PARTIAL;
        if (frame == XLSP_FRAME_ERROR) return XLSP_INPUT_BROKEN;
        if (content >= 0) break;
        if (input->length >= XLSP_FRAME_MAX_HEADER) return XLSP_INPUT_BROKEN;
        XlspInputStatus filled = input_fill(input, XLSP_FRAME_MAX_HEADER);
        if (filled != XLSP_INPUT_MESSAGE) return filled;
    }
    if (content > XLSP_FRAME_MAX_BODY || header > XLSP_FRAME_MAX_HEADER) return XLSP_INPUT_BROKEN;
    size_t total = header + (size_t)content;
    while (input->length < total) {
        XlspInputStatus filled = input_fill(input, total);
        if (filled != XLSP_INPUT_MESSAGE) return filled == XLSP_INPUT_END ? XLSP_INPUT_BROKEN : filled;
    }
    char *copy = xr_malloc((size_t)content + 1);
    if (!copy) return XLSP_INPUT_OUT_OF_MEMORY;
    memcpy(copy, input->bytes + header, (size_t)content);
    copy[content] = '\0';
    input->length -= total;
    memmove(input->bytes, input->bytes + total, input->length);
    *body = copy;
    *length = (size_t)content;
    return XLSP_INPUT_MESSAGE;
}

// ---------------------------------------------------------------------------
// Output
// ---------------------------------------------------------------------------

XR_FUNC void xlsp_output_write(XlspOutput *output, const char *body, size_t length) {
    XR_DCHECK(output && (body || !length), "a frame needs its body");
    if (!output->connected) return;
    char header[64];
    int header_length = length > XLSP_FRAME_MAX_BODY ? 0 : xlsp_frame_header(header, sizeof(header), length);
    output->connected = header_length > 0 && descriptor_write(output->fd, header, (size_t)header_length) &&
        descriptor_write(output->fd, body, length);
}
