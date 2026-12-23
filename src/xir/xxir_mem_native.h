/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_mem_native.h - Recognition of the one class that owns a byte storage
 *
 * KEY CONCEPT:
 *   The class is known by its shape and the module that declares it, never by a
 *   type code alone.
 */
#ifndef XXIR_MEM_NATIVE_H
#define XXIR_MEM_NATIVE_H
#include "../types/xty_pool.h"
#include "../types/xty_nominal.h"
#include "../shared/xnative_declaration.h"
#include <string.h>
static inline bool xir_mem_buffer_type(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    const XrXirNominalTable *table=types?types->nominals:NULL;
    if (!node || node->kind!=XR_XIR_TYPE_NOMINAL || node->parameter_span ||
        node->nominal.argument_count || node->nominal.field_count!=1 || !node->nominal.fields ||
        node->nominal.fields[0]!=XR_XIR_BUFFER_STORAGE || !table || node->nominal.declaration>=table->count ||
        (!table->declarations && !table->identities)) return false;
    uint32_t ordinal=node->nominal.declaration;
    const XrXirNominalDeclaration *d=table->declarations?&table->declarations[ordinal]:NULL;
    const XrXirNominalIdentity *id=d?NULL:&table->identities[ordinal];
    XrXirLiteral name=d?d->name:id->name;
    return (d?d->kind:id->kind)==XR_XIR_NOMINAL_CLASS && (d?d->flags:id->flags)==XR_XIR_NOMINAL_FINAL &&
        (d?d->exported:id->exported) && !(d?d->parameter_count:id->arity) &&
        !(d?d->native.native_id:id->native.native_id) && (d?d->field_count:id->field_count)==1 &&
        (d?d->fields!=NULL:id->fields!=NULL) && (!d || d->fields[0].type==XR_XIR_BUFFER_STORAGE) &&
        ((d?d->fields[0].flags:id->fields[0].flags)&XR_XIR_FIELD_PRIVATE) &&
        name.length==6 && name.bytes && !memcmp(name.bytes,"Buffer",6);
}
static inline bool xir_mem_buffer_ref(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *cell=xr_xir_type_node(types,type);
    return cell && cell->kind==XR_XIR_TYPE_CELL && xir_mem_buffer_type(types,cell->element);
}
static inline bool xir_mem_buffer_ref_scope(const XrXirModule *module,uint32_t function,XrXirType type) {
    if (!xir_mem_buffer_ref(module->types,type) || !module->declarations || !module->declarations->functions ||
        !module->declarations->modules || function>=module->function_count) return false;
    uint32_t owner=module->declarations->functions[function].module;
    if (owner>=module->declarations->module_count) return false;
    const XrXirTypeNode *cell=xr_xir_type_node(module->types,type);
    const XrXirTypeNode *node=xr_xir_type_node(module->types,cell->element);
    const XrXirNominalTable *table=module->types->nominals;
    XrXirLiteral nominal=table->declarations?table->declarations[node->nominal.declaration].module:
        table->identities[node->nominal.declaration].module;
    const XrXirSourceModule *scope=&module->declarations->modules[owner];
    return nominal.bytes && scope->name && nominal.length==scope->name_length &&
        !memcmp(nominal.bytes,scope->name,nominal.length);
}
#endif // XXIR_MEM_NATIVE_H
