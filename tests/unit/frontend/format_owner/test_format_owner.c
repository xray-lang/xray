/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_format_owner.c - Physical allocation and failure tests for formatting
 */
#include "base/xmalloc.h"
#include "frontend/format/xfmt.h"
#include "frontend/parser/xparse.h"
#include <stdio.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
typedef struct Block { void *pointer; size_t bytes; } Block;
static Block blocks[16384];
static uint64_t physical, peak, total;
static size_t attempts, failure = SIZE_MAX;
static void *observe_malloc(size_t bytes) {
    if (attempts++ == failure) return NULL;
    void *memory = xr_malloc(bytes);
    CHECK(memory);
    size_t i = 0;
    while (i < 16384 && blocks[i].pointer) ++i;
    CHECK(i < 16384);
    blocks[i] = (Block){memory,bytes};
    physical += bytes; total += bytes;
    if (physical > peak) peak = physical;
    return memory;
}
static void observe_free(void *memory) {
    if (!memory) return;
    size_t i = 0;
    while (i < 16384 && blocks[i].pointer != memory) ++i;
    CHECK(i < 16384);
    physical -= blocks[i].bytes; blocks[i] = (Block){0};
    xr_free(memory);
}
#undef xr_malloc
#undef xr_free
#define xr_malloc(n) observe_malloc(n)
#define xr_free(p) observe_free(p)
#include "base/xcompile_resources.c"
#include "frontend/format/xfmt.c"
#include "frontend/format/xfmt_comments.c"

static const XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY,0,true};
static const char source[] =
    "// retained\nfn value(n: i64) -> i64 {\nreturn match (n) {\n0 => 1,\n12 => 2,\n_ => 3,\n}\n}\n"
    "const short_name = 1 // alpha\nconst long_name = 2 // beta\n"
    "const double_neg=- -42\n";
static const char expected[] =
    "// retained\nfn value(n: i64) -> i64 {\n    return match (n) {\n        0  => 1,\n        12 => 2,\n        _  => 3,\n    }\n}\n\n"
    "const short_name = 1  // alpha\nconst long_name = 2   // beta\n"
    "const double_neg = - -42\n";

static void reset(void) { CHECK(!physical); total = peak = attempts = 0; failure = SIZE_MAX; }

static XrFmtStatus pipeline(const XrCompileResourceLimits *bound, XrCompileResourceStats *stats,
    size_t fail_format) {
    XrCompileResources *resources = NULL;
    XrCompilerSession *session = NULL;
    AstNode *ast = NULL;
    XrFmtOutput output = {0};
    XrCompileResourceStatus created = xr_compile_resources_new(bound, &resources);
    if (created != XR_COMPILE_RESOURCE_OK)
        return created == XR_COMPILE_RESOURCE_MEMORY_LIMIT ? XR_FMT_MEMORY_LIMIT : XR_FMT_OUT_OF_MEMORY;
    XrFmtStatus status = XR_FMT_OK;
    XrCompileResourceStatus opened = xr_compile_session_new(resources, &session);
    if (opened != XR_COMPILE_RESOURCE_OK) {
        status = opened == XR_COMPILE_RESOURCE_MEMORY_LIMIT ? XR_FMT_MEMORY_LIMIT : XR_FMT_OUT_OF_MEMORY;
        goto cleanup;
    }
    XrParseStatus parsed = xr_compile_parse_with_trivia(session, source, "retained.xr", NULL, &ast);
    if (parsed != XR_PARSE_OK) {
        CHECK(parsed == XR_PARSE_MEMORY_LIMIT || parsed == XR_PARSE_OUT_OF_MEMORY);
        status = parsed == XR_PARSE_MEMORY_LIMIT ? XR_FMT_MEMORY_LIMIT : XR_FMT_OUT_OF_MEMORY;
        goto cleanup;
    }
    size_t start = attempts;
    if (fail_format != SIZE_MAX) failure = start + fail_format;
    XrFmtConfig config = xfmt_default_config;
    config.align_trailing_comments = 1;
    status = xr_compile_format_ast(xr_compile_session_compile_state(session), ast, &config, &output);
    if (fail_format == SIZE_MAX && status == XR_FMT_OK)
        printf("format allocations=%zu\n", attempts-start);
    CHECK(xr_compile_resources_stats(resources, stats) == XR_COMPILE_RESOURCE_OK);
    CHECK(stats->held_bytes == physical && stats->allocated_bytes == total && stats->peak_bytes == peak);
    if (status == XR_FMT_OK) {
        if (output.length != sizeof(expected)-1 || memcmp(output.text, expected, sizeof(expected))) {
            fprintf(stderr, "actual[%zu]=%s\n", output.length, output.text); exit(1);
        }
    } else {
        CHECK(!output.text && !output.length);
        CHECK(xr_compile_format_ast(xr_compile_session_compile_state(session), ast, &config, &output) == status);
    }
cleanup:
    xr_program_destroy(ast);
    xr_compile_session_free(session);
    xr_compile_resources_release(resources);
    if (status == XR_FMT_OK) CHECK(!memcmp(output.text, expected, sizeof(expected)));
    xr_compile_format_output_free(&output);
    CHECK(!physical && !output.text && !output.length);
    return status;
}

