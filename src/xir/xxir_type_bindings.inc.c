/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * xxir_type_bindings.inc.c - Exact declaration authority through a named facade.
 *
 * HIR resolves spelling and visibility. An externally received table must
 * explain each selector using an earlier public spelling on a direct edge.
 * The terminal owner is never added to the consumer's module dependencies.
 */
#include "../types/xty_interface.h"
#include "../base/xhash.h"

bool xr_xir_imports_type(const XrXirDeclarations *scope,uint32_t caller,
    uint32_t owner,XrXirBindingFamily family,uint32_t declaration) {
    if (!scope || !scope->modules || caller>=scope->module_count || owner>=scope->module_count ||
        (unsigned)family>=XR_XIR_BIND_FAMILIES) return false;
    if (xr_xir_module_imports(scope,caller,owner)) return true;
    const XrXirTypeBindings *table=&scope->type_bindings[family];
    if (!table->rows) return false;
    /* Imports follow all forwards, grouped by consumer module. */
    uint32_t lo=0,hi=table->count;
    while (lo<hi) {
        uint32_t mid=lo+(hi-lo)/2;
        const XrXirTypeBinding *row=&table->rows[mid];
        if (row->role==XR_XIR_TYPE_FORWARD || row->module<caller) lo=mid+1;
        else hi=mid;
    }
    for (uint32_t i=lo;i<table->count && table->rows[i].module==caller;++i) {
        const XrXirTypeBinding *row=&table->rows[i];
        if ((row->role==XR_XIR_TYPE_SELECT || row->role==XR_XIR_TYPE_QUALIFY) &&
            row->owner==owner && row->declaration==declaration) return true;
    }
    return false;
}

static bool binding_text_same(XrXirLiteral a,XrXirLiteral b) {
    return a.length==b.length && a.bytes && b.bytes && !memcmp(a.bytes,b.bytes,a.length);
}

static bool binding_source_visible(const XrXirDeclarations *d,const XrXirTypes *types,
    uint32_t family,const XrXirTypeBinding *row) {
    XrXirLiteral owner,name;
    uint32_t exported;
    if (family==XR_XIR_BIND_INTERFACE) {
        const XrXirInterfaceTable *table=types->interfaces;
        if (!table || !table->declarations || row->declaration>=table->count) return false;
        const XrXirInterfaceDeclaration *item=&table->declarations[row->declaration];
        owner=item->module;name=item->name;exported=item->exported;
    } else {
        const XrXirNominalTable *table=types->nominals;
        if (!table || row->declaration>=table->count) return false;
        if (table->declarations) {
            const XrXirNominalDeclaration *item=&table->declarations[row->declaration];
            owner=item->module;name=item->name;exported=item->exported;
        } else if (table->identities) {
            const XrXirNominalIdentity *item=&table->identities[row->declaration];
            owner=item->module;name=item->name;exported=item->exported;
        } else return false;
    }
    const XrXirSourceModule *module=&d->modules[row->owner];
    return exported==1 && row->owner==row->from &&
        binding_text_same(owner,(XrXirLiteral){module->name,module->name_length}) &&
        binding_text_same(name,d->literals[row->selector]);
}

/* One namespace can expose several selectors under one lexical name.
 * Its source module must stay fixed, and each selector occurs only once. */
typedef struct BindingKey {
    const XrXirTypeBinding *row;
    bool qualified;
} BindingKey;

static XrXirStatus binding_key_insert(const XrXirDeclarations *d,const XrXirTypeBinding *row,
    BindingKey *keys,uint32_t capacity,bool qualified,XirResultAccess *search) {
    XrXirLiteral name=d->literals[row->name],selector=d->literals[row->selector];
    uint32_t hash=xr_hash_bytes_update(xr_hash_bytes(&row->module,sizeof(row->module)),name.bytes,name.length);
    if (qualified) hash=xr_hash_bytes_update(hash,selector.bytes,selector.length);
    uint32_t at=hash%capacity;
    while (keys[at].row) {
        XrXirStatus status=result_access_step(search);
        if (status!=XR_XIR_OK) return status;
        const XrXirTypeBinding *other=keys[at].row;
        if (keys[at].qualified==qualified && row->module==other->module &&
            binding_text_same(name,d->literals[other->name])) {
            if (!qualified) return row->role==XR_XIR_TYPE_QUALIFY && other->role==XR_XIR_TYPE_QUALIFY &&
                row->from==other->from ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
            if (binding_text_same(selector,d->literals[other->selector])) return XR_XIR_BAD_STRUCTURE;
        }
        if (++at==capacity) at=0;
    }
    keys[at]=(BindingKey){row,qualified};
    return XR_XIR_OK;
}

