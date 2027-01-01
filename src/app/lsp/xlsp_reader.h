/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_reader.h - The thread that waits for the client
 *
 * KEY CONCEPT:
 *   One thread reads the input, decodes it and puts each message into the
 *   queue that the event thread waits on. It never touches the server.
 */
#ifndef XLSP_READER_H
#define XLSP_READER_H
#include "xlsp_async.h"
#include "../../base/xjson.h"
#include <stddef.h>

typedef struct XlspReader XlspReader;
typedef enum XlspReaderEvent {
    XLSP_READER_MESSAGE,      // One JSON value, borrowed during the call
    XLSP_READER_INVALID_JSON, // The body of a frame was not JSON
    XLSP_READER_END,          // The client closed the stream
    XLSP_READER_FAILED        // The stream is unusable; the text says why
} XlspReaderEvent;
/* Runs on the event thread, in the order of the input. END, FAILED and the
 * message `exit` are the last event. */
typedef void (*XlspReaderHandler)(void *context, XlspReaderEvent event, XrJsonValue *message, const char *reason);

/* The reader keeps its own state, so the server may end while a read waits. */
XR_FUNC XlspReader *xlsp_reader_start(XrLspAsync *queue, int fd, XlspReaderHandler handler, void *context);
/* Nothing is posted after this returns. What is already queued dies with the
 * queue. A read that still waits for the client ends with the process. */
XR_FUNC void xlsp_reader_stop(XlspReader *reader);
#endif // XLSP_READER_H
