/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xmcp_source.c - Compile a text that a client sent
 *
 * KEY CONCEPT:
 *   The session ends with the call, and no result depends on it.
 */
#include "xmcp_source.h"
#include "../../base/xresource_limits.h"
#include "../../module/xmodule_identity.h"
#include "../../toolchain/xcompiler_session.h"
#include "../../xir/xxir_source_corpus.h"
#include <string.h>

XR_FUNC XrCompileResourceLimits xmcp_source_default_limits(void) {
    return (XrCompileResourceLimits)XR_RESOURCE_SANDBOX_COMPILER_LIMITS;
}

XR_FUNC XrXirStatus xmcp_source_resource_status(XrCompileResourceStatus status) {
    switch (status) {
    case XR_COMPILE_RESOURCE_OK: return XR_XIR_OK;
    case XR_COMPILE_RESOURCE_MEMORY_LIMIT: return XR_XIR_MEMORY_LIMIT;
    case XR_COMPILE_RESOURCE_OUT_OF_MEMORY: return XR_XIR_OUT_OF_MEMORY;
    case XR_COMPILE_RESOURCE_OVERFLOW: return XR_XIR_OVERFLOW;
    case XR_COMPILE_RESOURCE_CANCELLED: return XR_XIR_CANCELLED;
    case XR_COMPILE_RESOURCE_DEADLINE: return XR_XIR_DEADLINE;
    case XR_COMPILE_RESOURCE_CLOCK_FAILURE: return XR_XIR_CLOCK_FAILURE;
    default: return XR_XIR_BAD_STRUCTURE;
    }
}

static XrXirStatus source_poll(const XmcpSourceRequest *request) {
    return request->control ? xmcp_source_resource_status(xr_compile_request_control_poll(request->control)) : XR_XIR_OK;
}
/* The caller frees the session also after a failure. */
static XrXirStatus source_open(const XmcpSourceRequest *request, XrModuleIdentityAuthority *authority,
    XrCompilerSession **session) {
    if (!request || !request->text || !request->module_id || !request->context || !request->context->resources)
        return XR_XIR_BAD_STRUCTURE;
    *authority = (XrModuleIdentityAuthority){XR_MODULE_IDENTITY_MEMORY, request->module_id, NULL};
    if (!xr_module_identity_authority_valid(authority)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = source_poll(request);
    if (status == XR_XIR_OK)
        status = xmcp_source_resource_status(xr_compile_session_new(request->context->resources, session));
    if (status == XR_XIR_OK && request->control)
        status = xmcp_source_resource_status(xr_compile_session_bind_request(*session, request->control));
    return status;
}

XR_FUNC XrXirStatus xmcp_source_check(const XmcpSourceRequest *request, XmcpSourceOwner *output) {
    if (!output || output->result.checked || output->result.snapshot ||
        !xr_xir_compile_source_failure_empty(&output->failure)) return XR_XIR_BAD_STRUCTURE;
    XrModuleIdentityAuthority authority;
    XrCompilerSession *session = NULL;
    XrXirStatus status = source_open(request, &authority, &session);
    if (status == XR_XIR_OK) {
        const XrXirSourceRequest input = {.session = session, .authority = &authority, .context = request->context,
            .linkage_kind = XR_XIR_PROGRAM, .target = xr_xir_target_host()};
        const XrXirSourceText text = {NULL, request->text, request->length};
        status = xr_xir_compile_source_check_text(&input, &text, &output->result, NULL, &output->failure);
    }
    xr_compile_session_free(session);
    if (status == XR_XIR_OK) {
        status = source_poll(request);
        if (status != XR_XIR_OK) xmcp_source_free(output);
    }
    return status;
}

static XrXirStatus source_find_text(XrCompileResources *resources, const XrModuleIdentityAuthority *authority,
    const XrXirTreeFactsView *view, uint32_t *text) {
    char *identity = NULL;
    const XrModuleStatus named = xr_compile_module_identity_from_logical(resources, authority, NULL, &identity);
    if (named != XR_MODULE_OK)
        return named == XR_MODULE_OUT_OF_MEMORY ? XR_XIR_OUT_OF_MEMORY :
            named == XR_MODULE_MEMORY_LIMIT ? XR_XIR_MEMORY_LIMIT : XR_XIR_BAD_STRUCTURE;
    uint32_t m = 0;
    while (m < view->module_count && strcmp(view->modules[m].identity, identity)) ++m;
    xr_compile_resources_free(identity);
    *text = m;
    return m < view->module_count ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}
XR_FUNC XrXirStatus xmcp_source_query(const XmcpSourceRequest *request, XrXirTreeFacts **facts, uint32_t *text) {
    if (!facts || *facts || !text) return XR_XIR_BAD_STRUCTURE;
    XrModuleIdentityAuthority authority;
    XrCompilerSession *session = NULL;
    XrXirStatus status = source_open(request, &authority, &session);
    if (status == XR_XIR_OK) {
        const XrXirSourceRequest entry = {.session = session, .authority = &authority, .context = request->context,
            .linkage_kind = XR_XIR_PROGRAM, .target = xr_xir_target_host()};
        const XrXirSourceText supplied = {NULL, request->text, request->length};
        const XrXirSourceCorpusRequest corpus = {.entry = &entry, .text = &supplied};
        status = xr_xir_compile_source_query_corpus(&corpus, facts, NULL);
    }
    xr_compile_session_free(session);
    if (status == XR_XIR_OK)
        status = source_find_text(request->context->resources, &authority,
            xr_xir_tree_facts_view(*facts), text);
    if (status == XR_XIR_OK) status = source_poll(request);
    if (status != XR_XIR_OK && *facts) {
        xr_xir_tree_facts_free(*facts);
        *facts = NULL;
    }
    return status;
}

XR_FUNC void xmcp_source_free(XmcpSourceOwner *owner) {
    if (!owner) return;
    xr_xir_compile_source_result_free(&owner->result);
    xr_xir_compile_source_failure_free(&owner->failure);
    memset(owner, 0, sizeof(*owner));
}
