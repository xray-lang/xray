/* Copyright (c) 2026 Xinglei Xu. MIT License. */
static bool call_check_range(CallWork *w,const XrJsonValue *object,XrLspRange expected) {
    const XrJsonValue *start=NULL,*end=NULL;XrLspRange actual;
    if(!call_field(w,object,"start",&start)||!call_field(w,object,"end",&end)||
        !call_protocol_position(w,start,&actual.start)||!call_protocol_position(w,end,&actual.end))return false;
    return call_range_same(actual,expected)||call_fail(w,XR_XIR_UNRESOLVED);
}
static bool call_check_text_field(CallWork *w,const XrJsonValue *object,const char *key,const char *text) {
    const XrJsonValue *value=NULL;size_t length=0;
    return call_field(w,object,key,&value)&&call_length(w,text,&length)&&call_json_text(w,value,text,length);
}
static bool call_check_item(CallWork *w,const XrJsonValue *item) {
    const XrJsonValue *kind=NULL,*uri=NULL,*range=NULL,*selection=NULL,*data=NULL,*initializer=NULL;
    CallSymbol symbol=w->selected;const XlspSourceDocument *d=&w->corpus->documents[symbol.document];
    char fingerprint[XR_FINGERPRINT_BYTES*2+1];
    if(!call_field(w,item,"kind",&kind)||!call_field(w,item,"uri",&uri)||!call_field(w,item,"range",&range)||
        !call_field(w,item,"selectionRange",&selection)||!call_field(w,item,"data",&data)||
        !call_check_text_field(w,item,"name",call_symbol_name(w,symbol)))return false;
    if(kind->type!=XR_JSON_NUMBER||!kind->is_integer||kind->as.integer!=call_symbol_kind(w,symbol))return call_fail(w,XR_XIR_BAD_STRUCTURE);
    if(!call_json_text(w,uri,d->uri,d->uri_length)||!call_check_range(w,range,symbol.range)||!call_check_range(w,selection,symbol.selection))return false;
    if(data->type!=XR_JSON_OBJECT||data->as.object.count!=4)return call_fail(w,XR_XIR_BAD_STRUCTURE);
    if(!call_fingerprint(w,symbol,fingerprint)||
        !call_check_text_field(w,data,"schema","xray-source-call-2")||
        !call_check_text_field(w,data,"identity",call_view(w,symbol.root)->modules[symbol.module].identity)||
        !call_check_text_field(w,data,"fingerprint",fingerprint)||
        !call_field(w,data,"moduleInitializer",&initializer))return false;
    return (initializer->type==XR_JSON_BOOL&&initializer->as.boolean==symbol.initializer)||call_fail(w,XR_XIR_BAD_STRUCTURE);
}
static bool call_request_select(CallWork *w) {
    const XrJsonValue *object=NULL,*uri=NULL,*position=NULL,*data=NULL,*initializer=NULL;XrLspPosition at={0};bool module=false;
    const XlspSourceHierarchyRequest *request=w->request;
    if(!call_field(w,request->params,request->mode?"item":"textDocument",&object)||!call_field(w,object,"uri",&uri))return false;
    const XlspSourceDocument *d=&w->corpus->documents[w->corpus->entry];if(!call_json_text(w,uri,d->uri,d->uri_length))return false;
    if(!request->mode){if(!call_field(w,request->params,"position",&position)||!call_protocol_position(w,position,&at))return false;}
    else {const XrJsonValue *selection=NULL;if(!call_field(w,object,"selectionRange",&selection)||!call_field(w,selection,"start",&position)||
        !call_protocol_position(w,position,&at)||!call_field(w,object,"data",&data)||!call_field(w,data,"moduleInitializer",&initializer))return false;
        if(initializer->type!=XR_JSON_BOOL)return call_fail(w,XR_XIR_BAD_STRUCTURE);
        module=initializer->as.boolean;
    }
    if(!call_cursor(w,&at)||!call_pick(w,at,module))return false;
    return !request->mode||call_check_item(w,object);
}
XR_FUNC XrXirStatus xlsp_source_call_hierarchy_json(const XlspSourceHierarchyRequest *request,XrJsonValue **out,XrCompileRequestControl *control) {
    if(!request||!request->resources||!request->corpus||!request->bindings||request->mode>2||!request->params||!out||*out)
        return XR_XIR_BAD_STRUCTURE;
    CallWork w={.control=control,.request=request,.corpus=request->corpus,.resources=request->resources,.bindings=request->bindings};
    XrJsonValue *result=NULL;
    for(size_t i=0;i<w.corpus->program_count;++i){const XrXirSourceView *view=call_view(&w,i);const XrXirSourceSyntaxView *syntax=xlsp_source_bindings_syntax(w.bindings,i);
        const XrXirSourceCalls *calls=xlsp_source_bindings_calls(w.bindings,i);
        if(!call_poll(&w))goto done;
        if(!view||!view->complete||!syntax||!calls||calls->declaration_count!=view->declaration_count||
            syntax->declaration_count!=view->declaration_count||syntax->reference_count!=view->reference_count){call_fail(&w,XR_XIR_UNRESOLVED);goto done;}}
    if(!call_request_select(&w)) {
        /* No item to start from is an answer; a former item that is gone is not. */
        if(!request->mode&&call_skip(&w)){result=xjson_new_null();if(!result)w.status=XR_XIR_OUT_OF_MEMORY;goto publish;}
        goto done;
    }
    if(request->mode&&(!call_edges(&w)||!call_sort(&w)))goto done;
    result=call_json_result(&w);
    if(!result&&w.status==XR_XIR_OK)call_fail(&w,XR_XIR_OUT_OF_MEMORY);
publish:
    if(w.status==XR_XIR_OK&&call_poll(&w)){*out=result;result=NULL;}
done:
    xjson_free(result);for(size_t i=0;i<w.count;++i)xr_compile_resources_free(w.edges[i].sites);
    xr_compile_resources_free(w.edges);return w.status;
}
