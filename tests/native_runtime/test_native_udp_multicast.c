/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_udp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

#ifdef XR_OS_WINDOWS
typedef int AddressLength;
typedef DWORD MulticastOption;
#else
typedef socklen_t AddressLength;
typedef unsigned char MulticastOption;
#endif

static MulticastOption option(xr_socket_t descriptor, int name) {
    MulticastOption value = 0;
    AddressLength length = (AddressLength)sizeof(value);
    CHECK(getsockopt(descriptor, IPPROTO_IP, name, (char *)&value, &length) == 0 &&
        length == (AddressLength)sizeof(value));
    return value;
}

int main(void) {
    const char group[] = "239.255.42.77";
    xr_socket_t reservation = XR_INVALID_SOCKET;
    CHECK(xr_os_udp_bind(0, "", &reservation));
    struct sockaddr_in address = {0};
    AddressLength length = (AddressLength)sizeof(address);
    CHECK(getsockname(reservation, (struct sockaddr *)&address, &length) == 0);
    CHECK(address.sin_family == AF_INET && address.sin_addr.s_addr == htonl(INADDR_ANY));
    const uint16_t port = ntohs(address.sin_port);
    CHECK(port > 0);
    xr_os_connect_close(&reservation);

    xr_socket_t reader = XR_INVALID_SOCKET, writer = XR_INVALID_SOCKET;
    CHECK(!xr_os_udp_multicast_bind("127.0.0.1", port, 1, false, &reader) && reader == XR_INVALID_SOCKET);
    CHECK(xr_os_udp_multicast_bind(group, port, 255, false, &reader));
    CHECK(option(reader, IP_MULTICAST_TTL) == 255 && option(reader, IP_MULTICAST_LOOP) == 0);
    CHECK(xr_os_udp_multicast_bind(group, port, 0, true, &writer));
    CHECK(option(writer, IP_MULTICAST_TTL) == 0 && option(writer, IP_MULTICAST_LOOP) == 1);
    xr_os_connect_close(&reader);
    CHECK(xr_os_udp_multicast_bind(group, port, 17, true, &reader));
    CHECK(option(reader, IP_MULTICAST_TTL) == 17 && option(reader, IP_MULTICAST_LOOP) == 1);

    CHECK(inet_pton(AF_INET, group, &address.sin_addr) == 1);
    const char packet[] = {0, 'u', 'd', 'p'};
    CHECK(sendto(writer, packet, (int)sizeof(packet), 0, (const struct sockaddr *)&address,
        (AddressLength)sizeof(address)) == (int)sizeof(packet));
    char received[sizeof(packet)] = {0};
    CHECK(xr_recv_timeout(reader, received, sizeof(received), 1500) == (ssize_t)sizeof(received));
    CHECK(memcmp(received, packet, sizeof(received)) == 0);
    xr_os_connect_close(&writer);
    xr_os_connect_close(&reader);
    CHECK(writer == XR_INVALID_SOCKET && reader == XR_INVALID_SOCKET);
    CHECK(xr_os_udp_bind(port, "", &reservation));
    xr_os_connect_close(&reservation);
    puts("real IPv4 multicast membership, TTL, loopback, and release");
    return 0;
}
