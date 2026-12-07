/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_tls.h"
#include "os/os_net_connect.h"
#include "os/os_time.h"
#include "base/xmalloc.h"
#include <limits.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <string.h>

struct XrOsTlsClient {
    SSL *ssl;
    BIO_METHOD *transport;
    xr_socket_t socket;
    uint64_t deadline_ms;
    XrOsTlsStatus status;
};

static CRYPTO_ONCE socket_type_once = CRYPTO_ONCE_STATIC_INIT;
static int socket_bio_type;

static void socket_type_initialize(void) {
    int index = BIO_get_new_index();
    if (index >= 0) socket_bio_type = index | BIO_TYPE_SOURCE_SINK;
}

static int tls_read(BIO *bio, char *data, size_t bytes, size_t *received) {
    BIO_clear_retry_flags(bio);
    *received = 0;
    if (!bytes) return 1;
    XrOsTlsClient *client = BIO_get_data(bio);
    if (client->deadline_ms <= xr_time_monotonic_ms()) return 0;
    ssize_t n = xr_socket_recv(client->socket, data, bytes > INT_MAX ? INT_MAX : bytes);
    if (n <= 0) {
        if (n < 0) {
            const int error = xr_get_socket_error();
            if (xr_socket_err_is_again(error) || error == XR_EINTR) BIO_set_retry_read(bio);
        }
        return 0;
    }
    *received = (size_t)n;
    return 1;
}

static ssize_t tls_socket_send(xr_socket_t socket, const char *data, size_t bytes) {
#ifdef MSG_NOSIGNAL
    return send(socket, data, bytes, MSG_NOSIGNAL);
#else
    return xr_socket_send(socket, data, bytes);
#endif
}

static int tls_write(BIO *bio, const char *data, size_t bytes, size_t *written) {
    BIO_clear_retry_flags(bio);
    *written = 0;
    if (!bytes) return 1;
    XrOsTlsClient *client = BIO_get_data(bio);
    if (client->deadline_ms <= xr_time_monotonic_ms()) return 0;
    ssize_t n = tls_socket_send(client->socket, data, bytes > INT_MAX ? INT_MAX : bytes);
    if (n <= 0) {
        if (n < 0) {
            const int error = xr_get_socket_error();
            if (xr_socket_err_is_again(error) || error == XR_EINTR) BIO_set_retry_write(bio);
        }
        return 0;
    }
    *written = (size_t)n;
    return 1;
}

static long tls_control(BIO *bio, int command, long argument, void *pointer) {
    (void)bio;
    (void)argument;
    (void)pointer;
    return command == BIO_CTRL_FLUSH;
}

static bool tls_bind_socket(XrOsTlsClient *client) {
    if (!CRYPTO_THREAD_run_once(&socket_type_once, socket_type_initialize) || !socket_bio_type)
        return false;
    client->transport = BIO_meth_new(socket_bio_type, "Xray nonblocking stream");
    if (!client->transport || !BIO_meth_set_read_ex(client->transport, tls_read) ||
        !BIO_meth_set_write_ex(client->transport, tls_write) ||
        !BIO_meth_set_ctrl(client->transport, tls_control)) return false;
    BIO *bio = BIO_new(client->transport);
    if (!bio) return false;
    BIO_set_data(bio, client);
    BIO_set_init(bio, 1);
    if (!BIO_up_ref(bio)) {
        BIO_free(bio);
        return false;
    }
    SSL_set0_rbio(client->ssl, bio);
    SSL_set0_wbio(client->ssl, bio);
    return true;
}

static bool tls_trust(SSL_CTX *context, const char *ca_file) {
    if (ca_file) return SSL_CTX_load_verify_locations(context, ca_file, NULL) == 1;
#ifdef XR_OS_WINDOWS
    /* Importing the ROOT certificates alone omits Windows trust policies.
     * This provider requires explicit trust until native policy is wired. */
    return false;
#else
    return SSL_CTX_set_default_verify_paths(context) == 1;
#endif
}

