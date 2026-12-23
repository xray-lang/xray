/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_consumed.c - Consumed formals: adoption, consuming calls and elision
 */
#include "lir/xlir_array.h"
#include "lir/xlir_builder.h"
#include "lir/xlir_callable.h"
#include "lir/xlir_owner_elide.h"
#include "lir/xlir_print.h"
#include "lir/xlir_rebuild.h"
#include "lir/xlir_types.h"
#include "lir/xlir_verify.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XR_LIR_OK)

typedef enum ConsumedMode {
    CONSUMED_VALID,
    CONSUMED_LIVE_SOURCE,       /* the caller reads its owner after the call */
    CONSUMED_BORROWED_ACTUAL,   /* the caller passes its own borrowed formal */
    CONSUMED_REUSED,            /* the caller uses the transferred copy again */
    CONSUMED_ALIAS,             /* the same owner also fills a borrowed formal */
    CONSUMED_NO_ADOPT,          /* the callee reads its consumed formal directly */
    CONSUMED_ADOPT_TWICE,       /* the callee adopts its formal twice */
    CONSUMED_ADOPT_BORROWED,    /* the callee adopts a formal it only borrows */
    CONSUMED_ADOPT_LATE,        /* another operation runs before the adopt */
    CONSUMED_MODE_COUNT
} ConsumedMode;

typedef struct Build { XrLirModule *m; XrLirStatus emit; } Build;

static XrLirValue value(Build *b, XrLirBlock block, XrLirInstruction i) {
    XrLirValue result = {0};
    if (b->emit == XR_LIR_OK) b->emit = xr_lir_emit_value(b->m, block, &i, &result);
    return result;
}
static void effect(Build *b, XrLirBlock block, XrLirInstruction i) {
    if (b->emit == XR_LIR_OK) b->emit = xr_lir_emit_effect(b->m, block, &i);
}
static void ret(Build *b, XrLirBlock block, XrLirValue *result) {
    if (b->emit == XR_LIR_OK)
        b->emit = xr_lir_set_terminator(b->m, block, &(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,
            .operands=result,.operand_count=result ? 1u : 0u});
}
static XrLirValue drop(Build *b, XrLirBlock block, XrLirValue owner) {
    effect(b, block, (XrLirInstruction){.op=XR_LIR_ARRAY_DROP,.type=XR_LIR_UNIT,.operands=&owner,.operand_count=1});
    return owner;
}
static XrLirBlock body(Build *b, XrLirFunction f) {
    XrLirBlock entry = {0};
    OK(xr_lir_define_function(b->m, f));
    OK(xr_lir_add_block(b->m, f, NULL, 0, &entry));
    OK(xr_lir_set_entry(b->m, f, entry));
    return entry;
}
static XrLirValue formal(Build *b, XrLirFunction f, uint32_t p, bool array) {
    XrLirValue v = {0};
    OK(xr_lir_function_parameter(b->m, f, p, &v));
    if (array) OK(xr_lir_set_array_shape(b->m, v, &(XrLirArrayShape){XR_LIR_I64}));
    return v;
}

/* take(a consumed, b) returns len(a) + len(b); run(x) passes a fresh owner to
 * take and, by mode, reuses or aliases it. */
