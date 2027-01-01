/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef LSP_NAMED_WORKSPACE_PATHS_H
#define LSP_NAMED_WORKSPACE_PATHS_H
static bool cancel_snapshot(const void *context) {
    return *(const XlspWorkspaceStage *)context==XLSP_WORKSPACE_COMPILATION;
}
/* The mistake belongs to the file that holds it, open or not, by the name that
 * the client has for it. */
static void path_diagnostic(const XrXirCompileContext *context,const XlspSourceDocument *documents,
    size_t count,const char *expected_uri) {
    XlspSourceCheck check={0};
    CHECK(xlsp_source_check_run(context,documents,count,NULL,&check)==XR_XIR_OK);
    CHECK(check.count==2&&!check.unfinished&&!strcmp(check.files[0].uri,documents[0].uri)&&!check.files[0].list->as.array.count);
    const XlspFileDiagnostics *file=&check.files[1];
    CHECK(!strcmp(file->uri,expected_uri)&&file->open==(count==2)&&(!file->open||file->version==7));
    CHECK(xjson_array_len(file->list)==1);
    XrJsonValue *item=xjson_array_get(file->list,0),*start=xjson_get_object(xjson_get_object(item,"range"),"start");
    CHECK(start&&xjson_get_int(start,"line")==1&&xjson_get_int(start,"character")==13);
    CHECK(!strcmp(xjson_get_string(item,"message"),"expected variable name"));
    xlsp_source_check_free(&check);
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
    XlspSourceWorkspace *workspace=NULL;XlspWorkspaceStage stage=XLSP_WORKSPACE_READY;
    XrXirStatus status=program_build(&context,docs,2,NULL,&workspace,&stage);
    if(status!=XR_XIR_OK)fprintf(stderr,"overlay status=%d stage=%u\n",status,(unsigned)stage);
    CHECK(status==XR_XIR_OK&&workspace);
    signature(workspace,root,main_text,"n:4",0,"fn value(n: i64) -> i64");
    XrJsonValue *out=NULL;
    CHECK(xlsp_source_workspace_navigation(workspace,root,strlen(root),position(main_text,"value(n:"),XLSP_QUERY_DEFINITION,&out)==XR_XIR_OK);
    xlsp_source_workspace_free(workspace);workspace=NULL;
    CHECK(out&&!strcmp(xjson_get_string(out,"uri"),library));xjson_free(out);
    XrCompileRequestOptions options={.cancel_poll=cancel_snapshot,.cancel_context=&stage};
    XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(program_build(&context,docs,2,&control,&workspace,&stage)==XR_XIR_CANCELLED);
    CHECK(stage==XLSP_WORKSPACE_COMPILATION&&!workspace);
    docs[1].text=bad;docs[1].length=sizeof(bad)-1;
    path_diagnostic(&context,docs,2,library);
    docs[0].text=disk_text;docs[0].length=sizeof(disk_text)-1;
    path_diagnostic(&context,docs,1,disk);
    docs[1].text=lib_text;docs[1].length=sizeof(lib_text)-1;
    docs[0]=docs[1];docs[1].uri=duplicate;docs[1].uri_length=strlen(duplicate);
    CHECK(program_build(&context,docs,2,NULL,&workspace,&stage)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==XLSP_WORKSPACE_COMPILATION&&!workspace);
    docs[1].version++;
    CHECK(program_build(&context,docs,2,NULL,&workspace,&stage)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==XLSP_WORKSPACE_COMPILATION&&!workspace);
    docs[1].version--;docs[1].text="export fn value(n:i64)->i64{return 1}\n";
    CHECK(strlen(docs[1].text)==docs[1].length);
    CHECK(program_build(&context,docs,2,NULL,&workspace,&stage)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==XLSP_WORKSPACE_COMPILATION&&!workspace);
    docs[0]=(XlspSourceDocument){root,"",strlen(root),0,1};
    CHECK(program_build(&context,docs,1,NULL,&workspace,&stage)==XR_XIR_OK);
    xlsp_source_workspace_free(workspace);workspace=NULL;
    docs[0].text=NULL;
    CHECK(program_build(&context,docs,1,NULL,&workspace,&stage)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==XLSP_WORKSPACE_PROJECT&&!workspace);
    docs[0]=(XlspSourceDocument){invalid,"",strlen(invalid),0,1};
    CHECK(program_build(&context,docs,1,NULL,&workspace,&stage)==XR_XIR_BAD_STRUCTURE);
    CHECK(stage==XLSP_WORKSPACE_PROJECT&&!workspace);
    xr_compile_resources_release(resources);CHECK(!runtime_live&&!runtime_bytes);
    puts("Workspace paths, editor URI, overlay and disk diagnostics PASS physical0/0");
    return 0;
}
#endif
