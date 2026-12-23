/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_checked.c - Bounded canonical Checked serialization and re-admission
 *
 * KEY CONCEPT:
 *   One field traversal owns the wire schema; decoding publishes only after
 *   independent semantic verification of fully owned data.
 */
#include "xxir_checked.h"
#include "../types/xcompile_memory.h"
#include "../types/xty_nominal.h"
#include "../types/xty_pool.h"
#include "../types/xty_interface.h"
#include "xxir_implementation.h"
#include "xxir_internal.h"
#include "../base/xmalloc.h"
#include "../base/xsha256.h"

#include "xxir_checked_codec.inc.c"

void xr_xir_compile_checked_packet_free(XrXirCheckedPacket *packet) {
    if (packet) { xr_compile_resources_free(packet->bytes); *packet = (XrXirCheckedPacket) {0}; }
}
XR_FUNC XrXirStatus xir_checked_library_ranges_verify(const XrXirArtifact *artifact,
    XrCompileRequestControl *control) {
    if (!artifact || artifact->module.stage != XR_XIR_CHECKED ||
        artifact->module.linkage_kind != XR_XIR_LIBRARY || artifact->evaluation_only)
        return XR_XIR_BAD_STAGE;
    return checked_source_ranges_validate(artifact, true, control);
}

static XrXirStatus checked_write_mode(const XrXirArtifact *artifact, XrXirCheckedPacket *output,
    XrXirDiagnostic *diagnostic, bool require_library_ranges, XrCompileRequestControl *control) {
    if (!artifact) return XR_XIR_BAD_STRUCTURE;
    if (!output || output->bytes || output->length) return checked_error(XR_XIR_BAD_STRUCTURE, diagnostic);

    if (!artifact || artifact->module.stage != XR_XIR_CHECKED)
        return checked_error(XR_XIR_BAD_STAGE, diagnostic);
    if (xir_artifact_is_evaluation(artifact)) return checked_error(XR_XIR_BAD_STAGE,diagnostic);
    XrXirStatus status=control?xir_compile_resource_status(xr_compile_request_control_poll(control)):XR_XIR_OK;
    if (status!=XR_XIR_OK) return checked_error(status,diagnostic);
    status = xir_artifact_verify(artifact,diagnostic,control);
    if (status != XR_XIR_OK) return status;
    status = checked_source_ranges_validate(artifact, require_library_ranges, control);
    if (status != XR_XIR_OK) return checked_error(status, diagnostic);
    return checked_encode(artifact, output, diagnostic, control);
}
XR_FUNC XrXirStatus xir_checked_write(const XrXirArtifact *artifact, XrXirCheckedPacket *output,
    XrXirDiagnostic *diagnostic, XrCompileRequestControl *control) {
    return checked_write_mode(artifact, output, diagnostic, false, control);
}
XR_FUNC XrXirStatus xr_xir_compile_checked_write(const XrXirArtifact *artifact,
    XrXirCheckedPacket *output, XrXirDiagnostic *diagnostic) {
    return checked_write_mode(artifact, output, diagnostic, true, NULL);
}
static XrXirStatus checked_read_mode(const XrXirCompileContext *compile_context,const void *bytes,size_t length,
    XrXirArtifact **output,XrXirDiagnostic *diagnostic,bool evaluation,bool require_library_ranges,
    XrCompileRequestControl *control) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    if (!output || *output) return checked_error(XR_XIR_BAD_STRUCTURE, diagnostic);

    XrXirCompileContext limits = *budget;
    if (!bytes || length < 64) return checked_error(XR_XIR_BAD_STRUCTURE, diagnostic);

    CheckedCursor c = {bytes, NULL, 8, length, limits.limits, limits, XR_XIR_OK, true, NULL, 0, {0}};
    XrXirArtifact *artifact = NULL;
    if (memcmp(bytes,evaluation?"XRCEV\0\0\0":"XRCHK\0\0\0",8)) { c.status=XR_XIR_BAD_STRUCTURE; goto decode_failure; }
    uint32_t schema = checked_u32(&c,0), contract = checked_u32(&c,0);
    uint32_t stage = checked_u32(&c,0), target_word = checked_u32(&c,0);
    uint64_t payload = checked_integer(&c,0,8);
    if (c.status != XR_XIR_OK) goto decode_failure;
    if (schema != (evaluation ? XR_XIR_EVALUATION_SCHEMA : XR_XIR_CHECKED_SCHEMA) ||
        contract != XR_XIR_CHECKED_CONTRACT || payload != length - 64) {
        c.status=XR_XIR_BAD_STRUCTURE; goto decode_failure;
    }
    if (stage != XR_XIR_CHECKED) { c.status=XR_XIR_BAD_STAGE; goto decode_failure; }
    c.status=xir_receive_poll(control);
    if (c.status!=XR_XIR_OK) goto decode_failure;
    c.control=control;
    /* Hash reads length-32 bytes; comparing the stored digest reads another 32. */
    uint8_t digest[32];c.status=checked_digest(bytes,length,digest,control);
    if (c.status!=XR_XIR_OK) goto decode_failure;
    if (memcmp(digest,(const uint8_t *)bytes+32,32)) { c.status=XR_XIR_BAD_STRUCTURE; goto decode_failure; }
    c.target = (XrXirTarget){target_word & 255u, (target_word >> 8) & 255u, target_word >> 16};
    if (!xr_xir_target_is_host(&c.target)) { c.status=XR_XIR_BAD_LAYOUT; goto decode_failure; }
    artifact=xir_type_copy_zero(compile_context,1,sizeof(*artifact),&allocation_status,control);
    if (!artifact) { c.status=allocation_status; goto decode_failure; }
    artifact->module.stage=XR_XIR_CHECKED; artifact->context=limits;artifact->evaluation_only=evaluation?1u:0u;
    artifact->target=c.target;
    c.position=64;
    XirEvaluationRoot root={0};
    if (evaluation) { root.caller=checked_u32(&c,0);root.instruction=checked_u32(&c,0);root.callee=checked_u32(&c,0); }
    checked_module(&c,&artifact->module,&artifact->construction,evaluation?XR_XIR_EVIDENCE_EVALUATION:XR_XIR_EVIDENCE_INSTANCE);
    if (!evaluation && artifact->module.linkage_kind == XR_XIR_LIBRARY)
        checked_source_ranges(&c, &artifact->source_ranges);
    if (evaluation && c.status==XR_XIR_OK) {
        if (!xir_effect_evidence_is_evaluation(&artifact->module)) c.status=XR_XIR_BAD_STAGE;
        else ((XrXirProvenance *)artifact->module.provenance)->evaluation=root;
    }
    if (c.status==XR_XIR_OK && c.position!=length) c.status=XR_XIR_BAD_STRUCTURE;
    if (c.status==XR_XIR_OK)
        c.status=checked_source_ranges_validate(artifact, require_library_ranges, control);
    if (c.status!=XR_XIR_OK) goto decode_failure;
    /* Decoding and semantic verification share the allocation owner. */

    c.status=xir_source_facts_prepare_decoded(artifact,diagnostic,control);
    if (c.status==XR_XIR_OK) c.status=xir_artifact_verify(artifact,diagnostic,control);
    if (c.status==XR_XIR_OK) c.status=xir_receive_poll(control);

    if (c.status!=XR_XIR_OK) { xr_xir_compile_artifact_free(artifact); return c.status; }
    *output=artifact;
    return XR_XIR_OK;
