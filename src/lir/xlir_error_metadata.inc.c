/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Licensed under the MIT License
 *
 * xlir_error_metadata.inc.c - Owned diagnostic metadata for a nominal error sum, in its LIR-key form
 *
 * KEY CONCEPT:
 *   An enum record names its variants and typed fields, and after each field
 *   whatever names a report needs from inside that field. A union record lists
 *   each member's type, then embeds each member's complete
 *   enum record in variant order, so a reader selects one by the union tag.
 */
#include "shared/xr_value_format_core.h"

typedef struct LirErrorMetadata {
    uint8_t *output;
    const uint8_t *expected;
    size_t count, capacity;
} LirErrorMetadata;

static bool lir_error_bytes(LirErrorMetadata *metadata,const void *data,size_t length) {
    if (length > metadata->capacity - metadata->count) return false;
    if (metadata->expected && memcmp(metadata->expected + metadata->count,data,length)) return false;
    if (metadata->output) memcpy(metadata->output + metadata->count,data,length);
    metadata->count+=length;
    return true;
}

static bool lir_error_u32(LirErrorMetadata *metadata,uint32_t value) {
    uint8_t raw[4] = {(uint8_t)value,(uint8_t)(value>>8),(uint8_t)(value>>16),(uint8_t)(value>>24)};
    return lir_error_bytes(metadata,raw,sizeof(raw));
}

static bool lir_error_name(LirErrorMetadata *metadata,const char *text,uint32_t length) {
    return lir_error_u32(metadata,length) && lir_error_bytes(metadata,text,length);
}

static bool lir_error_metadata(const XrLirModule *m,XrLirType type,LirErrorMetadata *metadata);
/* What a field of this type adds: the names that the value image lacks. A
 * type whose values an error cannot carry describes nothing and fails. */
static bool lir_error_value(const XrLirModule *m, XrLirType type, XrLirType element, int depth,
    LirErrorMetadata *metadata);

static bool lir_error_fields(const XrLirModule *m, XrLirType record, int depth, LirErrorMetadata *metadata) {
    XrLirRecordIdentity identity;
    const XrLirRecordField *fields;
    uint32_t count;
    if (xr_lir_record_identity(m,record,&identity) != XR_LIR_OK || !identity.name ||
        xr_lir_aggregate_fields(m,record,&fields,&count) != XR_LIR_OK ||
        !lir_error_name(metadata,identity.name,identity.name_length) || !lir_error_u32(metadata,count))
        return false;
    for (uint32_t f=0; f<count; ++f)
        if (!lir_error_value(m,fields[f].type,fields[f].array_element,depth+1,metadata)) return false;
    return true;
}

static bool lir_error_variants(const XrLirModule *m, XrLirType type, int depth, LirErrorMetadata *metadata) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m,type);
    if (xr_lir_error_union(m,type)) {
        if (!lir_error_u32(metadata,XR_ERROR_METADATA_UNION) || !lir_error_u32(metadata,row->variant_count)) return false;
        for (uint32_t v=0; v<row->variant_count; ++v)
            if (!lir_error_value(m,row->fields[row->variants[v].field_begin].type,XR_LIR_TYPE_INVALID,depth,metadata))
                return false;
        return true;
    }
    if (!row->record.name || !row->variant_count || !lir_error_u32(metadata,XR_ERROR_METADATA_ENUM) ||
        !lir_error_name(metadata,row->record.name,row->record.name_length) ||
        !lir_error_u32(metadata,row->variant_count)) return false;
    for (uint32_t v=0; v<row->variant_count; ++v) {
        XrLirSumVariant variant = row->variants[v];
        if (!lir_error_name(metadata,variant.name,variant.name_length) ||
            !lir_error_u32(metadata,variant.field_count)) return false;
        for (uint32_t f=0; f<variant.field_count; ++f) {
            XrLirRecordField field = row->fields[variant.field_begin+f];
            if (!lir_error_name(metadata,field.name,field.name_length) ||
                !lir_error_value(m,field.type,field.array_element,depth+1,metadata)) return false;
        }
    }
    return true;
}

static bool lir_error_value(const XrLirModule *m, XrLirType type, XrLirType element, int depth,
    LirErrorMetadata *metadata) {
    /* The rows of an Array of Arrays name the inner Array by a type of their own. */
    const XrLirType inner = xr_lir_array_inner_element(m,type);
    if (inner) return lir_error_value(m,XR_LIR_ARRAY,inner,depth,metadata);
    type = xr_lir_array_item_type(m,type);
    if (type == XR_LIR_STRING || type == XR_LIR_MAP_STRING_I64 || lir_pod_scalar(type) < XR_POD_SCALAR_COUNT ||
        xr_value_format_depth_exceeded(depth)) return true;
    if (type == XR_LIR_ARRAY) return lir_error_value(m,element,XR_LIR_TYPE_INVALID,depth+1,metadata);
    XrLirType payload = type;
    if (xr_lir_class_payload(m,type,&payload))
        return !xr_lir_class_storage(m,type) && lir_error_fields(m,payload,depth,metadata);
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m,type);
    if (!row) return false;
    switch (row->shape.kind) {
    case XR_LIR_TYPE_RECORD: return lir_error_fields(m,type,depth,metadata);
    case XR_LIR_TYPE_SUM: return lir_error_variants(m,type,depth,metadata);
    case XR_LIR_TYPE_NULLABLE:
        return lir_error_value(m,row->shape.element,xr_lir_nullable_array_element(m,type),depth,metadata);
    case XR_LIR_TYPE_SET: return lir_error_value(m,row->shape.element,XR_LIR_TYPE_INVALID,depth+1,metadata);
    case XR_LIR_TYPE_MAP:
        return lir_error_value(m,xr_lir_hash_key_type(m,type),XR_LIR_TYPE_INVALID,depth+1,metadata) &&
            lir_error_value(m,row->shape.element,xr_lir_map_value_array(m,type),depth+1,metadata);
    case XR_LIR_TYPE_TUPLE: {
        const XrLirRecordField *fields;
        uint32_t count;
        if (xr_lir_aggregate_fields(m,type,&fields,&count) != XR_LIR_OK) return false;
        for (uint32_t f=0; f<count; ++f)
            if (!lir_error_value(m,fields[f].type,fields[f].array_element,depth+1,metadata)) return false;
        return true;
    }
    default: return false;
    }
}
/* After the header: the union's type key, tag width and member count; then
 * each member's LIR key; then each member record. */
