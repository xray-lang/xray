/* Copyright (c) 2026 Xinglei Xu. MIT License. */
static bool type_append(TypeWork *w,TypeSymbol symbol) {
    for(size_t i=0;i<w->count;++i){bool same=false;if(!type_symbol_same(w,w->rows[i],symbol,&same))return false;if(same)return true;}
    if(w->count==INT_MAX)return type_fail(w,XR_XIR_BUDGET);
    if(w->count==w->capacity){size_t next=w->capacity?w->capacity*2:16;
        if(next<w->capacity||next>SIZE_MAX/sizeof(*w->rows)||next>INT_MAX)return type_fail(w,XR_XIR_BUDGET);
        if(!type_resource(w,xr_compile_resources_resize(w->resources,(void **)&w->rows,next*sizeof(*w->rows))))return false;
        w->capacity=next;
    }
    if(!type_poll(w))return false;
    w->rows[w->count++]=symbol;
    return true;
}
static bool type_is_type(const XrXirSourceTypeFacts *facts,uint32_t id) {
    return id&&id<=facts->declaration_count&&facts->declarations[id-1].kind!=XR_XIR_SOURCE_TYPE_NONE;
}
/* One row of the answer. Declarations of the library have no text here. */
static bool type_relative(TypeWork *w,size_t root,uint32_t id) {
    TypeSymbol symbol;return type_symbol(w,root,id,&symbol)?type_append(w,symbol):type_skip(w);
}
/* What the text of the type names above it. */
static bool type_supertypes(TypeWork *w) {
    const XrXirSourceTypeFacts *facts=xlsp_source_bindings_types(w->bindings,w->selected.root);
    for(uint32_t i=0;i<facts->relation_count;++i){if(!type_poll(w))return false;
        if(facts->relations[i].from==w->selected.declaration&&!type_relative(w,w->selected.root,facts->relations[i].to))return false;}
    return true;
}
/* Every program can have types below one that several of them read. */
static bool type_subtypes(TypeWork *w) {
    for(size_t root=0;root<w->corpus->program_count;++root){
        const XrXirSourceTypeFacts *facts=xlsp_source_bindings_types(w->bindings,root);
        for(uint32_t i=0;i<facts->relation_count;++i){TypeSymbol upper;bool same=false;
            if(!type_poll(w))return false;
            if(!type_is_type(facts,facts->relations[i].from))continue;
            if(!type_symbol(w,root,facts->relations[i].to,&upper)){if(!type_skip(w))return false;continue;}
            if(!type_symbol_same(w,upper,w->selected,&same))return false;
            if(same&&!type_relative(w,root,facts->relations[i].from))return false;}}
    return true;
}
static bool type_before(TypeWork *w,TypeSymbol a,TypeSymbol b,bool *out) {
    const char *x=w->corpus->documents[a.document].uri,*y=w->corpus->documents[b.document].uri;
    for(;;){if(!type_poll(w))return false;unsigned char p=(unsigned char)*x++,q=(unsigned char)*y++;
        if(p!=q){*out=p<q;return true;}if(!p)break;}
    int order=type_position_compare(a.selection.start,b.selection.start);if(!order)order=type_position_compare(a.selection.end,b.selection.end);
    *out=order<0;return true;
}
static bool type_sort(TypeWork *w) {
    for(size_t i=1;i<w->count;++i){TypeSymbol current=w->rows[i];size_t at=i;
        while(at){bool before=false;if(!type_before(w,current,w->rows[at-1],&before)){w->rows[at]=current;return false;}if(!before)break;
            w->rows[at]=w->rows[at-1];--at;}w->rows[at]=current;}return true;
}