static void output_and_foreign(void) {
    XrCompileResources *a=NULL,*b=NULL;
    XrCompilerSession *sa=NULL,*sb=NULL;
    AstNode *ast=NULL;
    CHECK(xr_compile_resources_new(&limits,&a)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_resources_new(&limits,&b)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_session_new(a,&sa)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_session_new(b,&sb)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_parse_with_trivia(sa,"const x = 1\n","a.xr",NULL,&ast)==XR_PARSE_OK);
    XrFmtOutput output={.text=(char *)(uintptr_t)1,.length=99}, empty={0};
    CHECK(xr_compile_format_ast(xr_compile_session_compile_state(sa),ast,NULL,&output)==XR_FMT_BAD_ARGUMENT);
    CHECK(output.text==(char *)(uintptr_t)1 && output.length==99);
    uint64_t before=b->stats.allocated_bytes;
    CHECK(xr_compile_format_ast(xr_compile_session_compile_state(sb),ast,NULL,&empty)==XR_FMT_BAD_ARGUMENT);
    CHECK(!empty.text && !empty.length && b->stats.allocated_bytes==before);
    xr_program_destroy(ast); xr_compile_session_free(sa); xr_compile_session_free(sb);
    xr_compile_resources_release(a); xr_compile_resources_release(b); CHECK(!physical);
}

static void growth_and_types(void) {
    XrCompileResources *resources=NULL;
    XrCompilerSession *session=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_session_new(resources,&session)==XR_COMPILE_RESOURCE_OK);
    char text[8500]; size_t length=0;
    memcpy(text,"const text = \"",14); length=14;
    memset(text+length,'z',6000); length+=6000;
    length+=(size_t)snprintf(text+length,sizeof(text)-length,"\"\nstruct T { ");
    for(unsigned i=0;i<70;++i) length+=(size_t)snprintf(text+length,sizeof(text)-length,"field%u: i64%s",i,i==69?" }\n":"; ");
    AstNode *ast=NULL;
    CHECK(xr_compile_parse_with_trivia(session,text,"growth.xr",NULL,&ast)==XR_PARSE_OK);
    XrFmtOutput out={0};
    CHECK(xr_compile_format_ast(xr_compile_session_compile_state(session),ast,NULL,&out)==XR_FMT_OK);
    CHECK(out.length>6500 && strstr(out.text,"field69: i64"));
    AstNode *again=NULL;
    CHECK(xr_compile_parse_with_trivia(session,out.text,"again.xr",NULL,&again)==XR_PARSE_OK);
    CHECK(again->as.program.statements[0]->as.var_decl.initializer->as.literal.string_length==6000);
    xr_program_destroy(ast); xr_program_destroy(again); xr_compile_session_free(session);
    xr_compile_resources_release(resources); CHECK(out.text[14]=='z');
    xr_compile_format_output_free(&out); CHECK(!physical);
}