static bool tls_alpn_valid(const uint8_t *wire, size_t length) {
    if (length && (!wire || length > UINT16_MAX - 2u)) return false;
    for (size_t at = 0; at < length;) {
        size_t bytes = wire[at++];
        if (!bytes || bytes > length - at) return false;
        at += bytes;
    }
    return true;
}

static bool tls_dns_name(const char *host, size_t length) {
    size_t label = 0;
    for (size_t i = 0; i < length; ++i) {
        const char c = host[i];
        if (c == '.') {
            if (!label || host[i - 1] == '-') return false;
            label = 0;
        } else {
            const bool alphanumeric = (c >= 'A' && c <= 'Z') ||
                (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
            if ((!alphanumeric && c != '-') || (!label && c == '-') || label == 63) return false;
            ++label;
        }
    }
    return label && host[length - 1] != '-';
}

static size_t tls_ip_address(const char *host, struct in6_addr *ip) {
    if (inet_pton(AF_INET, host, ip) == 1) return sizeof(struct in_addr);
    if (inet_pton(AF_INET6, host, ip) == 1) return sizeof(*ip);
    return 0;
}

static bool tls_set_identity(SSL *ssl, const char *host, size_t length, const struct in6_addr *ip, size_t ip_length) {
    X509_VERIFY_PARAM *param = SSL_get0_param(ssl);
    if (ip_length)
        return X509_VERIFY_PARAM_set1_ip(param, (const unsigned char *)ip, ip_length) == 1;
    X509_VERIFY_PARAM_set_hostflags(param,
        X509_CHECK_FLAG_NEVER_CHECK_SUBJECT | X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    return X509_VERIFY_PARAM_set1_host(param, host, length) == 1 &&
        SSL_set_tlsext_host_name(ssl, host) == 1;
}

static XrOsTlsStatus tls_config_failure(void) {
    const unsigned long error = ERR_peek_last_error();
    ERR_clear_error();
    return ERR_GET_REASON(error) == ERR_R_MALLOC_FAILURE ? XR_OS_TLS_OOM : XR_OS_TLS_CONFIG;
}

static bool tls_prepare_socket(xr_socket_t socket) {
#ifdef SO_NOSIGPIPE
    int enabled = 1;
    if (setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) != 0) return false;
#endif
    return xr_socket_set_nonblocking(socket) == 0;
}

XR_FUNC XrOsTlsStatus xr_os_tls_client_prepare(xr_socket_t *owned, XrOsTlsClientOptions options,
    XrOsTlsClient **empty) {
    char host[254];
    if (!owned || *owned == XR_INVALID_SOCKET || !empty || *empty || !options.deadline_ms ||
        !options.hostname || !options.hostname_length || options.hostname_length >= sizeof(host) ||
        memchr(options.hostname, 0, options.hostname_length) ||
        !tls_alpn_valid(options.alpn, options.alpn_length)) return XR_OS_TLS_INVALID;
    if (options.deadline_ms <= xr_time_monotonic_ms()) return XR_OS_TLS_TIMEOUT;
    size_t host_length = options.hostname_length;
    memcpy(host, options.hostname, host_length);
    host[host_length] = 0;
    struct in6_addr ip;
    const size_t ip_length = tls_ip_address(host, &ip);
    if (!ip_length) {
        if (host[host_length - 1] == '.') {
            host[--host_length] = 0;
            if (tls_ip_address(host, &ip)) return XR_OS_TLS_INVALID;
        }
        if (!tls_dns_name(host, host_length)) return XR_OS_TLS_INVALID;
    }

    ERR_clear_error();
    SSL_CTX *context = SSL_CTX_new(TLS_client_method());
    if (!context) return tls_config_failure();
    SSL_CTX_set_verify(context, SSL_VERIFY_PEER, NULL);
    const bool trust = SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION) == 1 &&
        tls_trust(context, options.ca_file);
    SSL *ssl = trust ? SSL_new(context) : NULL;
    SSL_CTX_free(context);
    if (!ssl) return tls_config_failure();

    XrOsTlsClient *client = xr_calloc(1, sizeof(*client));
    if (!client) {
        SSL_free(ssl);
        return XR_OS_TLS_OOM;
    }
    *client = (XrOsTlsClient){.ssl=ssl,.socket=XR_INVALID_SOCKET,.deadline_ms=options.deadline_ms,
        .status=XR_OS_TLS_PREPARED};
    XrOsTlsStatus status = XR_OS_TLS_PREPARED;
    if (!tls_set_identity(ssl, host, host_length, &ip, ip_length) ||
        (options.alpn_length && SSL_set_alpn_protos(ssl, options.alpn, (unsigned int)options.alpn_length) != 0) ||
        !tls_bind_socket(client)) status = tls_config_failure();
    else if (options.deadline_ms <= xr_time_monotonic_ms()) status = XR_OS_TLS_TIMEOUT;
    else if (!tls_prepare_socket(*owned)) status = XR_OS_TLS_IO;
    if (status != XR_OS_TLS_PREPARED) {
        xr_os_tls_client_drop(&client);
        ERR_clear_error();
        return status;
    }
    SSL_set_connect_state(ssl);
    client->socket = *owned;
    *owned = XR_INVALID_SOCKET;
    *empty = client;
    return status;
}