decode_failure:
    xr_xir_compile_artifact_free(artifact);
    return checked_error(c.status,diagnostic);
}
XR_FUNC XrXirStatus xr_xir_compile_checked_read(const XrXirCompileContext *context,const void *bytes,size_t length,
    XrXirArtifact **output,XrXirDiagnostic *diagnostic) {
    return checked_read_mode(context,bytes,length,output,diagnostic,false,true,NULL);
}
XR_FUNC XrXirStatus xir_checked_read(const XrXirCompileContext *context,const void *bytes,size_t length,
    XrXirArtifact **output,XrXirDiagnostic *diagnostic,XrCompileRequestControl *control) {
    return checked_read_mode(context,bytes,length,output,diagnostic,false,false,control);
}
XR_FUNC XrXirStatus xir_evaluation_read(const XrXirCompileContext *context,const void *bytes,size_t length,
    XrXirArtifact **output,XrXirDiagnostic *diagnostic, XrCompileRequestControl *control) {
    return checked_read_mode(context,bytes,length,output,diagnostic,true,false,control);
}
XR_FUNC XrXirStatus xir_evaluation_write(const XrXirArtifact *artifact,XrXirCheckedPacket *output,
    XrXirDiagnostic *diagnostic, XrCompileRequestControl *control) {
    if (!artifact || !output || output->bytes || output->length) return checked_error(XR_XIR_BAD_STRUCTURE,diagnostic);
    if (artifact->module.stage!=XR_XIR_CHECKED || !artifact->evaluation_only ||
        !xir_effect_evidence_is_evaluation(&artifact->module)) return checked_error(XR_XIR_BAD_STAGE,diagnostic);
    XrXirStatus status=xir_receive_poll(control);
    if (status==XR_XIR_OK) status=checked_source_ranges_validate(artifact,false,control);
    if (status==XR_XIR_OK) status=xir_artifact_verify(artifact,diagnostic,control);
    return status==XR_XIR_OK?checked_evaluation_encode(artifact,output,diagnostic,control):status;
}