static XrLirStatus consumed_build(ConsumedMode mode, XrLirModule **output, char reason[192]) {
    Build b = {0};
    OK(xr_lir_array_module_create(NULL, &b.m));
    uint32_t create = 0, length = 0;
    OK(xr_lir_array_operation(b.m, XR_LIR_I64, XR_LIR_ARRAY_OP_NEW, &create));
    OK(xr_lir_array_operation(b.m, XR_LIR_I64, XR_LIR_ARRAY_OP_LEN, &length));
    const XrLirType pair[] = {XR_LIR_ARRAY, XR_LIR_ARRAY};
    const uint32_t first[] = {0};
    XrLirFunction take = {0}, run = {0};
    OK(xr_lir_declare_function(b.m, &(XrLirFunctionSpec){.name="take",.name_length=4,.parameters=pair,
        .parameter_count=2,.result=XR_LIR_I64,.consumed_parameters=first,.consumed_parameter_count=1}, &take));
    OK(xr_lir_declare_function(b.m, &(XrLirFunctionSpec){.name="run",.name_length=3,.parameters=pair,
        .parameter_count=1,.result=XR_LIR_I64}, &run));

    XrLirBlock entry = body(&b, take);
    XrLirValue a = formal(&b, take, 0, true), other = formal(&b, take, 1, true);
    XrLirValue owner = a;
    if (mode == CONSUMED_ADOPT_LATE)
        (void)value(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_I64,.intrinsic=length,
            .operands=&other,.operand_count=1});
    if (mode != CONSUMED_NO_ADOPT)
        owner = value(&b, entry, (XrLirInstruction){.op=XR_LIR_PARAMETER_ADOPT,.type=XR_LIR_ARRAY,
            .operands=mode == CONSUMED_ADOPT_BORROWED ? &other : &a,.operand_count=1});
    if (mode == CONSUMED_ADOPT_TWICE)
        drop(&b, entry, value(&b, entry, (XrLirInstruction){.op=XR_LIR_PARAMETER_ADOPT,.type=XR_LIR_ARRAY,
            .operands=&a,.operand_count=1}));
    XrLirValue lengths[2] = {
        value(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_I64,.intrinsic=length,
            .operands=&owner,.operand_count=1}),
        value(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_I64,.intrinsic=length,
            .operands=&other,.operand_count=1})};
    if (mode != CONSUMED_NO_ADOPT) drop(&b, entry, owner);
    XrLirValue total = value(&b, entry, (XrLirInstruction){.op=XR_LIR_ADD,.type=XR_LIR_I64,
        .operands=lengths,.operand_count=2});
    ret(&b, entry, &total);
    if (b.emit != XR_LIR_OK) {
        snprintf(reason, 192, "construction refused");
        xr_lir_module_destroy(b.m);
        return b.emit;
    }

    entry = body(&b, run);
    XrLirValue incoming = formal(&b, run, 0, true);
    XrLirValue array = value(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_ARRAY,
        .intrinsic=create});
    XrLirValue copy = mode == CONSUMED_BORROWED_ACTUAL ? incoming : value(&b, entry,
        (XrLirInstruction){.op=XR_LIR_ARRAY_RETAIN,.type=XR_LIR_ARRAY,.operands=&array,.operand_count=1});
    XrLirValue arguments[] = {copy, mode == CONSUMED_ALIAS ? copy : mode == CONSUMED_BORROWED_ACTUAL ? array : incoming};
    XrLirValue result = value(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_I64,.callee=take,
        .operands=arguments,.operand_count=2});
    if (mode == CONSUMED_REUSED) drop(&b, entry, copy);
    if (mode == CONSUMED_LIVE_SOURCE) {
        XrLirValue later = value(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_I64,
            .intrinsic=length,.operands=&array,.operand_count=1});
        XrLirValue sum[] = {result, later};
        result = value(&b, entry, (XrLirInstruction){.op=XR_LIR_ADD,.type=XR_LIR_I64,.operands=sum,.operand_count=2});
    }
    drop(&b, entry, array);
    ret(&b, entry, &result);

    XrLirDiagnostic diagnostic = {0};
    XrLirStatus status = b.emit == XR_LIR_OK ? xr_lir_module_finish(b.m, &diagnostic) : b.emit;
    snprintf(reason, 192, "%s", b.emit == XR_LIR_OK ? diagnostic.message : "construction refused");
    if (status == XR_LIR_OK) *output = b.m;
    else xr_lir_module_destroy(b.m);
    return status;
}

static XrLirStatus finish(Build *b, char reason[192]) {
    XrLirDiagnostic diagnostic = {0};
    OK(b->emit);
    XrLirStatus status = xr_lir_module_finish(b->m, &diagnostic);
    snprintf(reason, 192, "%s", diagnostic.message);
    xr_lir_module_destroy(b->m);
    return status;
}

