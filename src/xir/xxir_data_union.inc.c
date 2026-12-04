/* Closed data-union normalization and membership, independent of Error sets. */
#include "xxir_data_union.h"
#include "xxir_compile_memory.h"
#include "xxir_class_hierarchy_internal.h"
XR_FUNC bool xr_xir_data_union_atom(XrXirType type) {
    return type==XR_XIR_BOOL || type==XR_XIR_RUNE || type==XR_XIR_STRING || xr_xir_type_is_number(type);
}
/* A binder id is not a type identity: it must be substituted before a union
 * can be laid out, so a member carrying one is rejected at the declaration. */
static bool data_union_type_parameter(XrXirType type) {
    uint32_t id=(uint32_t)type;
    return id>=XR_XIR_TYPE_PARAMETER_BASE && id<XR_XIR_TYPE_PARAMETER_LIMIT;
}
typedef struct DataUnionShapeWork {
    XirDataUnionShapeStep step;
    void *context;
    XrXirStatus status;
} DataUnionShapeWork;

static bool data_union_shape_step(DataUnionShapeWork *work) {
    if (!work) return true;
    if (work->status == XR_XIR_OK) work->status = work->step(work->context);
    return work->status == XR_XIR_OK;
}

static bool data_union_shape(const XrXirTypes *types, XrXirType type, DataUnionShapeWork *work);

/* The rule covers a binder anywhere inside the member, such as Array<T>, not
 * only a bare one. An unexpectedly deep type is treated as mentioning one. */
static bool data_union_mentions_parameter(const XrXirTypes *types, XrXirType type,
    uint32_t depth, DataUnionShapeWork *work) {
    if (!data_union_shape_step(work) || data_union_type_parameter(type)) return true;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if(!node)return false;
    if(depth>=64)return true;
    if(node->element && data_union_mentions_parameter(types,node->element,depth+1,work))return true;
    if(node->result && data_union_mentions_parameter(types,node->result,depth+1,work))return true;
    if(node->kind!=XR_XIR_TYPE_FIXED_ARRAY && node->parameters)
        for(uint32_t p=0;p<node->parameter_count;++p)
            if(data_union_mentions_parameter(types,node->parameters[p].type,depth+1,work))return true;
    if(node->nominal.arguments)
        for(uint32_t a=0;a<node->nominal.argument_count;++a)
            if(data_union_mentions_parameter(types,node->nominal.arguments[a],depth+1,work))return true;
    return false;
}
/* A member is an ordinary stored value: a built-in atom, a Class identity, a
 * struct, a tuple, an enum, an Array, a Map, a Set, or an Optional of any of
 * these or of a union. Borrowed views can never be members; callables, Cells,
 * Atomics, Tasks, Channels, iterators, pointers and fixed arrays are not
 * admitted as members. Distinct final classes are told apart by nominal
 * identity, and two members of one numeric family are told apart by the tag. */
static bool data_union_value_member(const XrXirTypes *types, XrXirType type,
    uint32_t depth, DataUnionShapeWork *work) {
    if (!data_union_shape_step(work)) return false;
    if(xr_xir_data_union_atom(type) || xr_xir_type_is_class(types,type))return true;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if(!node || depth>=64)return false;
    switch(node->kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET:
        return true;
    case XR_XIR_TYPE_NOMINAL:
        return xr_xir_type_is_struct(types,type) || xr_xir_type_is_enum(types,type);
    case XR_XIR_TYPE_NULLABLE:
        return data_union_shape(types, node->element, work) ||
            data_union_value_member(types, node->element, depth + 1, work);
    default:
        return false;
    }
}
static bool data_union_member(const XrXirTypes *types, XrXirType type, DataUnionShapeWork *work) {
    return data_union_value_member(types, type, 0, work) &&
        !data_union_mentions_parameter(types, type, 0, work);
}

