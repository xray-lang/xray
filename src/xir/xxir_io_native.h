/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_io_native.h - Source-owned Path signatures and filesystem authority
 *
 * KEY CONCEPT:
 *   A canonical declaration selects its actual public String member. Ordinary
 *   import and READ permission remain independent of type-only visibility.
 */
#ifndef XXIR_IO_NATIVE_H
#define XXIR_IO_NATIVE_H
#include "xxir_path_prelude.h"
#include "xxir_types.h"
#include "xxir_file_stat_native.h"
#include "../shared/xnative_declaration.h"

typedef struct XirIoNativeContract {
    uint32_t id,count,paths;
    const char *name,*signature;
} XirIoNativeContract;
static const XirIoNativeContract xir_io_native_contracts[]={
    {XR_NATIVE_CALLABLE_IO_CHMOD,2,1,"__chmod","(path: Path, mode: i64): bool"},
    {XR_NATIVE_CALLABLE_IO_CHDIR,1,1,"__chdir","(path: Path): bool"},
    {XR_NATIVE_CALLABLE_IO_STAT,1,1,"__stat","(path: Path): __FileStat?"},
    {XR_NATIVE_CALLABLE_IO_MKDIR,1,1,"__mkdir","(path: Path): bool"},
    {XR_NATIVE_CALLABLE_IO_RMDIR,1,1,"__rmdir","(path: Path): bool"},
    {XR_NATIVE_CALLABLE_IO_REMOVE,1,1,"__remove","(path: Path): bool"},
    {XR_NATIVE_CALLABLE_IO_RENAME,2,2,"__rename","(old: Path, new: Path): bool"},
    {XR_NATIVE_CALLABLE_IO_UTIME_NOW,1,1,"__utimeNow","(path: Path): bool"},
    {XR_NATIVE_CALLABLE_IO_SYMLINK,2,2,"__symlink","(source: Path, link: Path): bool"},
    {XR_NATIVE_CALLABLE_IO_READLINK,1,1,"__readlink","(path: Path): string?"},
    {XR_NATIVE_CALLABLE_IO_REALPATH,1,1,"__realpath","(path: Path): string?"},
    {XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR,1,0,"__makeTempDir","(root: string): Path?"},
    {XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE,1,0,"__makeTempFile","(root: string): Path?"},
    {XR_NATIVE_CALLABLE_IO_DIR_OPEN,1,1,"__dirOpen","(path: Path): i64"},
    {XR_NATIVE_CALLABLE_IO_DIR_NEXT,1,0,"__dirNext","(handle: i64): string?"},
    {XR_NATIVE_CALLABLE_IO_DIR_CLOSE,1,0,"__dirClose","(handle: i64): bool"}
};
/* The file descriptor leaves the wrapper module calls for every read and write.
 * They own one host descriptor operation each; buffering, retries and text
 * validation stay in the wrapper. */