/* One Cell goes through STEPS: new, take, read, write and drop, by initial. */
static XrLirStatus cell_steps(const char *steps, char reason[192]) {
    Build b = {0};
    OK(xr_lir_array_module_create(NULL, &b.m));
    uint32_t create = 0;
    OK(xr_lir_array_operation(b.m, XR_LIR_I64, XR_LIR_ARRAY_OP_NEW, &create));
    XrLirFunction run = {0};
    OK(xr_lir_declare_function(b.m, &(XrLirFunctionSpec){.name="run",.name_length=3,.result=XR_LIR_UNIT}, &run));
    XrLirBlock entry = body(&b, run);
    XrLirValue operands[2] = {{0}};
    for (; *steps; ++steps) {
        if (*steps == 'n' || *steps == 'w') {
            XrLirValue array = value(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_ARRAY,
                .intrinsic=create});
            operands[1] = array;
            if (*steps == 'w')
                effect(&b, entry, (XrLirInstruction){.op=XR_LIR_CELL_WRITE,.type=XR_LIR_UNIT,
                    .operands=operands,.operand_count=2});
            else operands[0] = value(&b, entry, (XrLirInstruction){.op=XR_LIR_CELL_NEW,.type=XR_LIR_ARRAY_CELL,
                .operands=&array,.operand_count=1});
            drop(&b, entry, array);
        } else if (*steps == 'd') {
            effect(&b, entry, (XrLirInstruction){.op=XR_LIR_ARRAY_CELL_DROP,.type=XR_LIR_UNIT,
                .operands=operands,.operand_count=1});
        } else {
            drop(&b, entry, value(&b, entry, (XrLirInstruction){
                .op=*steps == 't' ? XR_LIR_CELL_TAKE : XR_LIR_CELL_READ,.type=XR_LIR_ARRAY,
                .operands=operands,.operand_count=1}));
        }
    }
    ret(&b, entry, NULL);
    return finish(&b, reason);
}

/* A throwing callee takes its argument on both edges, so neither may carry it. */
static XrLirStatus consuming_invoke(bool carried, char reason[192]) {
    Build b = {0};
    OK(xr_lir_array_module_create(NULL, &b.m));
    uint32_t create = 0;
    OK(xr_lir_array_operation(b.m, XR_LIR_I64, XR_LIR_ARRAY_OP_NEW, &create));
    XrLirType error = XR_LIR_TYPE_INVALID;
    OK(xr_lir_error_sum_type(b.m, &(XrLirRecordIdentity){.module="fixture",.module_length=7,.name="Failure",.name_length=7},
        NULL, 0, &(XrLirSumVariant){.name="Missing",.name_length=7}, 1, &error));
    const XrLirType array = XR_LIR_ARRAY, failure[] = {error, XR_LIR_ARRAY};
    const uint32_t carries = carried ? 1 : 0;
    const uint32_t first = 0;
    XrLirFunction take = {0}, run = {0};
    OK(xr_lir_declare_function(b.m, &(XrLirFunctionSpec){.name="take",.name_length=4,.parameters=&array,
        .parameter_count=1,.result=XR_LIR_UNIT,.error=error,.consumed_parameters=&first,
        .consumed_parameter_count=1}, &take));
    OK(xr_lir_declare_function(b.m, &(XrLirFunctionSpec){.name="run",.name_length=3,.result=XR_LIR_UNIT}, &run));
    XrLirBlock entry = body(&b, take);
    XrLirValue incoming = formal(&b, take, 0, true);
    drop(&b, entry, value(&b, entry, (XrLirInstruction){.op=XR_LIR_PARAMETER_ADOPT,.type=XR_LIR_ARRAY,
        .operands=&incoming,.operand_count=1}));
    ret(&b, entry, NULL);

    entry = body(&b, run);
    XrLirBlock normal = {0}, failed = {0};
    OK(xr_lir_add_block(b.m, run, &array, carries, &normal));
    OK(xr_lir_add_block(b.m, run, failure, 1 + carries, &failed));
    XrLirValue owner = value(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_ARRAY,
        .intrinsic=create});
    OK(xr_lir_set_terminator(b.m, entry, &(XrLirInstruction){.op=XR_LIR_INVOKE,.type=XR_LIR_UNIT,.callee=take,
        .operands=&owner,.operand_count=1,.edge_count=2,
        .edges={{normal, &owner, carries}, {failed, &owner, carries}}}));
    for (uint32_t e = 0; e < 2; ++e) {
        XrLirBlock landing = e ? failed : normal;
        if (carried) {
            XrLirValue late = {0};
            OK(xr_lir_block_parameter(b.m, landing, e, &late));
            OK(xr_lir_set_array_shape(b.m, late, &(XrLirArrayShape){XR_LIR_I64}));
            drop(&b, landing, late);
        }
        ret(&b, landing, NULL);
    }
    return finish(&b, reason);
}

