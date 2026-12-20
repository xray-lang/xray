/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_nosuspend_type.c - Real alias, formatting and syntax identity consumers
 */
#include "frontend/parser/xparse.h"
#include "frontend/parser/xtype_ref.h"
#include "frontend/parser/xast_walk.h"
#include "toolchain/xcompiler_session.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)
static AstNode *parse(XrCompilerSession *session,const char *text) {
    AstNode *program=NULL;CHECK(xr_compile_parse(session,text,&program)==XR_PARSE_OK && program);return program;
}
static XrTypeRef *parameter(AstNode *program,unsigned function) {
    AstNode *node=program->as.program.statements[function];CHECK(node->type==AST_FUNCTION_DECL && node->as.function_decl.param_count==1);
    return node->as.function_decl.params[0]->type;
}
static void check_span(XrNameSpan span, int line, int column) {
    CHECK(span.line == line && span.column == column);
}

typedef struct DeclarationDiagnostic {
    unsigned count;
    XrNameSpan first;
    bool bare_class_fn;
} DeclarationDiagnostic;

static void collect_declaration_diagnostic(void *context, int line, int column,
    int end_line, int end_column, const char *message) {
    (void)end_line;
    (void)end_column;
    DeclarationDiagnostic *diagnostic = context;
    if (!diagnostic->count++) {
        diagnostic->first = (XrNameSpan){line, column};
        diagnostic->bare_class_fn = strstr(message, "'fn' keyword not needed for method definitions in class body") != NULL;
    }
}

static void check_declaration_syntax(XrCompilerSession *session) {
    AstNode *program = parse(session,
        "nosuspend fn plain() {}\n"
        "export nosuspend fn published() {}\n"
        "@test\n"
        "nosuspend fn fixture() {}\n"
        "class Base {\n"
        "    nosuspend fn work() {}\n"
        "    static nosuspend fn create() {}\n"
        "    nosuspend() {}\n"
        "}\n"
        "class Child extends Base {\n"
        "    override nosuspend fn work() {}\n"
        "}\n"
        "interface Query {\n"
        "    nosuspend fn read() -> i64\n"
        "    nosuspend() -> i64\n"
        "}\n"
        "fn nosuspend() {}\n");
    CHECK(program->as.program.count == 7);
    AstNode **items = program->as.program.statements;
    check_span(items[0]->as.function_decl.modifiers.nosuspend.span, 1, 1);
    CHECK(items[0]->line == 1 && items[0]->column == 14);
    CHECK(items[1]->is_exported);
    check_span(items[1]->as.function_decl.modifiers.nosuspend.span, 2, 8);
    CHECK(items[2]->as.function_decl.attr_count == 1);
    check_span(items[2]->as.function_decl.modifiers.nosuspend.span, 4, 1);

    ClassDeclNode *base = &items[3]->as.class_decl;
    CHECK(base->method_count == 3);
    check_span(base->methods[0]->as.method_decl.modifiers.nosuspend.span, 6, 5);
    CHECK(base->methods[1]->as.method_decl.is_static);
    check_span(base->methods[1]->as.method_decl.modifiers.nosuspend.span, 7, 12);
    check_span(base->methods[2]->as.method_decl.modifiers.nosuspend.span, 0, 0);
    MethodDeclNode *override = &items[4]->as.class_decl.methods[0]->as.method_decl;
    CHECK(override->is_override);
    check_span(override->modifiers.nosuspend.span, 11, 14);

    InterfaceDeclNode *iface = &items[5]->as.interface_decl;
    CHECK(iface->method_count == 2);
    check_span(iface->methods[0]->as.interface_method.modifiers.nosuspend.span, 14, 5);
    check_span(iface->methods[1]->as.interface_method.modifiers.nosuspend.span, 0, 0);
    check_span(items[6]->as.function_decl.modifiers.nosuspend.span, 0, 0);

    char signature[1024];
    CHECK(xr_ast_node_signature(items[0], signature, sizeof(signature)) &&
          strstr(signature, " nosuspend"));
    CHECK(xr_ast_node_signature(base->methods[0], signature, sizeof(signature)) &&
          strstr(signature, " nosuspend"));
    CHECK(xr_ast_node_signature(iface->methods[0], signature, sizeof(signature)) &&
          strstr(signature, " nosuspend"));
    CHECK(xr_ast_node_signature(items[6], signature, sizeof(signature)) &&
          !strstr(signature, " nosuspend"));
    xr_program_destroy(program);

    program = parse(session, "var nosuspend = 1\nvar observed = nosuspend\nfn plain() {}\n");
    CHECK(program->as.program.count == 3);
    CHECK(program->as.program.statements[2]->type == AST_FUNCTION_DECL);
    check_span(program->as.program.statements[2]->as.function_decl.modifiers.nosuspend.span, 0, 0);
    xr_program_destroy(program);

    program = parse(session, "class C { nosuspend m() {} }");
    ClassDeclNode *ordinary = &program->as.program.statements[0]->as.class_decl;
    CHECK(ordinary->field_count == 1 && ordinary->method_count == 1);
    CHECK(!strcmp(ordinary->fields[0]->as.field_decl.name, "nosuspend"));
    CHECK(!strcmp(ordinary->methods[0]->as.method_decl.name, "m"));
    check_span(ordinary->methods[0]->as.method_decl.modifiers.nosuspend.span, 0, 0);
    xr_program_destroy(program);

    program = parse(session, "unsafe fn read() {}\nunsafe nosuspend fn both() {}\n"
        "class C { static unsafe fn value() {} }\nfn plain() {}\n");
    CHECK(program->as.program.count == 4);
    items = program->as.program.statements;
    check_span(items[0]->as.function_decl.modifiers.unsafe.span, 1, 1);
    check_span(items[0]->as.function_decl.modifiers.nosuspend.span, 0, 0);
    check_span(items[1]->as.function_decl.modifiers.unsafe.span, 2, 1);
    check_span(items[1]->as.function_decl.modifiers.nosuspend.span, 2, 8);
    AstNode *member = items[2]->as.class_decl.methods[0];
    check_span(member->as.method_decl.modifiers.unsafe.span, 3, 18);
    CHECK(xr_ast_node_signature(items[0], signature, sizeof(signature)) && strstr(signature, " unsafe"));
    CHECK(xr_ast_node_signature(member, signature, sizeof(signature)) && strstr(signature, " unsafe"));
    CHECK(xr_ast_node_signature(items[3], signature, sizeof(signature)) && !strstr(signature, " unsafe"));
    xr_program_destroy(program);

    const char *rejected[] = {
        "class C { fn m() {} }",
        "class C { nosuspend\nfn m() {} }",
        "nosuspend\nfn plain() {}",
        "class C { nosuspend fn value: i64 }",
        "class C { nosuspend fn init() {} }",
        "struct S { nosuspend fn m() {} }",
        "interface I { fn m() }",
        "fn outer() { nosuspend fn inner() {} }",
        "unsafe\nfn plain() {}",
        "class C { unsafe\nfn m() {} }",
        "interface I { unsafe fn m() }",
        "fn outer() { unsafe fn inner() {} }",
    };
    for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
        program = NULL;
        DeclarationDiagnostic diagnostic = {0};
        XrParseDiagnostics options = {collect_declaration_diagnostic, &diagnostic, 4};
        XrParseStatus status = xr_compile_parse_with_diagnostics(session, rejected[i], "<nosuspend>", &options, &program);
        if (status != XR_PARSE_SYNTAX || program || !diagnostic.count)
            fprintf(stderr, "Unexpected parse status %d for %s\n", (int)status, rejected[i]);
        CHECK(status == XR_PARSE_SYNTAX && !program && diagnostic.count);
        if (i == 0) {
            check_span(diagnostic.first, 1, 11);
            CHECK(diagnostic.bare_class_fn);
        }
    }
}