static size_t growth_fixture(const char *input,size_t fail_index,bool expect_success) {
    reset(); XrCompileResources *resources=NULL; XrCompilerSession *session=NULL; AstNode *ast=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_session_new(resources,&session)==XR_COMPILE_RESOURCE_OK);
    /* This separately owned source dies before the AST/trivia are consumed. */
    char *copy=NULL; CHECK(xr_compile_state_strdup(xr_compile_session_compile_state(session),input,&copy)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_parse_with_trivia(session,copy,"grown.xr",NULL,&ast)==XR_PARSE_OK);
    xr_compile_resources_free(copy);
    size_t start=attempts; if(fail_index!=SIZE_MAX)failure=start+fail_index;
    XrFmtOutput out={0}; XrFmtStatus status=xr_compile_format_ast(xr_compile_session_compile_state(session),ast,&xfmt_default_config,&out);
    size_t used=attempts-start;
    CHECK(status==(expect_success?XR_FMT_OK:XR_FMT_OUT_OF_MEMORY));
    if(!expect_success)CHECK(!out.text && !out.length && used==fail_index+1);
    xr_program_destroy(ast); xr_compile_session_free(session); xr_compile_resources_release(resources);
    if(expect_success)CHECK(out.length && out.text[out.length]==0);
    xr_compile_format_output_free(&out); CHECK(!physical); return used;
}
static void scratch_faults_and_depth(void) {
    char text[10000]; size_t used=0;
    memcpy(text,"// trivia\nconst s=\"",19); used=19;
    memset(text+used,'x',6000); used+=6000;
    used+=(size_t)snprintf(text+used,sizeof(text)-used,"\"\nstruct T{");
    for(unsigned i=0;i<70;++i)used+=(size_t)snprintf(text+used,sizeof(text)-used,"field%u:i64%s",i,i==69?"}\n":";");
    static const char select[]="fn main(){select{v from ch1=>{print(v)}\n100 to ch2=>{print(1)}\nafter 10=>{print(2)}\n_=>{print(3)}\n}}\n";
    const char *fixtures[]={text,select};
    for(unsigned f=0;f<2;++f) {
        size_t count=growth_fixture(fixtures[f],SIZE_MAX,true);
        for(size_t i=0;i<count;++i)growth_fixture(fixtures[f],i,false);
        printf("growth/select fixture=%u formatter malloc points=%zu\n",f,count);
    }
    /* Unary nesting reaches the parser's exact recursive expression ceiling. */
    for(unsigned extra=0;extra<2;++extra) {
        reset(); XrCompileResources *resources=NULL; XrCompilerSession *session=NULL; AstNode *ast=NULL;
        CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
        CHECK(xr_compile_session_new(resources,&session)==XR_COMPILE_RESOURCE_OK);
        size_t depth=XR_PARSER_MAX_DEPTH-1u+extra;
        memcpy(text,"const value=",12); memset(text+12,'!',depth); memcpy(text+12+depth,"true\n",6);
        XrParseStatus status=xr_compile_parse_with_trivia(session,text,"depth.xr",NULL,&ast);
        CHECK(status==(extra?XR_PARSE_SYNTAX:XR_PARSE_OK));
        XrFmtOutput out={0};
        if (!extra) {
            static const char prefix[] = "const value = ";
            static const char suffix[] = "true\n";
            const size_t expression = sizeof(prefix) - 1;
            CHECK(xr_compile_format_ast(xr_compile_session_compile_state(session), ast,
                &xfmt_default_config, &out) == XR_FMT_OK);
            CHECK(out.length == expression + depth + sizeof(suffix) - 1);
            CHECK(!memcmp(out.text, prefix, expression));
            for (size_t i = 0; i < depth; ++i)
                CHECK(out.text[expression + i] == '!');
            CHECK(!memcmp(out.text + expression + depth, suffix, sizeof(suffix)));
        }
        xr_program_destroy(ast); xr_compile_session_free(session); xr_compile_resources_release(resources);
        xr_compile_format_output_free(&out); CHECK(!physical);
    }
    puts("maximum legal unary parser depth and next rejected; producer/source death PASS");
}


