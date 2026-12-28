/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_lower_allocations.c - Representative unpublished lowering failures
 */
#include "lir_source_fixture.h"
#include "lir/xlir_lower.h"
#include "lir/xlir_owner_elide.h"
#include "lir/xlir_array_hold.h"
#include "lir/xlir_verify.h"
#include "base/xchecks.h"

static size_t attempts, fail_at = SIZE_MAX;
static size_t observed_callback_loans;
typedef struct LowerBlock { void *pointer; size_t bytes; } LowerBlock;
static LowerBlock observed_lower_blocks[1024];
static size_t lower_live, lower_bytes;
static void injected_release(void *pointer) {
    if (pointer) {
        size_t i=0;
        while (i<lower_live && observed_lower_blocks[i].pointer != pointer) ++i;
        CHECK(i<lower_live);
        lower_bytes -= observed_lower_blocks[i].bytes;
        observed_lower_blocks[i] = observed_lower_blocks[--lower_live];
    }
    xr_free(pointer);
}

static void *injected_allocate(size_t bytes) {
    if (attempts++ == fail_at)
        return NULL;
    void *pointer = xr_malloc(bytes);
    if (pointer) {
        CHECK(lower_live<1024 && bytes<=SIZE_MAX-lower_bytes);
        observed_lower_blocks[lower_live++] = (LowerBlock){pointer,bytes}; lower_bytes += bytes;
    }
    return pointer;
}

static void *injected_resize(void *pointer, size_t bytes) {
    CHECK(bytes);
    if (!pointer) return injected_allocate(bytes);
    size_t i=0;
    while (i<lower_live && observed_lower_blocks[i].pointer!=pointer) ++i;
    CHECK(i<lower_live);
    if (attempts++ == fail_at) return NULL;
    size_t previous=observed_lower_blocks[i].bytes;
    CHECK(bytes<=SIZE_MAX-(lower_bytes-previous));
    void *grown=xr_realloc(pointer,bytes);
    if (grown) {
        observed_lower_blocks[i]=(LowerBlock){grown,bytes};
        lower_bytes=lower_bytes-previous+bytes;
    }
    return grown;
}

#undef xr_malloc
#define xr_malloc(bytes) injected_allocate(bytes)
#undef xr_realloc
#define xr_realloc(pointer, bytes) injected_resize(pointer, bytes)
#undef xr_free
#define xr_free(pointer) injected_release(pointer)
static size_t elisions, holds;
#define xr_lir_owner_elide(input, output) (++elisions, xr_lir_owner_elide(input, output))
#define xr_lir_array_hold(input, output) (++holds, xr_lir_array_hold(input, output))
#include "lir/xlir_lower.c"
#undef xr_lir_owner_elide
#undef xr_lir_array_hold

static XrLirStatus run(const SourceFixture *fixture) {
    size_t prior_live=lower_live, prior_bytes=lower_bytes;
    XrLirLowerRequest request = {fixture->closed, fixture->source.snapshot, false, false};
    XrLirLowered output = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus status = xr_lir_lower_program_checked(&request, &output, &failure);
    if (status == XR_LIR_OK) {
        CHECK(output.module && output.entry.id && output.entry.module == output.module);
        OK(xr_lir_verify(output.module, NULL));
        observed_callback_loans = 0;
        if(output.module->slice_facts) {
            XrLirSliceFactsView facts;OK(xr_lir_slice_facts_view(output.module->slice_facts,&facts));
            CHECK(!facts.callback_loan_count || (facts.callback_loans_complete && facts.callback_loans));
            observed_callback_loans=facts.callback_loan_count;
        }
    } else {
        CHECK(!output.module && !output.entry.id);
        CHECK(failure.diagnostic.status == status && failure.diagnostic.message[0]);
    }
    xr_lir_lowered_free(&output);
    xr_lir_lower_failure_free(&failure);
    CHECK(!output.module && !failure.owned_path);
    CHECK(lower_live==prior_live && lower_bytes==prior_bytes);
    return status;
}

static void check_projections(const char *source, size_t expected) {
    SourceFixture fixture = source_fixture(source);
    elisions = holds = 0;
    OK(run(&fixture));
    CHECK(elisions == expected && holds == expected);
    source_fixture_free(&fixture);
}

