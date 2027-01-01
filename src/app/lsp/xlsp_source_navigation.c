/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#include "xlsp_source_navigation.h"
#include <limits.h>
#include <string.h>

/* xjson's mutation API is void. A new-key operation may fail either before
 * adoption (capacity allocation) or after adoption (key copy). Observe both
 * real publication boundaries, and free each child exactly once. */
static bool navigation_member(XrJsonValue *object,const char *key,XrJsonValue *child) {
    if(!child)return false;
    int before=object->as.object.count;
    xjson_object_set_new(object,key,child);
    if(object->as.object.count==before) { xjson_free(child);return false; }
    if(object->as.object.count!=before+1)return false;
    const XrJsonMember *member=&object->as.object.members[before];
    return member->key && member->value==child && member->key_len==strlen(key) &&
        !memcmp(member->key,key,member->key_len);
}
static XrJsonValue *navigation_position(XrLspPosition position) {
    XrJsonValue *object=xjson_new_object();
    if(!object)return NULL;
    if(!navigation_member(object,"line",xjson_new_number((double)position.line)) ||
        !navigation_member(object,"character",xjson_new_number((double)position.character))) {
        xjson_free(object);return NULL;
    }
    return object;
}
static XrJsonValue *navigation_range(XrLspRange range) {
    XrJsonValue *object=xjson_new_object();
    if(!object)return NULL;
    if(!navigation_member(object,"start",navigation_position(range.start)) ||
        !navigation_member(object,"end",navigation_position(range.end))) {
        xjson_free(object);return NULL;
    }
    return object;
}
static XrJsonValue *navigation_location(const XlspSourceLocation *location) {
    XrJsonValue *object=xjson_new_object();
    if(!object)return NULL;
    if(!navigation_member(object,"uri",xjson_new_string(location->uri)) ||
        !navigation_member(object,"range",navigation_range(location->range))) {
        xjson_free(object);return NULL;
    }
    return object;
}
/* The next program with the document, whose name has to be that of the former. */
static XrXirStatus navigation_next(XlspSourceSnapshot *const *snapshots,size_t count,const XlspSourceSnapshot *former,
    const char *uri,size_t length,XrLspPosition position,size_t *at) {
    for(;*at<count;++*at) {
        bool contains=false,equal=true;
        XrXirStatus status=xlsp_source_snapshot_contains(snapshots[*at],uri,length,&contains);
        if(status==XR_XIR_OK&&contains&&former)
            status=xlsp_source_same_symbol(former,snapshots[*at],uri,length,position,&equal);
        if(status!=XR_XIR_OK||contains)return equal?status:XR_XIR_BAD_STRUCTURE;
    }
    return former?XR_XIR_OK:XR_XIR_UNRESOLVED;
}
XrXirStatus xlsp_source_definition_many_json(XrCompileResources *resources,XlspSourceSnapshot *const *snapshots,
    size_t count,const char *uri,size_t length,XrLspPosition position,XrJsonValue **output) {
    if(!resources||!snapshots||!count||!uri||length==SIZE_MAX||!output||*output)return XR_XIR_BAD_STRUCTURE;
    XlspSourceLocation definition={0};const XlspSourceSnapshot *first=NULL;
    for(size_t i=0;i<count;++i) {
        XrXirStatus status=navigation_next(snapshots,count,first,uri,length,position,&i);
        if(status==XR_XIR_OK&&!first)status=xlsp_source_definition(snapshots[i],uri,length,position,&definition);
        if(status!=XR_XIR_OK)return status;
        if(!first)first=snapshots[i];
    }
    *output=navigation_location(&definition);
    return *output?XR_XIR_OK:XR_XIR_OUT_OF_MEMORY;
}
static bool navigation_json_range(XrJsonValue *value,XrLspRange range) {
    XrJsonValue *r=xjson_get_object(value,"range");
    XrJsonValue *a=xjson_get_object(r,"start"),*b=xjson_get_object(r,"end");
    return (uint64_t)xjson_get_int(a,"line")==range.start.line&&
        (uint64_t)xjson_get_int(a,"character")==range.start.character&&
        (uint64_t)xjson_get_int(b,"line")==range.end.line&&
        (uint64_t)xjson_get_int(b,"character")==range.end.character;
}
static bool navigation_has_range(const XrJsonValue *list,XrLspRange range) {
    for(int i=0;i<list->as.array.count;++i)if(navigation_json_range(list->as.array.items[i],range))return true;
    return false;
}
static XrXirStatus navigation_highlight(XrJsonValue *list,const XlspSourceLocation *location) {
    if(navigation_has_range(list,location->range))return XR_XIR_OK;
    const int kind=location->access==XR_XIR_SOURCE_WRITE||location->access==XR_XIR_SOURCE_READ_WRITE?3:2;
    XrJsonValue *item=xjson_new_object();
    const int count=list->as.array.count;
    if(item&&navigation_member(item,"range",navigation_range(location->range))&&
        navigation_member(item,"kind",xjson_new_number(kind)))xjson_array_push(list,item);
    if(list->as.array.count==count+1)return XR_XIR_OK;
    xjson_free(item);
    return XR_XIR_OUT_OF_MEMORY;
}
XrXirStatus xlsp_source_highlights_many_json(XrCompileResources *resources,XlspSourceSnapshot *const *snapshots,
    size_t count,const char *uri,size_t length,XrLspPosition position,XrJsonValue **output) {
    if(!resources||!snapshots||!count||!uri||length==SIZE_MAX||!output||*output)return XR_XIR_BAD_STRUCTURE;
    XrJsonValue *list=xjson_new_array();const XlspSourceSnapshot *first=NULL;
    XrXirStatus status=list?XR_XIR_OK:XR_XIR_OUT_OF_MEMORY;
    for(size_t i=0;i<count&&status==XR_XIR_OK;++i) {
        status=navigation_next(snapshots,count,first,uri,length,position,&i);
        if(status!=XR_XIR_OK||i==count)break;
        XlspSourceLocations locations={0};
        first=snapshots[i];
        status=xlsp_source_highlights(first,uri,length,position,&locations);
        for(size_t j=0;j<locations.count&&status==XR_XIR_OK;++j)status=navigation_highlight(list,&locations.items[j]);
        xlsp_source_locations_free(&locations);
    }
    if(status==XR_XIR_OK)*output=list;
    else xjson_free(list);
    return status;
}

#include "xlsp_source_hover_json_impl.h"

#include "xlsp_source_tokens_json_impl.h"