static void scalar_output(void) {
    reset();XrCompileResources *resources=NULL;XrCompileState *state=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_state_new(resources,&state)==XR_COMPILE_RESOURCE_OK);
    AstNode literal={.type=AST_LITERAL_TRUE},statement={.type=AST_EXPR_STMT};statement.as.expr_stmt=&literal;
    XrFmtOutput out={0};
    CHECK(xr_compile_format_ast(state,&statement,NULL,&out)==XR_FMT_OK);
    CHECK(out.length==5 && !memcmp(out.text,"true\n",6));
    xr_compile_state_release(state);xr_compile_resources_release(resources);
    xr_compile_format_output_free(&out);CHECK(!physical);
}
static void scratch_local_limit(void) {
    reset();XrCompileResources *resources=NULL;XrCompileState *state=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_state_new(resources,&state)==XR_COMPILE_RESOURCE_OK);
    uint64_t baseline=physical;
    char text[1025];memset(text,'x',sizeof(text));text[1023]=0;
    XrFmtContext ctx={0};ctx.state=state;ctx.config=&xfmt_default_config;
    xfmt_write_fmt(&ctx,"%s",text);
    CHECK(xfmt_healthy(&ctx) && ctx.length==1023 && !memcmp(ctx.output,text,1024));
    char *original=ctx.output;uint64_t held=physical;
    text[1023]='x';text[1024]=0;
    xfmt_write_fmt(&ctx,"%s",text);
    CHECK(ctx.local_status==XR_FMT_BUDGET && !xfmt_healthy(&ctx));
    CHECK(xr_compile_state_status(state)==XR_COMPILE_RESOURCE_OK);
    CHECK(ctx.output==original && ctx.length==1023 && !ctx.output[1023] && physical==held);
    xfmt_write_str(&ctx,"ignored");CHECK(ctx.length==1023 && physical==held);
    CHECK(!xfmt_alloc_array(&ctx,0,SIZE_MAX) && !xfmt_length(&ctx,"ignored"));
    CHECK(xr_compile_state_status(state)==XR_COMPILE_RESOURCE_OK && physical==held);
    xr_compile_state_free(ctx.output);CHECK(physical==baseline);
    xr_compile_state_release(state);xr_compile_resources_release(resources);CHECK(!physical);
    puts("scratch 1023 accepted/1024 local limit PASS");
}

/* What the checks say of `result` as the formatted text of `text`: the check of
 * the comments when `plain` is the text without them, else that of the code. */
static XrFmtStatus check_texts(const char *text, const char *plain, const char *result, int *line) {
    XrCompileResources *resources = NULL;
    XrCompileState *state = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_state_new(resources, &state) == XR_COMPILE_RESOURCE_OK);
    XrArena arena = {0};
    XrArenaBacking backing;
    CHECK(xr_compiler_arena_state_backing(state, &backing) == XR_ARENA_OK);
    CHECK(xr_arena_open(&arena, 1024, &backing) == XR_ARENA_OK);
    XrFmtContext ctx = {.state = state, .config = &xfmt_default_config};
    XfmtText written = {0};
    XfmtWeave w = {.ctx = &ctx, .source = &written};
    xfmt_read_text(&ctx, &arena, text, &written);
    xfmt_read_text(&ctx, &arena, plain ? plain : result, &w.plain);
    CHECK(xfmt_healthy(&ctx));
    if (plain) check_result(&w, &arena, result);
    else xfmt_pair_texts(&ctx, &written, &w.plain);
    CHECK(xr_compile_state_status(state) == XR_COMPILE_RESOURCE_OK);
    XrFmtStatus status = ctx.local_status;
    *line = ctx.refused_line;
    xfmt_free_text(&written);
    xfmt_free_text(&w.plain);
    xr_arena_destroy(&arena);
    xr_compile_state_release(state);
    xr_compile_resources_release(resources);
    CHECK(!physical);
    return status;
}

