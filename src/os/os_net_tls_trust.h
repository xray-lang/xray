/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * os_net_tls_trust.h - The certificate authorities that the system trusts
 *
 * KEY CONCEPT:
 *   macOS and Windows decide about a whole chain themselves, since their
 *   policies say more than a list of roots. Linux keeps a list of roots in a
 *   file, at a place that differs between distributions.
 */
#ifndef XRAY_OS_NET_TLS_TRUST_H
#define XRAY_OS_NET_TLS_TRUST_H

#include "base/xdefs.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(XR_OS_MACOS) || defined(XR_OS_WINDOWS)
typedef struct XrOsTlsEncodedCert {
    const uint8_t *der;
    size_t length;
} XrOsTlsEncodedCert;

typedef enum XrOsTlsPeerRole { XR_OS_TLS_PEER_SERVER, XR_OS_TLS_PEER_CLIENT } XrOsTlsPeerRole;

/* Whether the system trusts the chain, leaf first, for this role. The host is
 * NULL for a client and for a server known by its address. The caller compares
 * the identity of the leaf, whatever the system compared. */
XR_FUNC bool xr_os_tls_system_accepts(const XrOsTlsEncodedCert *chain, size_t count, XrOsTlsPeerRole, const char *host);
#else
/* The file with the roots, or NULL when none of the known places has one. */
XR_FUNC const char *xr_os_tls_system_bundle(void);
#endif

#endif // XRAY_OS_NET_TLS_TRUST_H
