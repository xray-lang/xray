/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_tree_facts.c - What the program tree says about the names of a program,
 * and the rows that checking keeps to compare itself with it
 *
 * KEY CONCEPT:
 *   Each question states the places it wants, in any order, and nothing may be
 *   found besides. The answer outlives the text and the session, and a refused
 *   allocation anywhere leaves no answer and no memory behind.
 */
#include "../fault_points.h"
#include "base/xmalloc.h"
#include "toolchain/xcompiler_session.h"
#include "types/xcompile_memory.h"
#include "types/xty_pool.h"
#include "xir/xxir_internal.h"
#include "xir/xxir_source_corpus.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#include "xir_source_compile_owner.h"

typedef void (*Answer)(const XrXirTreeFactsView *view, const XrXirSourceSyntaxView *syntax);

/* Asks the tree for FACTS, or checks the program and observes it into RESULT. */
static XrXirStatus ask(const char *text, XrCompileResourceLimits limits, XrXirTreeFacts **facts,
    XrXirSourceResult *result, uint64_t *peak) {
    XrXirCompileContext context = {.limits = xr_xir_compile_default_limits()};
    if (xr_compile_resources_new(&limits, &context.resources) != XR_COMPILE_RESOURCE_OK) return XR_XIR_OUT_OF_MEMORY;
    char *written = malloc(strlen(text) + 1);
    CHECK(written);
    strcpy(written, text);
    XrCompilerSession *session = NULL;
    XrXirStatus status = xir_compile_resource_status(xr_compile_session_new(context.resources, &session));
    if (status == XR_XIR_OK) {
        const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY, "tree-facts", NULL};
        const XrXirSourceRequest entry = {session, NULL, &authority, &context, XR_TREE_FACTS_STDLIB, NULL,
            XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
        const XrXirSourceText source = {NULL, written, strlen(written)};
        const XrXirSourceCorpusRequest request = {.entry = &entry, .text = &source, .observe = facts == NULL};
        XrXirSourceDiagnostic diagnostic = {0};
        status = facts ? xr_xir_compile_source_query_corpus(&request, facts, &diagnostic) :
            xr_xir_compile_source_check_corpus(&request, result, &diagnostic, NULL);
    }
    xr_compile_session_free(session);
    memset(written, '?', strlen(text));
    free(written);
    XrCompileResourceStats stats = {0};
    CHECK(xr_compile_resources_stats(context.resources, &stats) == XR_COMPILE_RESOURCE_OK);
    *peak = stats.peak_bytes;
    xr_compile_resources_release(context.resources);
    return status;
}

static void question(const char *name, const char *text, Answer answer) {
    size_t sites = 0;
    uint64_t peak = 0, unused = 0;
    for (size_t probe = 0; probe <= sites; probe = fault_point_next(probe, sites + 1)) {
        source_fixture_compile_attempts = 0;
        source_fixture_compile_fail_at = probe ? probe - 1 : SIZE_MAX;
        source_fixture_compile_injected = false;
        XrXirTreeFacts *facts = NULL;
        const XrXirStatus status = ask(text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY, 0, true}, &facts,
            NULL, probe ? &unused : &peak);
        if (probe) {
            CHECK(status == XR_XIR_OUT_OF_MEMORY && source_fixture_compile_injected && !facts);
        } else {
            CHECK(status == XR_XIR_OK && facts);
            sites = source_fixture_compile_attempts;
            answer(xr_xir_tree_facts_view(facts), xr_xir_tree_facts_syntax(facts));
        }
        xr_xir_tree_facts_free(facts);
        CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    }
    source_fixture_compile_fail_at = SIZE_MAX;
    for (uint64_t budget = peak - 1; budget <= peak; ++budget) {
        XrXirTreeFacts *facts = NULL;
        const XrXirStatus status = ask(text, (XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE, budget, true},
            &facts, NULL, &unused);
        CHECK(status == (budget == peak ? XR_XIR_OK : XR_XIR_MEMORY_LIMIT) && !facts == (budget != peak));
        xr_xir_tree_facts_free(facts);
        CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    }
    printf("%s: %zu allocations, each refused one leaves nothing\n", name, sites);
}

