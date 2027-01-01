/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_udp.h"
#include "receive_within.h"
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

#ifdef XR_OS_MACOS
/* macOS asks its user before a program may send to the local network, and an
 * unattended host may have no route for a group. The loopback interface needs
 * neither. Leaving the default interface proves that the bind had joined it. */
static void move_to_loopback(xr_socket_t descriptor, const char *group) {
    struct ip_mreq membership = {0};
    CHECK(inet_pton(AF_INET, group, &membership.imr_multiaddr) == 1);
    CHECK(setsockopt(descriptor, IPPROTO_IP, IP_DROP_MEMBERSHIP, &membership, sizeof(membership)) == 0);
    CHECK(setsockopt(descriptor, IPPROTO_IP, IP_DROP_MEMBERSHIP, &membership, sizeof(membership)) != 0);
    membership.imr_interface.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(setsockopt(descriptor, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership)) == 0);
    CHECK(setsockopt(descriptor, IPPROTO_IP, IP_MULTICAST_IF, &membership.imr_interface,
        sizeof(membership.imr_interface)) == 0);
}
#endif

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
    CHECK(receive_within(reader, received, sizeof(received), 1500) == (ssize_t)sizeof(packet));
    CHECK(memcmp(received, packet, sizeof(packet)) == 0);
    CHECK(receive_within(reader, received, sizeof(received), 1500) == 0);
    xr_os_connect_close(&writer);
    xr_os_connect_close(&reader);
    return true;
}

static void wait_readable(xr_socket_t descriptor) {
    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(descriptor, &read_fds);
    struct timeval timeout = {.tv_sec=1,.tv_usec=500000};
#ifdef XR_OS_WINDOWS
    CHECK(select(0, &read_fds, NULL, NULL, &timeout) == 1);
#else
    CHECK(select(descriptor + 1, &read_fds, NULL, NULL, &timeout) == 1);
#endif
}

static void receive_one_datagram(const char *literal) {
    xr_socket_t receiver = XR_INVALID_SOCKET, sender = XR_INVALID_SOCKET;
    CHECK(xr_os_udp_bind(0, literal, &receiver));
    CHECK(xr_os_udp_bind(0, literal, &sender));
    struct sockaddr_storage destination = {0}, source = {0};
    AddressLength destination_length = (AddressLength)sizeof(destination);
    AddressLength source_length = (AddressLength)sizeof(source);
    CHECK(getsockname(receiver, (struct sockaddr *)&destination, &destination_length) == 0);
    CHECK(getsockname(sender, (struct sockaddr *)&source, &source_length) == 0);
    CHECK(source.ss_family == destination.ss_family && (source.ss_family == AF_INET || source.ss_family == AF_INET6));
    const uint16_t source_port = ntohs(source.ss_family == AF_INET ? ((struct sockaddr_in *)&source)->sin_port :
        ((struct sockaddr_in6 *)&source)->sin6_port);
    CHECK(source_port != 0);

    XrOsUdpPeer peer = {.host="unchanged",.port=42};
    int error = 0;
    uint8_t contents[] = {0, 0, 0, UINT8_MAX};
    CHECK(xr_os_udp_receive(receiver, contents, sizeof(contents) - 1, &peer, &error) == -1);
    CHECK(xr_socket_err_is_again(error) && strcmp(peer.host, "unchanged") == 0 && peer.port == 42);

    const char packet[] = {'a', 0, 'c', 'd', 'e'};
    CHECK(sendto(sender, packet, (int)sizeof(packet), 0, (const struct sockaddr *)&destination,
        destination_length) == (int)sizeof(packet));
    wait_readable(receiver);
    CHECK(xr_os_udp_receive(receiver, contents, sizeof(contents) - 1, &peer, &error) == 3);
    CHECK(error == 0 && memcmp(contents, packet, 3) == 0 && contents[3] == UINT8_MAX);
    CHECK(strcmp(peer.host, literal) == 0 && peer.port == source_port);

    const char short_packet[] = {0, 'z'};
    CHECK(sendto(sender, short_packet, (int)sizeof(short_packet), 0, (const struct sockaddr *)&destination,
        destination_length) == (int)sizeof(short_packet));
    wait_readable(receiver);
    CHECK(xr_os_udp_receive(receiver, contents, sizeof(contents), &peer, &error) == 2);
    CHECK(error == 0 && memcmp(contents, short_packet, 2) == 0 && contents[2] == 'c');

    CHECK(sendto(sender, "", 0, 0, (const struct sockaddr *)&destination,
        destination_length) == 0);
    wait_readable(receiver);
    peer = (XrOsUdpPeer){.host="before empty",.port=42};
    CHECK(xr_os_udp_receive(receiver, contents, sizeof(contents), &peer, &error) == 0);
    CHECK(error == 0 && strcmp(peer.host, literal) == 0 && peer.port == source_port);
    CHECK(xr_os_udp_receive(receiver, contents, sizeof(contents), &peer, &error) == -1);
    CHECK(xr_socket_err_is_again(error) && strcmp(peer.host, literal) == 0 &&
        peer.port == source_port);
    xr_os_connect_close(&receiver);
    CHECK(xr_os_udp_receive(receiver, contents, sizeof(contents), &peer, &error) == -1);
    CHECK(error == XR_EBADF && strcmp(peer.host, literal) == 0 && peer.port == source_port);
    xr_os_connect_close(&sender);
}

int main(void) {
    XrOsUdpDestination destination = {0};
    CHECK(xr_os_udp_destination("::1", 0, &destination) && destination.address.ss_family == AF_INET6);
    CHECK(!xr_os_udp_destination("localhost", 0, &destination) && destination.address.ss_family == AF_INET6);
    CHECK(!xr_os_udp_destination("", 0, &destination));
    CHECK(send_loopback("127.0.0.1"));
    receive_one_datagram("127.0.0.1");
    if (send_loopback("::1")) {
        receive_one_datagram("::1");
        puts("real IPv6 UDP binary and empty packets with numeric sender");
    }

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

#ifdef XR_OS_MACOS
    move_to_loopback(reader, group);
    move_to_loopback(writer, group);
#endif
    CHECK(xr_os_udp_destination(group, port, &destination));
    const uint8_t packet[] = {0, 'u', 'd', 'p'};
    int error = 0;
    const ssize_t sent = xr_os_udp_send(writer, &destination, packet, sizeof(packet), &error);
    if (sent != (ssize_t)sizeof(packet) || error) fprintf(stderr, "multicast send: error %d\n", error);
    CHECK(sent == (ssize_t)sizeof(packet) && error == 0);
    char received[sizeof(packet)] = {0};
    CHECK(receive_within(reader, received, sizeof(received), 1500) == (ssize_t)sizeof(received));
    CHECK(memcmp(received, packet, sizeof(received)) == 0);
    xr_os_connect_close(&writer);
    xr_os_connect_close(&reader);
    CHECK(writer == XR_INVALID_SOCKET && reader == XR_INVALID_SOCKET);
    CHECK(xr_os_udp_bind(port, "", &reservation));
    xr_os_connect_close(&reservation);
    puts("real IPv4 multicast membership, TTL, loopback, and release");
    return 0;
}
