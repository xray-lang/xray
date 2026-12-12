/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef LSP_NAMED_WORKSPACE_PATHS_H
#define LSP_NAMED_WORKSPACE_PATHS_H
static bool cancel_snapshot(const void *context) {
    return *(const unsigned *)context==6;
}
static void path_diagnostic(const XrXirCompileContext *context,const XlspSourceDocument *documents,
    size_t count,const char *expected_uri) {
    XlspSourceOpen *open=NULL;
    CHECK(xlsp_source_open_prepare(context,documents,count,0,&open)==XR_XIR_OK);
    const XlspSourceWorkspaceFailure *failure=xlsp_source_open_failure(open);
    CHECK(failure&&failure->present&&failure->document_id==(count==2?2u:0u));
    XlspSourceBuffer *buffer=xlsp_source_open_take_buffer(open);
    XlspSyntaxSnapshot *syntax=xlsp_source_open_take_syntax(open);
    XrJsonValue *params=NULL;
    CHECK(xlsp_source_open_diagnostics_params_json(open,buffer,syntax,&params)==XR_XIR_OK);
    xlsp_source_buffer_free(buffer);xlsp_source_syntax_free(syntax);xlsp_source_open_free(open);
    CHECK(params&&!strcmp(xjson_get_string(params,"uri"),expected_uri));
    XrJsonValue *version=xjson_get(params,"version");
    CHECK(version&&(count==2?xjson_get_int(params,"version")==7:xjson_is_null(version)));
    XrJsonValue *diagnostics=xjson_get_array(params,"diagnostics");
    CHECK(diagnostics&&xjson_array_len(diagnostics)==1);
    XrJsonValue *item=xjson_array_get(diagnostics,0),*range=xjson_get_object(item,"range");
    XrJsonValue *start=xjson_get_object(range,"start"),*end=xjson_get_object(range,"end");
    CHECK(start&&end&&xjson_get_int(start,"line")==1&&xjson_get_int(end,"line")==1);
    CHECK(xjson_get_int(start,"character")==13&&xjson_get_int(end,"character")==13);
    CHECK(!strcmp(xjson_get_string(item,"message"),"expected variable name"));
    xjson_free(params);
}
static int workspace_paths(const char *root,const char *library,const char *duplicate,
    const char *disk,const char *invalid) {
    static const char main_text[]="import { value } from \"./lib\"\nvar answer=value(n:4)\n";
    static const char lib_text[]="export fn value(n:i64)->i64{return n}\n";
    static const char bad[]="/* bad */\r\n/* \xf0\x9f\x98\x80 */ var *** = ;\r\n";
    static const char disk_text[]="import { value } from \"./disk\"\nvar answer=value(n:4)\n";
    XrCompileResources *resources=sdk_ledger(&sdk_unlimited);
    XrXirCompileContext context={resources,xr_xir_compile_default_limits()};
    XlspSourceDocument docs[]={{root,main_text,strlen(root),sizeof(main_text)-1,1},
        {library,lib_text,strlen(library),sizeof(lib_text)-1,7}};
    XlspSourceWorkspace *workspace=NULL;unsigned stage=0;
    XlspSourceWorkspaceFailure failure={0};
    XrXirStatus status=xlsp_source_workspace_build(&context,docs,2,&workspace,&stage,&failure,NULL);
    if(status!=XR_XIR_OK)fprintf(stderr,"overlay status=%d stage=%u diagnostic=%s\n",status,stage,failure.diagnostic.message);
    CHECK(status==XR_XIR_OK&&workspace);
    signature(workspace,root,main_text,"n:4",0,"fn value(n: i64) -> i64");
    XrJsonValue *out=NULL;
    CHECK(xlsp_source_workspace_navigation(workspace,root,strlen(root),position(main_text,"value(n:"),0,false,&out)==XR_XIR_OK);
    xlsp_source_workspace_free(workspace);workspace=NULL;
    CHECK(out&&!strcmp(xjson_get_string(out,"uri"),library));xjson_free(out);
    XrCompileRequestOptions options={.cancel_poll=cancel_snapshot,.cancel_context=&stage};
    XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xlsp_source_workspace_build(&context,docs,2,&workspace,&stage,&failure,&control)==XR_XIR_CANCELLED);
    CHECK(stage==6&&!workspace&&!failure.present&&!failure.document_id&&!failure.source.path);
    docs[1].text=bad;docs[1].length=sizeof(bad)-1;
    path_diagnostic(&context,docs,2,library);
    docs[0].text=disk_text;docs[0].length=sizeof(disk_text)-1;
    path_diagnostic(&context,docs,1,disk);
    docs[1].text=lib_text;docs[1].length=sizeof(lib_text)-1;
    docs[0]=docs[1];docs[1].uri=duplicate;docs[1].uri_length=strlen(duplicate);
    CHECK(xlsp_source_workspace_build(&context,docs,2,&workspace,&stage,NULL,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==6&&!workspace);
    docs[1].version++;
    CHECK(xlsp_source_workspace_build(&context,docs,2,&workspace,&stage,NULL,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==6&&!workspace);
    docs[1].version--;docs[1].text="export fn value(n:i64)->i64{return 1}\n";
    CHECK(strlen(docs[1].text)==docs[1].length);
    CHECK(xlsp_source_workspace_build(&context,docs,2,&workspace,&stage,NULL,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==6&&!workspace);
    docs[0]=(XlspSourceDocument){root,"",strlen(root),0,1};
    CHECK(xlsp_source_workspace_build(&context,docs,1,&workspace,&stage,NULL,NULL)==XR_XIR_OK);
    xlsp_source_workspace_free(workspace);workspace=NULL;
    docs[0].text=NULL;
    CHECK(xlsp_source_workspace_build(&context,docs,1,&workspace,&stage,NULL,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==4&&!workspace);
    docs[0]=(XlspSourceDocument){invalid,"",strlen(invalid),0,1};
    CHECK(xlsp_source_workspace_build(&context,docs,1,&workspace,&stage,NULL,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==4&&!workspace);
    xr_compile_resources_release(resources);CHECK(!runtime_live&&!runtime_bytes);
    puts("Workspace paths, editor URI, overlay and disk diagnostics PASS physical0/0");
    return 0;
}
#endif
