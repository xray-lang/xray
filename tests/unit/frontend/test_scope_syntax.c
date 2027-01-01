/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Scope syntax preserves its mode across owned formatting. */
#include "ast_signature.h"
#include "base/xresource_limits.h"
#include "frontend/parser/xparse.h"
#include "frontend/parser/xast_walk.h"
#include "frontend/format/xfmt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do{if(!(c)){fprintf(stderr,"scope syntax %d: %s\n",__LINE__,#c);exit(1);}}while(0)
static const AstNode *scope_node(const AstNode *program) {
    CHECK(program && program->as.program.count==1);
    const AstNode *statement=program->as.program.statements[0];
    CHECK(statement->type==AST_SCOPE_BLOCK && statement->as.scope_block.body->type==AST_BLOCK);
    return statement;
}
static void roundtrip(XrCompileResources *resources,const char *text,uint8_t mode) {
    XrCompilerSession *session=NULL;CHECK(xr_compile_session_new(resources,&session)==XR_COMPILE_RESOURCE_OK);
    AstNode *first=NULL,*second=NULL;XrFmtOutput out={0},again={0};
    CHECK(xr_compile_parse_with_trivia(session,text,"scope.xr",NULL,&first)==XR_PARSE_OK);
    const AstNode *scope=scope_node(first);CHECK(scope->as.scope_block.scope_mode==mode);
    char before[256],after[256];CHECK(ast_node_signature(scope,before,sizeof(before)));
    CHECK(xr_compile_format_ast(xr_compile_session_compile_state(session),first,NULL,&out)==XR_FMT_OK);
    CHECK(out.text && !strstr(out.text,"linked"));
    CHECK(xr_compile_parse_with_trivia(session,out.text,"scope.xr",NULL,&second)==XR_PARSE_OK);
    scope=scope_node(second);CHECK(scope->as.scope_block.scope_mode==mode);
    CHECK(ast_node_signature(scope,after,sizeof(after)) && !strcmp(before,after));
    CHECK(xr_compile_format_ast(xr_compile_session_compile_state(session),second,NULL,&again)==XR_FMT_OK);
    CHECK(out.length==again.length && !memcmp(out.text,again.text,out.length));
    xr_compile_format_output_free(&out);xr_compile_format_output_free(&again);
    xr_compile_session_free(session);
    /* Both complete syntax owners survive the parser's borrowed session. */
    CHECK(scope_node(first)->as.scope_block.scope_mode==mode);
    xr_program_destroy(first);xr_program_destroy(second);
}
int main(void) {
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};XrCompileResources *resources=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrCompileResourceStats before={0},after={0};CHECK(xr_compile_resources_stats(resources,&before)==XR_COMPILE_RESOURCE_OK);
    roundtrip(resources,"scope { go worker() }",XR_SOURCE_SCOPE_NORMAL);
    roundtrip(resources,"scope(isolated) { go worker() }",XR_SOURCE_SCOPE_ISOLATED);
    const char *bad[]={"linked scope {go worker()}","linked go worker()","scope(other) {go worker()}",
        "scope(isolated, other) {go worker()}","try scope {go worker()}","try scope(isolated) {go worker()}","try? scope {go worker()}","try! scope {go worker()}"};
    for(size_t i=0;i<sizeof(bad)/sizeof(*bad);++i) {
        XrCompilerSession *session=NULL;AstNode *program=NULL;
        CHECK(xr_compile_session_new(resources,&session)==XR_COMPILE_RESOURCE_OK);
        CHECK(xr_compile_parse_with_source(session,bad[i],NULL,&program)==XR_PARSE_SYNTAX && !program);
        xr_compile_session_free(session);
    }
    CHECK(xr_compile_resources_stats(resources,&after)==XR_COMPILE_RESOURCE_OK && before.held_bytes==after.held_bytes);
    xr_compile_resources_release(resources);puts("Scope syntax: scope modes and legacy rejection PASS");return 0;
}
