/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_net_plain.c - TLS calls of the net library in a product without TLS
 *
 * KEY CONCEPT:
 *   xnative_net_tls.c implements the same calls for a product with TLS. The
 *   library asks whether there is TLS before it uses any of them.
 */
#include "xnative_connect.h"
#include "xray_native_entries.h"

XRAY_API bool xrt_net_has_tls(uint32_t source) {
    (void)source;
    return false;
}

XRAY_API XrtManagedHeader *xrt_net_tls_client_context(XrtBoundClass made, const XrtStringBacking *ca_file,
    const XrtStringBacking *cert_file, const XrtStringBacking *key_file,
    const XrtManagedHeader *alpn, uint32_t source) {
    (void)made, (void)ca_file, (void)cert_file, (void)key_file, (void)alpn, (void)source;
    return NULL;
}

XRAY_API XrtManagedHeader *xrt_net_tls_server_context(XrtBoundClass made, const XrtStringBacking *cert_file,
    const XrtStringBacking *key_file, const XrtStringBacking *ca_file, bool require_client_certificate,
    const XrtManagedHeader *alpn, uint32_t source) {
    (void)made, (void)cert_file, (void)key_file, (void)ca_file, (void)require_client_certificate, (void)alpn, (void)source;
    return NULL;
}

XRAY_API int64_t xrt_net_tls_connect(XrtNativeWait *wait, const XrtManagedHeader *connection,
    const XrtStringBacking *hostname, int64_t deadline_ms, const XrtManagedHeader *alpn, uint32_t source) {
    (void)wait, (void)connection, (void)hostname, (void)deadline_ms, (void)alpn, (void)source;
    return XR_NETERR_TLS;
}

XRAY_API int64_t xrt_net_tls_connect_with(XrtNativeWait *wait, const XrtManagedHeader *context,
    const XrtManagedHeader *connection, const XrtStringBacking *hostname, int64_t deadline_ms, uint32_t source) {
    (void)wait, (void)context, (void)connection, (void)hostname, (void)deadline_ms, (void)source;
    return XR_NETERR_TLS;
}

XRAY_API int64_t xrt_net_tls_accept(XrtNativeWait *wait, const XrtManagedHeader *context,
    const XrtManagedHeader *connection, int64_t deadline_ms, uint32_t source) {
    (void)wait, (void)context, (void)connection, (void)deadline_ms, (void)source;
    return XR_NETERR_TLS;
}
