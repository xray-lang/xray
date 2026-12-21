/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "base/xmalloc.h"
#include "os/os_net_connect.h"
#include "os/os_net_readiness.h"
#include "os/os_net_tls.h"
#include "os/os_time.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_host_nullable.h"
#include "runtime/native/xnative_net_listener.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_task_record.h"
#include "runtime/native/xnative_tls_client.h"
#include "runtime/native/xnative_tls_native.h"
#include "runtime/native/xnative_tls_task.h"
#include "runtime/native/xnative_values.h"
#include "shared/xnative_declaration.h"
#include "xray_native_values.h"
#include "slot_support.h"
#include "proven_rejection.h"
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

static void extension(X509 *certificate, int id, const char *value) {
    X509_EXTENSION *ext = X509V3_EXT_conf_nid(NULL, NULL, id, value);
    CHECK(ext && X509_add_ext(certificate, ext, -1) == 1);
    X509_EXTENSION_free(ext);
}

static void key_identifier(X509 *certificate, X509 *issuer) {
    X509V3_CTX context;
    X509V3_set_ctx(&context, issuer ? issuer : certificate, certificate, NULL, NULL, 0);
    X509_EXTENSION *ext = issuer ? X509V3_EXT_conf_nid(NULL, &context, NID_authority_key_identifier, "keyid:always") :
        X509V3_EXT_conf_nid(NULL, &context, NID_subject_key_identifier, "hash");
    CHECK(ext && X509_add_ext(certificate, ext, -1) == 1);
    X509_EXTENSION_free(ext);
}

static X509 *certificate(EVP_PKEY *key, long serial, const char *name, X509 *issuer, const char *purpose) {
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
        extension(cert, NID_ext_key_usage, purpose);
    } else {
        extension(cert, NID_key_usage, "critical,keyCertSign,cRLSign");
    }
    key_identifier(cert, issuer);
    return cert;
}

static void write_certificate(const char *name, X509 *certificate, EVP_PKEY *signer) {
    CHECK(X509_sign(certificate, signer, EVP_sha256()) > 0);
    BIO *file = BIO_new_file(name, "wb");
    CHECK(file && PEM_write_bio_X509(file, certificate) == 1 && BIO_free(file) == 1);
}

static void write_key(const char *name, EVP_PKEY *key) {
    BIO *file = BIO_new_file(name, "wb");
    CHECK(file && PEM_write_bio_PrivateKey(file, key, NULL, NULL, 0, NULL, NULL) == 1 && BIO_free(file) == 1);
}

static void make_identity(void) {
    EVP_PKEY *ca_key = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "prime256v1");
    EVP_PKEY *other_key = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "prime256v1");
    EVP_PKEY *server_key = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "prime256v1");
    EVP_PKEY *client_key = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "prime256v1");
    CHECK(ca_key && other_key && server_key && client_key);
    X509 *ca = certificate(ca_key, 1, "Xray ephemeral root", NULL, NULL);
    X509 *other = certificate(other_key, 2, "Xray unrelated root", NULL, NULL);
    X509 *server = certificate(server_key, 3, "tls.xray.test", ca, "serverAuth");
    X509 *common_name = certificate(server_key, 4, "tls.xray.test", ca, "serverAuth");
    X509 *client = certificate(client_key, 5, "Xray TLS test client", ca, "clientAuth");
    X509 *untrusted = certificate(client_key, 6, "Xray untrusted TLS client", other, "clientAuth");
    extension(server, NID_subject_alt_name, "DNS:tls.xray.test,IP:127.0.0.1,IP:::1");
    write_certificate("ca.pem", ca, ca_key);
    write_certificate("other.pem", other, other_key);
    write_certificate("server.pem", server, ca_key);
    write_certificate("common-name.pem", common_name, ca_key);
    write_certificate("client.pem", client, ca_key);
    write_certificate("untrusted-client.pem", untrusted, other_key);
    write_key("key.pem", server_key);
    write_key("client-key.pem", client_key);
    X509_free(untrusted);
    X509_free(client);
    X509_free(common_name);
    X509_free(server);
    X509_free(other);
    X509_free(ca);
    EVP_PKEY_free(client_key);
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

static bool waiting(XrOsTlsStatus status) {
    return status == XR_OS_TLS_WANT_READ || status == XR_OS_TLS_WANT_WRITE;
}

