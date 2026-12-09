/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_udp.h"
#include <limits.h>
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

static bool send_loopback(const char *literal) {
    xr_socket_t reader = XR_INVALID_SOCKET, writer = XR_INVALID_SOCKET;
    if (!xr_os_udp_bind(0, literal, &reader)) return false;
    CHECK(xr_os_udp_bind(0, literal, &writer));
    struct sockaddr_storage bound = {0};
    AddressLength length = (AddressLength)sizeof(bound);
    CHECK(getsockname(reader, (struct sockaddr *)&bound, &length) == 0);
    CHECK(bound.ss_family == AF_INET || bound.ss_family == AF_INET6);
    const uint16_t port = ntohs(bound.ss_family == AF_INET ? ((struct sockaddr_in *)&bound)->sin_port :
        ((struct sockaddr_in6 *)&bound)->sin6_port);
    CHECK(port != 0);

    XrOsUdpDestination destination;
    CHECK(xr_os_udp_destination(literal, port, &destination));
    const uint8_t packet[] = {0, 128, 255, 10};
    int error = 0;
    CHECK(xr_os_udp_send(writer, &destination, packet, (size_t)INT_MAX + 1, &error) == -1 && error != 0);
    CHECK(xr_os_udp_send(XR_INVALID_SOCKET, &destination, packet, sizeof(packet), &error) == -1 && error == XR_EBADF);
    CHECK(xr_os_udp_send(writer, &destination, packet, sizeof(packet), &error) == (ssize_t)sizeof(packet) && error == 0);
    CHECK(xr_os_udp_send(writer, &destination, NULL, 0, &error) == 0 && error == 0);

    uint8_t received[16];
    CHECK(xr_recv_timeout(reader, received, sizeof(received), 1500) == (ssize_t)sizeof(packet));
    CHECK(memcmp(received, packet, sizeof(packet)) == 0);
    CHECK(xr_recv_timeout(reader, received, sizeof(received), 1500) == 0);
    xr_os_connect_close(&writer);
    xr_os_connect_close(&reader);
    return true;
}

int main(void) {
    XrOsUdpDestination destination = {0};
    CHECK(xr_os_udp_destination("::1", 0, &destination) && destination.address.ss_family == AF_INET6);
    CHECK(!xr_os_udp_destination("localhost", 0, &destination) && destination.address.ss_family == AF_INET6);
    CHECK(!xr_os_udp_destination("", 0, &destination));
    CHECK(send_loopback("127.0.0.1"));
    if (send_loopback("::1")) puts("real IPv6 UDP binary and empty packets");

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

    CHECK(xr_os_udp_destination(group, port, &destination));
    const uint8_t packet[] = {0, 'u', 'd', 'p'};
    int error = 0;
    CHECK(xr_os_udp_send(writer, &destination, packet, sizeof(packet), &error) == (ssize_t)sizeof(packet) && error == 0);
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
