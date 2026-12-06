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

#include "xxir_constraint_proof.h"

#define XR_XIR_JSON_PARSE_DOCUMENT "json/scalar-document-decoding.xr"
#define XR_XIR_JSON_REST_DOCUMENT "json/record-with-rest.xr"

/* The declarations are optional for packets produced before these readers
 * existed. Their exact identity and closed signatures are authenticated. */
#define XR_XIR_JSON_SPECIAL_READERS(X) \
    X(STRING_ARRAY, ARRAY, XR_XIR_STRING, "jsonParseStringArrayDocument") \
    X(I64_ARRAY, ARRAY, XR_XIR_I64, "jsonParseIntegerArrayDocument") \
    X(F64_ARRAY, ARRAY, XR_XIR_F64, "jsonParseFloatArrayDocument") \
    X(I64_NULLABLE, NULLABLE, XR_XIR_I64, "jsonParseNullableIntegerDocument") \
    X(STRING_NULLABLE, NULLABLE, XR_XIR_STRING, "jsonParseNullableStringDocument") \
    X(BOOL_NULLABLE, NULLABLE, XR_XIR_BOOL, "jsonParseNullableBoolDocument") \
    X(F64_NULLABLE, NULLABLE, XR_XIR_F64, "jsonParseNullableFloatDocument") \
    X(VALUE, EXACT, XR_XIR_JSON_VALUE, "jsonParseValueDocument") \
    X(OBJECT, STRING_MAP, XR_XIR_JSON_VALUE, "jsonParseObjectDocument") \
    X(BOOL_ARRAY, ARRAY, XR_XIR_BOOL, "jsonParseBoolArrayDocument") \
    X(I64_MAP, STRING_MAP, XR_XIR_I64, "jsonParseIntegerMapDocument") \
    X(I64_MAP_NULLABLE, STRING_MAP_NULLABLE, XR_XIR_I64, "jsonParseNullableIntegerMapDocument") \
    X(VALUE_ARRAY, ARRAY, XR_XIR_JSON_VALUE, "jsonParseValueArrayDocument") \
    X(OBJECT_NULLABLE, STRING_MAP_NULLABLE, XR_XIR_JSON_VALUE, "jsonParseNullableObjectDocument") \
    X(VALUE_NULLABLE, NULLABLE, XR_XIR_JSON_VALUE, "jsonParseNullableValueDocument") \
    X(VALUE_ARRAY_NULLABLE, ARRAY_NULLABLE, XR_XIR_JSON_VALUE, "jsonParseNullableValueArrayDocument") \
    X(STRING_MAP, STRING_MAP, XR_XIR_STRING, "jsonParseStringMapDocument") \
    X(STRING_MAP_NULLABLE, STRING_MAP_NULLABLE, XR_XIR_STRING, "jsonParseNullableStringMapDocument") \
    X(BOOL_MAP, STRING_MAP, XR_XIR_BOOL, "jsonParseBoolMapDocument") \
    X(BOOL_MAP_NULLABLE, STRING_MAP_NULLABLE, XR_XIR_BOOL, "jsonParseNullableBoolMapDocument") \
    X(F64_MAP, STRING_MAP, XR_XIR_F64, "jsonParseFloatMapDocument") \
    X(F64_MAP_NULLABLE, STRING_MAP_NULLABLE, XR_XIR_F64, "jsonParseNullableFloatMapDocument") \
    X(STRING_ARRAY_NULLABLE, ARRAY_NULLABLE, XR_XIR_STRING, "jsonParseNullableStringArrayDocument") \
    X(I64_ARRAY_NULLABLE, ARRAY_NULLABLE, XR_XIR_I64, "jsonParseNullableIntegerArrayDocument") \
    X(BOOL_ARRAY_NULLABLE, ARRAY_NULLABLE, XR_XIR_BOOL, "jsonParseNullableBoolArrayDocument") \
    X(F64_ARRAY_NULLABLE, ARRAY_NULLABLE, XR_XIR_F64, "jsonParseNullableFloatArrayDocument")

enum {
#define XR_XIR_JSON_SPECIAL_READER(name, container, element, declaration) XR_XIR_JSON_SPECIAL_READER_##name,
    XR_XIR_JSON_SPECIAL_READERS(XR_XIR_JSON_SPECIAL_READER)
#undef XR_XIR_JSON_SPECIAL_READER
    XR_XIR_JSON_SPECIAL_READER_COUNT
};

/* Ordinals refer to the owning Checked module before specialization. */
typedef struct XrXirJsonCodecSite {
    uint32_t caller, instruction;
    uint32_t integer_reader, float_reader, bool_reader, string_reader;
    uint32_t special_readers[XR_XIR_JSON_SPECIAL_READER_COUNT]; /* One-based, zero when absent. */
} XrXirJsonCodecSite;

/* Coordinates in the current Checked owner. The exact nominal schema and
 * the receiving reader's signature distinguish the three reading paths. */
typedef struct XrXirJsonRecordReader {
    uint32_t module, function;
    XrXirType result;
} XrXirJsonRecordReader;

XR_FUNC XrXirStatus xir_json_record_readers_attach(XrXirConstruction *construction,
    const XrXirJsonRecordReader *readers, uint32_t count, XrCompileRequestControl *control);
XR_FUNC const XrXirJsonRecordReader *xir_json_record_readers(const XrXirConstruction *construction, uint32_t *count);
XR_FUNC XrXirStatus xir_json_record_readers_verify(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirConstruction *construction, XrCompileRequestControl *control);