static const XirIoNativeContract xir_io_file_contracts[]={
    {XR_NATIVE_CALLABLE_IO_FILE_OPEN,1,1,"__fileOpen","(path: Path): __FileStorage?"},
    {XR_NATIVE_CALLABLE_IO_FILE_OPEN_WRITE,2,1,"__fileOpenWrite","(path: Path, append: bool): __FileStorage?"},
    {XR_NATIVE_CALLABLE_IO_FILE_READ,2,0,"__fileRead","(file: __FileStorage, maxBytes: i64): Array<u8>?"},
    {XR_NATIVE_CALLABLE_IO_FILE_WRITE,3,0,"__fileWrite","(file: __FileStorage, data: Array<u8>, offset: i64): i64"},
    {XR_NATIVE_CALLABLE_IO_FILE_WRITE_STR,3,0,"__fileWriteStr","(file: __FileStorage, data: string, offset: i64): i64"},
    {XR_NATIVE_CALLABLE_IO_FILE_FLUSH,1,0,"__fileFlush","(file: __FileStorage): bool"},
    {XR_NATIVE_CALLABLE_IO_FILE_CLOSE,1,0,"__fileClose","(file: __FileStorage): bool"},
    {XR_NATIVE_CALLABLE_IO_FILE_STANDARD,1,0,"__fileStandard","(stream: i64): __FileStorage"},
    {XR_NATIVE_CALLABLE_IO_REFUSAL,0,0,"__ioRefusal","(): i64"}
};
/* Exact result and parameter terms for the descriptor leaves, in contract order. */
typedef struct XirIoFileTerms {
    uint32_t id;
    XrNativeTypeTerm result_term,parameter_terms[3];
    const char *result_text;
} XirIoFileTerms;
static const XirIoFileTerms xir_io_file_terms[]={
    {XR_NATIVE_CALLABLE_IO_FILE_OPEN,XR_NATIVE_TERM_NULLABLE_FILE_STORAGE,{XR_NATIVE_TERM_PATH},"__FileStorage?"},
    {XR_NATIVE_CALLABLE_IO_FILE_OPEN_WRITE,XR_NATIVE_TERM_NULLABLE_FILE_STORAGE,{XR_NATIVE_TERM_PATH,XR_NATIVE_TERM_BOOL},"__FileStorage?"},
    {XR_NATIVE_CALLABLE_IO_FILE_READ,XR_NATIVE_TERM_NULLABLE_ARRAY_U8,{XR_NATIVE_TERM_FILE_STORAGE,XR_NATIVE_TERM_I64},"Array<u8>?"},
    {XR_NATIVE_CALLABLE_IO_FILE_WRITE,XR_NATIVE_TERM_I64,{XR_NATIVE_TERM_FILE_STORAGE,XR_NATIVE_TERM_ARRAY_U8,XR_NATIVE_TERM_I64},"i64"},
    {XR_NATIVE_CALLABLE_IO_FILE_WRITE_STR,XR_NATIVE_TERM_I64,{XR_NATIVE_TERM_FILE_STORAGE,XR_NATIVE_TERM_STRING,XR_NATIVE_TERM_I64},"i64"},
    {XR_NATIVE_CALLABLE_IO_FILE_FLUSH,XR_NATIVE_TERM_BOOL,{XR_NATIVE_TERM_FILE_STORAGE},"bool"},
    {XR_NATIVE_CALLABLE_IO_FILE_CLOSE,XR_NATIVE_TERM_BOOL,{XR_NATIVE_TERM_FILE_STORAGE},"bool"},
    {XR_NATIVE_CALLABLE_IO_FILE_STANDARD,XR_NATIVE_TERM_FILE_STORAGE,{XR_NATIVE_TERM_I64},"__FileStorage"},
    {XR_NATIVE_CALLABLE_IO_REFUSAL,XR_NATIVE_TERM_I64,{XR_NATIVE_TERM_UNADMITTED},"i64"}
};
static inline const XirIoFileTerms *xir_io_file_terms_of(uint32_t id) {
    for(uint32_t n=0;n<sizeof(xir_io_file_terms)/sizeof(*xir_io_file_terms);++n)
        if(xir_io_file_terms[n].id==id)return xir_io_file_terms+n;
    return NULL;
}
static inline const XirIoNativeContract *xir_io_native_contract(uint32_t id) {
    for(uint32_t n=0;n<sizeof(xir_io_native_contracts)/sizeof(*xir_io_native_contracts);++n)
        if(xir_io_native_contracts[n].id==id)return xir_io_native_contracts+n;
    for(uint32_t n=0;n<sizeof(xir_io_file_contracts)/sizeof(*xir_io_file_contracts);++n)
        if(xir_io_file_contracts[n].id==id)return xir_io_file_contracts+n;
    return NULL;
}
static inline bool xir_io_native_id(uint32_t id) {return xir_io_native_contract(id)!=NULL;}
static inline bool xir_io_nullable_string(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && node->kind==XR_XIR_TYPE_NULLABLE && node->element==XR_XIR_STRING;
}
static inline bool xir_io_array_u8(const XrXirTypes *types,XrXirType type) {
    return xr_xir_type_is_array(types,type) && xr_xir_array_element(types,type)==XR_XIR_U8;
}
static inline bool xir_io_nullable_array_u8(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && node->kind==XR_XIR_TYPE_NULLABLE && xir_io_array_u8(types,node->element);
}
static inline bool xir_io_file_storage(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || node->nominal.argument_count ||
        node->nominal.field_count || !types->nominals || node->nominal.declaration >= types->nominals->count)
        return false;
    uint32_t id = node->nominal.declaration;
    const XrXirNominalTable *table = types->nominals;
    return (table->declarations ? table->declarations[id].native.native_id : table->identities[id].native.native_id)
        == XR_NATIVE_DECLARATION_FILE_STORAGE;
}
/* This observes a declaration, not a field-read capability. */
static inline bool xir_io_path_field(const XrXirTypes *types,XrXirType type,uint32_t *output) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if(!output || !node || node->kind!=XR_XIR_TYPE_NOMINAL || node->parameter_span ||
        node->nominal.argument_count || !node->nominal.fields ||
        !xir_path_prelude_declaration(types->nominals,node->nominal.declaration))return false;
    const XrXirNominalTable *table=types->nominals;uint32_t declaration=node->nominal.declaration;
    uint32_t count=table->declarations?table->declarations[declaration].field_count:table->identities[declaration].field_count;
    if(count!=node->nominal.field_count)return false;
    uint32_t found=UINT32_MAX;
    for(uint32_t f=0;f<count;++f) {
        XrXirLiteral name=table->declarations?table->declarations[declaration].fields[f].name:
            table->identities[declaration].fields[f].name;
        if(!xir_path_prelude_literal(name,"raw"))continue;
        uint32_t flags=table->declarations?table->declarations[declaration].fields[f].flags:
            table->identities[declaration].fields[f].flags;
        if(found!=UINT32_MAX || node->nominal.fields[f]!=XR_XIR_STRING ||
            (table->declarations && table->declarations[declaration].fields[f].type!=XR_XIR_STRING) ||
            (flags&(XR_XIR_FIELD_PRIVATE|XR_XIR_FIELD_PROTECTED)))return false;
        found=f;
    }
    if(found==UINT32_MAX)return false;
    *output=found;return true;
}
/* The constructor used in prepare owns the canonical one-field Path. */
static inline bool xir_io_nullable_path(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *optional = xr_xir_type_node(types, type);
    uint32_t field;
    if (!optional || optional->kind != XR_XIR_TYPE_NULLABLE ||
        !xir_io_path_field(types, optional->element, &field) || field != 0) return false;
    return xr_xir_type_node(types, optional->element)->nominal.field_count == 1;
}

