/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_task_local_type.h - Checked identity of the ordinary task-local key class
 */
#ifndef XXIR_TASK_LOCAL_TYPE_H
#define XXIR_TASK_LOCAL_TYPE_H
#include "../types/xty_pool.h"
#include "../types/xty_nominal.h"
#include <string.h>
#include "xxir_prelude_identity.h"
static inline bool xir_task_local_key_type(const XrXirTypes *types,XrXirType input) {
    const XrXirTypeNode *node=xr_xir_type_node(types,input);
    const XrXirNominalTable *table=types?types->nominals:NULL;
    if(!node || node->kind!=XR_XIR_TYPE_NOMINAL || node->nominal.argument_count!=1 || !node->nominal.arguments ||
        (node->nominal.field_count && (node->nominal.field_count!=1 || !node->nominal.fields || node->nominal.arguments[0]!=node->nominal.fields[0])) ||
        !table || node->nominal.declaration>=table->count || (!table->declarations && !table->identities)) return false;
    uint32_t index=node->nominal.declaration;
    const XrXirNominalDeclaration *d=table->declarations?&table->declarations[index]:NULL;
    const XrXirNominalIdentity *id=d?NULL:&table->identities[index];
    XrXirLiteral module=d?d->module:id->module,name=d?d->name:id->name;
    return (d?d->kind:id->kind)==XR_XIR_NOMINAL_CLASS && (d?d->flags:id->flags)==(XR_XIR_NOMINAL_SENDABLE|XR_XIR_NOMINAL_FINAL) &&
        (d?d->exported:id->exported) && (d?d->parameter_count:id->arity)==1 &&
        (d?d->field_count:id->field_count)==1 && (d?d->fields!=NULL:id->fields!=NULL) &&
        (d?d->fields[0].flags:id->fields[0].flags)==XR_XIR_FIELD_PRIVATE &&
        (!d || (d->constraints && d->fields[0].type==XR_XIR_TYPE_PARAMETER_BASE &&
         d->constraints[0].markers==(XR_XIR_CONSTRAINT_SENDABLE|XR_XIR_CONSTRAINT_COPYABLE) && !d->constraints[0].interface_count)) &&
        module.bytes && module.length==sizeof(XIR_PRELUDE_CANONICAL)-1 && !memcmp(module.bytes,XIR_PRELUDE_CANONICAL,module.length) &&
        name.bytes && name.length==sizeof("ContextKey")-1 && !memcmp(name.bytes,"ContextKey",name.length);
}
/* The prelude Context: a final Sendable class with one private i64 field. */
static inline bool xir_context_type(const XrXirTypes *types,XrXirType input) {
    const XrXirTypeNode *node=xr_xir_type_node(types,input);
    const XrXirNominalTable *table=types?types->nominals:NULL;
    if(!node || node->kind!=XR_XIR_TYPE_NOMINAL || node->nominal.argument_count ||
        (node->nominal.field_count && (node->nominal.field_count!=1 || !node->nominal.fields ||
            node->nominal.fields[0]!=XR_XIR_I64)) ||
        !table || node->nominal.declaration>=table->count || (!table->declarations && !table->identities)) return false;
    uint32_t index=node->nominal.declaration;
    const XrXirNominalDeclaration *d=table->declarations?&table->declarations[index]:NULL;
    const XrXirNominalIdentity *id=d?NULL:&table->identities[index];
    XrXirLiteral module=d?d->module:id->module,name=d?d->name:id->name;
    return (d?d->kind:id->kind)==XR_XIR_NOMINAL_CLASS && (d?d->flags:id->flags)==(XR_XIR_NOMINAL_SENDABLE|XR_XIR_NOMINAL_FINAL) &&
        (d?d->exported:id->exported) && !(d?d->parameter_count:id->arity) &&
        (d?d->field_count:id->field_count)==1 && (d?d->fields!=NULL:id->fields!=NULL) &&
        (d?d->fields[0].flags:id->fields[0].flags)==XR_XIR_FIELD_PRIVATE &&
        (!d || d->fields[0].type==XR_XIR_I64) &&
        module.bytes && module.length==sizeof(XIR_PRELUDE_CANONICAL)-1 && !memcmp(module.bytes,XIR_PRELUDE_CANONICAL,module.length) &&
        name.bytes && name.length==sizeof("Context")-1 && !memcmp(name.bytes,"Context",name.length);
}
#endif