static void supported_length(void) {
    SourceFixture fixture =
        source_fixture("fn answer()->i64{return len(\"unsupported\")}\nprint(answer())\n");
    attempts=0;fail_at=SIZE_MAX;OK(run(&fixture));
    size_t total=attempts;CHECK(total>1);
    const size_t points[]={0,total/2};
    for(size_t i=0;i<sizeof(points)/sizeof(points[0]);++i) {
        attempts=0;fail_at=points[i];CHECK(run(&fixture)==XR_LIR_OUT_OF_MEMORY);
        fail_at=SIZE_MAX;OK(run(&fixture));
    }
    source_fixture_free(&fixture);
}
static void callback_loan_lowering_failures(void) {
    SourceFixture fixture=source_fixture(
        "var values=[1,2,3]\nvar other=[4,5,6]\n"
        "fn invoke(part:Slice<i64>,callback:fn()->i64)->i64{return callback()+part[0]}\n"
        "fn relay(callback:fn()->i64,part:Slice<i64>)->i64{return invoke(part,callback)}\n"
        "fn change()->i64{values[0]=9\nreturn 0}\nprint(relay(change,other[0:2]))\n");
    attempts=0;fail_at=SIZE_MAX;OK(run(&fixture));size_t sites=attempts;
    CHECK(sites && observed_callback_loans>=2);
    for(size_t point=0;point<sites;++point) {
        attempts=0;fail_at=point;XrLirStatus status=run(&fixture);fail_at=SIZE_MAX;
        if(status!=XR_LIR_OUT_OF_MEMORY)
            fprintf(stderr,"callback relation Lower allocation%zu/%zu status%u\n",point,sites,(unsigned)status);
        CHECK(status==XR_LIR_OUT_OF_MEMORY);
    }
    OK(run(&fixture));CHECK(observed_callback_loans>=2);source_fixture_free(&fixture);
    CHECK(!lower_live && !lower_bytes);
    printf("callback relation Lower: %zu real allocation failures refund receiving storage\n",sites);
}
static void all_workspace_failures(const char *source) {
    SourceFixture fixture = source_fixture(source);
    attempts = 0;
    fail_at = SIZE_MAX;
    OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0;
        fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX;
    OK(run(&fixture));
    source_fixture_free(&fixture);
}
/* The second argument has no local consumer. Neither recursion alone
 * nor a use vetoed by a later capture needs a reverse edge. */
static void borrowed_argument_cycle(const char *program, bool returns_first) {
    SourceFixture fixture = source_fixture(program);
    XrLirLowerRequest request = {fixture.closed, fixture.source.snapshot, false, false};
    const XrXirModule *source = xr_xir_compile_artifact_module(fixture.closed);
    uint32_t queue[2] = {UINT32_MAX, UINT32_MAX};
    uint8_t states[4] = {0};
    Lower lower = {.request=&request, .source=source, .queue=queue, .formal_states=states};
    lower.consumed = lower_alloc(&lower, source->function_count, sizeof(*lower.consumed));
    CHECK(lower.consumed);
    for (uint32_t f = 0; f < source->function_count; ++f) {
        const XrXirFunction *body = &source->functions[f];
        if (body->parameter_count != 2 || body->name_length != 3) continue;
        uint32_t position = !memcmp(body->name, "one", 3) ? 0 : !memcmp(body->name, "two", 3) ? 1 : 2;
        if (position == 2) continue;
        CHECK(queue[position] == UINT32_MAX);
        queue[position] = f;
        lower.consumed[f] = states + 2 * position;
        for (uint32_t p = 0; p < 2; ++p)
            if (body->parameters[p] == XR_XIR_STRING) lower.consumed[f][p] = LOWER_FORMAL_CONSUMABLE;
        ++lower.queued;
    }
    CHECK(lower.queued == 2);
    attempts = 0;
    CHECK(lower_consumption_edges(&lower, sizeof(states)));
    CHECK((states[0] == LOWER_FORMAL_CONSUMED) == returns_first);
    CHECK(!memchr(states + 1, LOWER_FORMAL_CONSUMED, sizeof(states) - 1));
    CHECK(!attempts);
    xr_free(lower.consumed);
    CHECK(!lower_live && !lower_bytes);
    source_fixture_free(&fixture);
}