static bool data_union_shape(const XrXirTypes *types, XrXirType type, DataUnionShapeWork *work) {
    if (!data_union_shape_step(work)) return false;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if(!node || node->kind!=XR_XIR_TYPE_DATA_UNION || node->parameter_count<2 ||
        !node->parameters || node->element || node->result || node->flags || node->parameter_span ||
        node->nominal.declaration || node->nominal.arguments || node->nominal.argument_count ||
        node->nominal.fields || node->nominal.field_count) return false;
    for(uint32_t p=0;p<node->parameter_count;++p) {
        XrXirCallableParameter member=node->parameters[p];
        if(member.mode || member.escaping || !data_union_member(types,member.type,work) ||
            (p && (uint32_t)node->parameters[p-1].type>=(uint32_t)member.type)) return false;
    }
    return true;
}

XR_FUNC bool xr_xir_data_union_shape(const XrXirTypes *types, XrXirType type) {
    return data_union_shape(types, type, NULL);
}

XR_FUNC XrXirStatus xir_data_union_shape_metered(const XrXirTypes *types, XrXirType type,
    XirDataUnionShapeStep step, void *context) {
    if (!step) return XR_XIR_BAD_STRUCTURE;
    DataUnionShapeWork work = {step, context, XR_XIR_OK};
    if (data_union_shape(types, type, &work)) return XR_XIR_OK;
    return work.status == XR_XIR_OK ? XR_XIR_BAD_STRUCTURE : work.status;
}

XR_FUNC bool xr_xir_data_union_contains(const XrXirTypes *types,XrXirType target,XrXirType member) {
    if(!xr_xir_data_union_shape(types,target))return false;
    const XrXirTypeNode *node=xr_xir_type_node(types,target);
    for(uint32_t p=0;p<node->parameter_count;++p)if(node->parameters[p].type==member)return true;
    return false;
}
XR_FUNC bool xr_xir_data_union_member_index(const XrXirTypes *types,XrXirType target,
    XrXirType member,uint32_t *index) {
    if(!index || !xr_xir_data_union_shape(types,target))return false;
    const XrXirTypeNode *node=xr_xir_type_node(types,target);
    for(uint32_t p=0;p<node->parameter_count;++p)
        if(node->parameters[p].type==member) {*index=p;return true;}
    return false;
}
XR_FUNC bool xr_xir_data_union_all_classes(const XrXirTypes *types,XrXirType type) {
    if(!xr_xir_data_union_shape(types,type))return false;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    for(uint32_t p=0;p<node->parameter_count;++p)
        if(!xr_xir_type_is_class(types,node->parameters[p].type))return false;
    return true;
}
/* Member order is type identity order, so the same member set always interns to
 * the same constructed type regardless of spelling order or module. */
