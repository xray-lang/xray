/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_reader.c - Ownership of a thread that may outlive its server
 */
#include "xlsp_reader.h"
#include "xlsp_transport.h"
#include "../../base/xchecks.h"
#include "../../base/xjson_parse.h"
#include "../../base/xmalloc.h"
#include "../../os/os_thread.h"
#include <string.h>

/* A client that writes faster than the server works must wait as well. One
 * message of any size is always accepted. */
#define READER_MAXIMUM_QUEUED ((size_t)64 * 1024 * 1024)

typedef struct ReaderItem {
    XlspReader *reader;
    XrLspTask *task;
    XlspReaderEvent event;
    XrJsonValue *message;
    const char *reason;
    size_t bytes;
} ReaderItem;
struct XlspReader {
    xr_thread_t thread;
    xr_mutex_t mutex;
    xr_cond_t consumed;
    XrLspAsync *queue;   // NULL once the server has stopped listening
    size_t queued;       // Bytes of the messages that the server has not handled
    bool ending;         // The thread posts its last event and waits for nothing
    /* Fixed before the thread starts. */
    XlspReaderHandler handler;
    void *context;
    ReaderItem *last;    // Reserved, so that the end is always reported
    XlspInput input;     // Owned by the thread
};

static void item_free(ReaderItem *item) {
    if (!item) return;
    xjson_free(item->message);
    xr_free(item);
}
/* On the event thread. The queue hands over no result when it dies, and then
 * the reader may be gone as well. */
static void item_complete(void *data, void *result) {
    ReaderItem *item = data;
    if (result) {
        XlspReader *reader = item->reader;
        xr_mutex_lock(&reader->mutex);
        reader->queued -= item->bytes;
        xr_cond_signal(&reader->consumed);
        xr_mutex_unlock(&reader->mutex);
        reader->handler(reader->context, item->event, item->message, item->reason);
    }
    item_free(item);
}
static ReaderItem *item_new(XlspReader *reader) {
    ReaderItem *item = xr_calloc(1, sizeof(*item));
    if (!item) return NULL;
    item->reader = reader;
    item->task = xlsp_task_new(NULL, item_complete, item);
    if (!item->task) { xr_free(item); return NULL; }
    item->task->result = item;
    return item;
}
static void item_discard(ReaderItem *item) {
    if (!item) return;
    xlsp_task_free(item->task);
    item_free(item);
}
static void reader_free(XlspReader *reader) {
    item_discard(reader->last);
    xlsp_input_free(&reader->input);
    xr_cond_destroy(&reader->consumed);
    xr_mutex_destroy(&reader->mutex);
    xr_free(reader);
}
/* False when nobody listens any more. The item is gone in either case. */
static bool reader_post(XlspReader *reader, ReaderItem *item, bool last) {
    xr_mutex_lock(&reader->mutex);
    while (reader->queue && !last && reader->queued &&
           item->bytes > READER_MAXIMUM_QUEUED - reader->queued)
        xr_cond_wait(&reader->consumed, &reader->mutex);
    bool listening = reader->queue != NULL;
    if (listening) {
        reader->queued += item->bytes;
        reader->ending = last;
        xlsp_async_post(reader->queue, item->task);
    }
    xr_mutex_unlock(&reader->mutex);
    if (!listening) item_discard(item);
    return listening;
}
static bool reader_is_exit(const XrJsonValue *message) {
    const char *method = message->type == XR_JSON_OBJECT ? xjson_get_string((XrJsonValue *)message, "method") : NULL;
    return method && !strcmp(method, "exit") && !xjson_get((XrJsonValue *)message, "id");
}
/* One message, or the event that ends the input. */
static bool reader_next(XlspReader *reader, const char **failure) {
    char *body = NULL;
    size_t length = 0;
    switch (xlsp_input_read(&reader->input, &body, &length)) {
    case XLSP_INPUT_MESSAGE: break;
    case XLSP_INPUT_END: return false;
    case XLSP_INPUT_BROKEN: *failure = "the input is not a sequence of complete messages"; return false;
    case XLSP_INPUT_OUT_OF_MEMORY: *failure = "no memory for the next message"; return false;
    }
    XrJsonValue *message = NULL;
    XrJsonParseStatus parsed = xjson_parse_status(body, length, &message);
    xr_free(body);
    ReaderItem *item = parsed == XR_JSON_PARSE_OK || parsed == XR_JSON_PARSE_INVALID_JSON ? item_new(reader) : NULL;
    if (!item) {
        xjson_free(message);
        *failure = "no memory for the next message";
        return false;
    }
    item->event = message ? XLSP_READER_MESSAGE : XLSP_READER_INVALID_JSON;
    item->message = message;
    item->bytes = length;
    bool exits = message && reader_is_exit(message);
    /* After `exit` the client sends nothing that anybody reads. */
    if (exits) {
        item_discard(reader->last);
        reader->last = item;
        return false;
    }
    return reader_post(reader, item, false);
}
static void *reader_main(void *data) {
    XlspReader *reader = data;
    const char *failure = NULL;
    while (reader_next(reader, &failure)) {}
    ReaderItem *last = reader->last;
    reader->last = NULL;
    if (!last->message) {
        last->event = failure ? XLSP_READER_FAILED : XLSP_READER_END;
        last->reason = failure;
    }
    /* Whoever listens joins this thread. Otherwise nobody knows the reader. */
    if (!reader_post(reader, last, true)) reader_free(reader);
    return NULL;
}

XR_FUNC XlspReader *xlsp_reader_start(XrLspAsync *queue, int fd, XlspReaderHandler handler, void *context) {
    XR_DCHECK(queue && handler, "messages need a queue and a receiver");
    XlspReader *reader = xr_calloc(1, sizeof(*reader));
    if (!reader) return NULL;
    xr_mutex_init(&reader->mutex);
    xr_cond_init(&reader->consumed);
    xlsp_input_init(&reader->input, fd);
    reader->queue = queue;
    reader->handler = handler;
    reader->context = context;
    reader->last = item_new(reader);
    if (reader->last && xr_thread_create(&reader->thread, reader_main, reader)) return reader;
    reader_free(reader);
    return NULL;
}
XR_FUNC void xlsp_reader_stop(XlspReader *reader) {
    if (!reader) return;
    xr_mutex_lock(&reader->mutex);
    reader->queue = NULL;
    bool ending = reader->ending;
    xr_thread_t thread = reader->thread;
    xr_cond_signal(&reader->consumed);
    xr_mutex_unlock(&reader->mutex);
    if (!ending) {
        /* The thread frees the reader when its read returns. */
        xr_thread_detach(thread);
        return;
    }
    XR_CHECK(xr_thread_join(thread, NULL) == 0, "the reading thread has nothing left to wait for");
    reader_free(reader);
}