static void module_order_failures(void) {
    SourceFixture fixture = source_fixture("print(1)\n");
    XrLirLowerRequest request = {fixture.closed, fixture.source.snapshot, false, false};
    XrXirCompileContext context = {.limits=xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResourceStats stats;
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_resources_stats(context.resources, &stats) == XR_COMPILE_RESOURCE_OK);
    xr_compile_resources_release(context.resources);
    context.resources = NULL;
    /* Leave room for the owner but no ordering workspace. */
    limits = (XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE, stats.held_bytes, false};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    uint32_t dependency = 1;
    XrXirSourceModule modules[] = {
        {.name="root", .name_length=4, .dependencies=&dependency, .dependency_count=1},
        {.name="dep", .name_length=3, .initializer=1}
    };
    XrXirDeclarations declarations = {.modules=modules, .module_count=2};
    XrXirModule source = {.declarations=&declarations, .function_count=2};
    enum { LIMITED, INVALID_EDGE, INVALID_INITIALIZER, BIRTH, VALID };
    const XrLirStatus expected[] = {XR_LIR_OUT_OF_MEMORY, XR_LIR_VERIFY_ERROR,
        XR_LIR_VERIFY_ERROR, XR_LIR_UNSUPPORTED, XR_LIR_OK};
    for (unsigned mode = LIMITED; mode <= VALID; ++mode) {
        dependency = mode == INVALID_EDGE ? 2 : 1;
        modules[1].initializer = mode == INVALID_INITIALIZER ? 0 : 1;
        modules[1].storage = mode == BIRTH ? XR_XIR_MODULE_BIRTH_STORAGE : XR_XIR_MODULE_FRESH_STORAGE;
        XrLirLowerFailure failure = {0};
        Lower lower = {.request=&request, .source=&source, .failure=&failure, .instruction=UINT32_MAX};
        bool ok = lower_modules(&lower, mode == LIMITED ? &context : xr_xir_compile_artifact_context(fixture.closed));
        if (lower.status != expected[mode])
            fprintf(stderr, "module order case %u returned %u: %s\n", mode, lower.status, failure.diagnostic.message);
        CHECK(ok == (mode == VALID) && lower.status == expected[mode] && failure.diagnostic.status == lower.status);
        if (ok) CHECK(lower.initialization_count == 2 && lower.module_order[0] == 1 && lower.module_order[1] == 0);
        else CHECK(!lower.initialization_count && failure.diagnostic.message[0]);
        lower_modules_free(&lower);
        xr_lir_lower_failure_free(&failure);
        CHECK(!lower_live && !lower_bytes);
    }
    xr_compile_resources_release(context.resources);
    source_fixture_free(&fixture);
}

/* A truncated operand table cannot describe a source feature. Check the
 * failure before the lowering pass can read an operand or publish a value. */
static void malformed_checked_inputs(void) {
    XrXirInstruction range = {.op=XR_XIR_GENERATOR_NEW};
    XrXirFunction empty = {0};
    CHECK(xr_xir_operand_table_range_valid(&empty, &range));
    empty.operand_count = 1;
    range.args[0] = 1;
    CHECK(!xr_xir_operand_table_range_valid(&empty, &range));
    range.args[0] = 0;
    range.args[1] = 1;
    CHECK(!xr_xir_operand_table_range_valid(&empty, &range));
    SourceFixture fixture = source_fixture("print(1)\n");
    XrLirLowerRequest request = {fixture.closed, fixture.source.snapshot, false, false};
    const XrXirModule *module = xr_xir_compile_artifact_module(fixture.closed);
    XrXirInstruction inputs[] = {
        {.op=XR_XIR_CONST_STRING, .type=XR_XIR_STRING, .immediate=-1},
        {.op=XR_XIR_GENERATOR_NEW, .immediate=-1},
        {.op=XR_XIR_GENERATOR_NEW, .args={UINT32_MAX, 1}},
        {.op=XR_XIR_ARRAY_SET, .args={1, 3}},
        {.op=XR_XIR_STRING_INDEX_OF, .args={0, 2}},
        {.op=XR_XIR_STRING_REPLACE, .args={1, 3}},
        {.op=XR_XIR_STRING_REPLACE, .args={0, 3}, .immediate=2}
    };
    uint32_t operands[3] = {0};
    XrXirBlock block = {.count=1};
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        XrXirFunction source = {.instructions=&inputs[i], .instruction_count=1,
            .operands=operands, .operand_count=3, .blocks=&block, .block_count=1};
        XrLirLowerFailure failure = {0};
        Lower lower = {.request=&request, .source=module, .failure=&failure, .instruction=0};
        LowerFunction function = {.owner=&lower, .source=&source};
        bool handled = false;
        switch (inputs[i].op) {
        case XR_XIR_CONST_STRING: CHECK(!lower_literal_valid(&lower, &source, 0)); break;
        case XR_XIR_GENERATOR_NEW: CHECK(!lower_generator_admit(&lower, &source, inputs + i)); break;
        case XR_XIR_ARRAY_SET: CHECK(!lower_array_instruction(&function, 0, 0, &handled)); break;
        default: CHECK(!lower_emit_scalar(&function, 0, 0)); break;
        }
        if (lower.status != XR_LIR_VERIFY_ERROR)
            fprintf(stderr, "malformed input %zu: %s\n", i, failure.diagnostic.message);
        CHECK(lower.status == XR_LIR_VERIFY_ERROR && failure.diagnostic.status == lower.status);
        CHECK(failure.diagnostic.instruction == 1 && failure.diagnostic.message[0] && !lower.module);
        xr_lir_lower_failure_free(&failure);
        CHECK(!lower_live && !lower_bytes);
    }
    source_fixture_free(&fixture);
}

