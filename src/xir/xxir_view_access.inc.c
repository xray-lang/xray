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
#include "xxir_internal.h"
static XrXirStatus view_access_buffer_alias(ViewAccess *a,uint32_t *value) {
    uint32_t progress=0;
    while (*value>=a->body->parameter_count) {
        XrXirStatus status=xir_receive_step(a->cells?a->cells->control:NULL,&progress);if (status!=XR_XIR_OK) return status;
        if (*value-a->body->parameter_count>=a->body->instruction_count) return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *op=&a->body->instructions[*value-a->body->parameter_count];
        if (op->op!=XR_XIR_COPY && op->op!=XR_XIR_OWNED_RETAIN && !xr_xir_op_borrows_binding(a->body,op)) break;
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
    if((producer->op==XR_XIR_CALL || producer->op==XR_XIR_INVOKE) &&
        xir_native_opens_window(xir_native_callee(c->module,producer->immediate))) {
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
        const XrNativeEntry *leaf=xir_native_callee(c->module,op->immediate);
        if (!leaf || leaf->lender!=1) return XR_XIR_OK;
        XrXirStatus verified=xir_native_callable_verify(c->module,(uint32_t)op->immediate);
        if (verified!=XR_XIR_OK) return verified;
        row=xir_borrow_return_find(c->construction,a->function);
        XrXirStatus status=view_access_buffer_alias(a,&argument);
        if (status!=XR_XIR_OK) return status;
        if (!row) {
            if (xr_xir_operand_type(a->body,argument)!=XR_XIR_BUFFER_STORAGE) return XR_XIR_BAD_TYPE;
            *receiver=argument;*known=true;return XR_XIR_OK;
        }
        if (leaf!=xr_native_entry(row->native_callable)) return XR_XIR_OK;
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
    XrXirType type=xr_xir_operand_type(a->body,receiver);
    if(xir_mem_buffer_ref(c->module->types,type) || (xr_xir_place_is_binding(xr_xir_place_kind(a->body,receiver)) &&
        xir_mem_buffer_type(c->module->types,type))) {
        *cell=receiver;*present=true;return XR_XIR_OK;
    }
    if (receiver<a->body->parameter_count) return XR_XIR_OK;
    const XrXirInstruction *read=&a->body->instructions[receiver-a->body->parameter_count];
    if (!xr_xir_op_reads_binding(a->body,read)) return XR_XIR_OK;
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
    if((op->op!=XR_XIR_CALL && op->op!=XR_XIR_INVOKE) ||
        !xir_native_opens_window(xir_native_callee(c->module,op->immediate)))return XR_XIR_OK;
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
    /* The view names one value of the type, wherever it is kept. */
    bool place;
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
    if (r->open_world && (d.flags & XR_XIR_NOMINAL_OPEN)) return false;
    /* Inherited fields are already in the prefix. An open descendant can add
     * fields, while a sibling or an ancestor cannot add fields to this value. */
    for (uint32_t e = 0; e < table->count; ++e) {
        bool descends;
        if (!view_reach_descends(r, e, declaration, &descends) ||
            (descends && !view_reach_declaration_apart(r, e, depth + 1))) return false;
    }
    return true;
}
static bool view_reach_type_apart(ViewReach *r, XrXirType type, uint32_t depth) {
    /* Different paths can share a structural type, so depth alone cannot cap work. */
    if (depth >= VIEW_REACH_LIMIT || !view_reach_step(r) || (r->place && type == r->element)) return false;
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
static bool view_access_lends_place(const XrXirFunction *body, uint32_t view) {
    return view >= body->parameter_count && body->instructions[view - body->parameter_count].op == XR_XIR_PLACE_LOAN;
}
static bool view_access_owner_unreachable(const ViewAccess *a, uint32_t value, uint32_t owner) {
    if (xr_xir_place_is_binding(xr_xir_place_kind(a->body, value))) return false;
    const XrXirTypes *types = a->resolver->check.module->types;
    XrXirType object = xr_xir_operand_type(a->body, value);
    const XrXirTypeNode *view = xr_xir_type_node(types, xr_xir_operand_type(a->body, owner));
    const XrXirTypeNode *node = xr_xir_type_node(types, object);
    if (!view || (view->kind != XR_XIR_TYPE_SLICE && view->kind != XR_XIR_TYPE_MUT_SLICE) ||
        !node || (node->kind != XR_XIR_TYPE_NOMINAL && !xr_xir_data_union_all_classes(types, object))) return false;
    ViewReach reach = {.types = types, .element = view->element, .place = view_access_lends_place(a->body, owner),
        .open_world = a->resolver->check.module->linkage_kind == XR_XIR_LIBRARY,
        .steps_left = VIEW_REACH_WORK_LIMIT};
    if (node->kind == XR_XIR_TYPE_NOMINAL) return view_reach_type_apart(&reach, object, 0);
    for (uint32_t p = 0; p < node->parameter_count; ++p)
        if (!view_reach_type_apart(&reach, node->parameters[p].type, 0)) return false;
    return true;
}
/* What the closed effects know of the storage that a view borrows from. */
static XrXirStatus view_access_view_origin(ViewAccess *a,uint32_t view,uint32_t field,XirViewOrigin *origin) {
    *origin=(XirViewOrigin){0};
    return !a->cells || !a->cells->effects ? XR_XIR_OK : xir_effects_view_origin(a->resolver->check.context,
        a->cells->effects,a->resolver->check.module,a->function,view,field,origin);
}
static XrXirStatus view_access_owner(ViewAccess *a,uint32_t value,uint32_t owner,bool writable,bool view) {
    if (!view && view_access_owner_unreachable(a,value,owner)) return XR_XIR_OK;
    uint32_t field=XIR_CLASS_FIELD_NONE;
    if (!view && xir_class_field_root(a->resolver->check.module->types,a->body,value,&field)) {
        /* The caller lends no view of a class field to code that may touch that
         * field, so a view that comes in is apart from the fields of objects. */
        XirViewOrigin origin;
        XrXirStatus known=view_access_view_origin(a,owner,field,&origin);
        if (known!=XR_XIR_OK || (origin.known && !origin.field)) return known;
    }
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
    return result;
}
static bool view_access_live(const ViewAccess *a,const XrXirViewOwnerSet *owners,uint32_t p) {
    if (!(owners->bits[p/64]&(UINT64_C(1)<<(p%64)))) return false;
    uint32_t raw=a->cache[owners->values[p]].raw_index;
    return !raw || (a->raw_live[(size_t)a->instruction*a->raw_words+(raw-1u)/64u]&(UINT64_C(1)<<((raw-1u)%64u)))!=0;
}
static XrXirStatus view_access_use(ViewAccess *a,const XrXirViewOwnerSet *owners,uint32_t value,bool writable,bool view) {
    for (uint32_t p=0;p<owners->count;++p) {
        if (!view_access_live(a,owners,p)) continue;
        XrXirStatus status=view_access_owner(a,value,owners->values[p],writable,view);
        if (status!=XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
/* An object is a handle, and a field of it is storage of its own. To read or
 * write one FIELD touches the views that borrow from that field, in this
 * object or in another one. To use the handle alone (NONE) touches no view,
 * and to hand the object to another task (ANY) touches all its fields. When it
 * is not known what a view borrows from, the use counts for the whole object. */
static XrXirStatus view_access_object(ViewAccess *a,const XrXirViewOwnerSet *owners,uint32_t object,
    uint32_t field,bool writable) {
    for (uint32_t p=0;p<owners->count;++p) {
        if (!view_access_live(a,owners,p)) continue;
        uint32_t view=owners->values[p];XirViewOrigin origin;
        XrXirStatus status=view_access_view_origin(a,view,field,&origin);
        if (status!=XR_XIR_OK) return status;
        if (!origin.known) status=view_access_owner(a,object,view,writable,false);
        else if (origin.field && (writable || !view_access_shared(a,xr_xir_operand_type(a->body,view))) &&
            !view_access_owner_unreachable(a,object,view)) status=XR_XIR_BAD_VALUE;
        if (status!=XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
/* The code that a call runs must leave alone what the views in use borrow from.
 * The views that the call receives are checked with its arguments. */
static XrXirStatus view_access_call(ViewAccess *a,const XrXirViewOwnerSet *owners,const XrXirInstruction *op) {
    if (!a->cells || !a->cells->effects) return XR_XIR_OK;
    /* INVOKE_DEFAULT stores a declaration and ordinal in args, never operands. */
    bool defaulted = op->op == XR_XIR_CALL_DEFAULT || op->op == XR_XIR_INVOKE_DEFAULT;
    uint32_t arguments = defaulted ? 0 : op->args[1];
    for (uint32_t p=0;p<owners->count;++p) {
        if (!view_access_live(a,owners,p)) continue;
        uint32_t view=owners->values[p];bool received=false;
        for (uint32_t n=0;n<arguments;++n) received|=a->body->operands[op->args[0]+n]==view;
        if (received) continue;
        XirModuleBorrowConflict conflict={0};
        XrXirStatus status=xir_effects_view_call(a->resolver->check.context,a->cells->effects,
            a->resolver->check.module,a->function,a->instruction,view,&conflict);
        if (status!=XR_XIR_OK) return status;
        bool field=conflict.field!=XIR_CLASS_FIELD_NONE;
        if (!field && conflict.slot==UINT32_MAX) continue;
        /* A default helper has no source-level name for a call diagnostic. */
        if (defaulted) return XR_XIR_BAD_VALUE;
        a->resolver->check.location.reason=field ? XR_XIR_DIAGNOSTIC_FIELD_BORROW : conflict.unknown ?
            XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN : XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS;
        a->resolver->check.location.related=view+1u;
        return XR_XIR_BAD_VALUE;
    }
    return XR_XIR_OK;
}
static XrXirStatus view_access_constructor(ViewAccess *a,uint32_t value,uint32_t result) {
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
            if (producer->op==XR_XIR_CALL && xir_native_makes_storage(xir_native_callee(module,producer->immediate))) {
                status=xir_native_callable_verify(module,(uint32_t)producer->immediate);stable=status==XR_XIR_OK;
            }
        }
        if (!stable) status=view_access_class_body(a,receiver,&stable);
        if (status!=XR_XIR_OK) return status;
        if (stable) return XR_XIR_OK;
    }
    ViewRootComparison roots={a->resolver,NULL,false};XirViewRootRequest request={a->function,value,a->instruction,NULL,0};
    XirViewOrigin origin={0};
    status=view_access_view_origin(a,result,XIR_CLASS_FIELD_NONE,&origin);
    if (status==XR_XIR_OK)
        status=xir_compile_view_root_resolver_query(a->resolver,&request,view_root_save,&roots,NULL,a->cells?a->cells->control:NULL);
    bool unresolved=!roots.left;
    for (ViewRootSaved *p=roots.left;p && status==XR_XIR_OK;p=p->next) {
        const XrXirViewRootEvent *event=&p->event;
        unresolved|=event->opaque_suffix || event->kind==XR_XIR_VIEW_ROOT_UNRESOLVED || event->kind==XR_XIR_VIEW_ROOT_MODULE;
        /* The field that has the storage is enough, whichever object it is in. */
        if (origin.known) continue;
        unresolved|=event->dynamic_identity;
        for (uint32_t i=0;i<event->step_count;++i) {

            unresolved|=xr_xir_type_is_class(a->resolver->check.module->types,event->steps[i].container);
        }
    }
    view_access_roots_free(a,&roots);return status!=XR_XIR_OK?status:unresolved?XR_XIR_UNRESOLVED:XR_XIR_OK;
}
static bool view_access_structural(XrXirOp op) {
    return op==XR_XIR_PHI || op==XR_XIR_COPY || op==XR_XIR_OWNED_RETAIN ||
        op==XR_XIR_RETURN || op==XR_XIR_LOAN_OWNER ||
        op==XR_XIR_PTR_NULL || op==XR_XIR_PTR_READONLY || op==XR_XIR_PTR_OFFSET ||
        op==XR_XIR_BORROW_END || op==XR_XIR_RELEASE || op==XR_XIR_NULLABLE_NONE || op==XR_XIR_NULLABLE_SOME ||
        op==XR_XIR_NULLABLE_UNWRAP || op==XR_XIR_NULLABLE_IS_SOME || op==XR_XIR_TUPLE_NEW || op==XR_XIR_TUPLE_FIELD ||
        xr_xir_op_is_binding(op) || op==XR_XIR_OBJECT_PLACE || xr_xir_op_is_projection(op);
}
static uint32_t view_access_operands(const ViewAccess *a,const XrXirInstruction *op) {
    if (op->op==XR_XIR_NULLABLE_SOME && xr_xir_nullable_is_unit(a->resolver->check.module->types,op->type)) return 0;
    if (xr_xir_op_stores_contents(op->op))
        return xr_xir_stored_contents_operands(a->resolver->check.module->types,a->body,op);
    return xr_xir_op_uses_operand_table(op->op)?op->args[1]:view_access_rules[op->op].operands;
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
        if (op->op==XR_XIR_RELEASE || xr_xir_op_borrows_binding(body,op)) continue;
        uint32_t count=xir_instruction_operand_count(body,op,module);
        bool table=xr_xir_op_uses_operand_table(op->op);
        if (table ? (op->args[0]>body->operand_count || count>body->operand_count-op->args[0]) :
            count>sizeof(op->args)/sizeof(op->args[0])) return XR_XIR_BAD_STRUCTURE;
        for (uint32_t p=0;p<count;++p) {
            status=xir_receive_step(a->cells->control,&a->map_progress);
            if (status!=XR_XIR_OK) return status;
            if (op->op==XR_XIR_PHI && !(p&1u)) continue;
            uint32_t value=xr_xir_borrowed_binding(body,table?body->operands[op->args[0]+p]:op->args[p]);
            bool loaded=false;
            if (value>=body->parameter_count) {
                if (value-body->parameter_count>=body->instruction_count) return XR_XIR_BAD_STRUCTURE;
                const XrXirInstruction *producer=body->instructions+(value-body->parameter_count);
                if (xr_xir_op_reads_binding(body,producer)) {
                    if (!p && (op->op==XR_XIR_MAP_GET || op->op==XR_XIR_MAP_INDEX ||
                        op->op==XR_XIR_HASH_LEN || op->op==XR_XIR_HASH_CONTAINS)) continue;
                    value=producer->args[0];
                    if (value>=(uint64_t)body->parameter_count+body->instruction_count) return XR_XIR_BAD_STRUCTURE;
                    loaded=true;
                } else if (creator && (producer->op==XR_XIR_MAP_LITERAL || producer->op==XR_XIR_MAP_NEW)) {
                    ViewAccessCache *entry=a->cache+value;
                    if (op->op == XR_XIR_LOCAL_NEW && !p && !entry->bound) entry->bound=true;
                    else entry->other_use=true;
                    continue;
                } else if (producer->op != XR_XIR_LOCAL_NEW) continue;
            }
            if (!loaded && xr_xir_op_reads_binding(body,op) && !p) continue;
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
    if (cell->op != XR_XIR_LOCAL_NEW || !module->functions[target].parameter_count ||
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
        if (rows[n].lifetime==XR_XIR_LIFETIME_UNRESOLVED || rows[n].remainder ||
            rows[n].environment==XIR_EXECUTION_UNKNOWN_ENVIRONMENT) return XR_XIR_UNRESOLVED;
        owned|=rows[n].lifetime==XR_XIR_LIFETIME_LONG;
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
/* Whether no function value can reach what VIEW borrows from. It cannot reach a
 * variable of this function that nothing captures. What the caller lent by
 * `ref` was checked against every function value that the caller passed. The
 * effects of the call decide about module variables and class fields. */
static XrXirStatus view_access_beyond_functions(ViewAccess *a,uint32_t view,bool *beyond) {
    *beyond=false;const XrXirFunction *body=a->body;const XrXirModule *module=a->resolver->check.module;
    if (view<body->parameter_count) return XR_XIR_OK;
    const XrXirInstruction *op=&body->instructions[view-body->parameter_count];
    if (op->op!=XR_XIR_PLACE_LOAN && (op->op!=XR_XIR_RANGE_BORROW || xr_xir_range_of_view(module->types,body,op)))
        return XR_XIR_OK;
    uint32_t place=op->op==XR_XIR_PLACE_LOAN?op->args[0]:body->operands[op->args[0]];
    for (uint32_t steps=0;steps<body->instruction_count && place>=body->parameter_count;++steps) {
        const XrXirInstruction *step=&body->instructions[place-body->parameter_count];
        XrXirPlaceKind kind=xr_xir_place_op_kind(step->op);
        if (kind==XR_XIR_PLACE_LOCAL) {
            bool captured=false;
            XrXirStatus status=view_root_find(&a->resolver->check,(ViewOriginPair){a->function,place},&captured);
            *beyond=status==XR_XIR_OK && !captured;return status;
        }
        if (kind==XR_XIR_PLACE_SLOT || kind==XR_XIR_PLACE_OBJECT) {
            *beyond=a->cells && a->cells->effects;return XR_XIR_OK;
        }
        if (step->op!=XR_XIR_PLACE_BORROW && !xr_xir_place_is_projection(kind)) return XR_XIR_OK;
        place=step->args[0];
    }
    *beyond=place<body->parameter_count && xr_xir_type_is_cell(module->types,body->parameters[place]) &&
        module->declarations && module->declarations->functions &&
        place>=module->declarations->functions[a->function].capture_count;
    return XR_XIR_OK;
}
/* A call that runs unknown code leaves the views in use alone. */
static XrXirStatus view_access_unknown_code(ViewAccess *a,const XrXirViewOwnerEvent *event) {
    for (uint32_t p=0;p<event->before.count;++p) {
        if (!(event->before.bits[p/64u]&(UINT64_C(1)<<(p%64u)))) continue;
        bool beyond=false;XrXirStatus status=view_access_beyond_functions(a,event->before.values[p],&beyond);
        if (status!=XR_XIR_OK) return status;
        if (!beyond) return XR_XIR_UNRESOLVED;
    }
    return XR_XIR_OK;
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
        return view_access_unknown_code(a,event);
    }
    const XrXirInstruction *binding=&a->body->instructions[producer];
    if(binding->op==XR_XIR_CLASS_METHOD_REF)
        return view_access_object(a,&event->before,binding->args[0],XIR_CLASS_FIELD_NONE,true);
    const XrXirTypes *types=a->resolver->check.module->types;
    for(uint32_t p=0;p<binding->args[1];++p) {
        uint32_t value=a->body->operands[binding->args[0]+p];XrXirType type=xr_xir_operand_type(a->body,value);
        value=xr_xir_borrowed_binding(a->body,value);
        uint32_t borrowed=view_flags_at(types,a->resolver->check.flags,type);
        if(borrowed) {
            const XrXirTypeNode *node=xr_xir_type_node(types,type);
            bool write=(borrowed&XR_XIR_VIEW_MUTABLE)!=0 || (node && node->kind==XR_XIR_TYPE_MUT_PTR);
            status=view_access_use(a,&event->before,value,write,true);
        }
        else if(xr_xir_type_is_class(types,type) && !xr_xir_place_is_binding(xr_xir_place_kind(a->body,value)))
            status=view_access_object(a,&event->before,value,XIR_CLASS_FIELD_NONE,true);
        else if(xr_xir_type_is_class(types,type) || xr_xir_type_is_cell(types,type) || type==XR_XIR_BUFFER_STORAGE)
            status=view_access_use(a,&event->before,value,true,false);
        else {
            bool plain=false;status=view_access_plain_storage(a,type,&plain);
            if(status==XR_XIR_OK && !plain)status=view_access_unknown_code(a,event);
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
/* Another task may use the object while a view of one of its fields is in use. */
static bool view_access_hands_over(XrXirOp op) {
    return xr_xir_op_is_spawn(op) || op==XR_XIR_CHANNEL_SEND || op==XR_XIR_CHANNEL_TRY_SEND ||
        op==XR_XIR_CHANNEL_SEND_TIMEOUT || op==XR_XIR_CHANNEL_SELECT || op==XR_XIR_CHANNEL_PRODUCE;
}
static XrXirStatus view_access_instruction(ViewAccess *a,const XrXirViewOwnerEvent *event) {
    const XrXirInstruction *op=a->body->instructions+event->instruction;
    const XrXirTypes *types=a->resolver->check.module->types;const uint8_t *flags=a->resolver->check.flags;
    uint32_t result=a->body->parameter_count+event->instruction;
    if (xr_xir_op_borrows_binding(a->body,op) ||
        xr_xir_op_reads_constant(a->resolver->check.module->declarations,a->body,op)) return XR_XIR_OK;
    /* Receiving a moved Class parameter stores its identity in a new binding.
     * Check outstanding loans against the incoming instance before the transfer. */
    if (op->op==XR_XIR_LOCAL_NEW && op->args[0]<a->body->parameter_count) {
        uint32_t parameter=op->args[0];
        XrXirType type=a->body->parameters[parameter];
        if (xr_xir_type_is_class(types,type) && type==op->type &&
            xr_xir_declared_parameter_mode(types,type,a->body->consume_parameters,
                a->body->consume_parameter_count,parameter)==XR_PARAM_MOVE)
            return view_access_object(a,&event->before,parameter,XIR_CLASS_FIELD_NONE,true);
    }
    /* Taking a view moves its loan, which stays the same loan. */
    if (view_access_structural(op->op) || (op->op==XR_XIR_VALUE_TAKE && xr_xir_type_is_view(types,op->type)))
        return XR_XIR_OK;
    /* A Class-only union publishes an alias of its payload. Check the
     * incoming instance against current loans before handing it on. */
    if (op->op == XR_XIR_DATA_UNION_INJECT && xr_xir_data_union_all_classes(types, op->type))
        return view_access_object(a, &event->before, op->args[0], XIR_CLASS_FIELD_NONE, true);
    if (op->op==XR_XIR_RANGE_BORROW || op->op==XR_XIR_PLACE_LOAN) {
        uint32_t source=xr_xir_borrowed_binding(a->body,op->op==XR_XIR_PLACE_LOAN?op->args[0]:a->body->operands[op->args[0]]);
        uint32_t loan=xr_xir_place_loan(a->body,source);
        bool sub=loan!=UINT32_MAX || xr_xir_range_of_view(types,a->body,op);
        XrXirStatus status=sub?XR_XIR_OK:view_access_constructor(a,source,result);
        if (loan!=UINT32_MAX) source=loan;
        return status==XR_XIR_OK?view_access_use(a,&event->before,source,view_access_mutable(a,op->type),sub):status;
    }
    uint32_t view=0;
    if (xr_xir_op_accesses_view(types,a->body,op,&view))
        return view_access_use(a,&event->before,view,op->op==XR_XIR_ARRAY_SET,true);
    bool call=op->op==XR_XIR_CALL || op->op==XR_XIR_CALL_INDIRECT || op->op==XR_XIR_INVOKE || op->op==XR_XIR_INVOKE_INDIRECT;
    bool contract_call=call || xr_xir_op_is_call_invoke(op->op) ||
        op->op==XR_XIR_CALL_DEFAULT || op->op==XR_XIR_CALL_REQUIREMENT;
    bool live_call=false;
    if (contract_call) for (uint32_t p=0;p<event->before.count;++p)
        live_call|=(event->before.bits[p/64u]&(UINT64_C(1)<<(p%64u)))!=0;
    if (live_call && (call || xr_xir_op_is_requirement(op->op))) {
        XrXirStatus status=view_access_call(a,&event->before,op);if (status!=XR_XIR_OK) return status;
    }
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
        receiver_read=present || row.native_callable;
    }
    if (op->op==XR_XIR_CALL_DEFAULT || op->op==XR_XIR_INVOKE_DEFAULT) {
        if (!a->cells || !a->cells->effects || view_flags_at(types,flags,op->type))
            return XR_XIR_UNRESOLVED;
        /* Only a scalar result cannot carry an alias back out of the helper.
         * Other results still need the original storage proof. */
        bool check_loans = false;
        XrXirStatus status = xir_effects_default_access_site(a->resolver->check.context, a->cells->effects,
            (XirEffectInput){a->resolver->check.module, a->cells->construction, a->cells->control},
            a->function, event->instruction, view_access_scalar_storage(op->type) ? &check_loans : NULL);
        if (status != XR_XIR_OK || !check_loans) return status;
        return view_access_call(a, &event->before, op);
    }
    if (xr_xir_op_is_requirement(op->op)) return XR_XIR_UNRESOLVED;
    if (((op->op==XR_XIR_CALL || op->op==XR_XIR_CALL_INDIRECT) || op->op==XR_XIR_INVOKE_RESULT) && view_flags_at(types,flags,op->type)) {
        XrXirStatus status=view_access_constructor(a,result,result);if (status!=XR_XIR_OK) return status;
    }
    for (uint32_t p=0;p<view_access_operands(a,op);++p) {

        uint32_t value=xr_xir_op_uses_operand_table(op->op)?a->body->operands[op->args[0]+p]:op->args[p];
        XrXirType type=xr_xir_operand_type(a->body,value);uint32_t borrowed=view_flags_at(types,flags,type);
        /* No loan can name a module binding before its first value. */
        if (op->op==XR_XIR_PLACE_INIT && !p) continue;
        value=xr_xir_borrowed_binding(a->body,value);
        XrXirPlaceKind place=xr_xir_place_kind(a->body,value);
        /* A place that a loan gives is used with the right of the loan. */
        uint32_t loan=xr_xir_place_loan(a->body,value);
        if (loan!=UINT32_MAX) {
            bool reads=xr_xir_operand_role(op->op,p)==XR_XIR_OPERAND_READ || (receiver_read && !p);
            XrXirStatus status=view_access_use(a,&event->before,loan,!reads,true);
            if (status!=XR_XIR_OK) return status;
            continue;
        }
        /* A binding is storage, not a value of the type it holds. */
        bool binding=xr_xir_place_is_binding(place),cell=binding || xr_xir_type_is_cell(types,type);
        bool object=!binding && xr_xir_type_is_class(types,type);XrXirOperandRole role=xr_xir_operand_role(op->op,p);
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
            XrXirStatus status=view_access_use(a,&event->before,value,write,true);
            if (status!=XR_XIR_OK) return status;
        } else if (!binding && xr_xir_data_union_all_classes(types, type)) {
            /* A tag test observes identity. Other uses can pass on an alias of
             * the member, including a call after a new view was borrowed. */
            XrXirStatus status = view_access_object(a, &event->before, value,
                view_access_hands_over(op->op) ? XIR_CLASS_FIELD_ANY : XIR_CLASS_FIELD_NONE,
                op->op != XR_XIR_DATA_UNION_IS);
            if (status != XR_XIR_OK) return status;
        } else if (object) {
            uint32_t field=view_access_hands_over(op->op) ? XIR_CLASS_FIELD_ANY : XIR_CLASS_FIELD_NONE;
            bool read=op->op==XR_XIR_CLASS_GET || op->op==XR_XIR_CLASS_METHOD_REF ||
                role==XR_XIR_OPERAND_READ || (receiver_read && p==0);
            if (op->op==XR_XIR_CLASS_GET || (op->op==XR_XIR_CLASS_SET && !p))
                (void)xir_class_field_access(types,a->body,op,&field);
            XrXirStatus status=view_access_object(a,&event->before,value,field,!read);
            if (status!=XR_XIR_OK) return status;
        } else if (cell || type==XR_XIR_BUFFER_STORAGE || place!=XR_XIR_PLACE_NONE) {
            /* Binding observes and retains identity; invocation has its own access obligations. */
            if (op->op==XR_XIR_FUNCTION_REF && cell) {
                XrXirType payload=xr_xir_contents(types,type);
                if (view_access_scalar_storage(payload)) continue;
                if (role==XR_XIR_OPERAND_VALUE && (binding || place==XR_XIR_PLACE_NONE))
                    return view_access_map_capture(a,op,value,payload);
            }
            bool read=role==XR_XIR_OPERAND_READ || (receiver_read && p==0);
            bool write=(call && !(receiver_read && p==0)) || op->op==XR_XIR_PLACE_TAKE || xr_xir_op_writes_binding(a->body,op) ||
                op->op==XR_XIR_STRING_APPEND || role==XR_XIR_OPERAND_WRITE;
            if (!read && !write) return XR_XIR_UNRESOLVED;
            XrXirStatus status=view_access_use(a,&event->before,value,write,false);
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
    if (status==XR_XIR_BAD_VALUE && diagnostic && (c->location.reason==XR_XIR_DIAGNOSTIC_FIELD_BORROW ||
        c->location.reason==XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS || c->location.reason==XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN)) {
        diagnostic->reason=c->location.reason;
        diagnostic->related=c->location.related;
    }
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
