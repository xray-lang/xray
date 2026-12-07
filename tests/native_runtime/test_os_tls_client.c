/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_connect.h"
#include "os/os_net_tls.h"
#include "os/os_time.h"
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

static void extension(X509 *certificate, int id, const char *value) {
    X509_EXTENSION *ext = X509V3_EXT_conf_nid(NULL, NULL, id, value);
    CHECK(ext && X509_add_ext(certificate, ext, -1) == 1);
    X509_EXTENSION_free(ext);
}

static X509 *certificate(EVP_PKEY *key, long serial, const char *name, X509 *issuer) {
    X509 *cert = X509_new();
    CHECK(cert && X509_set_version(cert, 2) == 1);
    CHECK(ASN1_INTEGER_set(X509_get_serialNumber(cert), serial) == 1);
    CHECK(X509_gmtime_adj(X509_getm_notBefore(cert), -600));
    CHECK(X509_gmtime_adj(X509_getm_notAfter(cert), 86400));
    CHECK(X509_set_pubkey(cert, key) == 1);
    X509_NAME *subject = X509_NAME_new();
    CHECK(subject && X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC,
        (const unsigned char *)name, -1, -1, 0) == 1);
    CHECK(X509_set_subject_name(cert, subject) == 1);
    CHECK(X509_set_issuer_name(cert, issuer ? X509_get_subject_name(issuer) : subject) == 1);
    X509_NAME_free(subject);
    extension(cert, NID_basic_constraints, issuer ? "critical,CA:FALSE" : "critical,CA:TRUE,pathlen:0");
    if (issuer) {
        extension(cert, NID_key_usage, "critical,digitalSignature");
        extension(cert, NID_ext_key_usage, "serverAuth");
    } else {
        extension(cert, NID_key_usage, "critical,keyCertSign,cRLSign");
    }
    return cert;
}

static void write_certificate(const char *name, X509 *certificate, EVP_PKEY *signer) {
    CHECK(X509_sign(certificate, signer, EVP_sha256()) > 0);
    FILE *file = fopen(name, "wb");
    CHECK(file && PEM_write_X509(file, certificate) == 1 && fclose(file) == 0);
}

static void make_identity(void) {
    EVP_PKEY *ca_key = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "prime256v1");
    EVP_PKEY *other_key = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "prime256v1");
    EVP_PKEY *server_key = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "prime256v1");
    CHECK(ca_key && other_key && server_key);
    X509 *ca = certificate(ca_key, 1, "Xray ephemeral root", NULL);
    X509 *other = certificate(other_key, 2, "Xray unrelated root", NULL);
    X509 *server = certificate(server_key, 3, "tls.xray.test", ca);
    X509 *common_name = certificate(server_key, 4, "tls.xray.test", ca);
    extension(server, NID_subject_alt_name, "DNS:tls.xray.test,IP:127.0.0.1,IP:::1");
    write_certificate("ca.pem", ca, ca_key);
    write_certificate("other.pem", other, other_key);
    write_certificate("server.pem", server, ca_key);
    write_certificate("common-name.pem", common_name, ca_key);
    FILE *file = fopen("key.pem", "wb");
    CHECK(file && PEM_write_PrivateKey(file, server_key, NULL, NULL, 0, NULL, NULL) == 1 && fclose(file) == 0);
    X509_free(common_name);
    X509_free(server);
    X509_free(other);
    X509_free(ca);
    EVP_PKEY_free(server_key);
    EVP_PKEY_free(other_key);
    EVP_PKEY_free(ca_key);
}

static xr_socket_t connect_loopback(uint16_t port, bool ipv6) {
    CHECK(xr_winsock_init() == 0);
    xr_socket_t client = socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(client != XR_INVALID_SOCKET);
    struct sockaddr_in address4 = {.sin_family=AF_INET,.sin_port=htons(port)};
    struct sockaddr_in6 address6 = {.sin6_family=AF_INET6,.sin6_port=htons(port)};
    CHECK(inet_pton(AF_INET, "127.0.0.1", &address4.sin_addr) == 1);
    CHECK(inet_pton(AF_INET6, "::1", &address6.sin6_addr) == 1);
    const struct sockaddr *address = ipv6 ? (const struct sockaddr *)&address6 :
        (const struct sockaddr *)&address4;
#ifdef XR_OS_WINDOWS
    const int size = ipv6 ? (int)sizeof(address6) : (int)sizeof(address4);
#else
    const socklen_t size = ipv6 ? sizeof(address6) : sizeof(address4);
#endif
    CHECK(connect(client, address, size) == 0);
    return client;
}