static void diagnostic_copy_failure(void) {
    SourceFixture fixture = source_fixture("fn answer()->i64{return 42}\nprint(answer())\n");
    /* No source program ends a block with this, so nothing ever lowers it. */
    const XrXirModule *module = xr_xir_compile_artifact_module(fixture.closed);
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *body = &module->functions[f];
        if (body->name_length == 6 && !memcmp(body->name, "answer", 6))
            *(XrXirInstruction *)&body->instructions[body->instruction_count - 1] =
                (XrXirInstruction){.op = XR_XIR_CONST_INT, .type = XR_XIR_I64, .immediate = 42};
    }
    XrLirLowerRequest request = {fixture.closed, fixture.source.snapshot, false, false};
    XrLirLowered output = {0};
    XrLirLowerFailure failure = {0};
    attempts = 0;
    fail_at = SIZE_MAX;
    CHECK(xr_lir_lower_program_checked(&request, &output, &failure) == XR_LIR_UNSUPPORTED);
    CHECK(strstr(failure.diagnostic.message, "block terminator CONST_INT"));
    CHECK(!output.module && failure.owned_path && failure.diagnostic.source.path == failure.owned_path);
    CHECK(attempts > 0);
    size_t path_point = attempts - 1;
    xr_lir_lower_failure_free(&failure);
    attempts = 0;
    fail_at = path_point;
    CHECK(xr_lir_lower_program_checked(&request, &output, &failure) == XR_LIR_OUT_OF_MEMORY);
    CHECK(!output.module && !output.entry.id && failure.diagnostic.status == XR_LIR_OUT_OF_MEMORY);
    CHECK(!failure.owned_path && !failure.diagnostic.source.path);
    xr_lir_lower_failure_free(&failure);
    source_fixture_free(&fixture);
    fail_at = SIZE_MAX;
}

/* A report shows what an error holds, and it cannot show a channel end or a
 * function. The refusal points at the function that throws such an error, or
 * at the value that holds the function. */
static void error_field_refusals(void) {
    static const struct { const char *source; uint32_t line, column; } cases[] = {
        {"enum LineError{Bad{out:Sender<i64>}}\n"
         "fn f(n:i64,out:Sender<i64>)throws(LineError)->i64{if(n>0){throw LineError.Bad{out:out}}\nreturn n}\n"
         "const (tx,rx)=Channel<i64>(1)\nprint(try! f(0,tx))\n", 2, 4},
        {"enum Fault{Held{read:fn(i64)->i64},Closed}\nfn twice(value:i64)throws(Fault)->i64{return value*2}\n"
         "const kept=twice\ntry{print(kept(2))}catch(fault){print(\"fault\")}\n", 3, 7},
    };
    fail_at = SIZE_MAX;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        SourceFixture fixture = source_fixture(cases[i].source);
        XrLirLowerRequest request = {fixture.closed, fixture.source.snapshot, false, false};
        XrLirLowered output = {0};
        XrLirLowerFailure failure = {0};
        CHECK(xr_lir_lower_program_checked(&request, &output, &failure) == XR_LIR_UNSUPPORTED);
        CHECK(strstr(failure.diagnostic.message, "error enum field of a type that a report cannot show"));
        CHECK(failure.diagnostic.source.line == cases[i].line && failure.diagnostic.source.column == cases[i].column);
        CHECK(!output.module && !output.entry.id);
        xr_lir_lower_failure_free(&failure);
        source_fixture_free(&fixture);
    }
}

static void storage_source_failures(void) {
    SourceFixture fixture = source_fixture("fn leaf(n:i64)->i64{return n+1}\n"
        "fn middle(n:i64)->i64{return leaf(n)}\nfn top(n:i64)->i64{return middle(n)}\n"
        "print(top(40))\nvar state=7\nprint(state)\n");
    attempts = 0; fail_at = SIZE_MAX;
    OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX;
    OK(run(&fixture));
    source_fixture_free(&fixture);
}

static void frame_cell_failures(void) {
    SourceFixture fixture=source_fixture("var text=\"start\"\nvar i=0\n"
        "while(i<3){text=\"next${i}\"\ni=i+1}\nprint(text)\n");
    attempts=0;fail_at=SIZE_MAX;OK(run(&fixture));
    size_t total=attempts;CHECK(total>10);
    for(size_t point=0;point<total;++point) {
        attempts=0;fail_at=point;
        CHECK(run(&fixture)==XR_LIR_OUT_OF_MEMORY);
    }
    fail_at=SIZE_MAX;OK(run(&fixture));source_fixture_free(&fixture);
    puts("physical frame Cell inventory failures reclaim every partial lowering workspace");
}

