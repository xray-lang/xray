/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NET_ERROR_H
#define XRAY_NET_ERROR_H

/*
 * Portable network error codes. The numbering is a stable script-facing
 * contract: net.__connLastCode / __listenerLastCode return these values verbatim and the NetError
 * classification table in stdlib/net/net.xr maps them to enum variants,
 * so renumbering is a breaking semantic change, not a refactor.
 */
typedef enum {
    XR_NETERR_NONE = 0,
    XR_NETERR_TIMEOUT = 1,
    XR_NETERR_CLOSED = 2,
    XR_NETERR_RESET = 3,
    XR_NETERR_REFUSED = 4,
    XR_NETERR_DNS = 5,
    XR_NETERR_TLS = 6,
    XR_NETERR_IO = 7,
    XR_NETERR_INVALID = 8,
    XR_NETERR_CANCELLED = 9,
} XrNetErrorKind;

#endif