/* Direct Source construction and checked reception authenticate the same
 * concrete constructor declaration. The checked path also replays the field
 * and default facts from the owner that survives source retirement. */
XR_FUNC XrXirStatus xir_json_class_constructor_signature(const XrXirModule *module,
    uint32_t caller, XrXirType type, uint32_t constructor, const char **reason);
XR_FUNC XrXirStatus xir_json_class_constructor_prove(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction,
    XrXirType type, uint32_t constructor, XrCompileRequestControl *control);

/* A closed class can use the exact generic parser chain only through its
 * declaration module's verified reader. */
XR_FUNC uint32_t xir_json_forwarder_result_parameter(const XrXirModule *module, uint32_t forwarder);
XR_FUNC uint32_t xir_json_class_forwarder_result_parameter(const XrXirModule *module, uint32_t forwarder);
XR_FUNC uint32_t xir_json_class_materialized_parameter(const XrXirModule *module, uint32_t forwarder);
XR_FUNC bool xir_json_class_materialized_forwarder(const XrXirModule *module, uint32_t forwarder);
XR_FUNC bool xir_json_forwarder_argument(const XrXirModule *module, uint32_t caller,
    const XrXirInstruction *call, uint32_t parameter, XrXirType *argument);
XR_FUNC bool xir_json_class_forwarder_access(const XrXirModule *module, uint32_t caller,
    uint32_t forwarder);
XR_FUNC XrXirStatus xir_json_class_forwarder_prove(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirJsonCodecSite *site, uint32_t forwarder,
    XrCompileRequestControl *control);
XR_FUNC XrXirStatus xir_json_class_reader_prove(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction, XrXirType type,
    uint32_t target, XrCompileRequestControl *control);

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
enum { XR_XIR_JSON_DECODE_SCALAR_COUNT = 4, XR_XIR_JSON_DECODE_EXACT_COUNT = 15 };
typedef struct XrXirJsonDecodeProviders {
    uint32_t exact[XR_XIR_JSON_DECODE_EXACT_COUNT];
    uint32_t nullable[XR_XIR_JSON_DECODE_EXACT_COUNT];
} XrXirJsonDecodeProviders;
/* Each provider is scoped to the canonical reader module, input carrier and
 * exact result. Nullable targets retain both layers of the optional result. */
XR_FUNC XrXirStatus xir_json_decode_exact_providers(const XrXirModule *, const XrXirConstruction *,
    uint32_t caller, XrXirOp mode, XrXirJsonDecodeProviders *, XrCompileRequestControl *);
XR_FUNC uint32_t xir_json_decode_exact_provider(const XrXirTypes *, XrXirType result, XrXirOp mode,
    const XrXirJsonDecodeProviders *);
XR_FUNC XrXirStatus xir_json_decode_exact_dispatch(const XrXirModule *, const XrXirTypes *actual_types,
    const XrXirConstruction *, uint32_t caller, XrXirType result, XrXirOp mode, uint32_t *selected,
    XrCompileRequestControl *);
XR_FUNC XrXirStatus xir_json_decode_policy(const XrXirModule *, const XrXirConstruction *,
    uint32_t caller, XrXirType *policy);
XR_FUNC XrXirOp xir_json_record_reader_kind(const XrXirModule *, const XrXirJsonRecordReader *);
XR_FUNC XrXirStatus xir_json_materialized_dispatch(const XrXirModule *, const XrXirTypes *actual_types,
    const XrXirConstruction *, uint32_t caller, XrXirOp kind, XrXirType result, uint32_t *selected,
    XrCompileRequestControl *);
/* An exact record can select its declaration module's checked reader. */
XR_FUNC bool xir_json_record_reader_owns_result(const XrXirModule *module, const XrXirJsonRecordReader *reader);
XR_FUNC bool xir_json_integer_array_reader_owns_result(const XrXirModule *, const XrXirJsonCodecSite *,
    const XrXirJsonRecordReader *);
XR_FUNC bool xir_json_integer_array_decoder_owns_result(const XrXirModule *, const XrXirJsonCodecSite *,
    const XrXirJsonRecordReader *);
XR_FUNC XrXirType xir_json_nullable_record_payload(const XrXirTypes *, XrXirType result);
XR_FUNC XrXirType xir_json_with_rest_payload(const XrXirTypes *, XrXirType result);
XR_FUNC uint32_t xir_json_rest_provider(const XrXirModule *, uint32_t caller);
XR_FUNC uint32_t xir_json_rest_forwarder_parameter(const XrXirModule *, uint32_t forwarder);
XR_FUNC bool xir_json_rest_forwarder_body(const XrXirModule *, uint32_t forwarder);
XR_FUNC XrXirStatus xir_json_rest_dispatch(const XrXirModule *, const XrXirTypes *,
    const XrXirConstruction *, uint32_t caller, XrXirType result, uint32_t *selected, XrCompileRequestControl *);
XR_FUNC XrXirStatus xir_json_codec_dispatch(const XrXirModule *module, const XrXirTypes *actual_types,
    const XrXirConstruction *construction, uint32_t caller, uint32_t instruction, XrXirType result,
    uint32_t *selected, uint32_t *arguments);
/* Re-derive cross-module authority for the exact selected closed call. */
XR_FUNC XrXirStatus xir_json_record_call_authorized(const XrXirModule *module, uint32_t caller,
    uint32_t instruction, uint32_t target, bool *authorized);

#endif // XXIR_JSON_CODEC_SELECTION_H