static void wait_ready(xr_socket_t socket, XrOsTlsStatus outcome, uint64_t deadline_ms) {
    const uint64_t now = xr_time_monotonic_ms();
    if (now >= deadline_ms) return;
    const int delay = (int)(deadline_ms - now);
    XrOsNetPollFd fd = {.fd=socket,
        .events=outcome == XR_OS_TLS_WANT_READ ? XR_OS_NET_POLL_READ : XR_OS_NET_POLL_WRITE};
    CHECK(xr_os_net_poll(&fd, 1, delay) >= 0);
}

static XrOsTlsStatus drive(XrOsTlsClient *client, uint64_t deadline_ms) {
    for (;;) {
        XrOsTlsStatus outcome = xr_os_tls_client_step(client);
        if (!waiting(outcome)) return outcome;
        wait_ready(xr_os_tls_client_socket(client), outcome, deadline_ms);
    }
}

typedef struct StorageProbe {
    size_t live;
    size_t allocations;
    XrOsIoStatus refuse;
} StorageProbe;

static XrOsIoStatus record_allocate(void *context, size_t size, void **output) {
    StorageProbe *probe = context;
    if (probe->refuse != XR_OS_IO_OK) return probe->refuse;
    *output = xr_malloc(size);
    if (!*output) return XR_OS_IO_OUT_OF_MEMORY;
    ++probe->allocations;
    ++probe->live;
    return XR_OS_IO_OK;
}

static void record_free(void *context, void *allocation) {
    StorageProbe *probe = context;
    CHECK(probe->live);
    --probe->live;
    xr_free(allocation);
}

static uint64_t operation_deadline(void) { return xr_time_monotonic_ms() + 5000; }

static void run_server(uint16_t port, bool require_client) {
    uint8_t alpn[] = {8, 'h', 't', 't', 'p', '/', '1', '.', '1', 2, 'h', '2'};
    XrOsTlsServerContextOptions options = {
        .cert_file="server.pem", .key_file="key.pem", .ca_file="ca.pem",
        .alpn=alpn, .alpn_length=sizeof(alpn), .require_client_certificate=require_client
    };
    XrOsTlsServerContext *context = NULL;
    XrOsTlsServerContextOptions bad = options;
    bad.key_file = "client-key.pem";
    CHECK(xr_os_tls_server_context_new(bad, &context) == XR_OS_TLS_CONFIG && !context);
    bad = options;
    --bad.alpn_length;
    CHECK(xr_os_tls_server_context_new(bad, &context) == XR_OS_TLS_INVALID && !context);
    CHECK(xr_os_tls_server_context_new(options, &context) == XR_OS_TLS_PREPARED);
    memset(alpn, 0, sizeof(alpn));

    xr_socket_t socket = connect_loopback(port, false);
    const xr_socket_t original = socket;
    XrOsTlsClient *session = NULL;
    CHECK(xr_os_tls_server_prepare(&socket, context, xr_time_monotonic_ms(), &session) == XR_OS_TLS_TIMEOUT);
    CHECK(socket == original && !session);
    const uint64_t deadline = operation_deadline();
    CHECK(xr_os_tls_server_prepare(&socket, context, deadline, &session) == XR_OS_TLS_PREPARED);
    xr_os_tls_server_context_drop(&context);
    CHECK(!context && socket == XR_INVALID_SOCKET && xr_os_tls_client_socket(session) == original);
    const uint8_t *record = NULL;
    size_t length = 0;
    CHECK(!xr_os_tls_client_alpn(session, &record, &length));
    XrOsTlsStatus status = drive(session, deadline);
    if (status == XR_OS_TLS_VERIFY || status == XR_OS_TLS_PROTOCOL) {
        CHECK(xr_os_tls_client_socket(session) == XR_INVALID_SOCKET &&
            !xr_os_tls_client_alpn(session, &record, &length));
        if (status == XR_OS_TLS_VERIFY) {
            CHECK(require_client);
            puts("client verification failed");
        } else puts("handshake protocol rejected");
    } else {
        CHECK(status == XR_OS_TLS_CONNECTED && xr_os_tls_client_alpn(session, &record, &length));
        if (length) {
            CHECK(length == 8 && !memcmp(record, "http/1.1", length));
            puts("accepted http/1.1");
        } else puts("accepted without ALPN");
        StorageProbe probe = {0};
        const XrOsIoPolicy storage = {&probe, record_allocate, record_free};
        const uint8_t message[] = {0, 0x80, 0xff}, reply[] = {0xff, 1, 0, 0x80};
        uint64_t record_deadline = operation_deadline();
        CHECK(xr_os_tls_client_read_begin(session, &storage, 8, record_deadline) == XR_OS_TLS_PREPARED);
        CHECK(drive(session, record_deadline) == XR_OS_TLS_READ);
        CHECK(xr_os_tls_client_record(session, &record, &length) && length == sizeof(message) &&
            !memcmp(record, message, length));
        record_deadline = operation_deadline();
        CHECK(xr_os_tls_client_write_begin(session, &storage, reply, sizeof(reply),
            record_deadline) == XR_OS_TLS_PREPARED);
        CHECK(drive(session, record_deadline) == XR_OS_TLS_WRITTEN);
        CHECK(xr_os_tls_client_record(session, &record, &length) && !record && length == sizeof(reply));
        record_deadline = operation_deadline();
        CHECK(xr_os_tls_client_shutdown_begin(session, record_deadline) == XR_OS_TLS_PREPARED);
        CHECK(drive(session, record_deadline) == XR_OS_TLS_CLOSED && !probe.live &&
            xr_os_tls_client_socket(session) == XR_INVALID_SOCKET);
        puts("server close alerts exchanged");
    }
    xr_os_tls_client_drop(&session);
    CHECK(!session);
}