typedef struct Use {
    const char *name, *owner; /* a declaration, and the one it is in; NULL in a file */
    int line, column;
    XrXirSourceAccess access;
} Use;

/* The uses of the names that USES mentions are these, and no others. */
static void expect_uses(const XrXirTreeFactsView *view, const Use *uses, size_t count) {
    bool met[16] = {false};
    CHECK(view && count <= sizeof(met) / sizeof(*met));
    for (uint32_t r = 0; r < view->reference_count; ++r) {
        const XrXirSourceReference *use = &view->references[r];
        CHECK(use->declaration && use->declaration <= view->declaration_count && use->target <= view->declaration_count);
        const XrXirTreeFactsDeclaration *declaration = &view->declarations[use->declaration - 1];
        /* A library module has uses of its own. */
        if (use->range.line <= 0 || view->modules[use->range.module].path || !declaration->name) continue;
        const char *owner = declaration->parent ? view->declarations[declaration->parent - 1].name : NULL;
        bool wanted = false, found = false;
        for (size_t u = 0; u < count; ++u) {
            if (strcmp(uses[u].name, declaration->name)) continue;
            wanted = true;
            if (met[u] || uses[u].line != use->range.line || uses[u].column != use->range.column ||
                uses[u].access != use->access) continue;
            CHECK(use->range.end_line == use->range.line &&
                use->range.end_column == use->range.column + (int)strlen(uses[u].name));
            CHECK(!uses[u].owner ? !owner : owner && !strcmp(uses[u].owner, owner));
            met[u] = found = true;
            break;
        }
        if (wanted && !found)
            fprintf(stderr, "unexpected use of %s at %d:%d, access %d\n", declaration->name, use->range.line,
                use->range.column, (int)use->access);
        CHECK(!wanted || found);
    }
    for (size_t u = 0; u < count; ++u) {
        if (!met[u]) fprintf(stderr, "no use of %s at %d:%d\n", uses[u].name, uses[u].line, uses[u].column);
        CHECK(met[u]);
    }
}
static const XrXirTreeFactsDeclaration *declared(const XrXirTreeFactsView *view, const char *name, int line) {
    const XrXirTreeFactsDeclaration *found = NULL;
    for (uint32_t d = 0; d < view->declaration_count; ++d) {
        const XrXirTreeFactsDeclaration *row = &view->declarations[d];
        CHECK(row->id == d + 1);
        if (!row->name || strcmp(row->name, name) || row->range.line != line ||
            view->modules[row->range.module].path) continue;
        CHECK(!found);
        found = row;
    }
    CHECK(found);
    return found;
}
#define USES(view, ...) do { \
    static const Use wanted[] = {__VA_ARGS__}; \
    expect_uses(view, wanted, sizeof(wanted) / sizeof(*wanted)); \
} while (0)

static const char signature_text[] = "export fn unsaved(value:i64)->i64 { return value }\n";
static void signature_answer(const XrXirTreeFactsView *view, const XrXirSourceSyntaxView *syntax) {
    const XrXirTreeFactsDeclaration *function = declared(view, "unsaved", 1), *parameter = declared(view, "value", 1);
    CHECK(function->kind == XR_XIR_SOURCE_FUNCTION && function->exported && !function->parent);
    CHECK(function->type.known && function->type.type == XR_XIR_I64 && function->parameter_count == 1);
    CHECK(function->parameters[0].known && function->parameters[0].type == XR_XIR_I64);
    CHECK(parameter->parent == function->id && parameter->kind == XR_XIR_SOURCE_PARAMETER);
    CHECK(parameter->type.known && parameter->type.type == XR_XIR_I64);
    CHECK(parameter->range.column == 19 && parameter->range.end_column == 24);
    CHECK(syntax->declarations[function->id - 1].role == XR_XIR_SOURCE_SYNTAX_NAME);
    USES(view, {"value", "unsaved", 1, 44, XR_XIR_SOURCE_READ});
}

