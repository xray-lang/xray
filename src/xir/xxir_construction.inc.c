/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_construction.inc.c - Receiving-owner construction allocation and cloning
 *
 * KEY CONCEPT:
 *   A live immutable input may use another ledger; every receiving copy is charged.
 */
#include "../types/xty_receive_control.h"
#include "xxir_comptime_construction.inc.c"
#include "../shared/xr_utf8_core.h"
#include "xxir_constant_key.h"
#include "xxir_json_codec_selection.inc.c"
typedef struct ConstructionUtf8Read {
    XrCompileRequestControl *control;
    XrXirStatus status;
    uint32_t bytes;
} ConstructionUtf8Read;
static int construction_utf8_read(void *context,const uint8_t *address,uint8_t *output) {
    ConstructionUtf8Read *read=context;
    if (read->bytes==4096) {
        read->status=xir_receive_poll(read->control);
        if (read->status!=XR_XIR_OK) return 0;
        read->bytes=0;
    }
    *output=*address;++read->bytes;
    return 1;
}
static XrXirStatus construction_name_utf8(const char *name,size_t bytes,
    XrCompileRequestControl *control) {
    ConstructionUtf8Read read={control,xir_receive_poll(control),0};
    if (read.status!=XR_XIR_OK) return read.status;
    XrUtf8ScanResult result;
    if (!xr_utf8_core_scan_strict_read((const uint8_t *)name,bytes,
            construction_utf8_read,&read,&result)) return read.status;
    if (result.error!=XR_UTF8_OK) return XR_XIR_BAD_STRUCTURE;
    return xir_receive_poll(control);
}
static XrXirStatus construction_slots_shape(const XrXirCompileContext *context,
    const XrXirSlotFacts *slots,XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(context) || !slots || (!!slots->rows!=!!slots->count))
        return XR_XIR_BAD_STRUCTURE;

    uint32_t progress=0;
    for (uint32_t s=0;s<slots->count;++s) {

        const XrXirSlotFact *row=&slots->rows[s];
        if (row->slot!=s || !row->name || !row->name_length || row->exported>1 || !xir_constant_key_header(row->constant_key))
            return XR_XIR_BAD_STRUCTURE;

        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        status=xir_receive_nul_free(control,row->name,row->name_length);if (status!=XR_XIR_OK) return status;
        status=construction_name_utf8(row->name,row->name_length,control);
        if (status!=XR_XIR_OK) return status;
        status=xir_constant_key_utf8(row->constant_key,control);if(status!=XR_XIR_OK)return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus construction_slots_copy(const XrXirCompileContext *context,
    const XrXirSlotFacts *input,XrXirSlotFacts *output,XrCompileRequestControl *control) {
    XrXirStatus status=XR_XIR_OK;
    XrXirSlotFact *rows=input->count?xir_type_copy_zero(context,input->count,sizeof(*rows),&status,control):NULL;
    if (status!=XR_XIR_OK) return status;
    output->rows=rows;output->count=input->count;
    uint32_t progress=0;
    for (uint32_t s=0;s<input->count;++s) {
        status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        rows[s]=input->rows[s];rows[s].name=NULL;rows[s].constant_key.string.bytes=NULL;
        rows[s].name=xir_type_copy_bytes(context,input->rows[s].name,rows[s].name_length,1,&status,control);
        if (status!=XR_XIR_OK) return status;
        if(input->rows[s].constant_key.string.length) {
            rows[s].constant_key.string.bytes=xir_type_copy_bytes(context,input->rows[s].constant_key.string.bytes,
                rows[s].constant_key.string.length,1,&status,control);
            if(status!=XR_XIR_OK)return status;
        }
    }
    return XR_XIR_OK;
}
/* Dense immutable facts share the same receiving Compile owner as the graph. */
static XrXirStatus construction_rows_shape(const XrXirCompileContext *context,
    const XrXirTypes *types, const XrXirConstructionRow *rows, uint32_t count,XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(context) || (!!rows != !!count)) return XR_XIR_BAD_STRUCTURE;

    const XrXirNominalTable *table = types ? types->nominals : NULL;
    uint32_t expected = table && table->declarations ? table->count : 0;
    if (count != expected) return XR_XIR_BAD_STRUCTURE;
    uint32_t progress=0;
    for (uint32_t n = 0; n < count; ++n) {
        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        if (rows[n].field_count != table->declarations[n].field_count ||
            (!!rows[n].field_initializers != !!rows[n].field_count)) return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
static XrXirStatus construction_materialization_shape(
    const XrXirTypes *types,const XrXirMaterializationBinding *bindings,uint32_t count,XrCompileRequestControl *control) {
    if (!!bindings!=!!count) return XR_XIR_BAD_STRUCTURE;
    const XrXirNominalTable *table=types?types->nominals:NULL;
    uint32_t progress=0;
    for (uint32_t i=0;i<count;++i) {
        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        const XrXirMaterializationBinding *row=&bindings[i];
        /* Ordinals belong to the complete input, not the receiver's remaining
         * quotas. Full checking bounds each coordinate against its actual body. */
        if (!table || row->nominal>=table->count || row->caller==row->function) return XR_XIR_BAD_STRUCTURE;
        if (i && (bindings[i-1].caller>row->caller || (bindings[i-1].caller==row->caller &&
                bindings[i-1].instruction>=row->instruction))) return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
static XrXirStatus construction_returns_shape(const XrXirTypes *types,
    const XrXirBorrowReturns *table,XrCompileRequestControl *control) {
    if (!table) return XR_XIR_OK;
    if (!!table->rows!=!!table->count) return XR_XIR_BAD_STRUCTURE;
    uint32_t progress=0;
    for (uint32_t i=0;i<table->count;++i) {
        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        const XrXirBorrowReturn *row=&table->rows[i];
        if (!types || !types->nominals || row->nominal>=types->nominals->count ||
            row->receiver || row->field || (i && table->rows[i-1].function>=row->function) ||
            (row->native_callable!=XR_NATIVE_CALLABLE_BUFFER_AS_BYTES &&
             row->native_callable!=XR_NATIVE_CALLABLE_BUFFER_BORROW_PTR)) return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
XR_FUNC void xr_xir_compile_construction_free(XrXirConstruction *construction) {
    if (!construction) return;
    for (uint32_t n = 0; construction->rows && n < construction->count; ++n)
        xr_compile_resources_free((void *)construction->rows[n].field_initializers);
    xr_compile_resources_free(construction->rows);
    xr_compile_resources_free(construction->kinds);
    xr_compile_resources_free(construction->materializations);
    xr_compile_resources_free((void *)construction->borrow_returns.rows);
    xr_compile_resources_free(construction->json_record_readers);
    for (uint32_t b=0;b<construction->comptime.binding_count;++b)
        xr_compile_resources_free((void *)construction->comptime.bindings[b].arguments);
    xr_compile_resources_free((void *)construction->comptime.bindings);
    xr_compile_resources_free((void *)construction->comptime.sites);
    for (uint32_t s=0;s<construction->slots.count;++s) {
        xr_compile_resources_free((void *)construction->slots.rows[s].name);
        xr_compile_resources_free((void *)construction->slots.rows[s].constant_key.string.bytes);
    }
    xr_compile_resources_free((void *)construction->slots.rows);
    xr_compile_resources_free(construction);
}
XR_FUNC XrXirStatus xr_xir_compile_construction_new_v6(const XrXirCompileContext *context,
    const XrXirTypes *types, const XrXirConstructionSpec *input,
    const XrXirSlotFacts *complete_slots, XrXirConstruction **output, XrCompileRequestControl *control) {
    if (!output || *output || !input) return XR_XIR_BAD_STRUCTURE;
    const XrXirConstructionRow *rows=input->rows;uint32_t count=input->count;
    XrXirStatus status = construction_rows_shape(context, types, rows, count,control);
    if (status==XR_XIR_OK) status=construction_materialization_shape(types,
        input->materializations,input->materialization_count,control);
    if (status==XR_XIR_OK) status=comptime_storage_shape(context,input->comptime,control);
    if (status==XR_XIR_OK) status=construction_slots_shape(context,complete_slots,control);
    if (status==XR_XIR_OK) status=construction_returns_shape(types,input->borrow_returns,control);
    if (status != XR_XIR_OK) return status;
    status=xir_receive_poll(control);if (status!=XR_XIR_OK) return status;
    XrXirConstruction *owned = xir_type_copy_zero(context, 1, sizeof(*owned), &status,control);
    if (!owned) return status;
    owned->context = *context;
    owned->rows = count ? xir_type_copy_zero(context, count, sizeof(*owned->rows), &status,control) : NULL;
    owned->count = count;
    if (status == XR_XIR_OK && count)
        owned->kinds = xir_type_copy_zero(context, count, sizeof(*owned->kinds), &status,control);
    if (status != XR_XIR_OK) goto failed;
    uint32_t progress=0;
    for (uint32_t n = 0; n < count; ++n) {
        status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) goto failed;
        XrXirConstructionRow *to = &owned->rows[n];
        owned->kinds[n] = types->nominals->declarations[n].kind;
        to->default_initializer = rows[n].default_initializer;
        to->field_count = rows[n].field_count;
        uint64_t bytes = (uint64_t)to->field_count * sizeof(uint32_t);
        if (bytes > SIZE_MAX) { status = XR_XIR_BUDGET; goto failed; }
        if (bytes) {
            to->field_initializers = xir_type_copy_bytes(context, rows[n].field_initializers,
                (size_t)bytes,1,&status,control);
            if (!to->field_initializers) goto failed;
        }
    }
    if (input->materialization_count) {
        uint64_t bytes=(uint64_t)input->materialization_count*sizeof(*input->materializations);
        if (bytes>SIZE_MAX) { status=XR_XIR_BUDGET;goto failed; }
        owned->materializations=xir_type_copy_bytes(context,input->materializations,(size_t)bytes,1,&status,control);
        if (!owned->materializations) goto failed;
        owned->materialization_count=input->materialization_count;
    }
    status=comptime_storage_copy(context,input->comptime,&owned->comptime,control);
    if (status==XR_XIR_OK) status=construction_slots_copy(context,complete_slots,&owned->slots,control);
    if (status==XR_XIR_OK && input->borrow_returns && input->borrow_returns->count) {
        owned->borrow_returns.rows=xir_type_copy_bytes(context,input->borrow_returns->rows,
            input->borrow_returns->count,sizeof(*input->borrow_returns->rows),&status,control);
        if (status==XR_XIR_OK) owned->borrow_returns.count=input->borrow_returns->count;
    }
    if (status!=XR_XIR_OK) goto failed;
    status=xir_receive_poll(control);if (status!=XR_XIR_OK) goto failed;
    *output = owned;
    return XR_XIR_OK;
failed:
    xr_xir_compile_construction_free(owned);
    return status;
}
XR_FUNC uint32_t xr_xir_compile_construction_count(const XrXirConstruction *construction) {
    return construction ? construction->count : 0;
}
XR_FUNC const XrXirConstructionRow *xr_xir_compile_construction_row(
    const XrXirConstruction *construction, uint32_t ordinal) {
    return construction && ordinal < construction->count ? &construction->rows[ordinal] : NULL;
}
XR_FUNC uint32_t xr_xir_compile_construction_materialization_count(const XrXirConstruction *construction) {
    return construction?construction->materialization_count:0;
}
XR_FUNC const XrXirMaterializationBinding *xr_xir_compile_construction_materialization(
    const XrXirConstruction *construction,uint32_t ordinal) {
    return construction && ordinal<construction->materialization_count?&construction->materializations[ordinal]:NULL;
}
XR_FUNC const XrXirMaterializationBinding *xir_materialization_binding(
    const XrXirConstruction *construction,uint32_t caller,uint32_t instruction) {
    uint32_t low=0,high=construction?construction->materialization_count:0;
    while (low<high) {
        uint32_t middle=low+(high-low)/2;
        const XrXirMaterializationBinding *row=&construction->materializations[middle];
        if (row->caller<caller || (row->caller==caller && row->instruction<instruction)) low=middle+1;
        else high=middle;
    }
    if (!construction || low==construction->materialization_count) return NULL;
    const XrXirMaterializationBinding *row=&construction->materializations[low];
    return row->caller==caller && row->instruction==instruction?row:NULL;
}
XR_FUNC const XrXirConstruction *xr_xir_compile_artifact_construction(const XrXirArtifact *artifact) {
    return artifact ? artifact->construction : NULL;
}
XR_FUNC const XrXirSlotFacts *xr_xir_compile_construction_slots(const XrXirConstruction *construction) {
    return construction?&construction->slots:NULL;
}
XR_FUNC const XrXirBorrowReturns *xr_xir_compile_construction_borrow_returns(const XrXirConstruction *construction) {
    return construction?&construction->borrow_returns:NULL;
}
static bool construction_json_reader_ids(const XrXirJsonCodecSite *site) {
    uint32_t ids[5 + XR_XIR_JSON_SPECIAL_READER_COUNT] = {
        site->caller, site->integer_reader, site->float_reader, site->bool_reader, site->string_reader};
    size_t count = 5;
    for (uint32_t i = 0; i < XR_XIR_JSON_SPECIAL_READER_COUNT; ++i)
        if (site->special_readers[i]) ids[count++] = site->special_readers[i] - 1;
    for (size_t i = 0; i < count; ++i)
        for (size_t prev = 0; prev < i; ++prev)
            if (ids[i] == ids[prev]) return false;
    return true;
}

XR_FUNC XrXirStatus xir_construction_shape(const XrXirCompileContext *context,
    const XrXirTypes *types, const XrXirConstruction *construction, XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(context) || !construction ||
        !xir_compile_context_valid(&construction->context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = construction_rows_shape(context, types, construction->rows, construction->count,control);
    if (status != XR_XIR_OK) return status;
    if (!!construction->kinds != !!construction->count) return XR_XIR_BAD_STRUCTURE;
    uint32_t progress=0;
    for (uint32_t n = 0; n < construction->count; ++n) {
        status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;

        if (construction->kinds[n] != types->nominals->declarations[n].kind)
            return XR_XIR_BAD_STRUCTURE;
    }
    status=construction_materialization_shape(types,construction->materializations,construction->materialization_count,control);
    if (status==XR_XIR_OK) status=comptime_storage_shape(context,&construction->comptime,control);
    if (status==XR_XIR_OK) status=construction_returns_shape(types,&construction->borrow_returns,control);
    if (status != XR_XIR_OK) return status;
    const XrXirJsonCodecSite *site = &construction->json_parse;
    if (!!construction->json_record_readers != !!construction->json_record_reader_count ||
        construction->json_record_reader_count > context->limits.functions ||
        (construction->json_record_reader_count && !construction->has_json_parse)) return XR_XIR_BAD_STRUCTURE;
    if (construction->has_json_parse) {
        if (!construction_json_reader_ids(site)) return XR_XIR_BAD_STRUCTURE;
    } else {
        if (site->caller || site->instruction || site->integer_reader || site->float_reader ||
            site->bool_reader || site->string_reader) return XR_XIR_BAD_STRUCTURE;
        for (uint32_t i = 0; i < XR_XIR_JSON_SPECIAL_READER_COUNT; ++i)
            if (site->special_readers[i]) return XR_XIR_BAD_STRUCTURE;
    }
    for (uint32_t i = 0; i < construction->json_record_reader_count; ++i) {
        status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirJsonRecordReader *row = &construction->json_record_readers[i];
        if ((!xr_xir_type_is_struct(types, row->result) && !xr_xir_type_is_class(types, row->result) &&
                !xir_json_codec_array_payload(types, row->result)) ||
            xr_xir_type_span(types, row->result) ||
            (i && construction->json_record_readers[i - 1].function >= row->function)) return XR_XIR_BAD_STRUCTURE;
    }
    return construction_slots_shape(context,&construction->slots,control);
}
static XrXirStatus construction_compare_rows(
    const XrXirConstruction *left,const XrXirConstruction *right,bool *same,XrCompileRequestControl *control) {
    uint32_t progress=0;
    for (uint32_t s=0;s<left->slots.count;++s) {
        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        const XrXirSlotFact *a=&left->slots.rows[s],*b=&right->slots.rows[s];

        if (a->slot!=b->slot || a->name_length!=b->name_length || a->exported!=b->exported ||
            a->constant_key.kind!=b->constant_key.kind || a->constant_key.bits!=b->constant_key.bits ||
            a->constant_key.string.length!=b->constant_key.string.length) { *same=false;return XR_XIR_OK; }
        int order=0;status=xir_receive_compare(control,a->name,b->name,a->name_length,&order);
        if (status!=XR_XIR_OK) return status;
        if (order) {*same=false;return XR_XIR_OK;}
        status=xir_receive_compare(control,a->constant_key.string.bytes,b->constant_key.string.bytes,a->constant_key.string.length,&order);
        if(status!=XR_XIR_OK)return status;
        if(order){*same=false;return XR_XIR_OK;}
    }
    for (uint32_t n=0;n<left->count;++n) {
        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        const XrXirConstructionRow *a=&left->rows[n],*b=&right->rows[n];

        if (left->kinds[n]!=right->kinds[n] || a->default_initializer!=b->default_initializer ||
            a->field_count!=b->field_count) { *same=false;return XR_XIR_OK; }
        for (uint32_t f=0;f<a->field_count;++f) {
            status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
            if (a->field_initializers[f]!=b->field_initializers[f]) { *same=false;return XR_XIR_OK; }
        }
    }
    return XR_XIR_OK;
}
static XrXirStatus construction_compare_bindings(
    const XrXirConstruction *left,const XrXirConstruction *right,bool *same,XrCompileRequestControl *control) {
    if (left->has_json_parse) {
        const XrXirJsonCodecSite *a = &left->json_parse, *b = &right->json_parse;
        if (a->caller != b->caller || a->instruction != b->instruction ||
            a->integer_reader != b->integer_reader || a->float_reader != b->float_reader ||
            a->bool_reader != b->bool_reader || a->string_reader != b->string_reader ||
            memcmp(a->special_readers, b->special_readers, sizeof(a->special_readers))) {
            *same = false;
            return XR_XIR_OK;
        }
    }
    uint32_t progress=0;
    for (uint32_t r = 0; r < left->json_record_reader_count; ++r) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirJsonRecordReader *a = &left->json_record_readers[r], *b = &right->json_record_readers[r];
        if (a->module != b->module || a->function != b->function || a->result != b->result) {
            *same = false;
            return XR_XIR_OK;
        }
    }
    for (uint32_t r=0;r<left->borrow_returns.count;++r) {
        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        const XrXirBorrowReturn *a=&left->borrow_returns.rows[r],*b=&right->borrow_returns.rows[r];
        if (a->function!=b->function || a->receiver!=b->receiver || a->nominal!=b->nominal ||
            a->field!=b->field || a->native_callable!=b->native_callable) {*same=false;return XR_XIR_OK;}
    }
    for (uint32_t m=0;m<left->materialization_count;++m) {
        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        const XrXirMaterializationBinding *a=&left->materializations[m],*b=&right->materializations[m];

        if (a->caller!=b->caller || a->instruction!=b->instruction ||
            a->function!=b->function || a->nominal!=b->nominal) { *same=false;return XR_XIR_OK; }
    }
    for (uint32_t s=0;s<left->comptime.site_count;++s) {
        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        const XrXirComptimeSite *a=&left->comptime.sites[s],*b=&right->comptime.sites[s];

        if (a->caller!=b->caller || a->instruction!=b->instruction || a->helper!=b->helper) {
            *same=false;return XR_XIR_OK;
        }
    }
    for (uint32_t b=0;b<left->comptime.binding_count;++b) {
        XrXirStatus status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) return status;
        const XrXirComptimeBinding *a=&left->comptime.bindings[b],*c=&right->comptime.bindings[b];

        if (a->site!=c->site || a->argument_count!=c->argument_count || a->provider!=c->provider) {
            *same=false;return XR_XIR_OK;
        }

        int order=0;status=xir_comptime_key_order(a,c,&order,control);
        if (status!=XR_XIR_OK) return status;
        if (order) { *same=false;return XR_XIR_OK; }
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xir_construction_compare(const XrXirCompileContext *context,
    const XrXirTypes *types,const XrXirConstruction *left,
    const XrXirConstruction *right,bool *same, XrCompileRequestControl *control) {
    if (!same) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=xir_construction_shape(context,types,right,control);
    if (status==XR_XIR_OK) status=xir_construction_shape(context,types,left,control);
    if (status!=XR_XIR_OK) return status;

    bool equal=left->count==right->count && left->slots.count==right->slots.count &&
        left->has_json_parse==right->has_json_parse &&
        left->json_record_reader_count==right->json_record_reader_count &&
        left->borrow_returns.count==right->borrow_returns.count &&
        left->materialization_count==right->materialization_count &&
        left->comptime.site_count==right->comptime.site_count &&
        left->comptime.binding_count==right->comptime.binding_count;
    status=xir_receive_poll(control);
    if (status==XR_XIR_OK && equal) status=construction_compare_rows(left,right,&equal,control);
    if (status==XR_XIR_OK && equal) status=construction_compare_bindings(left,right,&equal,control);
    if (status==XR_XIR_OK) status=xir_receive_poll(control);
    if (status==XR_XIR_OK) *same=equal;
    return status;
}
XR_FUNC XrXirStatus xir_construction_clone(const XrXirCompileContext *context,
    const XrXirTypes *types, const XrXirConstruction *source, XrXirConstruction **output, XrCompileRequestControl *control) {
    XrXirStatus status = xir_construction_shape(context, types, source,control);
    XrXirConstructionSpec input={source?source->rows:NULL,source?source->count:0,
        source?source->materializations:NULL,source?source->materialization_count:0,
        source?&source->comptime:NULL,source?&source->borrow_returns:NULL};
    if (status != XR_XIR_OK || !output || *output) return status != XR_XIR_OK ? status : XR_XIR_BAD_STRUCTURE;
    XrXirConstruction *owned = NULL;
    status = xr_xir_compile_construction_new_v6(context,types,&input,&source->slots,&owned,control);
    if (status == XR_XIR_OK) {
        owned->json_parse = source->json_parse;
        owned->has_json_parse = source->has_json_parse;
        status = xir_json_record_readers_attach(owned, source->json_record_readers,
            source->json_record_reader_count, control);
    }
    if (status == XR_XIR_OK) *output = owned;
    else xr_xir_compile_construction_free(owned);
    return status;
}
XR_FUNC XrXirStatus xir_json_record_readers_attach(XrXirConstruction *construction,
    const XrXirJsonRecordReader *rows, uint32_t count, XrCompileRequestControl *control) {
    if (!construction || construction->json_record_reader_count || !!rows != !!count ||
        count > construction->context.limits.functions || (count && !construction->has_json_parse))
        return XR_XIR_BAD_STRUCTURE;
    if (!count) return XR_XIR_OK;
    XrXirStatus status = XR_XIR_OK;
    XrXirJsonRecordReader *copy = xir_type_copy_zero(&construction->context, count, sizeof(*copy), &status, control);
    if (!copy) return status;
    status = xir_receive_copy(control, copy, rows, (size_t)count * sizeof(*copy));
    if (status != XR_XIR_OK) {
        xr_compile_resources_free(copy);
        return status;
    }
    construction->json_record_readers = copy;
    construction->json_record_reader_count = count;
    return XR_XIR_OK;
}

XR_FUNC const XrXirJsonRecordReader *xir_json_record_readers(const XrXirConstruction *construction, uint32_t *count) {
    *count = construction ? construction->json_record_reader_count : 0;
    return construction ? construction->json_record_readers : NULL;
}

XR_FUNC XrXirStatus xir_json_codec_site_attach(XrXirConstruction *construction,
    XrXirJsonCodecSite site) {
    if (!construction || construction->has_json_parse || !construction_json_reader_ids(&site))
        return XR_XIR_BAD_STRUCTURE;
    construction->json_parse = site;
    construction->has_json_parse = true;
    return XR_XIR_OK;
}

XR_FUNC const XrXirJsonCodecSite *xir_json_codec_site(const XrXirConstruction *construction) {
    return construction && construction->has_json_parse ? &construction->json_parse : NULL;
}

XR_FUNC const XrXirJsonCodecSite *xir_json_codec_site_at(const XrXirConstruction *construction,
    uint32_t caller, uint32_t instruction) {
    const XrXirJsonCodecSite *site = xir_json_codec_site(construction);
    return site && site->caller == caller && site->instruction == instruction ? site : NULL;
}

XR_FUNC XrXirStatus xir_construction_lower(const XrXirCompileContext *context,
    const XrXirTypes *types,const XrXirConstruction *source,XrXirConstruction **output, XrCompileRequestControl *control) {
    if (!source || source->comptime.site_count || source->comptime.binding_count || source->has_json_parse)
        return XR_XIR_BAD_STRUCTURE;
    XrXirConstructionSpec input={NULL,0,source->materializations,source->materialization_count,NULL,&source->borrow_returns};
    return xr_xir_compile_construction_new_v6(context,types,&input,&source->slots,output,control);
}
/* Only nominal helper bindings are cleared. Slot facts remain explicit and
 * complete; a zero-slot owner cannot admit a module containing real slots. */
XR_FUNC XrXirStatus xir_construction_project(const XrXirCompileContext *context,
    const XrXirTypes *types,const XrXirSlotFacts *slots,XrXirConstruction **output, XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(context) || !output || *output) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=construction_slots_shape(context,slots,control);
    if (status!=XR_XIR_OK) return status;
    const XrXirNominalTable *table = types ? types->nominals : NULL;
    uint32_t count = table && table->declarations ? table->count : 0;
    XrXirConstruction *owned = xir_type_copy_zero(context, 1, sizeof(*owned), &status,control);
    if (!owned) return status;
    owned->context = *context;
    status=construction_slots_copy(context,slots,&owned->slots,control);
    if (status!=XR_XIR_OK) goto failed;
    owned->count = count;
    owned->rows = count ? xir_type_copy_zero(context, count, sizeof(*owned->rows), &status,control) : NULL;
    if (status == XR_XIR_OK && count)
        owned->kinds = xir_type_copy_zero(context, count, sizeof(*owned->kinds), &status,control);
    if (status != XR_XIR_OK) goto failed;
    uint32_t progress=0;
    for (uint32_t n = 0; n < count; ++n) {
        status=xir_receive_step(control,&progress);if (status!=XR_XIR_OK) goto failed;
        XrXirConstructionRow *row = &owned->rows[n];
        owned->kinds[n] = table->declarations[n].kind;
        row->field_count = table->declarations[n].field_count;
        if (row->field_count) {
            row->field_initializers = xir_type_copy_zero(context, row->field_count, sizeof(uint32_t), &status,control);
            if (!row->field_initializers) goto failed;
        }
    }
    status=xir_receive_poll(control);if (status!=XR_XIR_OK) goto failed;
    *output = owned; return XR_XIR_OK;
failed:
    xr_xir_compile_construction_free(owned); return status;
}
XR_FUNC XrXirStatus xir_construction_empty(const XrXirCompileContext *context,
    const XrXirTypes *types,XrXirConstruction **output, XrCompileRequestControl *control) {
    const XrXirSlotFacts slots={NULL,0};
    return xir_construction_project(context,types,&slots,output,control);
}