static bool data_union_insert(XrXirType *members,uint32_t *count,uint32_t capacity,XrXirType member) {
    uint32_t at=0;
    while(at<*count && (uint32_t)members[at]<(uint32_t)member)++at;
    if(at<*count && members[at]==member)return true;
    if(*count==capacity)return false;
    for(uint32_t q=*count;q>at;--q)members[q]=members[q-1];
    members[at]=member;++*count;
    return true;
}
static XrXirStatus data_union_reject(XrXirDataUnionRejectionDetail *detail,
    XrXirDataUnionRejection reason,XrXirType member,XrXirType related) {
    if(detail)*detail=(XrXirDataUnionRejectionDetail){reason,member,related};
    return XR_XIR_BAD_TYPE;
}
XR_FUNC XrXirStatus xr_xir_compile_data_union_detailed(const XrXirCompileContext *context,
    const XrXirTypes *types,const XrXirType *members,uint32_t count,
    XrCompileRequestControl *control,XrXirDataUnion *output,
    XrXirDataUnionRejectionDetail *detail) {
    if(detail)*detail=(XrXirDataUnionRejectionDetail){XR_XIR_DATA_UNION_ACCEPTED,XR_XIR_UNIT,XR_XIR_UNIT};
    if(!xir_compile_context_valid(context) || !types || !output || !count || !members)return XR_XIR_BAD_STRUCTURE;
    if(count>context->limits.parameters)return XR_XIR_BUDGET;
    /* Flattening nested unions bounds the distinct members by the summed member
     * counts, which is checked before any allocation. */
    uint64_t total=0;
    for(uint32_t i=0;i<count;++i) {
        XrXirStatus status=control?xir_compile_resource_status(xr_compile_request_control_poll(control)):XR_XIR_OK;
        if(status!=XR_XIR_OK)return status;
        const XrXirTypeNode *node=xr_xir_type_node(types,members[i]);
        bool nested=node && xr_xir_data_union_shape(types,members[i]);
        if(node && !nested && !data_union_member(types,members[i],NULL))
            return data_union_reject(detail,data_union_mentions_parameter(types,members[i],0,NULL)?
                XR_XIR_DATA_UNION_MEMBER_TYPE_PARAMETER:XR_XIR_DATA_UNION_MEMBER_NOT_CLOSED,
                members[i],XR_XIR_UNIT);
        total+=nested?node->parameter_count:1u;
        if(total>UINT32_MAX)return XR_XIR_OVERFLOW;
    }
    if(total>context->limits.parameters)return XR_XIR_BUDGET;
    XrXirStatus status=XR_XIR_OK;
    XrXirType *vector=(XrXirType *)xir_compile_calloc(context,(size_t)total,sizeof(*vector),&status);
    if(!vector)return status;
    uint32_t used=0;
    for(uint32_t i=0;i<count;++i) {
        const XrXirTypeNode *node=xr_xir_type_node(types,members[i]);
        bool nested=node && xr_xir_data_union_shape(types,members[i]);
        uint32_t n=nested?node->parameter_count:1u;
        for(uint32_t p=0;p<n;++p) {
            XrXirType member=nested?node->parameters[p].type:members[i];
            if(!data_union_member(types,member,NULL)) {
                xr_compile_resources_free(vector);
                return data_union_reject(detail,data_union_mentions_parameter(types,member,0,NULL)?
                    XR_XIR_DATA_UNION_MEMBER_TYPE_PARAMETER:XR_XIR_DATA_UNION_MEMBER_NOT_CLOSED,
                    member,XR_XIR_UNIT);
            }
            if(!data_union_insert(vector,&used,(uint32_t)total,member)) {
                xr_compile_resources_free(vector);
                return XR_XIR_BAD_TYPE;
            }
        }
    }
    /* A union whose Class members are each other's ancestor is rejected rather
     * than normalized. Keeping only the base would lose the dynamic identity
     * `is Derived` needs; keeping only the derived would reject base values.
     * Rejection is the unambiguous, fail-closed reading of the exclusivity
     * rule: distinct Class identities in one union must be unrelated. This also
     * covers a Class and an interface it implements. */
    if(types->nominals) for(uint32_t a=0;a<used;++a) {
        if(!xr_xir_type_is_class(types,vector[a]))continue;
        for(uint32_t b=a+1;b<used;++b) {
            if(!xr_xir_type_is_class(types,vector[b]))continue;
            if(xr_xir_class_is_subtype(types,vector[a],vector[b]) ||
                xr_xir_class_is_subtype(types,vector[b],vector[a])) {
                XrXirType member=vector[a],related=vector[b];
                xr_compile_resources_free(vector);
                return data_union_reject(detail,XR_XIR_DATA_UNION_MEMBER_ANCESTOR,member,related);
            }
        }
    }
    *output=(XrXirDataUnion){vector,used};return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_compile_data_union(const XrXirCompileContext *context,
    const XrXirTypes *types,const XrXirType *members,uint32_t count,
    XrCompileRequestControl *control,XrXirDataUnion *output) {
    return xr_xir_compile_data_union_detailed(context,types,members,count,control,output,NULL);
}
XR_FUNC XrXirStatus xr_xir_data_union_select(const XrXirTypes *types,XrXirType actual,
    XrXirType target,XrXirType *output) {
    if(!output || !xr_xir_data_union_shape(types,target))return XR_XIR_BAD_TYPE;
    if(!xr_xir_data_union_contains(types,target,actual))return XR_XIR_BAD_TYPE;
    *output=actual;return XR_XIR_OK;
}