static void exchange_records(XrOsTlsClient *client, const XrOsIoPolicy *storage, StorageProbe *probe) {
    enum { PAYLOAD_SIZE = 32769 };
    uint8_t payload[PAYLOAD_SIZE];
    size_t total = 0;
    bool partial = false;
    const uint8_t *record = NULL;
    size_t count = 0;
    uint64_t deadline = operation_deadline();
    CHECK(xr_os_tls_client_write_begin(client, storage, NULL, 0, deadline) == XR_OS_TLS_PREPARED);
    CHECK(drive(client, deadline) == XR_OS_TLS_WRITTEN);
    CHECK(xr_os_tls_client_record(client, &record, &count) && !record && !count && !probe->live);
    while (total < PAYLOAD_SIZE) {
        size_t remaining = PAYLOAD_SIZE - total;
        for (size_t index = 0; index < remaining; ++index)
            payload[index] = (uint8_t)((total + index) * 17);
        deadline = operation_deadline();
        CHECK(xr_os_tls_client_write_begin(client, storage, payload, remaining, deadline) == XR_OS_TLS_PREPARED);
        CHECK(probe->live == 1);
        memset(payload, 0, remaining);
        CHECK(xr_os_tls_client_read_begin(client, storage, 1, deadline) == XR_OS_TLS_INVALID);
        CHECK(xr_os_tls_client_shutdown_begin(client, deadline) == XR_OS_TLS_INVALID);
        CHECK(drive(client, deadline) == XR_OS_TLS_WRITTEN && !probe->live);
        CHECK(xr_os_tls_client_record(client, &record, &count) && !record && count && count <= remaining);
        partial |= count < remaining;
        total += count;
    }
    CHECK(partial && total == PAYLOAD_SIZE);

    const uint8_t expected[] = {0, 128, 255, 0, 1};
    deadline = operation_deadline();
    CHECK(xr_os_tls_client_read_begin(client, storage, 16, deadline) == XR_OS_TLS_PREPARED);
    CHECK(!xr_os_tls_client_record(client, &record, &count));
    CHECK(drive(client, deadline) == XR_OS_TLS_READ);
    CHECK(xr_os_tls_client_record(client, &record, &count) && record &&
        count == sizeof(expected) && !memcmp(record, expected, sizeof(expected)) && probe->live == 1);

    const uint8_t *previous = record;
    probe->refuse = XR_OS_IO_OUT_OF_MEMORY;
    CHECK(xr_os_tls_client_read_begin(client, storage, 32, deadline) == XR_OS_TLS_OOM);
    probe->refuse = XR_OS_IO_MEMORY_LIMIT;
    CHECK(xr_os_tls_client_write_begin(client, storage, previous, count, deadline) == XR_OS_TLS_LIMIT);
    probe->refuse = XR_OS_IO_OK;
    CHECK(xr_os_tls_client_record(client, &record, &count) && record == previous &&
        count == sizeof(expected) && !memcmp(record, expected, sizeof(expected)) && probe->live == 1);
    CHECK(xr_os_tls_client_write_begin(client, storage, record, count, deadline) == XR_OS_TLS_PREPARED);
    CHECK(drive(client, deadline) == XR_OS_TLS_WRITTEN && !probe->live);
    CHECK(xr_os_tls_client_record(client, &record, &count) && !record && count == sizeof(expected));
}