/* The type of a function value says who releases the argument: the callee
 * behind `fn(move Array)`, the caller otherwise. A body that disagrees with
 * MOVES is no target. RELEASED drops the owner in the caller after the call. */
static XrLirStatus indirect_call(bool moves, bool adopts, bool released, char reason[192]) {
    Build b = {0};
    OK(xr_lir_array_module_create(NULL, &b.m));
    uint32_t create = 0;
    OK(xr_lir_array_operation(b.m, XR_LIR_I64, XR_LIR_ARRAY_OP_NEW, &create));
    XrLirCallableParameter parameter = {.type=XR_LIR_ARRAY,.array_element=XR_LIR_I64,
        .mode=moves ? XR_PARAM_MOVE : XR_PARAM_READ};
    XrLirType callable = XR_LIR_TYPE_INVALID;
    OK(xr_lir_callable_type(b.m, &(XrLirCallableType){.parameters=&parameter,.parameter_count=1,
        .result=XR_LIR_UNIT}, &callable));
    const XrLirType array = XR_LIR_ARRAY;
    const uint32_t first = 0;
    XrLirFunction take = {0}, run = {0};
    OK(xr_lir_declare_function(b.m, &(XrLirFunctionSpec){.name="take",.name_length=4,.parameters=&array,
        .parameter_count=1,.result=XR_LIR_UNIT,.consumed_parameters=adopts ? &first : NULL,
        .consumed_parameter_count=adopts ? 1u : 0u}, &take));
    OK(xr_lir_declare_function(b.m, &(XrLirFunctionSpec){.name="run",.name_length=3,.result=XR_LIR_UNIT}, &run));
    XrLirValue incoming = formal(&b, take, 0, true);
    b.emit = xr_lir_set_closure_target(b.m, take, (XrLirClosureTarget){.callable=callable});
    if (b.emit != XR_LIR_OK) {
        snprintf(reason, 192, "target refused");
        xr_lir_module_destroy(b.m);
        return b.emit;
    }
    XrLirBlock entry = body(&b, take);
    if (adopts) drop(&b, entry, value(&b, entry, (XrLirInstruction){.op=XR_LIR_PARAMETER_ADOPT,.type=XR_LIR_ARRAY,
        .operands=&incoming,.operand_count=1}));
    ret(&b, entry, NULL);

    entry = body(&b, run);
    XrLirValue owner = value(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_ARRAY,
        .intrinsic=create});
    XrLirValue operands[] = {value(&b, entry, (XrLirInstruction){.op=XR_LIR_FUNCTION_REF,.type=callable,
        .callee=take}), owner};
    effect(&b, entry, (XrLirInstruction){.op=XR_LIR_CALL_INDIRECT,.type=XR_LIR_UNIT,
        .operands=operands,.operand_count=2});
    if (released) drop(&b, entry, owner);
    ret(&b, entry, NULL);
    return finish(&b, reason);
}

typedef struct Text { char bytes[8192]; size_t length; } Text;
static bool text_write(void *context, const char *bytes, size_t length) {
    Text *t = context;
    if (length > sizeof(t->bytes) - 1 - t->length) return false;
    memcpy(t->bytes + t->length, bytes, length); t->length += length; t->bytes[t->length] = 0;
    return true;
}
static void print_elided(ConsumedMode mode, Text *printed) {
    XrLirModule *module = NULL, *elided = NULL;
    char reason[192];
    OK(consumed_build(mode, &module, reason));
    OK(xr_lir_owner_elide(module, &elided));
    OK(xr_lir_print(elided, text_write, printed));
    if (getenv("CONSUMED_PRINT")) fputs(printed->bytes, stderr);
    xr_lir_module_destroy(elided);
    xr_lir_module_destroy(module);
}