static const char constraint_text[] =
    "interface Echo { echo(v:i64)->i64 }\n"
    "fn invoke<T:Echo>(value:T)->i64{return value.echo(1)}\n"
    "fn ping(v:i64)->i64{return v}\n"
    "fn probe(n:i64)->i64{return ping(n)+ping(n)}\n"
    "print(probe(3))\n";
static void constraint_answer(const XrXirTreeFactsView *view, const XrXirSourceSyntaxView *syntax) {
    (void)syntax;
    USES(view, {"Echo", NULL, 2, 13, XR_XIR_SOURCE_TYPE_USE}, {"echo", "Echo", 2, 46, XR_XIR_SOURCE_CALL},
        {"ping", NULL, 4, 29, XR_XIR_SOURCE_CALL}, {"ping", NULL, 4, 37, XR_XIR_SOURCE_CALL},
        {"n", "probe", 4, 34, XR_XIR_SOURCE_READ}, {"n", "probe", 4, 42, XR_XIR_SOURCE_READ});
}

/* A protected member has one declaration, whichever class uses it, so an
 * editor that follows or renames it finds the uses in every derived class. */
static const char inherited_text[] =
    "class Base {\n"
    "    private kept: i64 = 1\n"
    "    protected tag: i64 = 2\n"
    "    init() {}\n"
    "    protected step() -> i64 { return this.tag + this.kept }\n"
    "}\n"
    "class Middle extends Base {\n"
    "    private own: i64 = 3\n"
    "    init() { super() }\n"
    "}\n"
    "class Leaf extends Middle {\n"
    "    init() { super() }\n"
    "    use() -> i64 {\n"
    "        this.tag += 1\n"
    "        return this.tag + this.step()\n"
    "    }\n"
    "}\n"
    "print(Leaf().use())\n";
static void inherited_answer(const XrXirTreeFactsView *view, const XrXirSourceSyntaxView *syntax) {
    CHECK(declared(view, "kept", 2) && declared(view, "tag", 3));
    CHECK(syntax->declarations[declared(view, "step", 5)->id - 1].role == XR_XIR_SOURCE_SYNTAX_METHOD);
    USES(view, {"tag", "Base", 5, 43, XR_XIR_SOURCE_READ}, {"kept", "Base", 5, 54, XR_XIR_SOURCE_READ},
        {"tag", "Base", 14, 14, XR_XIR_SOURCE_READ_WRITE}, {"tag", "Base", 15, 21, XR_XIR_SOURCE_READ},
        {"step", "Base", 15, 32, XR_XIR_SOURCE_CALL});
}

static const char scope_text[] =
    "fn choose(n:i64,flag:bool)->i64 {\n"
    " var value=n\n if(flag) {\n  var value=n+1\n  var inside=value\n  return inside\n }\n"
    " var after=value\n return after\n}\n";
static void scope_answer(const XrXirTreeFactsView *view, const XrXirSourceSyntaxView *syntax) {
    (void)syntax;
    const uint32_t outer = declared(view, "value", 2)->id, inner = declared(view, "value", 4)->id;
    USES(view, {"value", "choose", 5, 14, XR_XIR_SOURCE_READ}, {"value", "choose", 8, 12, XR_XIR_SOURCE_READ});
    for (uint32_t r = 0; r < view->reference_count; ++r) {
        const XrXirSourceReference *use = &view->references[r];
        if (use->declaration == outer) CHECK(use->range.line == 8);
        if (use->declaration == inner) CHECK(use->range.line == 5);
    }
}

/* Members of built-in types with one name or one number are still told apart. */
static const char built_in_text[] =
    "export fn first(m:Map<i64,i64>,s:Set<i64>,x:i64)->bool{\n"
    "return m.containsKey(x)&&s.contains(x)&&m.containsKey(x)}\n"
    "export fn write(m:ref Map<i64,i64>,s:ref Set<i64>){\n"
    "m.set(2,3)\ns.add(2)}\n"
    "export fn room()->Array<u8>{return Array.withCapacity(3)}\n"
    "print(string.fromRune(value: 'A'))\n";
