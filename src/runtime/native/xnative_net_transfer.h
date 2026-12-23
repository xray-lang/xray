/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_net_transfer.h - Socket operations of the net library that wait
 *
 * KEY CONCEPT:
 *   Each function serves one library call. The first call starts the operation
 *   and answers at once, or leaves it in the wait. After the wait it is called
 *   again and answers from there. A failure of the runtime itself ends the
 *   program; a failure of the socket is an answer, whose reason the connection
 *   keeps.
 */
#ifndef XNATIVE_NET_TRANSFER_H
#define XNATIVE_NET_TRANSFER_H

#include "xnative_connect.h"
#include "xray_native_task.h"

/* What a socket operation needs from the task that runs it. */
typedef struct XrtNetIo {
    XrtBillingOwner *billing;
    XrtNetPoller *poller;
} XrtNetIo;

/* Ends the program unless the status is OK. */
XR_FUNC void xrt_net_check(XrtManagedStatus, uint32_t source);
/* False when the task is cancelled already, which its status then says. */
XR_FUNC bool xrt_net_io_begin(const XrtManagedHeader *connection, uint32_t source, XrtNetIo *);
/* Storage for one operation, which keeps the billing owner alive. */
XR_FUNC void *xrt_net_io_allocate(const XrtNetIo *, size_t size, uint32_t source);
XR_FUNC void xrt_net_io_free(XrtBillingOwner *, void *operation, size_t size);
/* An empty Array of the reading task that has room for the maximum. */
XR_FUNC XrtManagedHeader *xrt_net_receive_storage(int64_t maximum, uint32_t source);
/* A second reference to the bytes that a task sends. */
XR_FUNC XrtManagedHeader *xrt_net_send_bytes(const XrtNetIo *, const XrtManagedHeader *data, uint32_t source);
/* Ends the wait. The storage with its new length, or NULL when the count is
 * negative or the task is cancelled. */
XR_FUNC XrtManagedHeader *xrt_net_received(XrtNativeWait *, XrtManagedHeader **storage, int64_t count,
    XrtTaskResult cancelled, uint32_t source);

XR_FUNC XrtManagedHeader *xrt_net_tcp_read(XrtNativeWait *, const XrtManagedHeader *connection, int64_t maximum,
    uint32_t source);
XR_FUNC int64_t xrt_net_tcp_write(XrtNativeWait *, const XrtManagedHeader *connection, const XrtManagedHeader *data,
    uint32_t source);

#endif // XNATIVE_NET_TRANSFER_H