int main(void) {
    XrLirModule *module = NULL;
    char reason[192];
    OK(consumed_build(CONSUMED_VALID, &module, reason));
    Text printed = {0};
    OK(xr_lir_print(module, text_write, &printed));
    CHECK(strstr(printed.bytes, "%0: array consumed, %1: array") && strstr(printed.bytes, "adopt array %0"));
    XrLirModule *copy = NULL;
    OK(xr_lir_rebuild(module, &copy));
    Text again = {0};
    OK(xr_lir_print(copy, text_write, &again));
    CHECK(!strcmp(printed.bytes, again.bytes));
    xr_lir_module_destroy(copy);
    xr_lir_module_destroy(module);

    /* A dead source hands its reference to the call; a live one keeps the copy. */
    Text dead = {0}, live = {0};
    print_elided(CONSUMED_VALID, &dead);
    const char *caller = strstr(dead.bytes, "func @run");
    CHECK(caller && !strstr(caller, "array_retain") && !strstr(caller, "array_drop") &&
        strstr(caller, "call @take(%1, %0)"));
    print_elided(CONSUMED_LIVE_SOURCE, &live);
    caller = strstr(live.bytes, "func @run");
    CHECK(caller && strstr(caller, "array_retain") && strstr(caller, "array_drop"));

    static const char *const reasons[CONSUMED_MODE_COUNT] = {
        [CONSUMED_BORROWED_ACTUAL] = "consumed call operand requires an owned reference",
        [CONSUMED_REUSED] = "Managed use follows release or precedes ownership",
        [CONSUMED_ALIAS] = "consumed call operand is also borrowed by the call",
        [CONSUMED_NO_ADOPT] = "consumed formal requires exactly one entry adopt",
        [CONSUMED_ADOPT_TWICE] = "consumed formal requires exactly one entry adopt",
        [CONSUMED_ADOPT_BORROWED] = "construction refused",
        [CONSUMED_ADOPT_LATE] = "consumed formal adopt follows another operation"};
    for (ConsumedMode mode = CONSUMED_BORROWED_ACTUAL; mode < CONSUMED_MODE_COUNT; ++mode) {
        XrLirModule *rejected = NULL;
        XrLirStatus status = consumed_build(mode, &rejected, reason);
        if (status == XR_LIR_OK || strcmp(reason, reasons[mode]))
            fprintf(stderr, "consumed mode %d: status %d, reason \"%s\"\n", (int)mode, (int)status, reason);
        CHECK(status != XR_LIR_OK && !rejected && !strcmp(reason, reasons[mode]));
    }

    /* A taken Cell stays vacant until a write, and its release then frees nothing. */
    OK(cell_steps("ntd", reason));
    OK(cell_steps("ntwrd", reason));
    static const char *const vacant[] = {"nttd", "ntrd", "ndt"};
    for (size_t i = 0; i < sizeof(vacant) / sizeof(*vacant); ++i) {
        CHECK(cell_steps(vacant[i], reason) == XR_LIR_VERIFY_ERROR);
        CHECK(!strcmp(reason, "Managed Cell use follows release or precedes initialization"));
    }
    OK(consuming_invoke(false, reason));
    CHECK(consuming_invoke(true, reason) == XR_LIR_VERIFY_ERROR);
    CHECK(!strcmp(reason, "Managed edge requires a distinct owned reference"));
    OK(indirect_call(true, true, false, reason));
    OK(indirect_call(false, false, true, reason));
    CHECK(indirect_call(true, true, true, reason) == XR_LIR_VERIFY_ERROR);
    CHECK(!strcmp(reason, "Managed use follows release or precedes ownership"));
    CHECK(indirect_call(false, false, false, reason) == XR_LIR_VERIFY_ERROR);
    CHECK(!strcmp(reason, "Managed owner requires release or result transfer"));
    CHECK(indirect_call(true, false, false, reason) == XR_LIR_INVALID_ARGUMENT && !strcmp(reason, "target refused"));
    CHECK(indirect_call(false, true, true, reason) == XR_LIR_INVALID_ARGUMENT && !strcmp(reason, "target refused"));
    puts("consumed formals: one leading entry adopt, owned call operands, dead sources transfer and live ones copy; "
        "borrowed, reused or aliased operands, stray adopts and late adopts refuse; "
        "a function value hands over exactly what its type moves");
    return 0;
}