static bool lir_error_union_metadata(const XrLirModule *m,XrLirType type,LirErrorMetadata *metadata) {
    const XrLirRecordField *fields=NULL;
    const XrLirSumVariant *variants=NULL;
    uint32_t field_count=0,variant_count=0;
    if (!xr_lir_sum_variants(m,type,&fields,&field_count,&variants,&variant_count)) return false;
    uint32_t tag=xr_lir_sum_tag_size(variant_count);
    if (!lir_error_u32(metadata,XR_ERROR_METADATA_VERSION) || !lir_error_u32(metadata,XR_ERROR_METADATA_LIR_KEYS) ||
        !lir_error_u32(metadata,XR_ERROR_METADATA_UNION) || !lir_error_u32(metadata,type) ||
        !lir_error_u32(metadata,tag) ||
        !lir_error_u32(metadata,variant_count)) return false;
    for (uint32_t v=0;v<variant_count;++v) {
        XrLirRecordField member=fields[variants[v].field_begin];
        if (variants[v].field_count!=1 || !lir_error_u32(metadata,member.type) ||
            !lir_error_u32(metadata,member.array_element)) return false;
    }
    for (uint32_t v=0;v<variant_count;++v)
        if (xr_lir_error_union(m,fields[variants[v].field_begin].type) ||
            !lir_error_metadata(m,fields[variants[v].field_begin].type,metadata)) return false;
    return true;
}
static bool lir_error_metadata(const XrLirModule *m,XrLirType type,LirErrorMetadata *metadata) {
    if (xr_lir_error_union(m,type)) return lir_error_union_metadata(m,type,metadata);
    XrLirRecordIdentity key={0};
    const XrLirRecordField *fields=NULL;
    const XrLirSumVariant *variants=NULL;
    uint32_t field_count=0,variant_count=0;
    if (!xr_lir_error_sum_identity(m,type,&key) ||
        !xr_lir_sum_variants(m,type,&fields,&field_count,&variants,&variant_count)) return false;
    uint32_t tag=xr_lir_sum_tag_size(variant_count);
    if (!lir_error_u32(metadata,XR_ERROR_METADATA_VERSION) || !lir_error_u32(metadata,XR_ERROR_METADATA_LIR_KEYS) ||
        !lir_error_u32(metadata,XR_ERROR_METADATA_ENUM) || !lir_error_u32(metadata,type) ||
        !lir_error_u32(metadata,tag) ||
        !lir_error_u32(metadata,variant_count) || !lir_error_u32(metadata,key.argument_count) ||
        !lir_error_name(metadata,key.module,key.module_length) || !lir_error_name(metadata,key.name,key.name_length))
        return false;
    for (uint32_t a=0;a<key.argument_count;++a)
        if (!lir_error_u32(metadata,key.arguments[a].type) || !lir_error_u32(metadata,key.arguments[a].array_element))
            return false;
    for (uint32_t v=0;v<variant_count;++v) {
        XrLirSumVariant variant=variants[v];
        if (!lir_error_name(metadata,variant.name,variant.name_length) || !lir_error_u32(metadata,variant.field_count))
            return false;
        for (uint32_t f=0;f<variant.field_count;++f) {
            XrLirRecordField field=fields[variant.field_begin+f];
            /* The LIR key; each backend rewrites it to its own image type id
             * and offset. */
            if (!lir_error_u32(metadata,field.type) || !lir_error_u32(metadata,field.array_element) ||
                !lir_error_name(metadata,field.name,field.name_length))
                return false;
            if (!lir_error_value(m,field.type,field.array_element,1,metadata)) return false;
        }
    }
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    return row && lir_error_u32(metadata, row->error_sendable ? 1u : 0u);
}

XrLirStatus xr_lir_error_literal(XrLirModule *m,XrLirType type,XrLirLiteral *output) {
    LirErrorMetadata measure={.capacity=SIZE_MAX};
    if (!lir_error_metadata(m,type,&measure)) return XR_LIR_INVALID_ARGUMENT;
    uint8_t *bytes=lir_allocate(m,measure.count,1);
    if (!bytes) return m->failure;
    LirErrorMetadata write={.output=bytes,.capacity=measure.count};
    bool good=lir_error_metadata(m,type,&write) && write.count==measure.count;
    XrLirStatus status=good ? xr_lir_add_literal(m,bytes,write.count,output) : XR_LIR_VERIFY_ERROR;
    xr_free(bytes);
    return status;
}

bool xr_lir_error_literal_matches(const XrLirModule *m,XrLirType type,uint32_t literal) {
    if (!literal || literal>m->literal_count) return false;
    const XrLirLiteralData *data=&m->literals[literal-1];
    LirErrorMetadata read={.expected=data->bytes,.capacity=data->length};
    return lir_error_metadata(m,type,&read) && read.count==data->length;
}