/* A descriptor leaf accepts exactly the carrier its contract names, and the
 * Path carriers still have to be the governed prelude class. */
static inline bool xir_io_call_type(const XrXirTypes *types,XrNativeTypeTerm term,XrXirType type) {
    uint32_t field=0;
    switch(term) {
    case XR_NATIVE_TERM_PATH:return xir_io_path_field(types,type,&field);
    case XR_NATIVE_TERM_I64:return type==XR_XIR_I64;
    case XR_NATIVE_TERM_BOOL:return type==XR_XIR_BOOL;
    case XR_NATIVE_TERM_STRING:return type==XR_XIR_STRING;
    case XR_NATIVE_TERM_ARRAY_U8:return xir_io_array_u8(types,type);
    case XR_NATIVE_TERM_NULLABLE_ARRAY_U8:return xir_io_nullable_array_u8(types,type);
    case XR_NATIVE_TERM_FILE_STORAGE:return xir_io_file_storage(types,type);
    case XR_NATIVE_TERM_NULLABLE_FILE_STORAGE: {
        const XrXirTypeNode *node = xr_xir_type_node(types, type);
        return node && node->kind == XR_XIR_TYPE_NULLABLE && xir_io_file_storage(types, node->element);
    }
    default:return false;
    }
}
static inline bool xir_io_file_native_signature(uint32_t id,const XrXirTypes *types,
    const XrXirType *parameters,uint32_t count,XrXirType result,XrXirType error) {
    const XirIoFileTerms *terms=xir_io_file_terms_of(id);
    const XirIoNativeContract *contract=xir_io_native_contract(id);
    const XrNativeCallableDeclaration *native=xr_native_callable_by_id(id);
    if(!terms || !contract || !native || native->owner || native->error_e_type || native->ctfe ||
        !native->namespace_id || strcmp(native->namespace_id,"io") || !native->source_path ||
        strcmp(native->source_path,"stdlib/defs/core.def") || !native->member)return false;
    const XrNativeMemberDeclaration *m=native->member;
    if(!m->name || strcmp(m->name,contract->name) || !m->signature ||
        strcmp(m->signature,contract->signature) || !m->result_text ||
        strcmp(m->result_text,terms->result_text) || m->is_public || m->is_static || m->is_method ||
        m->lowered || m->receiver!=XR_NATIVE_RECEIVER_READ || m->operation!=XR_NATIVE_OPERATION_NONE ||
        m->allocation!=XR_NATIVE_ALLOCATION_UNKNOWN || !m->failures || *m->failures ||
        m->ownership!=XR_NATIVE_RESULT_OWNERSHIP_OWNED || m->result!=terms->result_term ||
        m->parameter_count!=contract->count || count!=m->parameter_count || (count && !parameters) ||
        !xir_io_call_type(types,terms->result_term,result) || error!=XR_XIR_NEVER)return false;
    for(uint32_t p=0;p<count;++p)
        if(!m->parameters || m->parameters[p].type!=terms->parameter_terms[p] ||
            !xir_io_call_type(types,terms->parameter_terms[p],parameters[p]))return false;
    return true;
}
static inline bool xir_io_native_signature(uint32_t id,const XrXirTypes *types,
    const XrXirType *parameters,uint32_t count,XrXirType result,XrXirType error) {
    if(xir_io_file_terms_of(id))return xir_io_file_native_signature(id,types,parameters,count,result,error);
    const XrNativeCallableDeclaration *native=xr_native_callable_by_id(id);
    const XirIoNativeContract *contract=xir_io_native_contract(id);
    bool stat=id==XR_NATIVE_CALLABLE_IO_STAT;
    bool directory=id==XR_NATIVE_CALLABLE_IO_DIR_OPEN;
    bool token=id==XR_NATIVE_CALLABLE_IO_DIR_NEXT || id==XR_NATIVE_CALLABLE_IO_DIR_CLOSE;
    bool temporary=id==XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR || id==XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE;
    bool text=id==XR_NATIVE_CALLABLE_IO_READLINK || id==XR_NATIVE_CALLABLE_IO_REALPATH || id==XR_NATIVE_CALLABLE_IO_DIR_NEXT;
    const char *result_text = stat ? "__FileStat?" : temporary ? "Path?" : text ? "string?" : directory ? "i64" : "bool";
    XrNativeTypeTerm result_term = stat ? XR_NATIVE_TERM_NULLABLE_FILE_STAT : temporary ? XR_NATIVE_TERM_NULLABLE_PATH :
        text ? XR_NATIVE_TERM_NULLABLE_STRING : directory ? XR_NATIVE_TERM_I64 : XR_NATIVE_TERM_BOOL;
    if(!contract || !native || native->owner || native->error_e_type || native->ctfe ||
        !native->namespace_id || strcmp(native->namespace_id,"io") || !native->source_path ||
        strcmp(native->source_path,"stdlib/defs/core.def") || !native->member)return false;
    const XrNativeMemberDeclaration *m=native->member;
    if(!m->name || strcmp(m->name,contract->name) || !m->signature ||
        strcmp(m->signature,contract->signature) ||
        !m->result_text || strcmp(m->result_text,result_text) || m->is_public || m->is_static ||
        m->is_method || m->lowered || m->receiver!=XR_NATIVE_RECEIVER_READ ||
        m->operation!=XR_NATIVE_OPERATION_NONE || m->allocation!=XR_NATIVE_ALLOCATION_UNKNOWN ||
        !m->failures || *m->failures || m->ownership!=XR_NATIVE_RESULT_OWNERSHIP_OWNED ||
        !m->parameters || m->parameter_count!=contract->count || count!=m->parameter_count ||
        !parameters || (stat?!xir_file_stat_nullable(types,result):temporary?!xir_io_nullable_path(types,result):
            text?!xir_io_nullable_string(types,result):result!=(directory?XR_XIR_I64:XR_XIR_BOOL)) ||
        error!=XR_XIR_NEVER || m->result!=result_term)return false;
    for(uint32_t p=0;p<count;++p) {
        bool path=p<contract->paths;const XrNativeParameter *parameter=m->parameters+p;
        const char *name=temporary?"root":token?"handle":id==XR_NATIVE_CALLABLE_IO_SYMLINK?(p?"link":"source"):
            contract->paths==2?(p?"new":"old"):p?"mode":"path";
        if(!parameter->name || strcmp(parameter->name,name) || !parameter->type_text ||
            strcmp(parameter->type_text,path?"Path":temporary?"string":"i64") ||
            parameter->type!=(path?XR_NATIVE_TERM_PATH:temporary?XR_NATIVE_TERM_STRING:XR_NATIVE_TERM_I64) ||
            parameter->optional || parameter->variadic)return false;
        uint32_t field=0;
        if(path?!xir_io_path_field(types,parameters[p],&field):parameters[p]!=(temporary?XR_XIR_STRING:XR_XIR_I64))return false;
    }
    return true;
}
/* io/_host.xr owns what the io and os modules share: the reason of a refused
 * request and the working directory. Every other leaf belongs to io/io.xr. */