static void array_lower_failures(void) {
    SourceFixture fixture = source_fixture("var values=[1,2]\nfn change(n:i64){if(n>0){values.push(n)}}\n"
        "change(3)\nconst copy=values\nprint(copy[0])\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts; CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture));
    source_fixture_free(&fixture);
    printf("Array Lower workspace: %zu allocation failures preserve empty output and reclaim owners\n", total);
}

static void array_flow_failures(void) {
    SourceFixture fixture = source_fixture("fn fold(n:i64)->i64{var sum=0\nvar i=0\n"
        "while(i<n){var xs=[i]\nconst saved=xs\nif(i%2==0){xs.push(2)}else{xs[0]=3}\n"
        "if(i==1){i=i+1\ncontinue}\nsum=sum+saved[0]+xs[0]\ni=i+1}\nreturn sum}\nprint(fold(4))\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts; CHECK(total > 50);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Array live-out state: %zu allocation failures reclaim selected edges and shapes\n", total);
}

static void array_cell_cfg_failures(void) {
    SourceFixture fixture = source_fixture("fn append(xs:ref Array<i64>,n:i64){xs.push(n)}\n"
        "fn test(n:i64)->i64{var i=0\nvar sum=0\nwhile(i<n){var xs=[i]\nappend(ref xs,7)\n"
        "if(i%2==0){i=i+1\ncontinue}\nsum=sum+xs[1]\ni=i+1}\nreturn sum}\nprint(test(5))\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts; CHECK(total > 50);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Physical Array Cell CFG: %zu allocation failures reclaim selected-edge owners\n", total);
}

static void array_repeat_failures(void) {
    SourceFixture fixture = source_fixture("fn fill(n:i64,value:string)->Array<string>{return Array<string>(n,value)}\n"
        "const values=fill(3,\"seed\")\nprint(values[1])\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts; CHECK(total > 30);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Array repeat Lower: %zu allocation failures preserve empty output\n", total);
}

static void array_unsigned_failures(void) {
    SourceFixture fixture = source_fixture("fn bytes(n:i64)->Array<u8>{return Array<u8>(n,255)}\n"
        "fn words(value:u64)->Array<u64>{return [value,value]}\n"
        "const a=bytes(3)\nconst b=words(18446744073709551615)\n"
        "print(a[0] as i64)\nprint(b[0] as i64)\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts; CHECK(total > 30);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Unsigned Array Lower: %zu allocation failures preserve empty output\n", total);
}

static void array_reference_failures(void) {
    SourceFixture fixture = source_fixture("var shared:Array<u8>=[1]\n"
        "fn append(values:ref Array<u8>,value:u8){values.push(value)}\n"
        "fn forward(values:ref Array<u8>){append(ref values,2)}\n"
        "fn local(){var values:Array<u8>=[3]\nvar i=0\n"
        "while(i<3){forward(ref values)\ni=i+1}\nprint(values[3] as i64)}\n"
        "forward(ref shared)\nlocal()\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts; CHECK(total > 30);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Borrowed Array binding Lower: %zu allocation failures preserve empty output\n", total);
}

static void unused_fixed_type_allocations(void) {
    SourceFixture builtin = source_fixture("print(17)\n");
    SourceFixture unused = source_fixture(
        "fn ignored()->[u8;3]{return b\"abc\"}\nprint(17)\n");
    fail_at = SIZE_MAX; attempts = 0; OK(run(&builtin));
    size_t baseline = attempts;
    attempts = 0; OK(run(&unused));
    CHECK(attempts == baseline);
    source_fixture_free(&unused); source_fixture_free(&builtin);
}

static void fixed_byte_failures(void) {
    SourceFixture fixture = source_fixture("var bytes=b\"A\\x00B\"\n"
        "fn change(){bytes=b\"XYZ\"}\nchange()\nprint(bytes[1])\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Fixed byte Lower: %zu allocation failures preserve empty output\n", total);
}

static void nullable_lower_failures(void) {
    SourceFixture fixture = source_fixture("var value:i64?=null\n"
        "fn replace(next:i64?)->i64?{const old=value\nvalue=next\nreturn old}\n"
        "replace(7)\nprint(replace(null)??0)\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Nullable Lower: %zu allocation failures preserve empty output\n", total);
}

static void callable_lower_failures(void) {
    const char *programs[] = {
        "fn apply(cb:fn(i64)->i64,x:i64)->i64{return cb(x)}\nprint(apply(fn(x:i64)->i64{return x+2},40))\n",
        "fn apply(cb:fn(i64)->i64,x:i64)->i64{return cb(x)}\n"
        "fn answer(seed:i64)->i64{const cb=fn(x:i64)->i64{return seed+x}\nreturn apply(cb,2)}\n"
        "var state=40\nfn leaf(x:i64)->i64{return state+x}\n"
        "fn current()->i64{const cb=leaf\nstate=50\nreturn apply(cb,2)}\nprint(answer(40))\nprint(current())\n",
        "fn sample(cb:fn()->i64)->i64{return cb()}\n"
        "fn answer(seed:i64)->i64{var value=seed\nconst first=fn()->i64{value=value+1\nreturn value}\n"
        "const second=fn()->i64{return value}\nconst result=sample(first)\nvalue=value+2\n"
        "return result+sample(second)}\nprint(answer(40))\n",
        ("fn make(seed:i64)->fn(i64)->i64{return fn(x:i64)->i64{return seed+x}}\n"
         "fn exercise(){const f=make(40)\nconst g=make(50)\nprint(f(2))\nprint(g(2))\nprint(f(3))}\nexercise()\n"),
        "fn make(seed:i64)->fn(i64)->i64{return fn(x:i64)->i64{return seed+x}}\n"
        "fn run(limit:i64)->i64{var n=0\nvar total=0\nwhile(n<limit){const cb=make(n)\n"
        "n=n+1\nif(n==2){continue}\ntotal=total+cb(1)\nif(n==4){break}}\nreturn total}\nprint(run(6))\n",
        "fn make(seed:i64)->fn(i64)->i64{return fn(x:i64)->i64{return seed+x}}\n"
        "fn choose(flag:bool)->fn(i64)->i64{const outer=make(40)\n{const inner=make(50)\n"
        "if(flag){return inner}\nreturn outer}}\n"
        "fn run(){make(0)\nconst cb=choose(true)\nprint(cb(2))}\nrun()\n",
        "fn makeCounter()->fn()->i64{var count=0\nreturn fn()->i64{count=count+1\nreturn count}}\n"
        "var counter=makeCounter()\nprint(counter())\nprint(counter())\n",
        "fn make(seed:i64)->fn()->i64{var table={\"value\":seed}\n"
        "return fn()->i64{table.set(\"value\",seed+1)\nreturn table.get(\"value\") ?? 0}}\n"
        "const callback=make(40)\nprint(callback())\n",
        "fn make(seed:i64)->fn(i64)->i64{var callback=fn(n:i64)->i64{if(n==0){return seed}\n"
        "return callback(n-1)+1}\nreturn callback}\nconst answer=make(40)\nprint(answer(2))\n",
        "fn unit(){}\nfn make()->fn()->i64{const marker=unit()\n"
        "var callback=fn()->i64{return 42}\nreturn callback}\nconst answer=make()\nprint(answer())\n",
        "fn render(seed:string){var label=seed+\"a\"\nvar read=()=>label+\"!\"\n"
        "const again=read\nprint(read())\nlabel=seed+\"b\"\nprint(again())}\nrender(\"x\")\n"};
    for (size_t program = 0; program < sizeof(programs) / sizeof(programs[0]); ++program) {
        SourceFixture fixture = source_fixture(programs[program]);
        attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
        size_t total = attempts;
        CHECK(total > 10);
        for (size_t point = 0; point < total; ++point) {
            attempts = 0; fail_at = point;
            CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
        }
        fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
        printf("Callable Lower: %zu allocation failures preserve empty output\n", total);
    }
}

static void string_capture_plan_failures(void) {
    /* Two immutable bindings share one use plan without owning a closure scope. */
    all_workspace_failures("fn exercise(seed:string){var value=seed\nvar other=seed+\"2\"\n"
        "const read=()=>value+\"!\"\nconst next=()=>other+\"?\"\n"
        "print(read())\nvalue+=\"3\"\nprint(next())\nother+=\"4\"\nprint(read())\nprint(next())}\nexercise(\"a\")\n");

    /* The first closure only reads the variable, and the next one shares it. */
    all_workspace_failures("fn exercise(seed:string){var value=seed\n"
        "const read=()=>value+\"!\"\nprint(read())\n"
        "const update=fn()->string{value+=\".\"\nreturn value}\nprint(update())}\nexercise(\"a\")\n");
}

/* A variable that a closure shares lives in an object of its own. */
static void shared_variable_failures(void) {
    all_workspace_failures("class Q{n:i64\ninit(n:i64){this.n=n}}\nstruct P{name:string}\nfn run(f:fn()){f()}\n"
        "fn exercise(seed:string){var list:Array<Q>=[]\nvar p=P{name:seed}\nvar last=fn()->string{return seed}\n"
        "run(fn(){list.push(Q(1))\np.name+=\"!\"\nlast=fn()->string{return \"b\"}})\n"
        "list[0].n+=1\np.name+=last()\nprint(p.name,list[0].n)}\nexercise(\"a\")\n");
    /* A function of a caller that meets another one still ends with the call. */
    all_workspace_failures("fn run(f:fn()){f()}\nfn quiet(){}\n"
        "fn exercise(callback:fn(),first:bool){var last=quiet\nif(first){last=callback}\n"
        "const pick=last\nrun(fn(){pick()})}\nexercise(quiet,true)\n");
}

static void range_lower_failures(void) {
    SourceFixture fixture = source_fixture("var values=[1,2,3]\n"
        "fn fill(start:i64,end:i64){values.fill(7,start,end)}\nfill(1,3)\nprint(values)\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts; CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Range check Lower: %zu allocation failures preserve empty output\n", total);
}

static void composition_lower_failures(void) {
    SourceFixture fixture = source_fixture("fn compose(f:escaping fn(i64)->i64,g:escaping fn(i64)->i64)->fn(i64)->i64{"
        "return fn(x:i64)->i64{return f(g(x))}}\n"
        "fn make(seed:i64)->fn(i64)->i64{return fn(x:i64)->i64{return seed+x}}\n"
        "const combined=compose(make(10),make(2))\nprint(combined(30))\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Owned Fn capture Lower: %zu allocation failures preserve empty output\n", total);
}

static void map_lower_failures(void) {
    SourceFixture fixture = source_fixture("var state={\"x\":40}\n"
        "fn change(items:ref Map<string,i64>){items.set(\"x\",42)}\n"
        "fn value(items:Map<string,i64>)->Map<string,i64>{return copy items}\n"
        "change(ref state)\nprint(value(state).get(\"x\"))\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Map State/borrow/value Lower: %zu allocation failures preserve empty output\n", total);
}

static void tuple_lower_failures(void) {
    SourceFixture fixture = source_fixture("fn pair(a:i64,b:i64)->(i64,i64){return(a,b)}\n"
        "var(a,b)=pair(40,2)\nprint(a+b)\nconst(c,d)=pair(17,25)\nprint(c+d)\n"
        "var[e,_,f]=[10,20,30]\nconst[g]=[7]\nprint(e+f+g)\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Tuple group Lower: %zu allocation failures preserve empty output\n", total);
}

static void record_lower_failures(void) {
    SourceFixture fixture = source_fixture("struct SnapshotRow{name:string?;score:i64}\n"
        "fn snapshot<T>(value:move T)->T{return value}\n"
        "fn some<T>(value:move T)->T?{return value}\n"
        "var current=SnapshotRow{name:some(\"alice\"),score:41}\n"
        "const saved=some(snapshot(current))\nvar empty:string?=null\ncurrent=SnapshotRow{name:empty,score:99}\n"
        "print(saved!.name!)\nprint(saved!.score)\n");
    attempts = 0; fail_at = SIZE_MAX; OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 10);
    for (size_t point = 0; point < total; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
    }
    fail_at = SIZE_MAX; OK(run(&fixture)); source_fixture_free(&fixture);
    printf("Record/Nullable Lower: %zu allocation failures preserve empty output\n", total);
}
int main(void) {
    module_order_failures();
    borrowed_argument_cycle(
        "fn one(s:string,n:i64)->i64{if(n==0){return 42}\nreturn two(s,n-1)}\n"
        "fn two(s:string,n:i64)->i64{return one(s,n)}\n"
        "print(one(\"borrow\",2))\n", false);
    borrowed_argument_cycle(
        "fn one(x:string,y:string)->string{print(two(x,y))\nreturn x}\n"
        "fn two(a:string,b:string)->i64{\n"
        "    if(len(a)==1){return two(b,a)}\n"
        "    const read=fn()->string{return a}\n"
        "    return len(read())\n"
        "}\nprint(one(\"a\",\"bb\"))\n", true);
    all_workspace_failures("fn one(a:string,b:string,n:i64)->string{\n"
        "    if(n==0){return a}\n    return two(b,a,n-1)\n}\n"
        "fn two(a:string,b:string,n:i64)->string{return one(b,a,n)}\n"
        "print(one(\"left\",\"right\",2))\n");
    malformed_checked_inputs();
    check_projections("fn inc(n:i64)->i64{return n+1}\nprint(inc(41))\n", 0);
    check_projections("fn id(s:string)->string{return s}\nprint(id(\"ok\"))\n", 1);
    all_workspace_failures("fn keep(a:i64,s:string)->string{return s}\n"
        "fn wrap(s:string)->string{return keep(1,s)}\nprint(wrap(\"ok\"))\n");
    check_projections("fn at(a:Array<i64>)->i64{return a[0]}\nprint(at([42]))\n", 1);
    check_projections("fn id(m:Map<string,i64>)->Map<string,i64>{return copy m}\n"
                      "var m:Map<string,i64>={}\nprint(len(id(m)))\n", 1);
    record_lower_failures();
    all_workspace_failures("struct Bag{words:Array<string>;label:string}\n"
        "fn add(flag:bool){var b=Bag{words:[\"a\"],label:\"keep\"}\n"
        "if(flag){b.words.push(b.words[0])}}\nadd(true)\n");
    map_lower_failures();
    error_field_refusals();
    composition_lower_failures();
    tuple_lower_failures();
    range_lower_failures();
    callable_lower_failures();
    string_capture_plan_failures();
    shared_variable_failures();
    nullable_lower_failures();
    unused_fixed_type_allocations();
    fixed_byte_failures();
    array_unsigned_failures();
    array_reference_failures();
    array_repeat_failures();
    array_cell_cfg_failures();
    array_flow_failures();
    array_lower_failures();
    storage_source_failures();
    frame_cell_failures();
    attempts = 0;
    SourceFixture fixture =
        source_fixture("fn add(n:i64)->i64{var i=0\nvar sum=0\nwhile(i<n){"
                       "sum=sum+(i<2 ? i : i+1)\ni=i+1}\nreturn sum}\nprint(add(5))\n");
    OK(run(&fixture));
    size_t total = attempts;
    CHECK(total > 0);
    const size_t points[] = {0, total / 2};
    for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); ++i) {
        attempts = 0;
        fail_at = points[i];
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
        fail_at = SIZE_MAX;
        OK(run(&fixture));
    }
    source_fixture_free(&fixture);
    fixture = source_fixture("var n=1\nfn bump()->i64{n=n+1\nreturn n}\nprint(bump())\n");
    fail_at = SIZE_MAX;
    attempts = 0;
    OK(run(&fixture));
    CHECK(attempts > 2);
    for (size_t point=0; point<2; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
        fail_at = SIZE_MAX;
        OK(run(&fixture));
    }
    source_fixture_free(&fixture);
    fixture = source_fixture("import time\nprint(1)\n");
    attempts = 0; fail_at = SIZE_MAX;
    OK(run(&fixture));
    size_t imported_attempts = attempts;
    CHECK(imported_attempts > 4);
    for (size_t point=0; point<imported_attempts; ++point) {
        attempts = 0; fail_at = point;
        CHECK(run(&fixture) == XR_LIR_OUT_OF_MEMORY);
        fail_at = SIZE_MAX;
        OK(run(&fixture));
    }
    source_fixture_free(&fixture);
    supported_length();
    callback_loan_lowering_failures();
    all_workspace_failures(
        "fn use(part:Slice<i64>,read:fn()->i64)->i64{return read()+part[0]}\n"
        "fn marker()->i64{return 4}\n"
        "fn sample()->i64{var values=[1,2,3]\nconst part:Slice<i64>=values[1:]\nconst f=use\n"
        "return f(part,marker)+f(part,marker)}\nprint(sample())\n");
    CHECK(observed_callback_loans);
    all_workspace_failures(
        "fn numbers()->Iterator<i64>{Task.yieldNow();yield 42}\n"
        "fn labels()->Iterator<string>{yield \"value-${numbers().next()}\"}\n"
        "fn ready()->Iterator<bool>{yield labels().next()==\"value-42\"}\n"
        "print(numbers().next(),labels().next(),ready().next())\n");
    all_workspace_failures(
        "var data=[1,2]\n"
        "class Base {value:i64;init(v:i64){this.value=v}\n"
        " first(x:i64)->i64{return this.value+x} second(x:i64)->i64{return this.value+x}}\n"
        "class Child extends Base {side:Array<i64>;init(v:i64){super(v);this.side=[3,4]}\n"
        " override first(x:i64)->i64{this.side[0]=x;return this.value-x}}\n"
        "fn inspect(b:Base,c:Child){var p:Slice<i64>=data[:]\n"
        " print(b.first(p[0]),c.second(p[1]),p[0])}\ninspect(Child(20),Child(30))\n");
    all_workspace_failures(
        "enum Color { Red, Blue }\n"
        "fn same(a:Color?,b:Color?)->bool{return a==b}\n"
        "print(same(null,Color.Blue))\n");
    all_workspace_failures("const n=6*7\nconst f=(n as f64)/2.0\nconst b=f>20.0\nprint(n)\n");
    all_workspace_failures("print(Atomic(42).toString(),Atomic(true).toString(),Atomic(1.25).toString())\n");
    all_workspace_failures(
        "fn render(value:i64)->string{return value.toHex()}\n"
        "print(render(-42))\n");
    all_workspace_failures(
        "fn empty(){}\n"
        "fn run(flag:bool){var u:()=empty();if(flag){u=empty()};print(u)}\n"
        "run(true)\n");
    all_workspace_failures(
        "enum Failure { Bad }\n"
        "fn key(fail:bool) throws(Failure)->Array<u8> {if(fail){throw Failure.Bad};return [2 as u8]}\n"
        "fn put(out:ref Array<u8>, v:Array<u8>){out[0]=v[0]}\n"
        "fn run(fail:bool)->Array<u8>{var out=Array<u8>(1);out[0]=7 as u8\n"
        "try {const v=key(fail);put(ref out,v)} catch(e:Failure){return [9 as u8]};return out}\n"
        "print(run(true)[0] as i64)\n");
    all_workspace_failures("struct Bag { items: Array<i64> }\n"
        "fn grow(n:i64) { var b = Bag{items: []}\nvar i = 0\n"
        "while (i < n) { b.items.push(i); i += 1 }\nprint(len(b.items)) }\ngrow(10)\n");
    all_workspace_failures("struct Bag { id:i64; items:Array<i64>; hot:bool }\n"
        "fn grow(n:i64) { var b = Bag{id: 9, items: [], hot: true}\nvar i = 0\n"
        "while (i < n) { b.items.push(i); i += 1 }\nprint(b.id, len(b.items), b.hot) }\ngrow(10)\n");
    diagnostic_copy_failure();
    CHECK(!lower_live && !lower_bytes);
    puts("representative lowering workspace and diagnostic-copy failures passed");
    return 0;
}