static void exercise_records(XrOsTlsClient *client, const char *mode) {
    StorageProbe probe = {0};
    const XrOsIoPolicy storage = {&probe, record_allocate, record_free};
    XrOsTlsStatus terminal = XR_OS_TLS_CLOSED;
    if (!strcmp(mode, "exchange")) {
        exchange_records(client, &storage, &probe);
        CHECK(probe.allocations >= 3);
    } else if (!strcmp(mode, "late-alert")) {
        terminal = XR_OS_TLS_TIMEOUT;
    } else if (!strcmp(mode, "unread")) {
        terminal = XR_OS_TLS_PROTOCOL;
    } else {
        const uint64_t read_deadline = operation_deadline();
        CHECK(xr_os_tls_client_read_begin(client, &storage, 8, read_deadline) == XR_OS_TLS_PREPARED);
        if (!strcmp(mode, "cancelled")) {
            CHECK(xr_os_tls_client_step(client) == XR_OS_TLS_WANT_READ && probe.live == 1);
            CHECK(xr_os_tls_client_cancel(client) == XR_OS_TLS_CANCELLED);
            CHECK(xr_os_tls_client_step(client) == XR_OS_TLS_CANCELLED && !probe.live &&
                xr_os_tls_client_socket(client) == XR_INVALID_SOCKET);
            puts("pending record cancelled");
            return;
        }
        if (!strcmp(mode, "missing-alert")) {
            XrOsTlsStatus status = drive(client, read_deadline);
            CHECK(status == XR_OS_TLS_PROTOCOL && xr_os_tls_client_socket(client) == XR_INVALID_SOCKET && !probe.live);
            CHECK(xr_os_tls_client_shutdown_begin(client, read_deadline) == XR_OS_TLS_INVALID);
            puts("missing close alert rejected");
            return;
        }
        CHECK(!strcmp(mode, "peer-alert"));
        CHECK(drive(client, read_deadline) == XR_OS_TLS_EOF &&
            xr_os_tls_client_socket(client) != XR_INVALID_SOCKET && !probe.live);
    }

    const uint64_t deadline = terminal == XR_OS_TLS_TIMEOUT ? xr_time_monotonic_ms() + 500 : operation_deadline();
    CHECK(xr_os_tls_client_shutdown_begin(client, deadline) == XR_OS_TLS_PREPARED);
    CHECK(drive(client, deadline) == terminal);
    CHECK(xr_os_tls_client_step(client) == terminal &&
        xr_os_tls_client_socket(client) == XR_INVALID_SOCKET && !probe.live);
    if (terminal == XR_OS_TLS_CLOSED) {
        CHECK(xr_os_tls_client_shutdown_begin(client, deadline) == XR_OS_TLS_CLOSED);
        puts("close alerts exchanged");
    } else if (terminal == XR_OS_TLS_TIMEOUT) {
        CHECK(xr_time_monotonic_ms() >= deadline);
        puts("close deadline expired");
    } else {
        puts("unread application data rejected");
    }
}