static XrXirStatus declaration_type_bindings_verify(const XrXirCompileContext *context,
    const XrXirDeclarations *d,const XrXirTypes *types,XrXirLinkageKind kind,XrCompileRequestControl *control) {
    uint64_t count=0;
    for (uint32_t f=0;f<XR_XIR_BIND_FAMILIES;++f) {
        const XrXirTypeBindings *table=&d->type_bindings[f];
        if (!!table->count!=!!table->rows) return XR_XIR_BAD_STRUCTURE;
        count+=table->count;
    }
    if (!count) return XR_XIR_OK;
    if (!types || kind!=XR_XIR_PROGRAM || !d->literals) return XR_XIR_BAD_STRUCTURE;
    if (count>context->limits.instructions || count>UINT32_MAX/4 ||
        count*4*sizeof(BindingKey)>SIZE_MAX || count*sizeof(XrXirTypeBinding)>SIZE_MAX) return XR_XIR_BUDGET;
    uint32_t capacity=(uint32_t)count*4;
    XirResultAccess search={.control=control,.remaining=context->limits.instructions};
    uint64_t bytes=context->limits.frame_bytes;
    XrXirStatus status=XR_XIR_OK;
    BindingKey *keys=xir_compile_calloc(context,capacity,sizeof(*keys),&status);
    for (uint32_t f=0;f<XR_XIR_BIND_FAMILIES && status==XR_XIR_OK;++f) {
        const XrXirTypeBindings *table=&d->type_bindings[f];
        for (uint32_t i=0;i<table->count;++i) {
            status=xir_receive_poll(control);
            if (status!=XR_XIR_OK) break;
            const XrXirTypeBinding *row=&table->rows[i];
            if (row->module>=d->module_count || row->from>=d->module_count || row->owner>=d->module_count ||
                row->from==row->module || row->name>=d->literal_count || row->selector>=d->literal_count ||
                row->role>XR_XIR_TYPE_QUALIFY || row->upstream>i ||
                (i && table->rows[i-1].role!=XR_XIR_TYPE_FORWARD &&
                    (row->role==XR_XIR_TYPE_FORWARD || row->module<table->rows[i-1].module))) {
                status=XR_XIR_BAD_STRUCTURE;break;
            }
            status=result_import_edge(&search,&d->modules[row->module],row->from);
            if (status==XR_XIR_BAD_TYPE) status=XR_XIR_BAD_STRUCTURE;
            if (status!=XR_XIR_OK) break;
            XrXirLiteral name=d->literals[row->name],selector=d->literals[row->selector];
            uint64_t cost=(uint64_t)name.length+selector.length;
            if (cost>bytes) {status=XR_XIR_BUDGET;break;}
            bytes-=cost;
            if (!name.bytes || !name.length || !selector.bytes || !selector.length ||
                memchr(name.bytes,0,name.length) || memchr(selector.bytes,0,selector.length)) {
                status=XR_XIR_BAD_STRUCTURE;break;
            }
            if (!row->upstream) {
                if (row->role!=XR_XIR_TYPE_FORWARD || !binding_source_visible(d,types,f,row)) {
                    status=XR_XIR_BAD_STRUCTURE;break;
                }
            } else {
                const XrXirTypeBinding *up=&table->rows[row->upstream-1];
                if (up->role!=XR_XIR_TYPE_FORWARD || up->module!=row->from ||
                    up->owner!=row->owner || up->declaration!=row->declaration ||
                    !binding_text_same(selector,d->literals[up->name])) {status=XR_XIR_BAD_STRUCTURE;break;}
            }
            status=binding_key_insert(d,row,keys,capacity,false,&search);
            if (status==XR_XIR_OK && row->role==XR_XIR_TYPE_QUALIFY)
                status=binding_key_insert(d,row,keys,capacity,true,&search);
            if (status!=XR_XIR_OK) break;
        }
    }
    xr_compile_resources_free(keys);
    return status;
}
