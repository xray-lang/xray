/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * file_standard.inc.c - Direction checks before borrowing process streams
 */
static bool standard_stream_valid(int stream, const XrOsBlockingObserver *observer) {
    return stream >= 0 && stream <= 2 && (!observer || (observer->begin && observer->end));
}

XR_FUNC XrOsIoStatus xr_os_io_stream_read_observed(int stream, uint8_t *bytes,
    size_t capacity, size_t *received, const XrOsBlockingObserver *observer) {
    if (!standard_stream_valid(stream, observer) || !received || (capacity && !bytes))
        return XR_OS_IO_BAD_ARGUMENT;
    if (!capacity) { *received = 0; return XR_OS_IO_OK; }
    if (stream != 0) return owned_file_refused(XR_IO_NOT_READABLE);
    return standard_stream_transfer(stream, bytes, NULL, capacity, received, observer);
}

XR_FUNC XrOsIoStatus xr_os_io_stream_write_observed(int stream, const uint8_t *bytes,
    size_t length, size_t *written, const XrOsBlockingObserver *observer) {
    if (!standard_stream_valid(stream, observer) || !written || (length && !bytes))
        return XR_OS_IO_BAD_ARGUMENT;
    if (!length) { *written = 0; return XR_OS_IO_OK; }
    if (!stream) return owned_file_refused(XR_IO_NOT_WRITABLE);
    return standard_stream_transfer(stream, NULL, bytes, length, written, observer);
}

XR_FUNC XrOsIoStatus xr_os_io_stream_flush_observed(int stream, const XrOsBlockingObserver *observer) {
    if (!standard_stream_valid(stream, observer)) return XR_OS_IO_BAD_ARGUMENT;
    if (!stream) return XR_OS_IO_OK;
    return standard_stream_flush(stream, observer);
}
