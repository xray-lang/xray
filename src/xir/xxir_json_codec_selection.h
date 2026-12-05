/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_json_codec_selection.h - Checked binding for ordinary JSON scalar readers
 */
#ifndef XXIR_JSON_CODEC_SELECTION_H
#define XXIR_JSON_CODEC_SELECTION_H

#include "xxir.h"

#define XR_XIR_JSON_PARSE_DOCUMENT "json/scalar-document-decoding.xr"

/* Ordinals refer to the owning Checked module before specialization. */
typedef struct XrXirJsonCodecSite {
    uint32_t caller, instruction;
    uint32_t integer_reader, float_reader, bool_reader, string_reader;
    uint32_t string_array_reader; /* One-based, zero for a scalar-only artifact. */
} XrXirJsonCodecSite;

/* The producer records the site before publishing its construction owner. */
XR_FUNC XrXirStatus xir_json_codec_site_attach(XrXirConstruction *construction,
    XrXirJsonCodecSite site);
XR_FUNC const XrXirJsonCodecSite *xir_json_codec_site(const XrXirConstruction *construction);
XR_FUNC const XrXirJsonCodecSite *xir_json_codec_site_at(const XrXirConstruction *construction,
    uint32_t caller, uint32_t instruction);

/* After common declaration and type validation, check the provider identity
 * and the exact closed signatures of its readers. */
XR_FUNC XrXirStatus xir_json_codec_site_signature(const XrXirModule *module,
    const XrXirJsonCodecSite *site);
XR_FUNC XrXirStatus xir_json_codec_site_default(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirJsonCodecSite *site);

/* Selection retains the verified operands and both ordinary invoke edges. */
XR_FUNC XrXirStatus xir_json_codec_select_reader(const XrXirTypes *types, const XrXirJsonCodecSite *site,
    XrXirType result, uint32_t *selected);

#endif // XXIR_JSON_CODEC_SELECTION_H