static inline bool xir_io_host_leaf(uint32_t id) {
    return id==XR_NATIVE_CALLABLE_IO_REFUSAL || id==XR_NATIVE_CALLABLE_IO_CHDIR;
}
static inline bool xir_io_native_module_scope(const XrXirDeclarations *scope,uint32_t function,uint32_t count) {
    if(!scope || !scope->functions || !scope->modules || function>=count)return false;
    const char *identity=xir_io_host_leaf(scope->functions[function].native_callable)?
        "stdlib-module-v1:module=2:io:path=11:io/_host.xr":"stdlib-module-v1:module=2:io:path=8:io/io.xr";
    uint32_t caller=scope->functions[function].module;
    if(caller>=scope->module_count)return false;
    const XrXirSourceModule *module=scope->modules+caller;
    return module->name && module->name_length==strlen(identity) && !module->lexical_scope &&
        !memcmp(module->name,identity,module->name_length);
}
static inline bool xir_io_native_scope(const XrXirDeclarations *scope,const XrXirTypes *types,
    uint32_t function,uint32_t count,XrXirType path,uint32_t *field) {
    uint32_t selected=0;
    if(!field || !xir_io_native_module_scope(scope,function,count) ||
        !xir_io_path_field(types,path,&selected))return false;
    uint32_t caller=scope->functions[function].module;
    const XrXirTypeNode *node=xr_xir_type_node(types,path);
    if(!xir_path_prelude_type(scope,types->nominals,node->nominal.declaration))return false;
    char logical[64],canonical[160];if(!xir_path_prelude_coordinates(logical,canonical))return false;
    for(uint32_t m=0;m<scope->module_count;++m) {
        const XrXirSourceModule *owner=scope->modules+m;
        if(owner->name && owner->name_length==strlen(canonical) &&
            !memcmp(owner->name,canonical,owner->name_length)) {
            if(!xr_xir_module_imports(scope,caller,m))return false;
            *field=selected;return true;
        }
    }
    return false;
}
#endif // XXIR_IO_NATIVE_H
