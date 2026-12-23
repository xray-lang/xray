/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_view_access.inc.c - Independent view, Cell and retained-place decisions
 */
#include "xxir_view_access_graph.inc.c"
#include "xxir_effect_callback_loan_internal.h"
#include "xxir_view_access_entry.inc.c"
#include "xxir_view_access_epoch.inc.c"
static XrXirStatus view_access_class_fresh_input(ViewAccess *,const XrXirViewRootEvent *,
    const XrXirViewRootEvent *,bool *);
static bool view_access_scalar_storage(XrXirType);
#include "xxir_view_access_relation.inc.c"
#include "xxir_view_types_internal.h"
#include "xxir_map.h"
#include "xxir_view_loan_internal.h"
static XrXirStatus view_access_buffer_alias(ViewAccess *a,uint32_t *value) {
    uint32_t progress=0;
    while (*value>=a->body->parameter_count) {
        XrXirStatus status=xir_receive_step(a->cells?a->cells->control:NULL,&progress);if (status!=XR_XIR_OK) return status;
        if (*value-a->body->parameter_count>=a->body->instruction_count) return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *op=&a->body->instructions[*value-a->body->parameter_count];
        if (op->op!=XR_XIR_COPY && op->op!=XR_XIR_OWNED_RETAIN) break;
        if (op->args[0]>=*value) return XR_XIR_BAD_STRUCTURE;
        *value=op->args[0];
    }
    return XR_XIR_OK;
}
static XrXirStatus view_access_buffer_source(ViewAccess *a,uint32_t value,uint32_t *receiver,bool *known) {
    *known=false;if (value<a->body->parameter_count) return XR_XIR_OK;
    uint32_t instruction=value-a->body->parameter_count;
    if (instruction>=a->body->instruction_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *op=&a->body->instructions[instruction];
    ViewRootCheck *c=&a->resolver->check;
    const XrXirInstruction *producer=op;
    if(op->op==XR_XIR_INVOKE_RESULT) {
        if(op->immediate<0 || (uint64_t)op->immediate>=a->body->instruction_count)return XR_XIR_BAD_STRUCTURE;
        producer=a->body->instructions+op->immediate;
        if(producer->op!=XR_XIR_INVOKE || producer->type!=op->type ||
            producer->targets[0]>=a->body->block_count || producer->targets[0]==producer->targets[1])return XR_XIR_BAD_TYPE;
        const XrXirBlock *normal=a->body->blocks+producer->targets[0];
        if(!normal->count || normal->first!=instruction)return XR_XIR_BAD_STRUCTURE;
    }
    if((producer->op==XR_XIR_CALL || producer->op==XR_XIR_INVOKE) && producer->immediate>=0 &&
        (uint64_t)producer->immediate<c->module->function_count &&
        c->module->declarations->functions[producer->immediate].native_callable==XR_NATIVE_CALLABLE_BUFFER_SLICE_MUT_BEGIN) {
        uint32_t site=(uint32_t)(producer-a->body->instructions);bool scoped=false;
        XrXirStatus status=xir_compile_buffer_scoped_site(c->context,
            (XirEffectInput){c->module,c->construction,a->cells?a->cells->control:NULL},a->function,site,&scoped);
        if(status!=XR_XIR_OK)return status;
        if(!scoped)return XR_XIR_BAD_TYPE;
        *receiver=a->body->operands[producer->args[0]+2u];*known=true;return XR_XIR_OK;
    }
    op=producer;
    if ((op->op!=XR_XIR_CALL && op->op!=XR_XIR_INVOKE) || op->immediate<0 || (uint64_t)op->immediate>=c->module->function_count ||
        op->args[1]!=1 || op->args[0]>=a->body->operand_count) return XR_XIR_OK;
    const XrXirBorrowReturn *row=xir_borrow_return_find(c->construction,(uint32_t)op->immediate);
    uint32_t argument=a->body->operands[op->args[0]];
    if (!row) {
        uint32_t leaf=c->module->declarations->functions[op->immediate].native_callable;
        if (leaf!=XR_NATIVE_CALLABLE_BUFFER_AS_BYTES && leaf!=XR_NATIVE_CALLABLE_BUFFER_BORROW_PTR) return XR_XIR_OK;
        XrXirStatus verified=xir_native_callable_verify(c->module,(uint32_t)op->immediate);
        if (verified!=XR_XIR_OK) return verified;
        row=xir_borrow_return_find(c->construction,a->function);
        XrXirStatus status=view_access_buffer_alias(a,&argument);
        if (status!=XR_XIR_OK) return status;
        if (!row) {
            if (xr_xir_operand_type(a->body,argument)!=XR_XIR_BUFFER_STORAGE) return XR_XIR_BAD_TYPE;
            *receiver=argument;*known=true;return XR_XIR_OK;
        }
        if (leaf!=row->native_callable) return XR_XIR_OK;
        if (argument<a->body->parameter_count) return XR_XIR_OK;
        const XrXirInstruction *field=&a->body->instructions[argument-a->body->parameter_count];
        if (field->op!=XR_XIR_CLASS_GET || field->immediate!=row->field || field->type!=XR_XIR_BUFFER_STORAGE)
            return XR_XIR_OK;
        argument=field->args[0];
    }
    const XrXirTypeNode *type=xr_xir_type_node(c->module->types,xr_xir_operand_type(a->body,argument));
    if (!type || type->kind!=XR_XIR_TYPE_NOMINAL || type->nominal.declaration!=row->nominal) return XR_XIR_OK;
    XrXirStatus status=view_access_buffer_alias(a,&argument);if (status!=XR_XIR_OK) return status;
    *receiver=argument;*known=true;return XR_XIR_OK;
}
static XrXirStatus view_access_buffer_binding(ViewAccess *a,uint32_t receiver,uint32_t *cell,bool *present) {
    *present=false;ViewRootCheck *c=&a->resolver->check;
    XrXirStatus status=view_access_buffer_alias(a,&receiver);if (status!=XR_XIR_OK) return status;
    if(xir_mem_buffer_ref(c->module->types,xr_xir_operand_type(a->body,receiver))) {
        *cell=receiver;*present=true;return XR_XIR_OK;
    }
    if (receiver<a->body->parameter_count) return XR_XIR_OK;
    const XrXirInstruction *read=&a->body->instructions[receiver-a->body->parameter_count];
    if (read->op!=XR_XIR_CELL_READ || !xr_xir_type_is_cell(c->module->types,xr_xir_operand_type(a->body,read->args[0])))
        return XR_XIR_OK;
    *cell=read->args[0];*present=true;return XR_XIR_OK;
}
static XrXirStatus view_access_buffer_pointer_binding(ViewAccess *a,uint32_t value,uint32_t *cell,bool *known) {
    *known=false;
    if(!view_pointer(a->resolver->check.module->types,xr_xir_operand_type(a->body,value)))return XR_XIR_OK;
    uint32_t progress=0;
    for(uint32_t n=0;value>=a->body->parameter_count;++n) {
        XrXirStatus status=xir_receive_step(a->cells?a->cells->control:NULL,&progress);if(status!=XR_XIR_OK)return status;
        if(n>=a->body->instruction_count || value-a->body->parameter_count>=a->body->instruction_count)return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *op=a->body->instructions+value-a->body->parameter_count;
        if(op->op!=XR_XIR_COPY && op->op!=XR_XIR_OWNED_RETAIN && op->op!=XR_XIR_PTR_OFFSET && op->op!=XR_XIR_PTR_READONLY)break;
        value=op->args[0];
    }
    uint32_t receiver=0;bool source=false;
    XrXirStatus status=view_access_buffer_source(a,value,&receiver,&source);
    return status!=XR_XIR_OK || !source?status:view_access_buffer_binding(a,receiver,cell,known);
}
/* The pointer supplies an address within this same proven Buffer binding.
 * Acquisition freezes metadata aliases; it grants no pointee access while the
 * resulting exclusive view is live. Ordinary later conflict checks stay active. */
static XrXirStatus view_access_buffer_scope(ViewAccess *a,uint32_t *cell,bool *scoped) {
    *scoped=false;const XrXirInstruction *op=a->body->instructions+a->instruction;
    ViewRootCheck *c=&a->resolver->check;
    if((op->op!=XR_XIR_CALL && op->op!=XR_XIR_INVOKE) || op->immediate<0 ||
        (uint64_t)op->immediate>=c->module->function_count ||
        c->module->declarations->functions[op->immediate].native_callable!=XR_NATIVE_CALLABLE_BUFFER_SLICE_MUT_BEGIN)return XR_XIR_OK;
    bool site=false;XrXirStatus status=xir_compile_buffer_scoped_site(c->context,
        (XirEffectInput){c->module,c->construction,a->cells?a->cells->control:NULL},a->function,a->instruction,&site);
    if(status!=XR_XIR_OK)return status;
    if(!site)return XR_XIR_BAD_TYPE;
    uint32_t owner=a->body->operands[op->args[0]+2u],pointer=0;bool known=false;
    status=view_access_buffer_alias(a,&owner);
    if(status==XR_XIR_OK)status=view_access_buffer_pointer_binding(a,a->body->operands[op->args[0]],&pointer,&known);
    if(status!=XR_XIR_OK)return status;
    if(!known || owner!=pointer)return XR_XIR_BAD_VALUE;
    *cell=owner;*scoped=true;return XR_XIR_OK;
}

static XrXirStatus view_access_pair(ViewAccess *a,const ViewAccessOrigin *left_origin,
    const ViewAccessOrigin *right_origin,bool writable,ViewAccessDecision *output) {
    const XrXirViewLoanOrigin *left=&left_origin->event,*right=&right_origin->event;
    *output=VIEW_ACCESS_UNKNOWN;
    if (left->kind==XR_XIR_VIEW_LOAN_ABSENT || right->kind==XR_XIR_VIEW_LOAN_ABSENT) {*output=VIEW_ACCESS_SAFE;return XR_XIR_OK;}
    if (!writable && view_access_shared(a,right->type)) {*output=VIEW_ACCESS_SAFE;return XR_XIR_OK;}
    if (left->kind==XR_XIR_VIEW_LOAN_UNRESOLVED || right->kind==XR_XIR_VIEW_LOAN_UNRESOLVED) return XR_XIR_OK;
    if (view_pointer(a->resolver->check.module->types,left->type) &&
        view_pointer(a->resolver->check.module->types,right->type)) {
        /* Raw aliases are copyable; this compatibility proves no separation
         * and cannot remove a physical Slice's independent write restriction. */
        *output=VIEW_ACCESS_SAFE;return XR_XIR_OK;
    }
    bool entry=false;XrXirStatus status=view_access_entry_pair(a,left,right,&entry);
    if (status != XR_XIR_OK)
        return status;
    if (entry) {
        *output = VIEW_ACCESS_SAFE;
        return XR_XIR_OK;
    }
    bool ls=false,rs=false;status=view_access_origin_stable(a,left_origin,&ls);
    if (status == XR_XIR_OK)
        status = view_access_origin_stable(a, right_origin, &rs);
    if (status != XR_XIR_OK)
        return status;
    if (ls && rs && view_access_same_scope(left,right)) {
        XR_CHECK(left->function==a->function && right->function==a->function,
            "scope equality compares owned observations of the current function");
        *output=view_access_mutable(a,left->type) && view_access_mutable(a,right->type)?VIEW_ACCESS_BLOCKED:VIEW_ACCESS_SAFE;
        return XR_XIR_OK;
    }
    ViewAccessAncestor down=VIEW_ACCESS_ANCESTRY_UNKNOWN,up=down;
    if (ls && rs) {
        status=view_access_ancestor(a,left_origin,right_origin,&down);
        if (status == XR_XIR_OK)
            status = view_access_ancestor(a, right_origin, left_origin, &up);
        if (status != XR_XIR_OK)
            return status;
        if (down==VIEW_ACCESS_ANCESTOR) {*output=writable || view_access_mutable(a,right->type)?VIEW_ACCESS_BLOCKED:VIEW_ACCESS_SAFE;return XR_XIR_OK;}
        if (up==VIEW_ACCESS_ANCESTOR) {*output=VIEW_ACCESS_SAFE;return XR_XIR_OK;}
    }
    status=view_access_storage(a,left->value,right->value,left_origin->queried_value,right_origin->queried_value,output);
    if (status!=XR_XIR_OK) return status;
    if (*output==VIEW_ACCESS_BLOCKED && (!ls || !rs || down!=VIEW_ACCESS_NO_ANCESTOR || up!=VIEW_ACCESS_NO_ANCESTOR))
        *output=VIEW_ACCESS_UNKNOWN;
    return XR_XIR_OK;
}
static XrXirStatus view_access_presence(ViewAccess *a,uint32_t owner,const XrXirViewLoanOrigin *left,
    const XrXirViewLoanOrigin *right,bool *present) {
    *present=true;if ((!left || !left->choice_count) && !right->choice_count) return XR_XIR_OK;
    ViewRootCheck *c=&a->resolver->check;
    uint64_t fixed=sizeof(XrXirCompileContext)+sizeof(XirViewOwnerPathRequest);
    if (c->reserved>c->context->limits.frame_bytes || fixed>c->context->limits.frame_bytes-c->reserved)
        return XR_XIR_BUDGET;
    XrXirCompileContext remaining=*c->context;remaining.limits.frame_bytes-=c->reserved+fixed;
    XirViewOwnerPathRequest request={a->function,a->instruction,owner,left?left->choices:NULL,right->choices,
        left?left->choice_count:0,right->choice_count};
    return xir_compile_view_owner_path_possible(&remaining,c->module,&request,present,NULL);
}
static XrXirStatus view_access_same_owned_leaf(ViewAccess *a,const ViewAccessOrigin *left,
    const ViewAccessOrigin *right,bool *same) {
    *same=false;
    if (view_access_same_scope(&left->event,&right->event)) {
        bool l=false,r=false;XrXirStatus status=view_access_entry_origin(a,&left->event,&l);
        if (status==XR_XIR_OK) status=view_access_entry_origin(a,&right->event,&r);
        if (status != XR_XIR_OK)
            return status;
        if (l && r) {
            *same = true;
            return XR_XIR_OK;
        }
    }
    if (!view_access_mutable(a,left->event.type) || !view_access_same_scope(&left->event,&right->event)) return XR_XIR_OK;
    bool ls=false,rs=false;XrXirStatus status=view_access_origin_stable(a,left,&ls);
    if (status==XR_XIR_OK) status=view_access_origin_stable(a,right,&rs);
    if (status == XR_XIR_OK)
        *same = ls && rs;
    return status;
}
/* A view parameter is granted at call entry. The caller refuses to lend a view
 * of a module binding to code that may write that binding, so storage reached
 * through a module binding is apart from every entry view of this body.
 * Captures are excluded: a closure's captured view is checked by no call. */
static XrXirStatus view_access_entry_module(ViewAccess *a,const XrXirViewLoanOrigin *loan,uint32_t value,bool *apart) {
    *apart=false;bool input=false;uint32_t slot=0;
    const XrXirModule *module=a->resolver->check.module;
    const XrXirDeclarations *declarations=module->declarations;
    if (!declarations || !declarations->functions || a->function>=module->function_count ||
        loan->value<declarations->functions[a->function].capture_count) return XR_XIR_OK;
    XrXirStatus status=view_access_entry_origin(a,loan,&input);
    if (status==XR_XIR_OK && input) *apart=xir_module_slot_root(module,a->body,value,&slot);
    return status;
}
/* A nominal value can touch a borrowed view's owner only through members
 * whose types can own storage of the view element type. The proof walks the
 * declared member types without allocating: fixed bounds or any opaque member
 * (callable, Cell, view, pointer, buffer, task, channel, generic or native)
 * refuse the shortcut and leave the ordinary root analysis in charge. */
#define VIEW_REACH_LIMIT 64u
#define VIEW_REACH_WORK_LIMIT 4096u
typedef struct ViewReach {
    const XrXirTypes *types;
    XrXirType element;
    /* A library may gain descendants of an exported open class in importers. */
    bool open_world;
    uint32_t visited[VIEW_REACH_LIMIT];
    uint32_t visited_count, steps_left;
} ViewReach;
static bool view_reach_step(ViewReach *r) {
    if (!r->steps_left) return false;
    --r->steps_left;
    return true;
}
static bool view_reach_type_apart(ViewReach *r, XrXirType type, uint32_t depth);
/* A Lowered table keeps the declared facts as identities and the member types
 * in each type node. A declaration without a node has no value in the program. */
static XrXirNominalIdentity view_reach_nominal(const XrXirNominalTable *table, uint32_t declaration) {
    if (table->identities) return table->identities[declaration];
    const XrXirNominalDeclaration *d = &table->declarations[declaration];
    return (XrXirNominalIdentity){.exported = d->exported, .arity = d->parameter_count,
        .field_count = d->field_count, .kind = d->kind, .flags = d->flags, .native = d->native,
        .parent = d->parent};
}
static bool view_reach_fields_apart(ViewReach *r, const XrXirNominalIdentity *d, uint32_t declaration,
    uint32_t depth) {
    /* An open file is a host handle; it keeps no storage of the program. */
    if (d->native.native_id == XR_NATIVE_DECLARATION_FILE_STORAGE) return true;
    if (d->native.native_id || d->arity || d->kind > XR_XIR_NOMINAL_CLASS) return false;
    const XrXirNominalDeclaration *declared = r->types->nominals->declarations;
    if (declared) {
        const XrXirNominalField *fields = declared[declaration].fields;
        if (d->field_count && !fields) return false;
        for (uint32_t f = 0; f < d->field_count; ++f)
            if (!view_reach_type_apart(r, fields[f].type, depth + 1)) return false;
        return true;
    }
    for (uint32_t n = 0; n < r->types->count; ++n) {
        const XrXirTypeNode *node = &r->types->nodes[n];
        if (node->kind != XR_XIR_TYPE_NOMINAL || node->nominal.declaration != declaration) continue;
        if (node->nominal.field_count && !node->nominal.fields) return false;
        for (uint32_t f = 0; f < node->nominal.field_count; ++f)
            if (!view_reach_type_apart(r, node->nominal.fields[f], depth + 1)) return false;
        return true;
    }
    return true;
}
static bool view_reach_descends(ViewReach *r, uint32_t candidate, uint32_t ancestor, bool *descends) {
    if (!view_reach_step(r)) return false;
    const XrXirNominalTable *table = r->types->nominals;
    *descends = false;
    uint32_t parent = view_reach_nominal(table, candidate).parent;
    for (uint32_t step = 0; parent && step < VIEW_REACH_LIMIT; ++step) {
        if (parent > table->count || !view_reach_step(r)) return false;
        if (parent - 1u == ancestor) {
            *descends = true;
            return true;
        }
        parent = view_reach_nominal(table, parent - 1u).parent;
    }
    return !parent;
}
static bool view_reach_declaration_apart(ViewReach *r, uint32_t declaration, uint32_t depth) {
    const XrXirNominalTable *table = r->types->nominals;
    if (depth >= VIEW_REACH_LIMIT || declaration >= table->count || !view_reach_step(r)) return false;
    for (uint32_t v = 0; v < r->visited_count; ++v)
        if (r->visited[v] == declaration) return true;
    if (r->visited_count == VIEW_REACH_LIMIT) return false;
    r->visited[r->visited_count++] = declaration;
    XR_DCHECK(r->visited_count <= VIEW_REACH_LIMIT, "Reach proof keeps its fixed visit bound");
    const XrXirNominalIdentity d = view_reach_nominal(table, declaration);
    if (!view_reach_fields_apart(r, &d, declaration, depth)) return false;
    if (d.kind != XR_XIR_NOMINAL_CLASS) return true;
    if (r->open_world && d.exported && !(d.flags & XR_XIR_NOMINAL_FINAL)) return false;
    /* A class value carries every ancestor field and may be any descendant. */
    if (d.parent && !view_reach_declaration_apart(r, d.parent - 1u, depth + 1)) return false;
    for (uint32_t e = 0; e < table->count; ++e) {
        bool descends;
        if (!view_reach_descends(r, e, declaration, &descends) ||
            (descends && !view_reach_declaration_apart(r, e, depth + 1))) return false;
    }
    return true;
}
static bool view_reach_type_apart(ViewReach *r, XrXirType type, uint32_t depth) {
    /* Different paths can share a structural type, so depth alone cannot cap work. */
    if (depth >= VIEW_REACH_LIMIT || !view_reach_step(r)) return false;
    if (type == XR_XIR_UNIT || type == XR_XIR_BOOL || type == XR_XIR_RUNE || type == XR_XIR_STRING ||
        type == XR_XIR_NEVER || xr_xir_type_is_number(type)) return true;
    const XrXirTypeNode *node = xr_xir_type_node(r->types, type);
    if (!node) return false;
    switch (node->kind) {
        case XR_XIR_TYPE_NOMINAL: {
            const XrXirNominalTable *table = r->types->nominals;
            if (node->nominal.argument_count || node->parameter_span || !table || (!table->declarations && !table->identities))
                return false;
            return view_reach_declaration_apart(r, node->nominal.declaration, depth + 1);
        }
        case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_FIXED_ARRAY:
            return node->element != r->element && view_reach_type_apart(r, node->element, depth + 1);
        case XR_XIR_TYPE_MAP:
            return view_reach_type_apart(r, node->element, depth + 1) &&
                view_reach_type_apart(r, node->result, depth + 1);
        case XR_XIR_TYPE_SET: case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_ATOMIC:
            return view_reach_type_apart(r, node->element, depth + 1);
        case XR_XIR_TYPE_TUPLE:
            if (node->parameter_count && !node->parameters) return false;
            for (uint32_t p = 0; p < node->parameter_count; ++p)
                if (!view_reach_type_apart(r, node->parameters[p].type, depth + 1)) return false;
            return true;
        default:
            return false;
    }
}
static bool view_access_owner_unreachable(const ViewAccess *a, uint32_t value, uint32_t owner) {
    const XrXirTypes *types = a->resolver->check.module->types;
    XrXirType object = xr_xir_operand_type(a->body, value);
    const XrXirTypeNode *view = xr_xir_type_node(types, xr_xir_operand_type(a->body, owner));
    const XrXirTypeNode *node = xr_xir_type_node(types, object);
    if (!view || (view->kind != XR_XIR_TYPE_SLICE && view->kind != XR_XIR_TYPE_MUT_SLICE) ||
        !node || (node->kind != XR_XIR_TYPE_NOMINAL && !xr_xir_data_union_all_classes(types, object))) return false;
    ViewReach reach = {.types = types, .element = view->element,
        .open_world = a->resolver->check.module->linkage_kind == XR_XIR_LIBRARY,
        .steps_left = VIEW_REACH_WORK_LIMIT};
    if (node->kind == XR_XIR_TYPE_NOMINAL) return view_reach_type_apart(&reach, object, 0);
    for (uint32_t p = 0; p < node->parameter_count; ++p)
        if (!view_reach_type_apart(&reach, node->parameters[p].type, 0)) return false;
    return true;
}
static XrXirStatus view_access_owner(ViewAccess *a,uint32_t value,uint32_t owner,bool writable,bool view,bool *blocked) {
    if (blocked) *blocked=false;
    if (!view && view_access_owner_unreachable(a,value,owner)) return XR_XIR_OK;
    if (view && value==owner && view_leaves_at(a->resolver->check.module->types,a->resolver->check.flags,
        xr_xir_operand_type(a->body,value))==1) return XR_XIR_OK;
    /* Shared owners never block a read; aggregate input identities do not
     * need expansion to establish this permission-independent relation. */
    if (!writable && view_access_shared(a,xr_xir_operand_type(a->body,owner))) return XR_XIR_OK;
    if(writable&&view && view_pointer(a->resolver->check.module->types,xr_xir_operand_type(a->body,owner))) {
        const XrXirInstruction *call=a->body->instructions+a->instruction;
        if((call->op==XR_XIR_CALL_INDIRECT || call->op==XR_XIR_INVOKE_INDIRECT) &&
            call->args[1]==1 && call->args[0]<a->body->operand_count) {
            uint32_t argument=a->body->operands[call->args[0]],current=value;
            XrXirStatus status=view_access_buffer_alias(a,&argument);
            if(status==XR_XIR_OK)status=view_access_buffer_alias(a,&current);
            if(status!=XR_XIR_OK)return status;
            if(current==argument && view_access_mutable(a,xr_xir_operand_type(a->body,current))) {
                uint32_t receiver=0,cell=0,borrowed=0;bool source=false,binding=false,known=false;
                status=view_access_buffer_source(a,current,&receiver,&source);
                if(status==XR_XIR_OK&&source)status=view_access_buffer_binding(a,receiver,&cell,&binding);
                if(status==XR_XIR_OK&&binding)status=view_access_buffer_pointer_binding(a,owner,&borrowed,&known);
                if(status!=XR_XIR_OK)return status;
                if(binding&&known&&cell==borrowed)return XR_XIR_OK;
            }
        }
    }
    if(writable&&!view && view_pointer(a->resolver->check.module->types,xr_xir_operand_type(a->body,owner))) {
        uint32_t cell=0;bool scoped=false;XrXirStatus status=view_access_buffer_scope(a,&cell,&scoped);
        if(status!=XR_XIR_OK)return status;
        if(scoped) {
            uint32_t current=value,borrowed=0;bool known=false;
            status=view_access_buffer_alias(a,&current);
            if(status==XR_XIR_OK && current==cell)status=view_access_buffer_pointer_binding(a,owner,&borrowed,&known);
            if(status!=XR_XIR_OK)return status;
            if(current==cell && known && borrowed==cell)return XR_XIR_OK;
        }
    }
    ViewAccessOrigin *left=NULL,*right=NULL;XrXirStatus status=view_access_origins(a,owner,&right);
    if (status == XR_XIR_OK && view)
        status = view_access_origins(a, value, &left);
    if (status != XR_XIR_OK)
        return status;
    bool all_safe=true,all_blocked=true,any=false;
    for (ViewAccessOrigin *r=right;r;r=r->next) {
        if (!view) {
            bool apart=false;status=view_access_entry_module(a,&r->event,value,&apart);
            if (status!=XR_XIR_OK) return status;
            if (apart) {all_blocked=false;any=true;continue;}
            ViewAccessDecision decision=VIEW_ACCESS_UNKNOWN;
            if (writable && r->event.kind==XR_XIR_VIEW_LOAN_CALL) {
                uint32_t receiver=0,cell=0;bool known=false,present=false;
                status=view_access_buffer_source(a,r->event.value,&receiver,&known);
                if (status==XR_XIR_OK && known) status=view_access_buffer_binding(a,receiver,&cell,&present);
                if (status==XR_XIR_OK && present) status=view_access_storage(a,value,cell,value,cell,&decision);
                if (status!=XR_XIR_OK) return status;
                if (present && decision!=VIEW_ACCESS_SAFE) return decision==VIEW_ACCESS_BLOCKED?XR_XIR_BAD_VALUE:XR_XIR_UNRESOLVED;
            }
            if (r->event.kind==XR_XIR_VIEW_LOAN_ABSENT || (!writable && view_access_shared(a,r->event.type)))
                decision=VIEW_ACCESS_SAFE;
            else if (r->event.kind==XR_XIR_VIEW_LOAN_UNRESOLVED) decision=VIEW_ACCESS_UNKNOWN;
            else {status=view_access_storage(a,value,r->event.value,value,r->queried_value,&decision);if (status!=XR_XIR_OK) return status;}
            if (decision!=VIEW_ACCESS_SAFE) {
                bool present=true;status=view_access_presence(a,owner,NULL,&r->event,&present);
                if (status != XR_XIR_OK)
                    return status;
                if (!present)
                    decision = VIEW_ACCESS_SAFE;
            }
            all_safe&=decision==VIEW_ACCESS_SAFE;all_blocked&=decision==VIEW_ACCESS_BLOCKED;any=true;continue;
        }
        for (ViewAccessOrigin *l=left;l;l=l->next) {
            bool compatible=false;status=view_access_compatible(&l->event,&r->event,&compatible);
            if (status != XR_XIR_OK)
                return status;
            if (!compatible)
                continue;
            /* An owner contains its own admitted input subtree or Mut leaf.
             * Every other leaf still participates, including local children. */
            bool own=false;
            if (value==owner) status=view_access_same_owned_leaf(a,l,r,&own);
            if (status!=XR_XIR_OK) return status;
            ViewAccessDecision decision=own?VIEW_ACCESS_SAFE:VIEW_ACCESS_UNKNOWN;
            bool write=writable && (!view_access_shared(a,l->event.type) ||
                view_pointer(a->resolver->check.module->types,l->event.type));
            if (!own) status=view_access_pair(a,l,r,write,&decision);
            if (status!=XR_XIR_OK) return status;
            if (decision!=VIEW_ACCESS_SAFE) {
                bool present=true;status=view_access_presence(a,owner,&l->event,&r->event,&present);
                if (status != XR_XIR_OK)
                    return status;
                if (!present)
                    decision = VIEW_ACCESS_SAFE;
            }
            all_safe&=decision==VIEW_ACCESS_SAFE;all_blocked&=decision==VIEW_ACCESS_BLOCKED;any=true;
        }
    }
    XrXirStatus result=!any || all_safe?XR_XIR_OK:all_blocked?XR_XIR_BAD_VALUE:XR_XIR_UNRESOLVED;
    if (blocked)
        *blocked = result == XR_XIR_BAD_VALUE;
    return result;
}
static XrXirStatus view_access_use(ViewAccess *a,const XrXirViewOwnerSet *owners,uint32_t value,bool writable,bool view,bool *blocked) {
    if (blocked) *blocked=false;
    for (uint32_t p=0;p<owners->count;++p) {

        if (!(owners->bits[p/64]&(UINT64_C(1)<<(p%64)))) continue;
        uint32_t raw=a->cache[owners->values[p]].raw_index;
        if (raw && !(a->raw_live[(size_t)a->instruction*a->raw_words+(raw-1u)/64u]&
            (UINT64_C(1)<<((raw-1u)%64u)))) continue;
        XrXirStatus status=view_access_owner(a,value,owners->values[p],writable,view,blocked);
        if (status!=XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus view_access_constructor(ViewAccess *a,uint32_t value) {
    uint32_t receiver=0;bool buffer=false;
    XrXirStatus status=view_access_buffer_source(a,value,&receiver,&buffer);
    if (status!=XR_XIR_OK) return status;
    if (buffer) {
        uint32_t cell=0;bool binding=false;
        status=view_access_buffer_binding(a,receiver,&cell,&binding);if (status!=XR_XIR_OK) return status;
        bool stable=receiver<a->body->parameter_count || binding;
        if (!stable && xr_xir_operand_type(a->body,receiver)==XR_XIR_BUFFER_STORAGE) {
            const XrXirInstruction *producer=&a->body->instructions[receiver-a->body->parameter_count];
            const XrXirModule *module=a->resolver->check.module;
            if (producer->op==XR_XIR_CALL && producer->immediate>=0 && (uint64_t)producer->immediate<module->function_count) {
                uint32_t leaf=module->declarations->functions[producer->immediate].native_callable;
                if (leaf==XR_NATIVE_CALLABLE_BUFFER_ALLOCATE || leaf==XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ZEROED ||
                    leaf==XR_NATIVE_CALLABLE_BUFFER_ALLOCATE_ALIGNED) {
                    status=xir_native_callable_verify(module,(uint32_t)producer->immediate);stable=status==XR_XIR_OK;
                }
            }
        }
        if (!stable) status=view_access_class_body(a,receiver,&stable);
        if (status!=XR_XIR_OK) return status;
        if (stable) return XR_XIR_OK;
    }
    ViewRootComparison roots={a->resolver,NULL,false};XirViewRootRequest request={a->function,value,a->instruction,NULL,0};
    status=xir_compile_view_root_resolver_query(a->resolver,&request,view_root_save,&roots,NULL,a->cells?a->cells->control:NULL);
    bool unresolved=!roots.left;
    for (ViewRootSaved *p=roots.left;p && status==XR_XIR_OK;p=p->next) {
        const XrXirViewRootEvent *event=&p->event;
        unresolved|=event->opaque_suffix || event->dynamic_identity || event->kind==XR_XIR_VIEW_ROOT_UNRESOLVED || event->kind==XR_XIR_VIEW_ROOT_MODULE;
        for (uint32_t i=0;i<event->step_count;++i) {

            unresolved|=xr_xir_type_is_class(a->resolver->check.module->types,event->steps[i].container);
        }
    }
    view_access_roots_free(a,&roots);return status!=XR_XIR_OK?status:unresolved?XR_XIR_UNRESOLVED:XR_XIR_OK;
}
static bool view_access_structural(XrXirOp op) {
    return op==XR_XIR_PHI || op==XR_XIR_COPY || op==XR_XIR_OWNED_RETAIN ||
        op==XR_XIR_VIEW_MOVE || op==XR_XIR_RETURN ||
        op==XR_XIR_PTR_NULL || op==XR_XIR_PTR_READONLY || op==XR_XIR_PTR_OFFSET ||
        op==XR_XIR_VIEW_END || op==XR_XIR_VIEW_CLEANUP || op==XR_XIR_RELEASE || op==XR_XIR_NULLABLE_NONE || op==XR_XIR_NULLABLE_SOME ||
        op==XR_XIR_NULLABLE_UNWRAP || op==XR_XIR_NULLABLE_IS_SOME || op==XR_XIR_TUPLE_NEW || op==XR_XIR_TUPLE_FIELD ||
        xr_xir_op_makes_cell(op) || op==XR_XIR_CELL_PLACE || op==XR_XIR_OBJECT_PLACE || op==XR_XIR_FIELD_PLACE || op==XR_XIR_INDEX_PLACE;
}
static uint32_t view_access_operands(const ViewAccess *a,const XrXirInstruction *op) {
    if (op->op==XR_XIR_NULLABLE_SOME && xr_xir_nullable_is_unit(a->resolver->check.module->types,op->type)) return 0;
    if (op->op==XR_XIR_SLOT_INIT || op->op==XR_XIR_SLOT_STORE) {
        const XrXirDeclarations *d=a->resolver->check.module->declarations;
        return xr_xir_slot_payload_operands(d->slots,d->slot_count,op);
    }
    if (op->op==XR_XIR_CELL_READ || op->op==XR_XIR_CELL_WRITE_TAKE || op->op==XR_XIR_CELL_WRITE || op->op==XR_XIR_CELL_LOCAL_WRITE)
        return xr_xir_cell_payload_operands(a->resolver->check.module->types,xr_xir_operand_type(a->body,op->args[0]),op->op);
    return xr_xir_op_uses_operand_table(op->op)?op->args[1]:view_access_rules[op->op].operands;
}
static XrXirStatus view_access_binding(ViewAccess *a,const XrXirInstruction *op,bool *handled) {
    *handled=op->op==XR_XIR_LOCAL_NEW || op->op==XR_XIR_LOCAL_READ || op->op==XR_XIR_LOCAL_WRITE ||
        op->op==XR_XIR_LOCAL_UNINIT || op->op==XR_XIR_OWNED_LOCAL_NEW || op->op==XR_XIR_OWNED_LOCAL_READ ||
        op->op==XR_XIR_OWNED_LOCAL_WRITE || op->op==XR_XIR_SCALAR_LOCAL_NEW ||
        op->op==XR_XIR_SCALAR_LOCAL_READ || op->op==XR_XIR_SCALAR_LOCAL_WRITE ||
        ((op->op==XR_XIR_PLACE_READ || op->op==XR_XIR_PLACE_WRITE) &&
        xr_xir_place_kind(a->body,op->args[0])==XR_XIR_PLACE_LOCAL);
    if (!*handled) return XR_XIR_OK;
    ViewRootCheck *c=&a->resolver->check;
    /* Borrowed transfers still require their availability proof. */
    if (view_flags_at(c->module->types,c->flags,op->type)) return XR_XIR_UNRESOLVED;
    for (uint32_t p=0;p<view_access_operands(a,op);++p) {

        uint32_t value=xr_xir_op_uses_operand_table(op->op)?a->body->operands[op->args[0]+p]:op->args[p];
        if (view_flags_at(c->module->types,c->flags,xr_xir_operand_type(a->body,value))) return XR_XIR_UNRESOLVED;
    }
    return XR_XIR_OK;
}
/* Only complete data edges are transparent here. Behavior and foreign handles
 * may hide captures; zero view flags never classify those payloads as plain. */
static bool view_access_plain_at(const uint8_t *plain,uint32_t before,XrXirType type) {
    if (type==XR_XIR_UNIT || type==XR_XIR_BOOL || type==XR_XIR_RUNE || type==XR_XIR_STRING ||
        xr_xir_type_is_number(type)) return true;
    uint32_t index=(uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE;
    return plain && index<before && plain[index];
}
static XrXirStatus view_access_plain_poll(const ViewAccess *a,uint32_t index) {
    return index%64u || !a->cells || !a->cells->control ? XR_XIR_OK :
        xir_compile_resource_status(xr_compile_request_control_poll(a->cells->control));
}
static XrXirStatus view_access_plain_storage(ViewAccess *a,XrXirType type,bool *output) {
    *output=false;
    if (view_access_plain_at(NULL,0,type)) {*output=true;return XR_XIR_OK;}
    const XrXirTypes *types=a->resolver->check.module->types;
    if (!types || !types->count || !types->nodes) return XR_XIR_OK;
    XrXirStatus status=XR_XIR_OK;uint8_t *plain=view_access_allocate(a,types->count,&status);
    if (!plain) return status;
    /* Descriptor verification already proved the earlier-edge DAG and every
     * payload. Each physical edge is visited once, including shared subgraphs. */
    for (uint32_t i=0;i<types->count && status==XR_XIR_OK;++i) {
        status=view_access_plain_poll(a,i);if (status!=XR_XIR_OK) break;
        const XrXirTypeNode *node=types->nodes+i;bool valid=false;
        if (node->parameter_span) continue;
        if (node->kind==XR_XIR_TYPE_NULLABLE || node->kind==XR_XIR_TYPE_ARRAY || node->kind==XR_XIR_TYPE_SET)
            valid=view_access_plain_at(plain,i,node->element);
        else if (node->kind==XR_XIR_TYPE_MAP)
            valid=view_access_plain_at(plain,i,node->element) && view_access_plain_at(plain,i,node->result);
        else if (node->kind==XR_XIR_TYPE_TUPLE) {
            valid=true;
            for (uint32_t p=0;p<node->parameter_count && valid;++p) {
                status=view_access_plain_poll(a,p);if (status!=XR_XIR_OK) break;
                valid=view_access_plain_at(plain,i,node->parameters[p].type);
            }
        }
        plain[i]=(uint8_t)valid;
    }
    if (status==XR_XIR_OK) *output=view_access_plain_at(plain,types->count,type);
    view_access_release(a,plain,types->count);return status;
}
static bool view_access_scalar_storage(XrXirType type) {
    return type==XR_XIR_BOOL || type==XR_XIR_RUNE || xr_xir_type_is_number(type);
}
/* Scan every physical operand, including all branches and back edges. In
 * the creator classify all Cell uses together. The sole environment input
 * in the target must be read directly. A loaded map can only feed a query,
 * never an alias, a forwarded value or an update. */
static XrXirStatus view_access_map_uses(ViewAccess *a,const XrXirFunction *body,bool creator) {
    const XrXirModule *module=a->resolver->check.module;
    for (uint32_t i=0;i<body->instruction_count;++i) {
        XrXirStatus status=xir_receive_step(a->cells->control,&a->map_progress);
        if (status!=XR_XIR_OK) return status;
        const XrXirInstruction *op=body->instructions+i;
        /* The end of an owner binds nothing. */
        if (op->op==XR_XIR_RELEASE) continue;
        uint32_t count=xir_instruction_operand_count(body,op,module);
        bool table=xr_xir_op_uses_operand_table(op->op);
        if (table ? (op->args[0]>body->operand_count || count>body->operand_count-op->args[0]) :
            count>sizeof(op->args)/sizeof(op->args[0])) return XR_XIR_BAD_STRUCTURE;
        for (uint32_t p=0;p<count;++p) {
            status=xir_receive_step(a->cells->control,&a->map_progress);
            if (status!=XR_XIR_OK) return status;
            if (op->op==XR_XIR_PHI && !(p&1u)) continue;
            uint32_t value=table?body->operands[op->args[0]+p]:op->args[p];
            bool loaded=false;
            if (value>=body->parameter_count) {
                if (value-body->parameter_count>=body->instruction_count) return XR_XIR_BAD_STRUCTURE;
                const XrXirInstruction *producer=body->instructions+(value-body->parameter_count);
                if (producer->op==XR_XIR_CELL_READ) {
                    if (!p && (op->op==XR_XIR_MAP_GET || op->op==XR_XIR_MAP_INDEX ||
                        op->op==XR_XIR_HASH_LEN || op->op==XR_XIR_HASH_CONTAINS)) continue;
                    value=producer->args[0];
                    if (value>=(uint64_t)body->parameter_count+body->instruction_count) return XR_XIR_BAD_STRUCTURE;
                    loaded=true;
                } else if (creator && (producer->op==XR_XIR_MAP_LITERAL || producer->op==XR_XIR_MAP_NEW)) {
                    ViewAccessCache *entry=a->cache+value;
                    if (xr_xir_op_makes_cell(op->op) && !p && !entry->bound) entry->bound=true;
                    else entry->other_use=true;
                    continue;
                } else if (!xr_xir_op_makes_cell(producer->op)) continue;
            }
            if (!loaded && op->op==XR_XIR_CELL_READ && !p) continue;
            if (!creator) {
                if (!value) return XR_XIR_UNRESOLVED;
                continue;
            }
            ViewAccessCache *cache=a->cache+value;
            if (!loaded && op->op==XR_XIR_FUNCTION_REF && !cache->bound) cache->bound=true;
            else cache->other_use=true;
        }
    }
    return XR_XIR_OK;
}
/* Map<string,i64> is the supported Map Cell binding. Its fresh payload and
 * Cell must each have a single binding. The shared constructor uses the upper
 * bound of observed placements: a frame occurrence cannot cancel an owning
 * one. A missing, unresolved or partial observation proves nothing. */
static XrXirStatus view_access_map_capture(ViewAccess *a,const XrXirInstruction *binding,
    uint32_t value,XrXirType payload) {
    const ViewRootCheck *c=&a->resolver->check;
    const XrXirModule *module=c->module;
    if (!a->cells || !a->cells->owner || !a->cells->role || !a->cells->effects || binding->args[1]!=1 ||
        binding->immediate<0 || (uint64_t)binding->immediate>=module->function_count ||
        value<a->body->parameter_count || value-a->body->parameter_count>=a->body->instruction_count ||
        !xr_xir_type_is_map(module->types,payload) || xr_xir_map_key(module->types,payload)!=XR_XIR_STRING ||
        xr_xir_map_element(module->types,payload)!=XR_XIR_I64) return XR_XIR_UNRESOLVED;
    uint32_t target=(uint32_t)binding->immediate;
    const XrXirInstruction *cell=a->body->instructions+(value-a->body->parameter_count);
    if (!xr_xir_op_makes_cell(cell->op) || !module->functions[target].parameter_count ||
        xr_xir_cell_provenance_origin(a->cells->owner,a->function,value)!=XR_XIR_CELL_ORIGIN_OWNED ||
        a->cells->role(a->cells->owner,target,0)!=XR_XIR_CELL_PROOF_OWNED_CAPTURE)
        return XR_XIR_UNRESOLVED;
    uint32_t initial=cell->args[0];
    if (initial<a->body->parameter_count || initial-a->body->parameter_count>=a->body->instruction_count)
        return XR_XIR_UNRESOLVED;
    XrXirOp source=a->body->instructions[initial-a->body->parameter_count].op;
    if (source!=XR_XIR_MAP_LITERAL && source!=XR_XIR_MAP_NEW) return XR_XIR_UNRESOLVED;
    uint32_t edge=c->heads[c->offsets[target]];
    if (edge>=c->edge_count || c->edges[edge].next!=UINT32_MAX ||
        c->edges[edge].function!=a->function || c->edges[edge].value!=value) return XR_XIR_UNRESOLVED;
    XirViewLoanFacts facts={0};
    XrXirStatus status=xir_effects_view_loan_facts(c->context,a->cells->effects,&facts);
    if (status!=XR_XIR_OK) return status;
    if (facts.restrictions.function_count!=module->function_count) return XR_XIR_BAD_STRUCTURE;
    const XirClosurePlacement *rows=facts.restrictions.placements;
    if (!rows) return XR_XIR_UNRESOLVED;
    uint32_t first=0,end=facts.restrictions.placement_count,result=a->body->parameter_count+a->instruction;
    while (first<end) {
        status=xir_receive_step(a->cells->control,&a->map_progress);
        if (status!=XR_XIR_OK) return status;
        uint32_t mid=first+(end-first)/2;
        if (rows[mid].function<a->function || (rows[mid].function==a->function && rows[mid].value<result))
            first=mid+1;
        else end=mid;
    }
    if (first>=facts.restrictions.placement_count || rows[first].function!=a->function || rows[first].value!=result)
        return XR_XIR_UNRESOLVED;
    bool owned=false;
    for (uint32_t n=first;n<facts.restrictions.placement_count &&
        rows[n].function==a->function && rows[n].value==result;++n) {
        status=xir_receive_step(a->cells->control,&a->map_progress);
        if (status!=XR_XIR_OK) return status;
        if ((rows[n].storage!=XIR_CLOSURE_FRAME && rows[n].storage!=XIR_CLOSURE_OWNED) || rows[n].remainder ||
            rows[n].environment==XIR_EXECUTION_UNKNOWN_ENVIRONMENT) return XR_XIR_UNRESOLVED;
        owned|=rows[n].storage==XIR_CLOSURE_OWNED;
    }
    if (!owned) return XR_XIR_UNRESOLVED;
    if (!a->cache[value].bound) {
        status=view_access_map_uses(a,a->body,true);
        if (status!=XR_XIR_OK) return status;
    }
    if (!a->cache[value].bound || a->cache[value].other_use ||
        !a->cache[initial].bound || a->cache[initial].other_use) return XR_XIR_UNRESOLVED;
    return view_access_map_uses(a,module->functions+target,false);
}
#include "xxir_view_access_class_candidate.inc.c"
#include "xxir_view_access_uncaptured.inc.c"
static XrXirStatus view_access_callback_origin(ViewAccess *a,uint32_t value,uint32_t *parameter,bool *complete) {
    *complete=false;ViewRootCheck *c=&a->resolver->check;
    uint64_t total=(uint64_t)a->body->parameter_count+a->body->instruction_count;
    for (uint64_t depth=0;depth<total;++depth) {
        ViewAccessOrigin *origins=NULL;XrXirStatus status=view_access_origins(a,value,&origins);
        if (status!=XR_XIR_OK || !origins || origins->next) return status;
        XrXirViewLoanOrigin origin=origins->event;
        if (origin.function!=a->function || origin.repeated_phi || origin.selection_count) return XR_XIR_OK;
        for (uint32_t p=0;p<origin.choice_count;++p) {
            if (origin.choices[p].block>=a->body->block_count) return XR_XIR_BAD_STRUCTURE;
            if (a->repeated[origin.choices[p].block]) return XR_XIR_OK;
        }
        if (origin.kind==XR_XIR_VIEW_LOAN_INPUT) {
            bool entry=false;status=view_access_entry_origin(a,&origin,&entry);
            if (status!=XR_XIR_OK || !entry) return status;
            uint32_t capture=c->module->declarations->functions[a->function].capture_count;
            if (origin.value<capture || origin.value>=a->body->parameter_count) return XR_XIR_OK;
            *parameter=origin.value;*complete=true;return XR_XIR_OK;
        }
        if ((origin.kind!=XR_XIR_VIEW_LOAN_REBORROW && origin.kind!=XR_XIR_VIEW_LOAN_CALL) ||
            origin.source>=value) return XR_XIR_OK;
        const XrXirTypeNode *source=xr_xir_type_node(c->module->types,xr_xir_operand_type(a->body,origin.source));
        if (!source || source->kind!=XR_XIR_TYPE_SLICE ||
            (source->element!=XR_XIR_I64 && source->element!=XR_XIR_U8)) return XR_XIR_OK;
        value=origin.source;
    }
    return XR_XIR_OK;
}
/* Conditional entry grants cover every actual live origin, not merely one
 * pair found in a module summary. Unknown, captured and mixed roots retain
 * their independent unresolved obligation. */
static XrXirStatus view_access_callback_entry(ViewAccess *a,const XrXirViewOwnerEvent *event,
    uint32_t receiver,bool *granted) {
    *granted=false;
    if (!a->cells || !a->cells->effects) return XR_XIR_OK;
    ViewRootCheck *c=&a->resolver->check;uint32_t callback=0;bool formal=false;
    XrXirStatus status=xir_effects_callback_loan_receiver(c->context,c->module,a->cells->effects,
        a->function,receiver,&callback,&formal);
    if (status!=XR_XIR_OK || !formal) return status;
    for (uint32_t p=0;p<event->before.count;++p) {
        if (!(event->before.bits[p/64u]&(UINT64_C(1)<<(p%64u)))) continue;
        uint32_t value=event->before.values[p];
        const XrXirTypeNode *type=xr_xir_type_node(c->module->types,xr_xir_operand_type(a->body,value));
        if (!type || type->kind!=XR_XIR_TYPE_SLICE ||
            (type->element!=XR_XIR_I64 && type->element!=XR_XIR_U8)) return XR_XIR_OK;
        uint32_t loan=0;bool complete=false;status=view_access_callback_origin(a,value,&loan,&complete);
        if (status!=XR_XIR_OK || !complete) return status;
        const XrXirTypeNode *parameter=xr_xir_type_node(c->module->types,a->body->parameters[loan]);
        if (!parameter || parameter->kind!=XR_XIR_TYPE_SLICE || parameter->element!=type->element) return XR_XIR_OK;
        bool paired=false;
        status=xir_effects_callback_loan_contract(c->context,c->module,a->cells->effects,a->function,
            callback,XIR_MODULE_EFFECT_PARAMETER,loan,&paired);
        if (status!=XR_XIR_OK || !paired) return status;
    }
    *granted=true;return XR_XIR_OK;
}
static XrXirStatus view_access_callable_captures(ViewAccess *a,const XrXirViewOwnerEvent *event,uint32_t receiver) {
    uint32_t producer=UINT32_MAX;
    XrXirStatus status=view_root_reference_producer(&a->resolver->check,a->function,
        receiver,&producer,a->cells?a->cells->control:NULL);
    if(status!=XR_XIR_OK)return status;
    if(producer==UINT32_MAX) {
        bool empty=false;status=view_access_uncaptured_result(a,receiver,&empty);
        if(status!=XR_XIR_OK || empty)return status;
        bool conditional=false;status=view_access_callback_entry(a,event,receiver,&conditional);
        if (status!=XR_XIR_OK || conditional) return status;
        /* Arity and NoSuspend do not describe an unknown callable's captures. */
        for(uint32_t p=0;p<event->before.count;++p)
            if(event->before.bits[p/64u]&(UINT64_C(1)<<(p%64u)))return XR_XIR_UNRESOLVED;
        return XR_XIR_OK;
    }
    const XrXirInstruction *binding=&a->body->instructions[producer];
    if(binding->op==XR_XIR_CLASS_METHOD_REF)
        return view_access_use(a,&event->before,binding->args[0],true,false,NULL);
    const XrXirTypes *types=a->resolver->check.module->types;
    for(uint32_t p=0;p<binding->args[1];++p) {
        uint32_t value=a->body->operands[binding->args[0]+p];XrXirType type=xr_xir_operand_type(a->body,value);
        uint32_t borrowed=view_flags_at(types,a->resolver->check.flags,type);
        if(borrowed) {
            const XrXirTypeNode *node=xr_xir_type_node(types,type);
            bool write=(borrowed&XR_XIR_VIEW_MUTABLE)!=0 || (node && node->kind==XR_XIR_TYPE_MUT_PTR);
            status=view_access_use(a,&event->before,value,write,true,NULL);
        }
        else if(xr_xir_type_is_class(types,type) || xr_xir_type_is_cell(types,type) || type==XR_XIR_BUFFER_STORAGE)
            status=view_access_use(a,&event->before,value,true,false,NULL);
        else {
            bool plain=false;status=view_access_plain_storage(a,type,&plain);
            if(status==XR_XIR_OK && !plain) {
                for(uint32_t q=0;q<event->before.count;++q)
                    if(event->before.bits[q/64u]&(UINT64_C(1)<<(q%64u)))return XR_XIR_UNRESOLVED;
            }
        }
        if(status!=XR_XIR_OK)return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus view_access_indirect_captures(ViewAccess *a,const XrXirViewOwnerEvent *event) {
    const XrXirInstruction *call=&a->body->instructions[event->instruction];
    return view_access_callable_captures(a,event,(uint32_t)call->immediate);
}
typedef struct ViewCallbackApplication {
    ViewAccess *access;
    const XrXirViewOwnerEvent *event;
} ViewCallbackApplication;
static XrXirStatus view_access_callback_actual(void *context,const XirCallbackLoanApplication *actual) {
    ViewCallbackApplication *walk=context;ViewAccess *a=walk->access;
    if (actual->function!=a->function || actual->instruction!=walk->event->instruction ||
        actual->callback>=(uint64_t)a->body->parameter_count+a->body->instruction_count ||
        actual->loan>=(uint64_t)a->body->parameter_count+a->body->instruction_count) return XR_XIR_BAD_STRUCTURE;
    bool loan_live=false;
    for (uint32_t p=0;p<walk->event->before.count;++p)
        if (walk->event->before.values[p]==actual->loan &&
            (walk->event->before.bits[p/64u]&(UINT64_C(1)<<(p%64u)))) {loan_live=true;break;}
    if (!loan_live || !xr_xir_callable_signature(a->resolver->check.module->types,
        xr_xir_operand_type(a->body,actual->callback))) return XR_XIR_UNRESOLVED;
    const XrXirTypeNode *loan=xr_xir_type_node(a->resolver->check.module->types,xr_xir_operand_type(a->body,actual->loan));
    if (!loan || loan->kind!=XR_XIR_TYPE_SLICE ||
        (loan->element!=XR_XIR_I64 && loan->element!=XR_XIR_U8)) return XR_XIR_UNRESOLVED;
    return view_access_callable_captures(a,walk->event,actual->callback);
}
/* A Class handle carries only its instance. An Array carries its elements and
 * a struct or enum its fields, so they publish nothing more than those do. */
static XrXirStatus view_access_published_storage(ViewAccess *a,XrXirType type,uint32_t depth,bool *output) {
    const XrXirTypes *types=a->resolver->check.module->types;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    *output=view_access_scalar_storage(type) || type==XR_XIR_STRING || xr_xir_type_is_class(types,type);
    if (*output || !node || node->parameter_span || depth>=16u) return XR_XIR_OK;
    if (node->kind==XR_XIR_TYPE_NULLABLE || node->kind==XR_XIR_TYPE_ARRAY)
        return view_access_published_storage(a,node->element,depth+1u,output);
    if (!xr_xir_type_is_struct(types,type) && !xr_xir_type_is_enum(types,type))
        return view_access_plain_storage(a,type,output);
    for (uint32_t f=0;f<node->nominal.field_count;++f) {
        XrXirStatus status=view_access_published_storage(a,node->nominal.fields[f],depth+1u,output);
        if (status!=XR_XIR_OK || !*output) return status;
    }
    *output=true;
    return XR_XIR_OK;
}
static XrXirStatus view_access_instruction(ViewAccess *a,const XrXirViewOwnerEvent *event) {
    const XrXirInstruction *op=a->body->instructions+event->instruction;
    const XrXirTypes *types=a->resolver->check.module->types;const uint8_t *flags=a->resolver->check.flags;
    uint32_t result=a->body->parameter_count+event->instruction;
    bool binding=false;XrXirStatus bound=view_access_binding(a,op,&binding);if (binding) return bound;
    if (op->op==XR_XIR_SLOT_INIT) {
        const XrXirDeclarations *d=a->resolver->check.module->declarations;
        if (d && d->slots && d->modules && d->functions && op->immediate>=0 &&
            (uint64_t)op->immediate<d->slot_count && a->function<a->resolver->check.module->function_count) {
            const XrXirSlot *slot=d->slots+(uint32_t)op->immediate;
            XrXirType payload=xr_xir_operand_type(a->body,op->args[0]);
            if (slot->mutable && slot->type==payload && slot->module<d->module_count &&
                d->functions[a->function].module==slot->module &&
                d->modules[slot->module].initializer==a->function && xr_xir_type_is_cell(types,payload)) {
                XrXirType scalar=xr_xir_cell_element(types,payload);
                /* Publishing scalar storage does not access another referent.
                 * Ordinary IR, Cell origin and runtime publication checks retain authority. */
                if (view_access_scalar_storage(scalar)) return XR_XIR_OK;
                const XrXirTypeNode *array=xr_xir_type_node(types,scalar);
                bool storage=false;
                XrXirStatus classified=view_access_published_storage(a,scalar,0,&storage);
                if (classified!=XR_XIR_OK) return classified;
                if (storage && !view_flags_at(types,flags,payload) &&
                    !view_flags_at(types,flags,array && array->kind==XR_XIR_TYPE_ARRAY?array->element:scalar) &&
                    a->cells && a->cells->owner &&
                    xr_xir_cell_provenance_origin(a->cells->owner,a->function,op->args[0])==
                        (XR_XIR_CELL_ORIGIN_OWNED|XR_XIR_CELL_ORIGIN_MODULE)) return XR_XIR_OK;
            }
        }
    }
    /* Receiving a moved Class parameter stores its identity in a new binding.
     * Check outstanding loans against the incoming instance before the transfer. */
    if (op->op==XR_XIR_CELL_NEW_TAKE && op->args[0]<a->body->parameter_count) {
        uint32_t parameter=op->args[0];
        XrXirType type=a->body->parameters[parameter];
        if (xr_xir_type_is_class(types,type) && type==xr_xir_cell_element(types,op->type) &&
            xr_xir_declared_parameter_mode(types,type,a->body->consume_parameters,
                a->body->consume_parameter_count,parameter)==XR_PARAM_MOVE)
            return view_access_use(a,&event->before,parameter,true,false,NULL);
    }
    if (view_access_structural(op->op)) return XR_XIR_OK;
    /* A Class-only union publishes an alias of its payload. Check the
     * incoming instance against current loans before handing it on. */
    if (op->op == XR_XIR_DATA_UNION_INJECT && xr_xir_data_union_all_classes(types, op->type))
        return view_access_use(a, &event->before, op->args[0], true, false, NULL);
    if (op->op==XR_XIR_VIEW_NEW || op->op==XR_XIR_VIEW_REBORROW) {
        uint32_t source=a->body->operands[op->args[0]];bool sub=op->op==XR_XIR_VIEW_REBORROW;
        XrXirStatus status=sub?XR_XIR_OK:view_access_constructor(a,source);
        return status==XR_XIR_OK?view_access_use(a,&event->before,source,view_access_mutable(a,op->type),sub,NULL):status;
    }
    if (op->op==XR_XIR_VIEW_LEN || op->op==XR_XIR_VIEW_GET || op->op==XR_XIR_VIEW_SET || op->op==XR_XIR_VIEW_COPY) {
        uint32_t source=op->op==XR_XIR_VIEW_SET?a->body->operands[op->args[0]]:op->args[0];
        return view_access_use(a,&event->before,source,op->op==XR_XIR_VIEW_SET,true,NULL);
    }
    bool call=op->op==XR_XIR_CALL || op->op==XR_XIR_CALL_INDIRECT || op->op==XR_XIR_INVOKE || op->op==XR_XIR_INVOKE_INDIRECT;
    bool contract_call=call || xr_xir_op_is_call_invoke(op->op) ||
        op->op==XR_XIR_CALL_DEFAULT || op->op==XR_XIR_CALL_REQUIREMENT;
    bool live_call=false;
    if (contract_call) for (uint32_t p=0;p<event->before.count;++p)
        live_call|=(event->before.bits[p/64u]&(UINT64_C(1)<<(p%64u)))!=0;
    if (live_call && a->cells && a->cells->effects) {
        ViewCallbackApplication application={a,event};
        XrXirStatus status=xir_effects_callback_loan_applications(a->resolver->check.context,
            a->resolver->check.module,a->cells->effects,a->function,event->instruction,
            view_access_callback_actual,&application);
        if (status==XR_XIR_UNRESOLVED && a->resolver->check.location.reason==XR_XIR_DIAGNOSTIC_NONE)
            a->resolver->check.location.reason=XR_XIR_DIAGNOSTIC_CALLBACK_LOAN_UNRESOLVED;
        if (status!=XR_XIR_OK) return status;
    }
    if(op->op==XR_XIR_CALL_INDIRECT || op->op==XR_XIR_INVOKE_INDIRECT) {
        XrXirStatus status=view_access_indirect_captures(a,event);
        if(status!=XR_XIR_OK)return status;
    }
    if(call) {
        uint32_t cell=0;bool scoped=false;XrXirStatus status=view_access_buffer_scope(a,&cell,&scoped);
        if(status!=XR_XIR_OK)return status;
    }
    bool pointer=op->op==XR_XIR_PTR_LOAD || op->op==XR_XIR_PTR_STORE || op->op==XR_XIR_PTR_COPY || op->op==XR_XIR_PTR_EQ;
    bool receiver_read=false;
    if ((op->op==XR_XIR_CALL || op->op==XR_XIR_INVOKE) && op->immediate>=0 &&
        (uint64_t)op->immediate<a->resolver->check.module->function_count) {
        XrXirBorrowReturn row={0};bool present=false;
        XrXirStatus status=xir_borrow_return_describe(a->resolver->check.context,a->resolver->check.module,
            (uint32_t)op->immediate,&row,&present,a->cells?a->cells->control:NULL);
        if (status!=XR_XIR_OK) return status;
        receiver_read=present || row.native_callable==XR_NATIVE_CALLABLE_BUFFER_LENGTH;
    }
    if (op->op==XR_XIR_CALL_DEFAULT || op->op==XR_XIR_INVOKE_DEFAULT) {
        if (!a->cells || !a->cells->effects || view_flags_at(types,flags,op->type))
            return XR_XIR_UNRESOLVED;
        /* Current default identity selects the helper's numeric access fact
         * without retiring any caller loan or epoch. */
        return xir_effects_default_access_site(a->resolver->check.context,a->cells->effects,
            (XirEffectInput){a->resolver->check.module,a->cells->construction,a->cells->control},a->function,event->instruction);
    }
    if (op->op==XR_XIR_CALL_REQUIREMENT) return XR_XIR_UNRESOLVED;
    if (((op->op==XR_XIR_CALL || op->op==XR_XIR_CALL_INDIRECT) || op->op==XR_XIR_INVOKE_RESULT) && view_flags_at(types,flags,op->type)) {
        XrXirStatus status=view_access_constructor(a,result);if (status!=XR_XIR_OK) return status;
    }
    for (uint32_t p=0;p<view_access_operands(a,op);++p) {

        uint32_t value=xr_xir_op_uses_operand_table(op->op)?a->body->operands[op->args[0]+p]:op->args[p];
        XrXirType type=xr_xir_operand_type(a->body,value);uint32_t borrowed=view_flags_at(types,flags,type);
        bool cell=xr_xir_type_is_cell(types,type),object=xr_xir_type_is_class(types,type);
        XrXirPlaceKind place=xr_xir_place_kind(a->body,value);XrXirOperandRole role=xr_xir_operand_role(op->op,p);
        if (borrowed) {
            bool capture = false;
            if (op->op == XR_XIR_FUNCTION_REF && a->cells && a->cells->effects) {
                XrXirStatus status = xir_effects_value_restricted(a->resolver->check.context,
                    a->cells->effects, a->function, result, &capture);
                if (status != XR_XIR_OK) return status;
            }
            if (!call && !pointer && !capture) return XR_XIR_UNRESOLVED;
            const XrXirTypeNode *node=xr_xir_type_node(types,type);
            bool write=(borrowed&XR_XIR_VIEW_MUTABLE)!=0 || (node && node->kind==XR_XIR_TYPE_MUT_PTR &&
                (call || ((op->op==XR_XIR_PTR_STORE || op->op==XR_XIR_PTR_COPY) && p==0)));
            XrXirStatus status=view_access_use(a,&event->before,value,write,true,NULL);
            if (status!=XR_XIR_OK) return status;
        } else if (xr_xir_data_union_all_classes(types, type)) {
            /* A tag test observes identity. Other uses can pass on an alias of
             * the member, including a call after a new view was borrowed. */
            XrXirStatus status = view_access_use(a, &event->before, value,
                op->op != XR_XIR_DATA_UNION_IS, false, NULL);
            if (status != XR_XIR_OK) return status;
        } else if (cell || object || type==XR_XIR_BUFFER_STORAGE || place!=XR_XIR_PLACE_NONE) {
            /* Binding observes and retains identity; invocation has its own access obligations. */
            if (op->op==XR_XIR_FUNCTION_REF && cell) {
                XrXirType payload=xr_xir_cell_element(types,type);
                if (view_access_scalar_storage(payload)) continue;
                if (role==XR_XIR_OPERAND_VALUE && place==XR_XIR_PLACE_NONE)
                    return view_access_map_capture(a,op,value,payload);
            }
            bool read=op->op==XR_XIR_CELL_READ || op->op==XR_XIR_CLASS_GET || op->op==XR_XIR_CLASS_METHOD_REF ||
                role==XR_XIR_OPERAND_READ || (receiver_read && p==0);
            /* Storing a class handle makes its fields accessible through the array
             * or module binding. Check publication against live loans on the stored
             * object as a write. */
            bool publish_class=object && ((op->op==XR_XIR_ARRAY_PUSH && p==1) ||
                op->op==XR_XIR_SLOT_INIT || op->op==XR_XIR_SLOT_STORE);
            if (object && op->op==XR_XIR_ARRAY_NEW && place==XR_XIR_PLACE_NONE && role==XR_XIR_OPERAND_VALUE) {
                const XrXirTypeNode *array=xr_xir_type_node(types,op->type);
                publish_class=array && array->kind==XR_XIR_TYPE_ARRAY && array->element==type &&
                    !view_flags_at(types,flags,op->type);
            }
            bool write=publish_class || (call && !(receiver_read && p==0)) || op->op==XR_XIR_CELL_TAKE || op->op==XR_XIR_CELL_WRITE_TAKE || op->op==XR_XIR_CELL_WRITE || op->op==XR_XIR_CELL_LOCAL_WRITE ||
                op->op==XR_XIR_CELL_STRING_APPEND || op->op==XR_XIR_CLASS_SET || role==XR_XIR_OPERAND_WRITE;
            if (!read && !write) return XR_XIR_UNRESOLVED;
            bool blocked=false;XrXirStatus status=view_access_use(a,&event->before,value,write,false,&blocked);
            if (place==XR_XIR_PLACE_LOCAL && (status==XR_XIR_BAD_TYPE || (status==XR_XIR_BAD_VALUE && !blocked)))
                return XR_XIR_UNRESOLVED;
            if (status!=XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}
static XrXirStatus view_access_visit(void *user,const XrXirCompileContext *remaining,const XrXirViewOwnerEvent *event) {
    if (event->kind!=XR_XIR_VIEW_OWNER_INSTRUCTION) return XR_XIR_OK;
    ViewAccess *a=user;ViewRootCheck *c=&a->resolver->check;const XrXirCompileContext *original=c->context;
    XrXirCompileContext limited=*original;
    /* The scoped producer already subtracted this function's initial receiver
     * storage. Add it back exactly once to cap their simultaneous residents. */
    if (a->initial_reservation>UINT64_MAX-remaining->limits.frame_bytes) return XR_XIR_BUDGET;
    limited.limits.frame_bytes=remaining->limits.frame_bytes+a->initial_reservation;
    a->instruction=event->instruction;
    c->context=&limited;XrXirStatus status=view_access_instruction(a,event);c->context=original;return status;
}
static XrXirStatus view_access_function_needed(ViewAccess *a,uint32_t function,bool *needed) {
    ViewRootCheck *c=&a->resolver->check;const XrXirFunction *body=c->module->functions+function;*needed=false;
    uint64_t values=(uint64_t)body->parameter_count+body->instruction_count;
    if (values>UINT32_MAX) return XR_XIR_BUDGET;
    for (uint32_t v=0;v<(uint32_t)values;++v) {

        *needed|=view_flags_at(c->module->types,c->flags,xr_xir_operand_type(body,v))!=0;
    }
    return XR_XIR_OK;
}
static XrXirStatus view_access_check(const XrXirCompileContext *context,
    const XrXirModule *module,const XirViewAccessCells *cells,XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(context) || !module || !module->functions || !module->function_count)
        return XR_XIR_BAD_STRUCTURE;
    bool needed=false;
    if (module->types) for (uint32_t i=0;i<module->types->count;++i) {

        uint32_t kind=module->types->nodes[i].kind;needed|=kind==XR_XIR_TYPE_SLICE || kind==XR_XIR_TYPE_MUT_SLICE ||
            kind==XR_XIR_TYPE_PTR || kind==XR_XIR_TYPE_MUT_PTR;
    }
    if (!needed) return XR_XIR_OK;
    XrXirStatus status=xir_view_types_verify(context,module->types);
    XirViewRootResolver *resolver=NULL;
    XirEffectInput input={module,cells?cells->construction:NULL,cells?cells->control:NULL};
    if (status==XR_XIR_OK) status=view_root_resolver_create(context,input,true,&resolver,diagnostic);
    if (status!=XR_XIR_OK) return status;
    ViewRootCheck *c=&resolver->check;uint64_t fixed=sizeof(ViewAccess)+sizeof(XrXirCompileContext);
    if (c->reserved>context->limits.frame_bytes || fixed>context->limits.frame_bytes-c->reserved) {
        xir_compile_view_root_resolver_free(resolver);return XR_XIR_BUDGET;
    }
    c->reserved+=fixed;ViewAccess access={.resolver=resolver,.cells=cells};
    for (uint32_t f=0;f<module->function_count;++f) {
        if (module->declarations && module->declarations->functions[f].native_callable) {
            status=xir_native_callable_verify(module,f);if (status!=XR_XIR_OK) break;continue;
        }
        status=view_access_function_needed(&access,f,&needed);if (status!=XR_XIR_OK) break;
        if (!needed) continue;
        status=view_access_function_new(&access,f);
        if (status==XR_XIR_OK) {
            access.initial_reservation=c->reserved;
            status=xir_compile_view_may_owned_function_scoped(context,module,resolver,f,view_access_visit,&access,diagnostic);
        }
        view_access_function_free(&access);if (status!=XR_XIR_OK) break;
    }
    if (status==XR_XIR_UNRESOLVED && diagnostic &&
        c->location.reason==XR_XIR_DIAGNOSTIC_CALLBACK_LOAN_UNRESOLVED)
        diagnostic->reason=c->location.reason;
    XR_CHECK(c->reserved>=fixed,"access checking retires its receiver after every borrowed callback");
    c->reserved-=fixed;xir_compile_view_root_resolver_free(resolver);return status;
}
XR_FUNC XrXirStatus xir_compile_view_access_verified(const XrXirCompileContext *context,
    const XrXirModule *module,XrXirDiagnostic *diagnostic) {
    return view_access_check(context,module,NULL,diagnostic);
}
XR_FUNC XrXirStatus xir_compile_view_access_cells_verified(const XrXirCompileContext *context,
    const XrXirModule *module,const XirViewAccessCells *cells,XrXirDiagnostic *diagnostic) {
    if (!cells || !cells->owner || !cells->role) return XR_XIR_BAD_STRUCTURE;
    return view_access_check(context,module,cells,diagnostic);
}
