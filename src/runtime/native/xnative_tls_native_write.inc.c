/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */

typedef struct XrtNativeTlsWriteRequest {
    XrtTlsWriteTask task;
    XrtManagedHeader *bytes;
    XrtScheduler *scheduler;
    uint32_t source;
} XrtNativeTlsWriteRequest;

static XrtTaskHandle native_tls_write_step(XrtNativeTlsWriteRequest *request, XrtTaskResult wake) {
    const XrtArrayBacking *bytes = (const XrtArrayBacking *)request->bytes;
    return xrt_tls_write_task_step(&request->task, bytes->elements, bytes->length, wake, request->source);
}

static XrtManagedStatus native_tls_write_begin(XrtNativeStreamWriteWait *wait, const XrtNativeTcpWriteCall *call,
    const XrtValuePlan *plan, uint32_t source) {
    XrtNetWriteInput input = {0};
    XrtManagedStatus status = xrt_net_write_capture(&input, call->connection, call->bytes, plan, source);
    if (status != XRT_MANAGED_OK) return status;
    if (input.cancellation.kind == XRT_TASK_CANCELLED) {
        wait->cancellation = input.cancellation;
        return XRT_MANAGED_OK;
    }
    void *memory = NULL;
    status = xrt_managed_metadata_allocate(input.billing, sizeof(XrtNativeTlsWriteRequest), &memory);
    XrtNativeTlsWriteRequest *request = memory;
    if (status == XRT_MANAGED_OK) {
        *request = (XrtNativeTlsWriteRequest){.bytes=input.bytes,.scheduler=xrt_execution_tasks(),.source=source};
        const XrtArrayBacking *bytes = (const XrtArrayBacking *)input.bytes;
        status = xrt_tls_write_task_begin(&request->task, input.poller, call->connection, plan, bytes->length, 0);
    }
    if (status != XRT_MANAGED_OK) {
        if (request) xrt_managed_metadata_free(input.billing, request, sizeof(*request));
        xrt_managed_drop(input.bytes);
        return status;
    }
    wait->transport.tls = request;
    wait->ready = native_tls_write_step(request, (XrtTaskResult){0});
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_net_stream_write_begin(XrtNativeStreamWriteWait *wait,
    const XrtNativeTcpWriteCall *call, const XrtValuePlan *plan, uint32_t source) {
    if (!wait || wait->request || wait->ready || !call) return XRT_MANAGED_ARGUMENT;
    bool secure = false;
    XrtManagedStatus status = xrt_connect_socket_is_tls(call->connection, plan, &secure);
    if (status != XRT_MANAGED_OK) return status;
    /* The plain provider checks the transport again under its own lock. */
    if (secure) status = native_tls_write_begin(wait, call, plan, source);
    else {
        status = xrt_net_tcp_write_begin(&wait->transport.tcp, call, plan, source);
        if (status == XRT_MANAGED_OK) wait->ready = wait->transport.tcp.ready;
    }
    if (status == XRT_MANAGED_OK) {
        wait->secure = secure;
        wait->request = true;
    }
    return status;
}

XRAY_API XrtManagedStatus xrt_native_net_stream_write_begin(XrtNativeStreamWriteWait *wait,
    const XrtNativeTcpWriteCall *call, uint32_t source) {
    if (!call) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = xrt_native_net_conn_plan(call->image, call->connection_type, call->connection, &plan);
    return status == XRT_MANAGED_OK ? xrt_net_stream_write_begin(wait, call, plan, source) : status;
}

XRAY_API void xrt_native_net_stream_write_resume(XrtNativeStreamWriteWait *wait, XrtTaskResult wake) {
    XR_CHECK(wait && wait->request && wait->ready, "resume an active stream write");
    if (wait->secure) {
        XrtNativeTlsWriteRequest *request = wait->transport.tls;
        XR_CHECK(request && request->scheduler == xrt_execution_tasks(), "resume a TLS write in its execution");
        wait->ready = native_tls_write_step(request, wake);
    } else {
        xrt_native_net_tcp_write_resume(&wait->transport.tcp, wake);
        wait->ready = wait->transport.tcp.ready;
    }
}

XRAY_API void xrt_native_net_stream_write_drop(XrtNativeStreamWriteWait *wait) {
    if (!wait || !wait->request) return;
    if (wait->secure) {
        XrtNativeTlsWriteRequest *request = wait->transport.tls;
        if (request) {
            XrtManagedHeader *bytes = request->bytes;
            xrt_tls_write_task_drop(&request->task);
            xrt_managed_metadata_free(bytes->ops->billing, request, sizeof(*request));
            xrt_managed_drop(bytes);
        }
    } else xrt_native_net_tcp_write_drop(&wait->transport.tcp);
    *wait = (XrtNativeStreamWriteWait){0};
}

XRAY_API int64_t xrt_native_net_stream_write_finish(XrtNativeStreamWriteWait *wait, uint32_t source) {
    if (!wait || !wait->request || wait->ready) {
        xrt_native_net_stream_write_drop(wait);
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
        return -1;
    }
    if (!wait->secure) {
        int64_t result = xrt_native_net_tcp_write_finish(&wait->transport.tcp, source);
        *wait = (XrtNativeStreamWriteWait){0};
        return result;
    }
    XrtNativeTlsWriteRequest *request = wait->transport.tls;
    XrtTlsWriteResult result = {.cancellation=wait->cancellation};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (result.cancellation.kind != XRT_TASK_CANCELLED) {
        status = request && request->scheduler == xrt_execution_tasks() ?
            xrt_tls_write_task_finish(&request->task, &result) : XRT_MANAGED_ARGUMENT;
    }
    xrt_native_net_stream_write_drop(wait);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    else if (!xrt_native_task_result_status(result.cancellation, source)) {
        status = tls_io_status(result.outcome);
        if (status == XRT_MANAGED_ARGUMENT && result.outcome != XR_OS_TLS_INVALID)
            (void)xrt_fail_value(xrt_exec_current(), (XrtValueFailure){.status=XR_XIR_VALUE_IO,.source_id=source});
        else if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    }
    return result.count || result.outcome == XR_OS_TLS_WRITTEN ? (int64_t)result.count : -1;
}