static XrOsTlsStatus drive(XrOsTlsClient *client, uint64_t deadline_ms) {
    for (;;) {
        XrOsTlsStatus outcome = xr_os_tls_client_step(client);
        if (outcome != XR_OS_TLS_WANT_READ && outcome != XR_OS_TLS_WANT_WRITE) return outcome;
        const uint64_t now = xr_time_monotonic_ms();
        if (now >= deadline_ms) continue;
        const int delay = (int)(deadline_ms - now);
#ifdef XR_OS_WINDOWS
        WSAPOLLFD fd = {.fd=xr_os_tls_client_socket(client),
            .events=(SHORT)(outcome == XR_OS_TLS_WANT_READ ? POLLRDNORM : POLLWRNORM)};
        CHECK(WSAPoll(&fd, 1, delay) >= 0);
#else
        struct pollfd fd = {.fd=xr_os_tls_client_socket(client),
            .events=(short)(outcome == XR_OS_TLS_WANT_READ ? POLLIN : POLLOUT)};
        CHECK(xr_os_connect_poll(&fd, 1, delay) >= 0);
#endif
    }
}

static void run_client(uint16_t port, const char *host, const char *ca, int wait_ms, bool malformed_alpn, bool ipv6) {
    xr_socket_t socket = connect_loopback(port, ipv6);
    const xr_socket_t original = socket;
    const uint64_t deadline = xr_time_monotonic_ms() + (uint64_t)wait_ms;
    static const uint8_t alpn[] = {2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
    XrOsTlsClient *client = NULL;
    const XrOsTlsClientOptions options = {
        .hostname=host,.hostname_length=strlen(host),.alpn=alpn,
        .alpn_length=sizeof(alpn) - (malformed_alpn ? 1u : 0u),.ca_file=ca,.deadline_ms=deadline
    };
    XrOsTlsStatus outcome = xr_os_tls_client_prepare(&socket, options, &client);
    if (outcome == XR_OS_TLS_PREPARED) {
        CHECK(socket == XR_INVALID_SOCKET && xr_os_tls_client_socket(client) == original);
        const uint8_t *negotiated = NULL;
        size_t length = 0;
        CHECK(!xr_os_tls_client_alpn(client, &negotiated, &length));
        outcome = drive(client, deadline);
        CHECK(xr_os_tls_client_step(client) == outcome);
        if (outcome == XR_OS_TLS_CONNECTED) {
            CHECK(xr_os_tls_client_alpn(client, &negotiated, &length));
            if (length) {
                CHECK(length == 2 && !memcmp(negotiated, "h2", 2));
                puts("connected h2");
            } else {
                puts("connected without ALPN");
            }
        } else {
            CHECK(!xr_os_tls_client_alpn(client, &negotiated, &length));
            CHECK(xr_os_tls_client_socket(client) == XR_INVALID_SOCKET);
        }
        if (outcome == XR_OS_TLS_TIMEOUT) CHECK(xr_time_monotonic_ms() >= deadline);
    } else {
        CHECK(!client && socket == original);
    }
    if (outcome == XR_OS_TLS_VERIFY) puts("verification failed");
    else if (outcome == XR_OS_TLS_TIMEOUT) puts("deadline expired");
    else if (outcome == XR_OS_TLS_INVALID) puts("invalid configuration");
    else if (outcome == XR_OS_TLS_CONFIG) puts("trust configuration failed");
    else CHECK(outcome == XR_OS_TLS_CONNECTED);
    xr_os_tls_client_drop(&client);
    xr_os_tls_client_drop(&client);
    xr_os_connect_close(&socket);
    CHECK(!client && socket == XR_INVALID_SOCKET);
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--make-identity")) {
        make_identity();
        return 0;
    }
    CHECK(argc == 7);
    const int port = atoi(argv[1]), wait_ms = atoi(argv[4]);
    CHECK(port > 0 && port <= UINT16_MAX && wait_ms > 0 && wait_ms < 10000);
    const char *ca = !strcmp(argv[3], "-") ? NULL : argv[3];
    run_client((uint16_t)port, argv[2], ca, wait_ms, atoi(argv[5]) != 0, atoi(argv[6]) != 0);
    return 0;
}