static void comment_guard(void) {
    static const char text[] = "a() // one\n/* two */ b()\n// three\n";
    static const char plain[] = "a()\nb()\n";
    static const struct { const char *result; int line; } cases[] = {
        {"a()  // one\n/* two */ b()\n// three\n", 0},
        {"a()  // one  \n/* two */\nb()\n\n  // three", 0},
        {"a()  // one\n/* two */ b()\n", 3},                     /* the last is missing */
        {"a()\n/* two */ b()\n// three\n", 1},                  /* the first is missing */
        {"a()  // one\nb()\n// three\n", 2},                    /* the middle is missing */
        {"a()  // one\n/* two */ /* two */ b()\n// three\n", 3}, /* one is repeated */
        {"a()  // one\n// three\nb()\n/* two */\n", 2},         /* out of order */
        {"a()  // One\n/* two */ b()\n// three\n", 1},          /* changed */
        {"a()  // one\n// two \nb()\n// three\n", 2},           /* another kind */
        {"a()  // one\n/* two */ b()\n// three\n// four\n", 1}, /* added */
        {"a()  // one\n/* two */\n// three\nb()\n", 0},         /* moved, still in order */
        {"a()  // one\n/* two */ b\n// three\n", 1},            /* code is missing */
        {"a()  // one /* two */ b()\n// three\n", 1},            /* code inside a comment */
        {"a()  // one\n/* two */ b()\n/* three\n", 3},           /* not closed */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int line = 0;
        XrFmtStatus status = check_texts(text, plain, cases[i].result, &line);
        if (status != (cases[i].line ? XR_FMT_COMMENTS_DIFFER : XR_FMT_OK) || line != cases[i].line) {
            fprintf(stderr, "comment guard case %zu: status=%d line=%d\n", i, (int) status, line);
            exit(1);
        }
    }
    puts("missing, repeated, changed, moved and added comments are refused PASS");
}

static void code_guard(void) {
    static const struct { const char *source, *result; int line; } cases[] = {
        /* layout and separators */
        {"f(a, b,)\n", "f(a,\n  b)\n", 0},
        {"a(); b()\n", "a()\nb()\n", 0},
        {"var a: Array<Array<i64>>= b\n", "var a: Array<Array<i64> > = b\n", 0},
        {"var a: i64?? = b\n", "var a: i64? ? = b\n", 0},
        /* a function written as an arrow */
        {"var f = fn(x) { return x }\n", "var f = x => x\n", 0},
        {"var f = fn(x: i64, y) { return x }\n", "var f = (x: i64, y) => x\n", 0},
        {"var f = fn() { g(); h() }\n", "var f = () => {\n    g()\n    h()\n}\n", 0},
        {"var f = (x) => x\n", "var f = x => x\n", 0},
        {"var f = x => { return { a: x } }\n", "var f = x => ({ a: x })\n", 0},
        {"f(fn(x) { return fn(y) { return x } }, z)\n", "f(x => y => x, z)\n", 0},
        /* the same block with another margin and number of quotes */
        {"var s = \"\"\"\"\n    a\n      b\n\n    \"\"\"\"\n", "var s = \"\"\"\na\n  b\n\n\"\"\"\n", 0},
        {"var s = \"\"\"\n  a ${b}\n    c\n  \"\"\"\n", "var s = \"\"\"\na ${b}\n  c\n\"\"\"\n", 0},
        /* another spelling */
        {"a(0xFF)\n", "a(255)\n", 1},
        {"a()\nb(\"\\x41\")\n", "a()\nb(\"A\")\n", 2},
        {"a()\nb('\\u{41}')\n", "a()\nb('A')\n", 2},
        {"type M = fn()\nvar m: M = f\n", "type M = fn()\nvar m: fn() = f\n", 2},
        {"var s = r\"a\"\n", "var s = \"a\"\n", 1},
        {"var s = \"a${0x1}\"\n", "var s = \"a${1}\"\n", 1},
        /* missing, added and moved code */
        {"a()\nb()\n", "a()\n", 2},
        {"a()\n", "a()\nb()\n", 1},
        {"a()\nb()\n", "b()\na()\n", 1},
        {"(a)\n", "a\n", 1},
        {"a + b\n", "a - b\n", 1},
        /* an arrow with other code, and an arrow where the source has none */
        {"var f = fn(x) { return x }\n", "var f = (x, y) => x\n", 1},
        {"var f = fn(x) { return x }\n", "var f = x => (x)\n", 1},
        {"var f = fn(x) -> T { return x }\n", "var f = x => x\n", 1},
        {"var f = x => {\n  g()\n  return x\n}\n", "var f = x => {\n  g()\n  x\n}\n", 3},
        {"var f = x => { return x }\n", "var f = x => { x }\n", 1},
        {"var f = x => x\n", "var f = fn(x) { return x }\n", 1},
        /* a block with other lines */
        {"var s = \"\"\"\n  a\n    b\n  \"\"\"\n", "var s = \"\"\"\na\nb\n\"\"\"\n", 1},
        {"var s = \"\"\"\n  a\n  b\n  \"\"\"\n", "var s = \"\"\"\na\nc\n\"\"\"\n", 1},
        {"var s = \"\"\"\n  a\n  \"\"\"\n", "var s = \"\"\"\na\n\n\"\"\"\n", 1},
        {"var s = r\"\"\"\n  a\n  \"\"\"\n", "var s = b\"\"\"\na\n\"\"\"\n", 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int line = 0;
        XrFmtStatus status = check_texts(cases[i].source, NULL, cases[i].result, &line);
        if (status != (cases[i].line ? XR_FMT_CODE_DIFFERS : XR_FMT_OK) || line != cases[i].line) {
            fprintf(stderr, "code guard case %zu: status=%d line=%d\n", i, (int) status, line);
            exit(1);
        }
    }
    puts("respelled, missing, added and moved code is refused PASS");
}

/* A syntax that the formatter does not know is written as a comment, so the
 * code of the source is missing in the result. Nothing is returned. */
static void refused_output(void) {
    reset();
    XrCompileResources *resources = NULL;
    XrCompilerSession *session = NULL;
    AstNode *ast = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_session_new(resources, &session) == XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_parse_with_trivia(session, "print(1)\nprint(2) // kept\n", "refused.xr", NULL, &ast) == XR_PARSE_OK);
    AstNode *statement = ast->as.program.statements[1];
    AstNodeType known = statement->type;
    XrFmtOutput out = {0};
    statement->type = (AstNodeType) 9999;
    CHECK(xr_compile_format_ast(xr_compile_session_compile_state(session), ast, NULL, &out) == XR_FMT_CODE_DIFFERS);
    CHECK(!out.text && !out.length && out.refused_line == 2);
    statement->type = known;
    out = (XrFmtOutput) {0};
    /* The refusal belongs to that result; the owner still formats. */
    CHECK(xr_compile_format_ast(xr_compile_session_compile_state(session), ast, NULL, &out) == XR_FMT_OK);
    CHECK(!strcmp(out.text, "print(1)\nprint(2)  // kept\n"));
    xr_compile_format_output_free(&out);
    /* Without its text a program cannot show that its comments are kept. */
    const char *kept = ast->as.program.source;
    ast->as.program.source = NULL;
    CHECK(xr_compile_format_ast(xr_compile_session_compile_state(session), ast, NULL, &out) == XR_FMT_BAD_ARGUMENT);
    CHECK(!out.text);
    ast->as.program.source = kept;
    xr_program_destroy(ast);
    xr_compile_session_free(session);
    xr_compile_resources_release(resources);
    CHECK(!physical);
    puts("a refused result returns no text PASS");
}

