/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_net_tls.h"
#include "os/os_net_connect.h"
#include "os/os_net_tls_trust.h"
#include "os/os_proc.h"
#include "os/os_time.h"
#include "base/xmalloc.h"
#include "base/xio_policy.inc.h"
#include <limits.h>
#if !defined(XR_OS_MACOS) && !defined(XR_OS_WINDOWS)
#include <stdatomic.h>
#endif
#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#endif
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/sslerr.h>
#include <openssl/x509v3.h>
#include <string.h>

typedef enum TlsOperation {
    TLS_IDLE, TLS_HANDSHAKE, TLS_READ, TLS_WRITE, TLS_SHUTDOWN_SEND, TLS_SHUTDOWN_RECEIVE
} TlsOperation;

struct XrOsTlsClientContext {
    SSL_CTX *provider;
};

struct XrOsTlsServerContext {
    SSL_CTX *provider;
};

typedef struct TlsServerAlpn {
    unsigned int length;
    uint8_t *wire;
} TlsServerAlpn;

struct XrOsTlsClient {
    SSL *ssl;
    BIO_METHOD *transport;
    xr_socket_t socket;
    XrOsIoPolicy storage;
    uint8_t *bytes;
    size_t capacity, count;
    uint64_t deadline_ms;
    XrOsTlsStatus status;
    TlsOperation operation;
    bool verified, peer_closed, transport_eof;
    uint8_t unexpected_data;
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
        if (!n) client->transport_eof = true;
        else {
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
    (void)argument;
    (void)pointer;
    if (command == BIO_CTRL_EOF) {
        const XrOsTlsClient *client = BIO_get_data(bio);
        return client && client->transport_eof;
    }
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

#if defined(XR_OS_MACOS) || defined(XR_OS_WINDOWS)
static const XrOsTlsPeerRole server_peer = XR_OS_TLS_PEER_SERVER, client_peer = XR_OS_TLS_PEER_CLIENT;

static bool tls_system_accepts(STACK_OF(X509) *peer, XrOsTlsPeerRole role, const char *host) {
    const int count = sk_X509_num(peer);
    XrOsTlsEncodedCert *chain = count > 0 ? xr_calloc((size_t)count, sizeof(*chain)) : NULL;
    int encoded = 0;
    for (; chain && encoded < count; ++encoded) {
        unsigned char *der = NULL;
        const int length = i2d_X509(sk_X509_value(peer, encoded), &der);
        if (length <= 0) break;
        chain[encoded] = (XrOsTlsEncodedCert){der, (size_t)length};
    }
    const bool accepted = chain && encoded == count && xr_os_tls_system_accepts(chain, (size_t)count, role, host);
    for (int i = 0; i < encoded; ++i) OPENSSL_free((void *)chain[i].der);
    xr_free(chain);
    return accepted;
}

/* OpenSSL calls this in place of its own verification. The system decides
 * whether the leaf is genuine. OpenSSL then trusts the leaf itself and compares
 * its identity, as it does with a file of authorities. */
static int tls_system_verify(X509_STORE_CTX *store, void *role) {
    const char *host = X509_VERIFY_PARAM_get0_host(X509_STORE_CTX_get0_param(store), 0);
    STACK_OF(X509) *peer = X509_STORE_CTX_get0_untrusted(store);
    X509 *leaf = X509_STORE_CTX_get0_cert(store);
    if (!leaf || sk_X509_value(peer, 0) != leaf ||
        !tls_system_accepts(peer, *(const XrOsTlsPeerRole *)role, host)) {
        X509_STORE_CTX_set_error(store, X509_V_ERR_CERT_UNTRUSTED);
        return 0;
    }
    STACK_OF(X509) *trusted = sk_X509_new_null();
    int verified = 0;
    if (trusted && sk_X509_push(trusted, leaf)) {
        X509_STORE_CTX_set0_trusted_stack(store, trusted);
        X509_STORE_CTX_set_flags(store, X509_V_FLAG_PARTIAL_CHAIN);
        verified = X509_verify_cert(store) == 1;
        X509_STORE_CTX_set0_trusted_stack(store, NULL);
    } else X509_STORE_CTX_set_error(store, X509_V_ERR_OUT_OF_MEM);
    sk_X509_free(trusted);
    return verified;
}

static bool tls_system_trust(SSL_CTX *context, bool clients) {
    SSL_CTX_set_cert_verify_callback(context, tls_system_verify, (void *)(clients ? &client_peer : &server_peer));
    return true;
}
#else
/* Reading the roots takes several milliseconds, so the process keeps those of
 * the first success for all its connections. A failure is tried again. */
static X509_STORE *tls_system_roots(void) {
    static _Atomic(X509_STORE *) kept;
    X509_STORE *known = atomic_load_explicit(&kept, memory_order_acquire);
    if (known) return known;
    const char *bundle = xr_os_tls_system_bundle();
    X509_STORE *roots = bundle ? X509_STORE_new() : NULL;
    if (!roots) return NULL;
    if (X509_STORE_load_file(roots, bundle) == 1 &&
        atomic_compare_exchange_strong_explicit(&kept, &known, roots, memory_order_acq_rel, memory_order_acquire))
        return roots;
    X509_STORE_free(roots);
    return known;
}

static bool tls_system_trust(SSL_CTX *context, bool clients) {
    (void)clients;
    X509_STORE *roots = tls_system_roots();
    if (!roots || !X509_STORE_up_ref(roots)) return false;
    SSL_CTX_set_cert_store(context, roots);
    return true;
}
#endif

static XrOsIoStatus tls_setting_alloc(void *context, size_t bytes, void **output) {
    (void)context;
    *output = xr_malloc(bytes);
    return *output ? XR_OS_IO_OK : XR_OS_IO_OUT_OF_MEMORY;
}

static void tls_setting_free(void *context, void *memory) {
    (void)context;
    xr_free(memory);
}

/* False when the setting cannot be read. An absent or empty one is NULL. */
static bool tls_setting(const char *name, char **value) {
    static char unused;
    const XrOsIoPolicy memory = {&unused, tls_setting_alloc, tls_setting_free};
    const XrOsIoStatus status = xr_os_io_environment_get(&memory, name, value);
    if (status == XR_OS_IO_OK && !(*value)[0]) {
        xr_free(*value);
        *value = NULL;
    }
    return status == XR_OS_IO_OK || status == XR_OS_IO_NOT_FOUND;
}

/* The caller's file comes first, then what the operator of the program chose
 * with the two settings of OpenSSL, then the system. */
static bool tls_trust(SSL_CTX *context, const char *ca_file, bool clients) {
    if (ca_file) return SSL_CTX_load_verify_locations(context, ca_file, NULL) == 1;
    char *file = NULL, *folder = NULL;
    bool trusted = tls_setting("SSL_CERT_FILE", &file) && tls_setting("SSL_CERT_DIR", &folder);
    if (trusted) trusted = file || folder ? SSL_CTX_load_verify_locations(context, file, folder) == 1 :
        tls_system_trust(context, clients);
    xr_free(file);
    xr_free(folder);
    return trusted;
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

/* SSL retains its parent context, including the immutable callback data,
 * even if the application retires the original server policy first. */
static CRYPTO_ONCE server_alpn_once = CRYPTO_ONCE_STATIC_INIT;
static int server_alpn_index = -1;

static void tls_server_alpn_free(void *parent, void *pointer, CRYPTO_EX_DATA *data,
    int index, long number, void *argument) {
    (void)parent;
    (void)data;
    (void)index;
    (void)number;
    (void)argument;
    xr_free(pointer);
}

static void tls_server_alpn_initialize(void) {
    server_alpn_index = SSL_CTX_get_ex_new_index(0, NULL, NULL, NULL, tls_server_alpn_free);
}

static int tls_select_server_alpn(SSL *ssl, const unsigned char **selected, unsigned char *selected_length,
    const unsigned char *offer, unsigned int offer_length, void *argument) {
    (void)ssl;
    const TlsServerAlpn *policy = argument;
    unsigned char *choice = NULL;
    if (SSL_select_next_proto(&choice, selected_length, policy->wire, policy->length,
            offer, offer_length) != OPENSSL_NPN_NEGOTIATED) return SSL_TLSEXT_ERR_ALERT_FATAL;
    *selected = choice;
    return SSL_TLSEXT_ERR_OK;
}

static XrOsTlsStatus tls_configure_server_alpn(SSL_CTX *context, const uint8_t *wire, size_t length) {
    if (!length) return XR_OS_TLS_PREPARED;
    if (!CRYPTO_THREAD_run_once(&server_alpn_once, tls_server_alpn_initialize) || server_alpn_index < 0)
        return XR_OS_TLS_CONFIG;
    TlsServerAlpn *policy = xr_malloc(sizeof(*policy) + length);
    if (!policy) return XR_OS_TLS_OOM;
    policy->length = (unsigned int)length;
    policy->wire = (uint8_t *)(policy + 1);
    memcpy(policy->wire, wire, length);
    if (!SSL_CTX_set_ex_data(context, server_alpn_index, policy)) {
        xr_free(policy);
        return XR_OS_TLS_CONFIG;
    }
    SSL_CTX_set_alpn_select_cb(context, tls_select_server_alpn, policy);
    return XR_OS_TLS_PREPARED;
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

static int tls_reject_password(char *buffer, int size, int writing, void *context) {
    (void)buffer;
    (void)size;
    (void)writing;
    (void)context;
    return 0;
}

/* The provider is a part of the program, so the OpenSSL of the host does not
 * configure it. Otherwise it would read the folder of the machine that built
 * the archives, which on another machine anybody may create. */
static SSL_CTX *tls_context_new(const SSL_METHOD *method) {
    ERR_clear_error();
    return OPENSSL_init_ssl(OPENSSL_INIT_NO_LOAD_CONFIG, NULL) == 1 ? SSL_CTX_new(method) : NULL;
}

static bool tls_configure_context(SSL_CTX *context) {
    /* Host configuration cannot turn unauthenticated EOF into a close alert. */
    SSL_CTX_clear_options(context, SSL_OP_IGNORE_UNEXPECTED_EOF);
    SSL_CTX_set_quiet_shutdown(context, 0);
    SSL_CTX_set_default_passwd_cb(context, tls_reject_password);
    return SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION) == 1;
}

static bool tls_context_identity(SSL_CTX *context, const char *cert, const char *key) {
    return SSL_CTX_use_certificate_chain_file(context, cert) == 1 &&
        SSL_CTX_use_PrivateKey_file(context, key, SSL_FILETYPE_PEM) == 1 &&
        SSL_CTX_check_private_key(context) == 1;
}

XR_FUNC XrOsTlsStatus xr_os_tls_client_context_new(XrOsTlsClientContextOptions options,
    XrOsTlsClientContext **empty) {
    if (!empty || *empty || (options.cert_file == NULL) != (options.key_file == NULL) ||
            !tls_alpn_valid(options.alpn, options.alpn_length)) return XR_OS_TLS_INVALID;

    SSL_CTX *context = tls_context_new(TLS_client_method());
    if (!context) return tls_config_failure();
    SSL_CTX_set_verify(context, SSL_VERIFY_PEER, NULL);
    const bool configured = tls_configure_context(context) &&
        tls_trust(context, options.ca_file, false) &&
        (!options.cert_file || tls_context_identity(context, options.cert_file, options.key_file)) &&
        (!options.alpn_length || SSL_CTX_set_alpn_protos(context, options.alpn, (unsigned int)options.alpn_length) == 0);
    if (!configured) {
        XrOsTlsStatus status = tls_config_failure();
        SSL_CTX_free(context);
        return status;
    }
    XrOsTlsClientContext *policy = xr_malloc(sizeof(*policy));
    if (!policy) {
        SSL_CTX_free(context);
        return XR_OS_TLS_OOM;
    }
    *policy = (XrOsTlsClientContext){.provider=context};
    *empty = policy;
    return XR_OS_TLS_PREPARED;
}

XR_FUNC void xr_os_tls_client_context_drop(XrOsTlsClientContext **owned) {
    if (!owned || !*owned) return;
    XrOsTlsClientContext *policy = *owned;
    *owned = NULL;
    SSL_CTX_free(policy->provider);
    xr_free(policy);
}

XR_FUNC XrOsTlsStatus xr_os_tls_server_context_new(XrOsTlsServerContextOptions options,
    XrOsTlsServerContext **empty) {
    if (!empty || *empty || !options.cert_file || !options.cert_file[0] ||
            !options.key_file || !options.key_file[0] || !tls_alpn_valid(options.alpn, options.alpn_length))
        return XR_OS_TLS_INVALID;
    SSL_CTX *context = tls_context_new(TLS_server_method());
    if (!context) return tls_config_failure();
    SSL_CTX_set_verify(context, options.require_client_certificate ?
        SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT : SSL_VERIFY_NONE, NULL);
    if (!tls_configure_context(context) || !tls_context_identity(context, options.cert_file, options.key_file) ||
            ((options.ca_file || options.require_client_certificate) && !tls_trust(context, options.ca_file, true))) {
        XrOsTlsStatus status = tls_config_failure();
        SSL_CTX_free(context);
        return status;
    }
    XrOsTlsStatus status = tls_configure_server_alpn(context, options.alpn, options.alpn_length);
    if (status != XR_OS_TLS_PREPARED) {
        SSL_CTX_free(context);
        ERR_clear_error();
        return status;
    }
    XrOsTlsServerContext *policy = xr_malloc(sizeof(*policy));
    if (!policy) {
        SSL_CTX_free(context);
        return XR_OS_TLS_OOM;
    }
    *policy = (XrOsTlsServerContext){.provider=context};
    *empty = policy;
    return XR_OS_TLS_PREPARED;
}

XR_FUNC void xr_os_tls_server_context_drop(XrOsTlsServerContext **owned) {
    if (!owned || !*owned) return;
    XrOsTlsServerContext *policy = *owned;
    *owned = NULL;
    SSL_CTX_free(policy->provider);
    xr_free(policy);
}

/* SSL already carries the verified policy and selected handshake role.
 * This takes SSL on every path and takes the connected socket on success. */
static XrOsTlsStatus tls_prepare_session(SSL *ssl, xr_socket_t *owned, uint64_t deadline,
    XrOsTlsClient **empty) {
    XrOsTlsClient *client = xr_calloc(1, sizeof(*client));
    if (!client) {
        SSL_free(ssl);
        return XR_OS_TLS_OOM;
    }
    *client = (XrOsTlsClient){.ssl=ssl,.socket=XR_INVALID_SOCKET,.deadline_ms=deadline,
        .status=XR_OS_TLS_PREPARED,.operation=TLS_HANDSHAKE};
    XrOsTlsStatus status = XR_OS_TLS_PREPARED;
    if (!tls_bind_socket(client)) status = tls_config_failure();
    else if (deadline <= xr_time_monotonic_ms()) status = XR_OS_TLS_TIMEOUT;
    else if (!tls_prepare_socket(*owned)) status = XR_OS_TLS_IO;
    if (status != XR_OS_TLS_PREPARED) {
        xr_os_tls_client_drop(&client);
        ERR_clear_error();
        return status;
    }
    SSL_set_mode(ssl, SSL_MODE_ENABLE_PARTIAL_WRITE);
    client->socket = *owned;
    *owned = XR_INVALID_SOCKET;
    *empty = client;
    return status;
}

XR_FUNC XrOsTlsStatus xr_os_tls_client_prepare(xr_socket_t *owned, const XrOsTlsClientContext *policy,
    XrOsTlsClientOptions options, XrOsTlsClient **empty) {
    char host[254];
    if (!owned || *owned == XR_INVALID_SOCKET || !empty || *empty || !policy || !options.deadline_ms ||
        !options.hostname || !options.hostname_length || options.hostname_length >= sizeof(host) ||
        memchr(options.hostname, 0, options.hostname_length)) return XR_OS_TLS_INVALID;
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
    SSL *ssl = SSL_new(policy->provider);
    if (!ssl) return tls_config_failure();
    if (!tls_set_identity(ssl, host, host_length, &ip, ip_length)) {
        XrOsTlsStatus status = tls_config_failure();
        SSL_free(ssl);
        return status;
    }
    SSL_set_connect_state(ssl);
    return tls_prepare_session(ssl, owned, options.deadline_ms, empty);
}

XR_FUNC XrOsTlsStatus xr_os_tls_server_prepare(xr_socket_t *owned, const XrOsTlsServerContext *policy,
    uint64_t deadline, XrOsTlsClient **empty) {
    if (!owned || *owned == XR_INVALID_SOCKET || !empty || *empty || !policy || !deadline)
        return XR_OS_TLS_INVALID;
    if (deadline <= xr_time_monotonic_ms()) return XR_OS_TLS_TIMEOUT;
    ERR_clear_error();
    SSL *ssl = SSL_new(policy->provider);
    if (!ssl) return tls_config_failure();
    SSL_set_accept_state(ssl);
    return tls_prepare_session(ssl, owned, deadline, empty);
}

static void tls_buffer_drop(XrOsTlsClient *client) {
    if (client->bytes) client->storage.free(client->storage.context, client->bytes);
    client->storage = (XrOsIoPolicy){0};
    client->bytes = NULL;
    client->capacity = 0;
}

static void tls_transport_retire(XrOsTlsClient *client) {
    SSL_free(client->ssl);
    client->ssl = NULL;
    if (client->transport) BIO_meth_free(client->transport);
    client->transport = NULL;
    xr_os_connect_close(&client->socket);
}

static XrOsTlsStatus tls_complete(XrOsTlsClient *client, XrOsTlsStatus status, size_t count) {
    client->operation = TLS_IDLE;
    client->status = status;
    client->count = count;
    if (status == XR_OS_TLS_CONNECTED) client->verified = true;
    if (status == XR_OS_TLS_EOF) client->peer_closed = true;
#ifdef XR_OS_WINDOWS
    /* With unread peer handshake bytes, closesocket can reset the connection
     * before the peer receives OpenSSL's fatal verification alert. */
    if (status == XR_OS_TLS_VERIFY && client->socket != XR_INVALID_SOCKET)
        (void)shutdown(client->socket, XR_SHUT_WR);
#endif
    if (status != XR_OS_TLS_CONNECTED && status != XR_OS_TLS_READ &&
            status != XR_OS_TLS_WRITTEN && status != XR_OS_TLS_EOF)
        tls_transport_retire(client);
    if (status != XR_OS_TLS_READ) tls_buffer_drop(client);
    return status;
}

static XrOsTlsStatus tls_storage_error(XrOsIoStatus status) {
    switch (status) {
    case XR_OS_IO_OK: case XR_OS_IO_BAD_ARGUMENT: return XR_OS_TLS_INVALID;
    case XR_OS_IO_OUT_OF_MEMORY: return XR_OS_TLS_OOM;
    case XR_OS_IO_MEMORY_LIMIT: return XR_OS_TLS_LIMIT;
    case XR_OS_IO_OVERFLOW: return XR_OS_TLS_OVERFLOW;
    case XR_OS_IO_CANCELLED: return XR_OS_TLS_CANCELLED;
    default: return XR_OS_TLS_IO;
    }
}

static bool tls_ready(const XrOsTlsClient *client) {
    return client && client->operation == TLS_IDLE && client->verified && client->socket != XR_INVALID_SOCKET;
}

static XrOsTlsStatus tls_record_begin(XrOsTlsClient *client, const XrOsIoPolicy *memory,
    const uint8_t *bytes, size_t capacity, uint64_t deadline, TlsOperation operation) {
    if (!tls_ready(client) || !io_policy_valid(memory) || !deadline ||
            (operation == TLS_WRITE && capacity && !bytes)) return XR_OS_TLS_INVALID;
    if (client->peer_closed) return XR_OS_TLS_EOF;
    if (deadline <= xr_time_monotonic_ms()) return XR_OS_TLS_TIMEOUT;

    void *storage = NULL;
    if (capacity) {
        XrOsIoStatus allocated = memory->alloc(memory->context, capacity, &storage);
        if (allocated != XR_OS_IO_OK || !storage) {
            if (storage) memory->free(memory->context, storage);
            return tls_storage_error(allocated);
        }
        /* Keep the identical byte span across SSL_write_ex retries. The
         * borrowed input may itself be the preceding read result. */
        if (operation == TLS_WRITE) memcpy(storage, bytes, capacity);
        if (deadline <= xr_time_monotonic_ms()) {
            memory->free(memory->context, storage);
            return XR_OS_TLS_TIMEOUT;
        }
    }
    tls_buffer_drop(client);
    client->storage = *memory;
    client->bytes = storage;
    client->capacity = capacity;
    client->deadline_ms = deadline;
    client->operation = operation;
    client->status = XR_OS_TLS_PREPARED;
    return client->status;
}

XR_FUNC XrOsTlsStatus xr_os_tls_client_read_begin(XrOsTlsClient *client, const XrOsIoPolicy *memory,
    size_t maximum, uint64_t deadline) {
    return tls_record_begin(client, memory, NULL, maximum, deadline, TLS_READ);
}

XR_FUNC XrOsTlsStatus xr_os_tls_client_write_begin(XrOsTlsClient *client, const XrOsIoPolicy *memory,
    const uint8_t *bytes, size_t length, uint64_t deadline) {
    return tls_record_begin(client, memory, bytes, length, deadline, TLS_WRITE);
}

XR_FUNC XrOsTlsStatus xr_os_tls_client_shutdown_begin(XrOsTlsClient *client, uint64_t deadline) {
    if (client && client->status == XR_OS_TLS_CLOSED) return client->status;
    if (!tls_ready(client) || !deadline) return XR_OS_TLS_INVALID;
    if (deadline <= xr_time_monotonic_ms()) return tls_complete(client, XR_OS_TLS_TIMEOUT, 0);
    tls_buffer_drop(client);
    client->deadline_ms = deadline;
    client->operation = TLS_SHUTDOWN_SEND;
    client->status = XR_OS_TLS_PREPARED;
    return client->status;
}

static XrOsTlsStatus tls_io_error(int error) {
    if (error == SSL_ERROR_WANT_READ) return XR_OS_TLS_WANT_READ;
    if (error == SSL_ERROR_WANT_WRITE) return XR_OS_TLS_WANT_WRITE;
    if (ERR_GET_REASON(ERR_peek_last_error()) == ERR_R_MALLOC_FAILURE) return XR_OS_TLS_OOM;
    return error == SSL_ERROR_SYSCALL ? XR_OS_TLS_IO : XR_OS_TLS_PROTOCOL;
}

static XrOsTlsStatus tls_handshake_step(XrOsTlsClient *client) {
    const int connected = SSL_do_handshake(client->ssl);
    const int error = connected == 1 ? SSL_ERROR_NONE : SSL_get_error(client->ssl, connected);
    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) return tls_io_error(error);
    if (SSL_get_verify_mode(client->ssl) & SSL_VERIFY_PEER) {
        const unsigned long provider_error = ERR_peek_last_error();
        if (SSL_get_verify_result(client->ssl) != X509_V_OK ||
                (connected == 1 && !SSL_get0_peer_certificate(client->ssl)) ||
                (ERR_GET_LIB(provider_error) == ERR_LIB_SSL &&
                 ERR_GET_REASON(provider_error) == SSL_R_PEER_DID_NOT_RETURN_A_CERTIFICATE))
            return XR_OS_TLS_VERIFY;
    }
    if (connected == 1) return XR_OS_TLS_CONNECTED;
    return tls_io_error(error);
}

static XrOsTlsStatus tls_record_step(XrOsTlsClient *client, size_t *count) {
    const bool reading = client->operation == TLS_READ;
    const XrOsTlsStatus success = reading ? XR_OS_TLS_READ : XR_OS_TLS_WRITTEN;
    if (!client->capacity) return success;
    int outcome = reading ? SSL_read_ex(client->ssl, client->bytes, client->capacity, count) :
        SSL_write_ex(client->ssl, client->bytes, client->capacity, count);
    if (outcome == 1) return *count && *count <= client->capacity ? success : XR_OS_TLS_PROTOCOL;
    int error = SSL_get_error(client->ssl, outcome);
    if (error == SSL_ERROR_ZERO_RETURN) return XR_OS_TLS_EOF;
    const XrOsTlsStatus status = tls_io_error(error);
    return reading && client->transport_eof && status == XR_OS_TLS_IO ? XR_OS_TLS_PROTOCOL : status;
}

static XrOsTlsStatus tls_shutdown_step(XrOsTlsClient *client) {
    if (client->operation == TLS_SHUTDOWN_SEND) {
        const int outcome = SSL_shutdown(client->ssl);
        if (outcome == 1) return XR_OS_TLS_CLOSED;
        if (outcome < 0) return tls_io_error(SSL_get_error(client->ssl, outcome));
        client->operation = TLS_SHUTDOWN_RECEIVE;
    }
    /* Process encrypted records until the reciprocal close alert. Reaching
     * a final application byte is a protocol failure for this drained close. */
    size_t count = 0;
    int outcome = SSL_read_ex(client->ssl, &client->unexpected_data, 1, &count);
    if (outcome == 1) return XR_OS_TLS_PROTOCOL;
    int error = SSL_get_error(client->ssl, outcome);
    return error == SSL_ERROR_ZERO_RETURN ? XR_OS_TLS_CLOSED : tls_io_error(error);
}

XR_FUNC XrOsTlsStatus xr_os_tls_client_step(XrOsTlsClient *client) {
    if (!client) return XR_OS_TLS_INVALID;
    if (client->operation == TLS_IDLE) return client->status;
    if (client->deadline_ms <= xr_time_monotonic_ms()) return tls_complete(client, XR_OS_TLS_TIMEOUT, 0);
    ERR_clear_error();
    size_t count = 0;
    XrOsTlsStatus status;
    switch (client->operation) {
    case TLS_HANDSHAKE: status = tls_handshake_step(client); break;
    case TLS_READ: case TLS_WRITE: status = tls_record_step(client, &count); break;
    case TLS_SHUTDOWN_SEND: case TLS_SHUTDOWN_RECEIVE: status = tls_shutdown_step(client); break;
    default: status = XR_OS_TLS_INVALID; break;
    }
    ERR_clear_error();
    /* SSL_write_ex may have accepted the record before returning. Preserve
     * that count even when the caller cannot start another record on time. */
    if (status != XR_OS_TLS_WRITTEN && client->deadline_ms <= xr_time_monotonic_ms())
        return tls_complete(client, XR_OS_TLS_TIMEOUT, 0);
    if (status == XR_OS_TLS_WANT_READ || status == XR_OS_TLS_WANT_WRITE) {
        client->status = status;
        return status;
    }
    return tls_complete(client, status, count);
}

XR_FUNC XrOsTlsStatus xr_os_tls_client_cancel(XrOsTlsClient *client) {
    if (!client) return XR_OS_TLS_INVALID;
    if (client->operation == TLS_IDLE) return client->status;
    return tls_complete(client, XR_OS_TLS_CANCELLED, 0);
}

XR_FUNC void xr_os_tls_client_close_transport(XrOsTlsClient *client) {
    if (!client) return;
    if (client->operation == TLS_IDLE) tls_transport_retire(client);
    else (void)xr_os_tls_client_cancel(client);
}

XR_FUNC bool xr_os_tls_client_record(const XrOsTlsClient *client, const uint8_t **bytes, size_t *length) {
    if (!client || !bytes || !length ||
            (client->status != XR_OS_TLS_READ && client->status != XR_OS_TLS_WRITTEN)) return false;
    *bytes = client->bytes;
    *length = client->count;
    return true;
}

XR_FUNC xr_socket_t xr_os_tls_client_socket(const XrOsTlsClient *client) {
    return client ? client->socket : XR_INVALID_SOCKET;
}

XR_FUNC bool xr_os_tls_client_alpn(const XrOsTlsClient *client, const uint8_t **bytes, size_t *length) {
    if (!client || !client->verified || client->socket == XR_INVALID_SOCKET || !bytes || !length) return false;
    unsigned int negotiated = 0;
    SSL_get0_alpn_selected(client->ssl, bytes, &negotiated);
    *length = negotiated;
    return true;
}

XR_FUNC void xr_os_tls_client_drop(XrOsTlsClient **owned) {
    if (!owned || !*owned) return;
    XrOsTlsClient *client = *owned;
    *owned = NULL;
    tls_transport_retire(client);
    tls_buffer_drop(client);
    xr_free(client);
}
