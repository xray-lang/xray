/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * net_tls_trust_win.c - Trust of Windows
 */
#include "os/os_net_tls_trust.h"
#include <windows.h>
#include <wincrypt.h>

#pragma comment(lib, "crypt32.lib")

/* The system reads a DNS name of at most 253 characters. */
enum { TRUST_HOST_UNITS = 254 };

/* The system installs a root when a chain first needs it, so the chain engine
 * keeps its access to the network. */
static const CERT_CHAIN_CONTEXT *trust_chain(HCERTSTORE store, const CERT_CONTEXT *leaf, XrOsTlsPeerRole role) {
    char server_usage[] = szOID_PKIX_KP_SERVER_AUTH, client_usage[] = szOID_PKIX_KP_CLIENT_AUTH;
    LPSTR usage = role == XR_OS_TLS_PEER_SERVER ? server_usage : client_usage;
    CERT_CHAIN_PARA wanted = {.cbSize=sizeof(wanted)};
    wanted.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
    wanted.RequestedUsage.Usage.cUsageIdentifier = 1;
    wanted.RequestedUsage.Usage.rgpszUsageIdentifier = &usage;
    const CERT_CHAIN_CONTEXT *chain = NULL;
    return CertGetCertificateChain(NULL, leaf, NULL, store, &wanted, 0, NULL, &chain) ? chain : NULL;
}

static bool trust_policy(const CERT_CHAIN_CONTEXT *chain, XrOsTlsPeerRole role, WCHAR *host) {
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA tls = {.cbSize=sizeof(tls),
        .dwAuthType=role == XR_OS_TLS_PEER_SERVER ? AUTHTYPE_SERVER : AUTHTYPE_CLIENT, .pwszServerName=host};
    CERT_CHAIN_POLICY_PARA policy = {.cbSize=sizeof(policy), .pvExtraPolicyPara=&tls};
    CERT_CHAIN_POLICY_STATUS status = {.cbSize=sizeof(status)};
    return CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &status) &&
        status.dwError == ERROR_SUCCESS;
}

XR_FUNC bool xr_os_tls_system_accepts(const XrOsTlsEncodedCert *chain, size_t count, XrOsTlsPeerRole role,
    const char *host) {
    WCHAR name[TRUST_HOST_UNITS];
    if (host && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, host, -1, name, TRUST_HOST_UNITS)) return false;
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
    if (!store) return false;
    const CERT_CONTEXT *leaf = NULL;
    bool complete = count != 0;
    for (size_t i = 0; complete && i < count; ++i)
        complete = chain[i].length <= MAXDWORD && CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING,
            chain[i].der, (DWORD)chain[i].length, CERT_STORE_ADD_ALWAYS, i ? NULL : &leaf);
    const CERT_CHAIN_CONTEXT *built = complete ? trust_chain(store, leaf, role) : NULL;
    const bool accepted = built && trust_policy(built, role, host ? name : NULL);
    if (built) CertFreeCertificateChain(built);
    if (leaf) CertFreeCertificateContext(leaf);
    CertCloseStore(store, 0);
    return accepted;
}
