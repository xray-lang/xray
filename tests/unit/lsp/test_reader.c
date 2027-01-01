/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * test_reader.c - Messages arrive in their order and the end of the input once
 */
#include "app/lsp/xlsp_reader.h"
#include "base/xmalloc.h"
#include "os/os_fd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if XR_OS_WINDOWS
#include <fcntl.h>
#include <io.h>
#define pipe_open(ends) _pipe(ends, 65536, _O_BINARY)
#define pipe_close _close
#define pipe_write(fd, text, length) _write(fd, text, (unsigned)(length))
#else
#include <unistd.h>
#define pipe_open(ends) pipe(ends)
#define pipe_close close
#define pipe_write(fd, text, length) (int)write(fd, text, length)
#endif
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct Seen {
    char log[512];
    bool ended;
} Seen;
/* Writes what arrived as one line, so that a test compares the whole order. */
static void seen_event(void *context, XlspReaderEvent event, XrJsonValue *message, const char *reason) {
    Seen *seen = context;
    size_t used = strlen(seen->log), room = sizeof(seen->log) - used;
    CHECK(!seen->ended);
    switch (event) {
    case XLSP_READER_MESSAGE: {
        const char *method = message->type == XR_JSON_OBJECT ? xjson_get_string(message, "method") : NULL;
        snprintf(seen->log + used, room, "%s ", method ? method : "value");
        seen->ended = method && !strcmp(method, "exit") && !xjson_get(message, "id");
        return;
    }
    case XLSP_READER_INVALID_JSON: snprintf(seen->log + used, room, "invalid "); CHECK(!message); return;
    case XLSP_READER_END: snprintf(seen->log + used, room, "end "); CHECK(!message && !reason); break;
    case XLSP_READER_FAILED: snprintf(seen->log + used, room, "failed "); CHECK(!message && reason); break;
    }
    seen->ended = true;
}
typedef struct Session {
    int input[2];
    XrLspAsync *queue;
    XlspReader *reader;
    Seen seen;
} Session;
static void session_start(Session *session) {
    memset(session, 0, sizeof(*session));
    CHECK(!pipe_open(session->input));
    session->queue = xlsp_async_new();
    CHECK(session->queue);
    session->reader = xlsp_reader_start(session->queue, session->input[0], seen_event, &session->seen);
    CHECK(session->reader);
}
static void session_write(Session *session, const char *text, size_t length) {
    CHECK(pipe_write(session->input[1], text, length) == (int)length);
}
static void session_send(Session *session, const char *body) {
    char frame[512];
    int length = snprintf(frame, sizeof(frame), "Content-Length: %zu\r\n\r\n%s", strlen(body), body);
    CHECK(length > 0 && (size_t)length < sizeof(frame));
    session_write(session, frame, (size_t)length);
}
static void session_expect(Session *session, const char *log) {
    while (strlen(session->seen.log) < strlen(log))
        CHECK(xlsp_async_wait(session->queue, XLSP_WAIT_FOREVER) == XLSP_WAIT_COMPLETED);
    if (strcmp(session->seen.log, log)) fprintf(stderr, "got '%s', expected '%s'\n", session->seen.log, log);
    CHECK(!strcmp(session->seen.log, log));
}
/* After its last event the thread is joined, so nobody reads the pipe any more. */
static void session_end(Session *session) {
    CHECK(session->seen.ended);
    xlsp_reader_stop(session->reader);
    xlsp_async_free(session->queue);
    CHECK(!pipe_close(session->input[0]));
}

static void messages_then_end(void) {
    Session session;
    session_start(&session);
    session_send(&session, "{\"method\":\"one\"}");
    session_send(&session, "{\"method\":");
    session_send(&session, "[1]");
    session_send(&session, "{\"method\":\"two\"}");
    session_expect(&session, "one invalid value two ");
    CHECK(!pipe_close(session.input[1]));
    session_expect(&session, "one invalid value two end ");
    session_end(&session);
}
/* A frame may arrive in pieces that end anywhere. */
static void pieces(void) {
    static const char frame[] = "Content-Type: application/vscode-jsonrpc; charset=utf-8\r\ncontent-length: 16\r\n\r\n{\"method\":\"one\"}";
    for (size_t cut = 1; cut + 1 < sizeof(frame); ++cut) {
        Session session;
        session_start(&session);
        session_write(&session, frame, cut);
        session_write(&session, frame + cut, sizeof(frame) - 1 - cut);
        CHECK(!pipe_close(session.input[1]));
        session_expect(&session, "one end ");
        session_end(&session);
    }
}
static void broken_input(void) {
    static const char *const inputs[] = {"Content-Length: x\r\n\r\n{}", "Content-Length: 7\r\n\r\n{}", "Content-Le",
        "Content-Length: 999999999999\r\n\r\n"};
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        Session session;
        session_start(&session);
        session_send(&session, "{\"method\":\"one\"}");
        session_write(&session, inputs[i], strlen(inputs[i]));
        CHECK(!pipe_close(session.input[1]));
        session_expect(&session, "one failed ");
        session_end(&session);
    }
}
/* Nothing is read behind `exit`, and the thread ends although the input is open. */
static void exit_is_the_last(void) {
    Session session;
    session_start(&session);
    session_send(&session, "{\"method\":\"exit\",\"id\":1}");
    session_send(&session, "{\"method\":\"exit\"}");
    session_send(&session, "{\"method\":\"late\"}");
    session_expect(&session, "exit exit ");
    session_end(&session);
    CHECK(!pipe_close(session.input[1]));
}
/* The server may stop while the thread waits for the client. What is queued
 * and what comes later is nobody's any more. */
static void stop_while_reading(void) {
    for (unsigned i = 0; i < 32; ++i) {
        Session session;
        session_start(&session);
        if (i % 2) session_send(&session, "{\"method\":\"one\"}");
        xlsp_reader_stop(session.reader);
        xlsp_async_free(session.queue);
        CHECK(!session.seen.log[0]);
        /* The thread sees the end of the input and releases its state. */
        CHECK(!pipe_close(session.input[1]));
    }
}
int main(void) {
    messages_then_end();
    pieces();
    broken_input();
    exit_is_the_last();
    stop_while_reading();
    return 0;
}
