/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_transport.h - Framed messages over two blocking byte streams
 *
 * KEY CONCEPT:
 *   Reading and writing share nothing, because two threads use them: the
 *   input belongs to the reading thread and the output to the event thread.
 *   Both block. Only the reading thread ever waits for the client.
 */
#ifndef XLSP_TRANSPORT_H
#define XLSP_TRANSPORT_H

#include "../../base/xdefs.h"
#include <stdbool.h>
#include <stddef.h>

typedef struct XlspInput {
    int fd;
    char *bytes;         // What arrived and no message has taken yet
    size_t length, capacity;
} XlspInput;

typedef enum XlspInputStatus {
    XLSP_INPUT_MESSAGE,      // One complete body, terminated by NUL
    XLSP_INPUT_END,          // The client closed the stream between two messages
    XLSP_INPUT_BROKEN,       // Not a frame, or the stream ended inside one
    XLSP_INPUT_OUT_OF_MEMORY
} XlspInputStatus;

/* Puts both standard streams into the state that the protocol needs: bytes
 * without translation, and calls that wait. */
XR_FUNC bool xlsp_transport_prepare_stdio(void);

XR_FUNC void xlsp_input_init(XlspInput *input, int fd);
/* Waits for one message. The body belongs to the caller. After any other
 * status the input only waits to be freed. */
XR_FUNC XlspInputStatus xlsp_input_read(XlspInput *input, char **body, size_t *length);
/* Releases the buffer and leaves the descriptor open. */
XR_FUNC void xlsp_input_free(XlspInput *input);

typedef struct XlspOutput {
    int fd;
    bool connected; // False after the first failed write
} XlspOutput;
/* Writes one frame completely, or ends the connection. */
XR_FUNC void xlsp_output_write(XlspOutput *output, const char *body, size_t length);

#endif  // XLSP_TRANSPORT_H
