/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "os_net.h"
#include "os_net_resolve.h"
#include <errno.h>
#include <string.h>

_Static_assert(XR_OS_RESOLVE_ADDRESS_TEXT >= INET6_ADDRSTRLEN, "IPv6 formatting fits each result row");

static void append_address(XrOsResolveRows *output, int family, const void *address) {
    if (inet_ntop(family, address, output->text[output->count], sizeof(output->text[0])))
        ++output->count;
}

XR_FUNC XrOsResolveStatus xr_os_resolve_literal(const char *host, XrOsResolveRows *output) {
    /* InetPton and InetNtop need no Winsock session for address conversion. */
    *output = (XrOsResolveRows){0};
    if (!*host) return XR_OS_RESOLVE_DONE;
    struct in_addr v4;
    if (inet_pton(AF_INET, host, &v4) == 1) {
        append_address(output, AF_INET, &v4);
        return XR_OS_RESOLVE_DONE;
    }
    struct in6_addr v6;
    if (inet_pton(AF_INET6, host, &v6) == 1) {
        append_address(output, AF_INET6, &v6);
        return XR_OS_RESOLVE_DONE;
    }
    return XR_OS_RESOLVE_HOSTNAME;
}

static void collect_addresses(const struct addrinfo *source, XrOsResolveRows *output) {
    size_t count4 = 0, count6 = 0;
    for (const struct addrinfo *entry = source; entry; entry = entry->ai_next) {
        if (!entry->ai_addr) continue;
        if (entry->ai_family == AF_INET6 && entry->ai_addrlen >= sizeof(struct sockaddr_in6) &&
            count6 < XR_OS_RESOLVE_FAMILY_LIMIT) {
            struct sockaddr_in6 address;
            memcpy(&address, entry->ai_addr, sizeof(address));
            append_address(output, AF_INET6, &address.sin6_addr);
            ++count6;
        } else if (entry->ai_family == AF_INET && entry->ai_addrlen >= sizeof(struct sockaddr_in) &&
                   count4 < XR_OS_RESOLVE_FAMILY_LIMIT) {
            struct sockaddr_in address;
            memcpy(&address, entry->ai_addr, sizeof(address));
            append_address(output, AF_INET, &address.sin_addr);
            ++count4;
        }
        if (count4 == XR_OS_RESOLVE_FAMILY_LIMIT && count6 == XR_OS_RESOLVE_FAMILY_LIMIT) break;
    }
}

XR_FUNC XrOsResolveStatus xr_os_resolve_hostname(const char *host, XrOsResolveRows *output) {
    *output = (XrOsResolveRows){0};
    if (xr_winsock_init() != 0) return XR_OS_RESOLVE_DONE;
    const struct addrinfo hints = {.ai_family=AF_UNSPEC, .ai_socktype=SOCK_STREAM};
    struct addrinfo *addresses = NULL;
    int status = getaddrinfo(host, NULL, &hints, &addresses);
    bool out_of_memory = status == EAI_MEMORY;
#ifndef XR_OS_WINDOWS
    out_of_memory |= status == EAI_SYSTEM && errno == ENOMEM;
#endif
    if (!status && addresses) {
        collect_addresses(addresses, output);
        freeaddrinfo(addresses);
    }
    xr_winsock_cleanup();
    return out_of_memory ? XR_OS_RESOLVE_MEMORY : XR_OS_RESOLVE_DONE;
}