int main(void) {
    scalar_output();scratch_local_limit();
    reset();comment_guard();code_guard();refused_output();
    scratch_faults_and_depth();
    reset();output_and_foreign();reset();growth_and_types();
    XrCompileResourceStats baseline={0};reset();CHECK(pipeline(&limits,&baseline,SIZE_MAX)==XR_FMT_OK);
    size_t count=attempts;
    for(size_t i=0;i<count;++i) {
        reset();failure=i;XrCompileResourceStats ignored={0};
        CHECK(pipeline(&limits,&ignored,SIZE_MAX)==XR_FMT_OUT_OF_MEMORY);CHECK(!physical);
    }
    for(int delta=-1;delta<=1;++delta) {
        uint64_t boundary=delta<0?baseline.peak_bytes-1:baseline.peak_bytes+(unsigned)delta;
        XrCompileResourceLimits bound={XR_COMPILE_MEMORY_FINITE,boundary,true};
        reset();XrCompileResourceStats observed={0};
        CHECK(pipeline(&bound,&observed,SIZE_MAX)==(delta<0?XR_FMT_MEMORY_LIMIT:XR_FMT_OK));
    }
    printf("PASS allocations=%zu held peak=%llu minus1/exact/plus1 physical=0\n",count,(unsigned long long)baseline.peak_bytes);
    return 0;
}