static void built_in_answer(const XrXirTreeFactsView *view, const XrXirSourceSyntaxView *syntax) {
    (void)syntax;
    USES(view, {"containsKey", "Map", 2, 10, XR_XIR_SOURCE_CALL}, {"containsKey", "Map", 2, 43, XR_XIR_SOURCE_CALL},
        {"contains", "Set", 2, 28, XR_XIR_SOURCE_CALL}, {"set", "Map", 4, 3, XR_XIR_SOURCE_CALL},
        {"add", "Set", 5, 3, XR_XIR_SOURCE_CALL}, {"withCapacity", "Array", 6, 42, XR_XIR_SOURCE_CALL},
        {"fromRune", "string", 7, 14, XR_XIR_SOURCE_CALL});
}

/* A call through a name, with its arguments in another order, one that fills
 * several parameters, and a method, which takes the object first. */
static const char observed_text[] =
    "fn mix(left:i64,right:i64,tail:i64=7)->i64{return left+right+tail}\n"
    "struct Box { n:i64\nadd(other:i64)->i64{return this.n+other} }\n"
    "fn run(call:fn(i64)->i64)->i64{return call(1)+mix(right:2,left:3)+mix(...(4,5))}\n"
    "print(Box{n:6}.add(8)+run(fn(n:i64)->i64{return n}))\n";
static void observed_answer(const XrXirSourceResult *result) {
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(result->snapshot);
    const XrXirSourceObserved *known = xr_xir_compile_source_snapshot_observed(result->snapshot);
    CHECK(view && known && known->value_count);
    unsigned met = 0;
    for (uint32_t c = 0; c < known->call_count; ++c) {
        const XrXirObservedCall *call = &known->calls[c];
        if (view->modules[call->at.module].path) continue;
        const char *name = call->target ? view->declarations[call->target - 1].name : "";
        if (call->at.line == 4 && call->at.column == 39) {
            CHECK(!call->target && call->argument_count == 1 && call->formals[0] == 0 && !call->receiver_count);
            met |= 1;
        } else if (!strcmp(name, "mix") && call->argument_count == 2) {
            CHECK(call->at.line == 4 && call->formals[0] == 1 && call->formals[1] == 0);
            met |= 2;
        } else if (!strcmp(name, "mix")) {
            CHECK(call->at.line == 4 && call->argument_count == 1 && call->formals[0] == UINT32_MAX);
            met |= 4;
        } else if (!strcmp(name, "add")) {
            CHECK(call->at.line == 5 && call->argument_count == 1 && call->receiver_count == 1 && call->formals[0] == 1);
            met |= 8;
        }
    }
    CHECK(met == 15);
    unsigned fields = 0;
    for (uint32_t n = 0; n < known->name_count; ++n) {
        const XrXirSourceDeclaration *target = &view->declarations[known->names[n].target - 1];
        fields += target->kind == XR_XIR_SOURCE_MEMBER && !strcmp(target->name, "n");
    }
    CHECK(fields == 2);
}
static void observed_rows(void) {
    const XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    size_t sites = 0;
    uint64_t unused = 0;
    for (size_t probe = 0; probe <= sites; probe = fault_point_next(probe, sites + 1)) {
        source_fixture_compile_attempts = 0;
        source_fixture_compile_fail_at = probe ? probe - 1 : SIZE_MAX;
        source_fixture_compile_injected = false;
        XrXirSourceResult result = {0};
        const XrXirStatus status = ask(observed_text, limits, NULL, &result, &unused);
        if (probe) {
            CHECK(status == XR_XIR_OUT_OF_MEMORY && source_fixture_compile_injected);
            CHECK(!result.checked && !result.snapshot);
        } else {
            CHECK(status == XR_XIR_OK);
            sites = source_fixture_compile_attempts;
            observed_answer(&result);
        }
        xr_xir_compile_source_result_free(&result);
        CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    }
    source_fixture_compile_fail_at = SIZE_MAX;
    printf("observed rows: %zu allocations, each refused one leaves nothing\n", sites);
}

int main(void) {
    question("signature", signature_text, signature_answer);
    question("constraint", constraint_text, constraint_answer);
    question("inherited members", inherited_text, inherited_answer);
    question("scopes", scope_text, scope_answer);
    question("built-in members", built_in_text, built_in_answer);
    observed_rows();
    return 0;
}
