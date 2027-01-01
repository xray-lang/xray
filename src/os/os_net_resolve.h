/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_OS_NET_RESOLVE_H
#define XRAY_OS_NET_RESOLVE_H

#include "base/xdefs.h"
#include <stddef.h>

enum { XR_OS_RESOLVE_FAMILY_LIMIT = 8, XR_OS_RESOLVE_MAX = 2 * XR_OS_RESOLVE_FAMILY_LIMIT,
    XR_OS_RESOLVE_ADDRESS_TEXT = 65, /* Enough for Winsock's INET6_ADDRSTRLEN. */
    XR_OS_RESOLVE_NAME = 1025 }; /* NI_MAXHOST. A name that does not fit with its terminator has no address. */

typedef struct XrOsResolveRows {
    char text[XR_OS_RESOLVE_MAX][XR_OS_RESOLVE_ADDRESS_TEXT];
    size_t count;
} XrOsResolveRows;

typedef enum XrOsResolveStatus {
    XR_OS_RESOLVE_DONE,
    XR_OS_RESOLVE_HOSTNAME,
    XR_OS_RESOLVE_MEMORY
} XrOsResolveStatus;

/* Input has a validated terminating NUL. Literals perform no name lookup. */
XR_FUNC XrOsResolveStatus xr_os_resolve_literal(const char *, XrOsResolveRows *);
/* Only a DNS worker calls this blocking operation. Ordinary resolution errors
 * return an empty result. Addresses retain provider order, up to eight of each
 * family. The caller owns both input and result storage. */
XR_FUNC XrOsResolveStatus xr_os_resolve_hostname(const char *, XrOsResolveRows *);

#endif