static XrOsTlsStatus tls_settle(XrOsTlsClient *client, XrOsTlsStatus status) {
    client->status = status;
    if (status > XR_OS_TLS_CONNECTED) xr_os_connect_close(&client->socket);
    return status;
}

XR_FUNC XrOsTlsStatus xr_os_tls_client_step(XrOsTlsClient *client) {
    if (!client) return XR_OS_TLS_INVALID;
    if (client->status >= XR_OS_TLS_CONNECTED) return client->status;
    if (client->deadline_ms <= xr_time_monotonic_ms()) return tls_settle(client, XR_OS_TLS_TIMEOUT);
    ERR_clear_error();
    const int connected = SSL_do_handshake(client->ssl);
    const int error = connected == 1 ? SSL_ERROR_NONE : SSL_get_error(client->ssl, connected);
    const long verification = SSL_get_verify_result(client->ssl);
    ERR_clear_error();
    if (client->deadline_ms <= xr_time_monotonic_ms()) return tls_settle(client, XR_OS_TLS_TIMEOUT);
    if (error == SSL_ERROR_WANT_READ) return tls_settle(client, XR_OS_TLS_WANT_READ);
    if (error == SSL_ERROR_WANT_WRITE) return tls_settle(client, XR_OS_TLS_WANT_WRITE);
    if (verification != X509_V_OK) return tls_settle(client, XR_OS_TLS_VERIFY);
    if (connected == 1 && SSL_get0_peer_certificate(client->ssl))
        return tls_settle(client, XR_OS_TLS_CONNECTED);
    return tls_settle(client, error == SSL_ERROR_SYSCALL ? XR_OS_TLS_IO : XR_OS_TLS_PROTOCOL);
}

XR_FUNC xr_socket_t xr_os_tls_client_socket(const XrOsTlsClient *client) {
    return client ? client->socket : XR_INVALID_SOCKET;
}

XR_FUNC bool xr_os_tls_client_alpn(const XrOsTlsClient *client, const uint8_t **bytes, size_t *length) {
    if (!client || client->status != XR_OS_TLS_CONNECTED || !bytes || !length) return false;
    unsigned int negotiated = 0;
    SSL_get0_alpn_selected(client->ssl, bytes, &negotiated);
    *length = negotiated;
    return true;
}

XR_FUNC void xr_os_tls_client_drop(XrOsTlsClient **owned) {
    if (!owned || !*owned) return;
    XrOsTlsClient *client = *owned;
    *owned = NULL;
    SSL_free(client->ssl);
    if (client->transport) BIO_meth_free(client->transport);
    xr_os_connect_close(&client->socket);
    xr_free(client);
}
