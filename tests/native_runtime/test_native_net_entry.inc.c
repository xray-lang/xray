/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_net_transfer.h"

/* Connects to a loopback listener and keeps the connection in a slot. */
static XrtManagedHeader *open_connection(XrtManagedFrame *frame, size_t slot, XrtBoundClass binding, uint16_t port) {
    XrtManagedHeader *address = xrt_native_string_create("127.0.0.1", sizeof("127.0.0.1") - 1, 1);
    XrtNativeWait wait = {0};
    XrtManagedHeader *connection = NULL;
    CHECK(xrt_connect_begin(&wait, binding, (const XrtStringBacking *)address, port,
        (int64_t)xr_time_monotonic_ms() + 60000, &connection) == XRT_MANAGED_OK && !connection);
    xrt_managed_drop(address);
    XrtTaskResult ready = {0};
    CHECK(xrt_sched_await(xrt_execution_tasks(), wait.ready, &ready) == XRT_MANAGED_OK);
    CHECK(xrt_connect_finish(&wait, &connection) == XRT_MANAGED_OK && !wait.request);
    slot_keep(frame, slot, connection);
    return connection;
}

/* A read of the net library, called the way a program calls it. */
static const uint8_t stream_payload[] = {255, 128, 0, 65, 66, 0};

typedef XrtManagedHeader *(*NetReadEntry)(XrtNativeWait *, const XrtManagedHeader *, int64_t, uint32_t);

typedef struct NetReadProbe {
    NetReadEntry read;
    const XrtManagedHeader *connection;
    int64_t maximum;
    XrtNativeWait wait;
    XrtManagedHeader *bytes;
    void (*armed)(void *);
    void *peer;
    bool parked;
} NetReadProbe;

static void drop_net_read(void *context) {
    xrt_native_wait_drop(&((NetReadProbe *)context)->wait);
}

static XrtTaskStep resume_net_read(void *context, XrtTaskResult wake) {
    NetReadProbe *probe = context;
    if (probe->wait.request) xrt_native_wait_resume(&probe->wait, wake);
    if (!probe->wait.ready) probe->bytes = probe->read(&probe->wait, probe->connection, probe->maximum, 1);
    if (!probe->wait.ready) return (XrtTaskStep){0};
    CHECK(!probe->bytes);
    if (probe->wait.ready == XRT_TASK_PARKED && !probe->parked) {
        probe->parked = true;
        if (probe->armed) probe->armed(probe->peer);
    }
    return (XrtTaskStep){.wait_for=probe->wait.ready,.resume=resume_net_read,.frame=probe,
        .drop_frame=drop_net_read,.wait_source=1};
}

static XrtTaskStep start_net_read(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    return resume_net_read(context, (XrtTaskResult){0});
}

/* The caller owns the bytes. The peer acts when the read waits for it. */
static XrtManagedHeader *run_net_read(NetReadEntry read, const XrtManagedHeader *connection, int64_t maximum,
    void (*armed)(void *), void *peer) {
    NetReadProbe probe = {.read=read,.connection=connection,.maximum=maximum,.armed=armed,.peer=peer};
    XrtTaskHandle task = NULL;
    XrtTaskResult completion = {0};
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(xrt_sched_spawn(scheduler, start_net_read, &probe, 0, NULL, 0, &task) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(scheduler, task, &completion) == XRT_MANAGED_OK && completion.kind == XRT_TASK_VALUE);
    CHECK(xrt_sched_release(scheduler, task) == XRT_MANAGED_OK);
    CHECK(!probe.wait.request && !probe.wait.ready && (!armed || probe.parked));
    return probe.bytes;
}

/* A refused read answers without bytes and the connection keeps the reason.
 * The end of the stream is an answer with no bytes in it. */
static void check_net_read(NetReadEntry read, XrtManagedHeader *connection, void (*armed)(void *), void *peer) {
    CHECK(!run_net_read(read, connection, 0, NULL, NULL));
    CHECK(xrt_net_conn_last_code(connection, 1) == XR_NETERR_INVALID);
    CHECK(xrt_net_conn_set_deadline(connection, (int64_t)xr_time_monotonic_ms(), 0, 1));
    CHECK(!run_net_read(read, connection, 3, NULL, NULL));
    CHECK(xrt_net_conn_last_code(connection, 1) == XR_NETERR_TIMEOUT);
    CHECK(xrt_net_conn_set_deadline(connection, 0, 0, 1));
    for (size_t total = 0; total < sizeof(stream_payload);) {
        XrtManagedHeader *made = run_net_read(read, connection, 3, total ? NULL : armed, peer);
        CHECK(made && xrt_backing_array_matches(made, XRT_BACKING_ARRAY_U8));
        const XrtArrayBacking *bytes = (const XrtArrayBacking *)made;
        CHECK(bytes->length && bytes->length <= 3 && bytes->length <= sizeof(stream_payload) - total &&
            !memcmp(bytes->elements, stream_payload + total, bytes->length));
        total += bytes->length;
        xrt_managed_drop(made);
    }
    XrtManagedHeader *end = run_net_read(read, connection, 3, NULL, NULL);
    CHECK(end && !((const XrtArrayBacking *)end)->length);
    xrt_managed_drop(end);
    CHECK(xrt_net_conn_last_code(connection, 1) == XR_NETERR_NONE);
}
