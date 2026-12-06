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

/* The declarations are optional for packets produced before these readers
 * existed. Their exact identity and closed signatures are authenticated. */
#define XR_XIR_JSON_ARRAY_READERS(X) \
    X(STRING, XR_XIR_STRING, "jsonParseStringArrayDocument") \
    X(I64, XR_XIR_I64, "jsonParseIntegerArrayDocument") \
    X(F64, XR_XIR_F64, "jsonParseFloatArrayDocument")

enum {
#define XR_XIR_JSON_ARRAY_READER(name, element, declaration) XR_XIR_JSON_ARRAY_READER_##name,
    XR_XIR_JSON_ARRAY_READERS(XR_XIR_JSON_ARRAY_READER)
#undef XR_XIR_JSON_ARRAY_READER
    XR_XIR_JSON_ARRAY_READER_COUNT
};

/* Ordinals refer to the owning Checked module before specialization. */
typedef struct XrXirJsonCodecSite {
    uint32_t caller, instruction;
    uint32_t integer_reader, float_reader, bool_reader, string_reader;
    uint32_t array_readers[XR_XIR_JSON_ARRAY_READER_COUNT]; /* One-based, zero when absent. */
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
