/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * net_tls_trust_unix.c - Trust of macOS, and the root files of Linux
 */
#include "os/os_net_tls_trust.h"
#include <string.h>

#ifdef XR_OS_MACOS
#include <Security/Security.h>
#include <dlfcn.h>
#include <pthread.h>

/* Linked frameworks add 2 to 3 ms to the start of every program that can use
 * TLS, and to every start of the compiler, so the first handshake loads them. */
#define TRUST_CALLS(CALL) \
    CALL(CFArrayAppendValue) CALL(CFArrayCreateMutable) CALL(CFDataCreate) CALL(CFRelease) \
    CALL(CFStringCreateWithCString) CALL(SecCertificateCreateWithData) CALL(SecPolicyCreateSSL) \
    CALL(SecTrustCreateWithCertificates) CALL(SecTrustEvaluateWithError) CALL(SecTrustSetNetworkFetchAllowed)

static struct {
#define TRUST_MEMBER(name) __typeof__(&name) name;
    TRUST_CALLS(TRUST_MEMBER)
#undef TRUST_MEMBER
    const CFArrayCallBacks *array_callbacks;
    bool loaded;
} trust;
static pthread_once_t trust_once = PTHREAD_ONCE_INIT;

static bool trust_symbol(void *framework, const char *name, void *call, size_t size) {
    void *address = dlsym(framework, name);
    memcpy(call, &address, size);
    return address != NULL;
}

static void trust_load(void) {
    void *framework = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_LAZY | RTLD_LOCAL);
    if (!framework) return;
    bool loaded = trust_symbol(framework, "kCFTypeArrayCallBacks", &trust.array_callbacks, sizeof(void *));
#define TRUST_LOAD(name) loaded = trust_symbol(framework, #name, &trust.name, sizeof(trust.name)) && loaded;
    TRUST_CALLS(TRUST_LOAD)
#undef TRUST_LOAD
    trust.loaded = loaded;
}

static CFArrayRef trust_certificates(const XrOsTlsEncodedCert *chain, size_t count) {
    CFMutableArrayRef certificates = trust.CFArrayCreateMutable(NULL, (CFIndex)count, trust.array_callbacks);
    for (size_t i = 0; certificates && i < count; ++i) {
        CFDataRef der = trust.CFDataCreate(NULL, chain[i].der, (CFIndex)chain[i].length);
        SecCertificateRef certificate = der ? trust.SecCertificateCreateWithData(NULL, der) : NULL;
        if (der) trust.CFRelease(der);
        if (!certificate) {
            trust.CFRelease(certificates);
            return NULL;
        }
        trust.CFArrayAppendValue(certificates, certificate);
        trust.CFRelease(certificate);
    }
    return certificates;
}

XR_FUNC bool xr_os_tls_system_accepts(const XrOsTlsEncodedCert *chain, size_t count, XrOsTlsPeerRole role,
    const char *host) {
    if (pthread_once(&trust_once, trust_load) != 0 || !trust.loaded) return false;
    CFArrayRef certificates = trust_certificates(chain, count);
    CFStringRef name = host ? trust.CFStringCreateWithCString(NULL, host, kCFStringEncodingASCII) : NULL;
    SecPolicyRef policy = host && !name ? NULL : trust.SecPolicyCreateSSL(role == XR_OS_TLS_PEER_SERVER, name);
    SecTrustRef decision = NULL;
    /* A missing intermediate is not fetched: the handshake runs on a thread
     * that other tasks need. */
    const bool accepted = certificates && policy &&
        trust.SecTrustCreateWithCertificates(certificates, policy, &decision) == errSecSuccess &&
        trust.SecTrustSetNetworkFetchAllowed(decision, false) == errSecSuccess &&
        trust.SecTrustEvaluateWithError(decision, NULL);
    if (decision) trust.CFRelease(decision);
    if (policy) trust.CFRelease(policy);
    if (name) trust.CFRelease(name);
    if (certificates) trust.CFRelease(certificates);
    return accepted;
}
#else
#include <unistd.h>

XR_FUNC const char *xr_os_tls_system_bundle(void) {
    static const char *const places[] = {
        "/etc/ssl/certs/ca-certificates.crt",                /* Debian, Ubuntu, Arch, Gentoo */
        "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", /* Fedora, RHEL */
        "/etc/pki/tls/certs/ca-bundle.crt",                  /* older Fedora and RHEL */
        "/etc/ssl/ca-bundle.pem",                            /* openSUSE */
        "/etc/ssl/cert.pem",                                 /* Alpine */
    };
    for (size_t i = 0; i < sizeof(places) / sizeof(places[0]); ++i)
        if (access(places[i], R_OK) == 0) return places[i];
    return NULL;
}
#endif