int main(void) {
    XrCompileResources *resources=NULL;const XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrCompileResourceStats before={0};CHECK(xr_compile_resources_stats(resources,&before)==XR_COMPILE_RESOURCE_OK);
    XrCompilerSession *session=NULL;CHECK(xr_compile_session_new(resources,&session)==XR_COMPILE_RESOURCE_OK);
    char input[]="type Callback<E> = nosuspend fn(i64) throws(E)->i64\nfn apply(cb:(Callback<Failure>)?){}\n";
    AstNode *alias=parse(session,input);XrTypeRef *optional=parameter(alias,1);
    CHECK(optional->kind==XR_TREF_OPTIONAL && optional->nchildren==1);
    XrTypeRef *function=optional->children[0];
    CHECK(function->kind==XR_TREF_FUNCTION && function->requires_nosuspend && !function->requires_nothrow);
    CHECK(function->throws_clause.syntax==XR_THROWS_TYPED && function->throws_clause.type &&
        !strcmp(function->throws_clause.type->name,"Failure"));
    char printed[512]={0};
    CHECK(xr_compile_tref_to_string_buf(xr_compile_session_compile_state(session),optional,printed,sizeof(printed))>0);
    CHECK(strstr(printed,"nosuspend fn(") && strstr(printed,"throws(Failure)"));
    char text[1024];int written=snprintf(text,sizeof(text),"fn apply(cb:%s){}\n",printed);CHECK(written>0 && (size_t)written<sizeof(text));
    AstNode *formatted=parse(session,text);XrTypeRef *again=parameter(formatted,0);
    CHECK(again->kind==XR_TREF_OPTIONAL && again->children[0]->requires_nosuspend &&
        again->children[0]->throws_clause.syntax==XR_THROWS_TYPED &&
        !strcmp(again->children[0]->throws_clause.type->name,"Failure"));
    AstNode *qualified=parse(session,"fn apply(cb:nosuspend fn(i64)->i64){}\n");
    AstNode *ordinary=parse(session,"fn apply(cb:fn(i64)->i64){}\n");
    char restricted[4096],unrestricted[4096];
    CHECK(xr_ast_node_signature(qualified->as.program.statements[0],restricted,sizeof(restricted)) &&
        xr_ast_node_signature(ordinary->as.program.statements[0],unrestricted,sizeof(unrestricted)) && strcmp(restricted,unrestricted));
    check_declaration_syntax(session);
    memset(input,'!',sizeof(input));memset(text,'!',sizeof(text));xr_compile_session_free(session);
    xr_program_destroy(alias);xr_program_destroy(formatted);xr_program_destroy(qualified);xr_program_destroy(ordinary);
    CHECK(strstr(printed,"nosuspend fn(") && strstr(restricted,"/nosuspend"));
    XrCompileResourceStats stats={0};CHECK(xr_compile_resources_stats(resources,&stats)==XR_COMPILE_RESOURCE_OK && stats.held_bytes==before.held_bytes);
    xr_compile_resources_release(resources);puts("Source nosuspend: alias E/nullable, real format roundtrip, syntax identity and retired owners PASS");return 0;
}