static void run_client(uint16_t port, const char *host, const char *ca, int wait_ms,
    bool malformed_alpn, bool ipv6, const char *record_mode) {
    xr_socket_t socket = connect_loopback(port, ipv6);
    const xr_socket_t original = socket;
    const uint64_t deadline = xr_time_monotonic_ms() + (uint64_t)wait_ms;
    uint8_t alpn[] = {2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
    XrOsTlsClient *client = NULL;
    XrOsTlsClientContext *context = NULL;
    const bool mutual = record_mode && !strcmp(record_mode, "client-identity");
    const XrOsTlsClientContextOptions policy = {
        .alpn=alpn,.alpn_length=sizeof(alpn) - (malformed_alpn ? 1u : 0u),.ca_file=ca,
        .cert_file=mutual ? "client.pem" : NULL,.key_file=mutual ? "client-key.pem" : NULL
    };
    const XrOsTlsClientOptions options = {
        .hostname=host,.hostname_length=strlen(host),.deadline_ms=deadline
    };
    XrOsTlsStatus outcome = xr_os_tls_client_context_new(policy, &context);
    memset(alpn, 0, sizeof(alpn));
    if (outcome == XR_OS_TLS_PREPARED)
        outcome = xr_os_tls_client_prepare(&socket, context, options, &client);
    xr_os_tls_client_context_drop(&context);
    xr_os_tls_client_context_drop(&context);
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
            if (record_mode) exercise_records(client, mutual ? "exchange" : record_mode);
            else {
                const uint64_t close_deadline = operation_deadline();
                CHECK(xr_os_tls_client_shutdown_begin(client, close_deadline) == XR_OS_TLS_PREPARED);
                CHECK(drive(client, close_deadline) == XR_OS_TLS_CLOSED);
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

#include "test_tls_native_execution.inc.c"
#include "test_tls_server_execution.inc.c"
#include "test_tls_native_abi.inc.c"

int main(int argc, char **argv) {
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && argv[1][0] != '-' && rejection_probe(argv[1])) {
        XrNetErrorKind code = XR_NETERR_NONE;
        XrtNativeStreamReadWait read_wait = {.ready=XRT_TASK_PARKED,.request=true};
        XrtNativeStreamWriteWait write_wait = {.ready=XRT_TASK_PARKED,.request=true};
        XrtNetReadResult read = {0};
        XrtTlsWriteTask task = {0};
        REJECT_PROVEN("a TLS handshake delivers only a terminal handshake outcome",
            xrt_tls_handshake_code(XR_OS_TLS_WANT_READ, &code));
        REJECT_PROVEN("a negotiated TLS protocol has a result", xrt_tls_negotiated_protocol(NULL, NULL, NULL));
        REJECT_PROVEN("a stream read delivers to an empty result after wake",
            xrt_net_stream_read_collect(&read_wait, &read));
        REJECT_PROVEN("a stream write finishes a woken wait", xrt_native_net_stream_write_finish(&write_wait, 1));
        REJECT_PROVEN("a TLS write task delivers to a result", xrt_tls_write_task_finish(&task, NULL));
        return 1;
    }
#endif
#ifdef _WIN32
    CHECK(_setmode(_fileno(stdout), _O_BINARY) != -1);
#endif
    if (argc == 2 && !strcmp(argv[1], "--make-identity")) {
        make_identity();
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "--server")) {
        const int port = atoi(argv[2]);
        CHECK(port > 0 && port <= UINT16_MAX);
        CHECK(!strcmp(argv[3], "open") || !strcmp(argv[3], "require"));
        run_server((uint16_t)port, !strcmp(argv[3], "require"));
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "--managed-server")) {
        run_managed_server(argv[2], atoi(argv[3]) != 0);
        return 0;
    }
    if (argc == 6 && !strcmp(argv[1], "--handshake-abi")) {
        const int port = atoi(argv[2]);
        CHECK(port > 0 && port <= UINT16_MAX);
        run_tls_abi((uint16_t)port, argv[3], argv[4], atoi(argv[5]) != 0);
        return 0;
    }
    CHECK(argc == 7 || argc == 8);
    const int port = atoi(argv[1]), wait_ms = atoi(argv[4]);
    CHECK(port > 0 && port <= UINT16_MAX && wait_ms > 0 && wait_ms < 10000);
    const char *ca = !strcmp(argv[3], "-") ? NULL : argv[3];
    if (argc == 8 && !strncmp(argv[7], "managed-", sizeof("managed-") - 1)) {
        run_managed((uint16_t)port, argv[2], ca, argv[7], atoi(argv[5]) != 0);
        return 0;
    }
    run_client((uint16_t)port, argv[2], ca, wait_ms, atoi(argv[5]) != 0, atoi(argv[6]) != 0,
        argc == 8 ? argv[7] : NULL);
    return 0;
}
