/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XNATIVE_TLS_CONTEXT_STORAGE_H
#define XNATIVE_TLS_CONTEXT_STORAGE_H

#include "xnative_value_plan.h"

/* Value images own the physical schema. Only a configured TLS provider
 * installs a policy and its matching retirement function. */
typedef enum TlsContextRole { TLS_CLIENT_CONTEXT, TLS_SERVER_CONTEXT } TlsContextRole;

typedef struct XrtTlsContext {
    XrtManagedHeader header;
    TlsContextRole role;
    union {
        struct XrOsTlsClientContext *client;
        struct XrOsTlsServerContext *server;
    } policy;
    void (*retire)(struct XrtTlsContext *);
} XrtTlsContext;

XR_FUNC bool xrt_tls_context_ops_match(const XrtManagedOps *, const XrtValuePlan *);

#endif
