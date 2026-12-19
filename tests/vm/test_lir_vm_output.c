/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_vm_output.c - Real VM leaf failures observed by the parent process
 *
 * KEY CONCEPT:
 *   Source and LIR are retired before invocation. Diagnostics retain their
 *   locations across source retirement and nested synchronous executions.
 */
#include "../lir/lir_source_fixture.h"
#include "lir/xlir_builder.h"
#include "lir/xlir_lower.h"
#include "vm/register/xrbc_lir.h"
#include <fcntl.h>
#if defined(XR_OS_WINDOWS)
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

static XrRbcProgram *from_source(const char *text) {
    SourceFixture source = source_fixture(text);
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    OK(xr_lir_lower_program_checked(&request, &lowered, &failure));
    source_fixture_free(&source);
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(&lowered);
    xr_lir_lower_failure_free(&failure);
    return program;
}

static XrRbcProgram *from_lir(const char *path, bool known, bool point, uint32_t panic_code, bool string_output) {
    bool arithmetic = panic_code != 0;
    XrLirModule *module = NULL;
    OK(xr_lir_module_create(NULL, &module));
    XrLirFunction root = {0};
    XrLirFunctionSpec spec = {.name = "root", .name_length = 4,
        .result = arithmetic ? XR_LIR_I64 : XR_LIR_UNIT};
    OK(xr_lir_declare_function(module, &spec, &root));
    OK(xr_lir_define_function(module, root));
    XrLirBlock block = {0};
    OK(xr_lir_add_block(module, root, NULL, 0, &block));
    OK(xr_lir_set_entry(module, root, block));
    XrLirValue value = {0}, result = {0};
    XrLirSource source = known ? (XrLirSource) {path, strlen(path), 3, 2, 3, 2} : (XrLirSource) {0};
    XrLirInstruction instruction = {.op = XR_LIR_CONST, .type = XR_LIR_I64,
        .bits = 42, .source = source};
    OK(xr_lir_emit_value(module, block, &instruction, &value));
    // These failures exercise a real live cell bank, not only scalar slots.
    XrLirValue cell;
    XrLirInstruction cell_instruction = {.op = XR_LIR_CELL_NEW, .type = XR_LIR_I64_CELL,
        .operands = &value, .operand_count = 1};
    OK(xr_lir_emit_value(module, block, &cell_instruction, &cell));
    cell_instruction = (XrLirInstruction) {.op = XR_LIR_CELL_READ, .type = XR_LIR_I64,
        .operands = &cell, .operand_count = 1};
    OK(xr_lir_emit_value(module, block, &cell_instruction, &value));
    if (arithmetic) {
        XrLirValue zero = {0};
        instruction.bits = 0;
        OK(xr_lir_emit_value(module, block, &instruction, &zero));
        XrLirValue arguments[] = {value, zero};
        if (known) source = (XrLirSource) {path, strlen(path), 7, 9, 8, 11};
        instruction = (XrLirInstruction) {.op = panic_code == 421 ? XR_LIR_REM : XR_LIR_DIV,
            .type = XR_LIR_I64, .operands = arguments, .operand_count = 2, .source = source};
        OK(xr_lir_emit_value(module, block, &instruction, &result));
        instruction = (XrLirInstruction) {.op = XR_LIR_RET, .type = XR_LIR_UNIT,
            .operands = &result, .operand_count = 1};
    } else {
        XrLirValue text = value;
        if (string_output) {
            const unsigned char bytes[] = {'A', 0, 0xc3, 0xa9};
            XrLirLiteral literal = {0};
            OK(xr_lir_add_literal(module, bytes, sizeof(bytes), &literal));
            XrLirInstruction make = {.op = XR_LIR_STRING_LITERAL, .type = XR_LIR_STRING, .bits = literal.id};
            OK(xr_lir_emit_value(module, block, &make, &text));
        }
        if (known) source = (XrLirSource) {path, strlen(path), 7, 9, point ? 7u : 8u, point ? 9u : 11u};
        instruction = (XrLirInstruction) {.op = XR_LIR_PRINT, .type = XR_LIR_UNIT,
            .operands = &text, .operand_count = 1, .source = source};
        OK(xr_lir_emit_effect(module, block, &instruction));
        if (known) instruction.source.line = instruction.source.end_line = 8;
        OK(xr_lir_emit_effect(module, block, &instruction)); // Must never follow a failed first print.
        if (string_output) {
            XrLirInstruction drop = {.op = XR_LIR_STRING_DROP, .type = XR_LIR_UNIT, .operands = &text, .operand_count = 1};
            OK(xr_lir_emit_effect(module, block, &drop));
        }
        instruction = (XrLirInstruction) {.op = XR_LIR_RET, .type = XR_LIR_UNIT};
    }
    OK(xr_lir_set_terminator(module, block, &instruction));
    OK(xr_lir_module_finish(module, NULL));
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(module, root, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    return program;
}

static XrRbcExecution *prepare(XrRbcProgram *program) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK && execution);
    return execution;
}

static XrRbcOutcome *invoke(XrRbcProgram *program) {
    XrRbcExecution *execution = prepare(program);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome && !xr_rbc_execution_run(execution));
    xr_rbc_execution_free(&execution);
    CHECK(!execution);
    return outcome;
}

static void disable_output(bool buffered) {
#if defined(XR_OS_WINDOWS)
    if (buffered) {
        int input = _open("NUL", _O_RDONLY | _O_BINARY);
        CHECK(input >= 0 && _dup2(input, _fileno(stdout)) == 0 && _close(input) == 0);
        CHECK(SetStdHandle(STD_OUTPUT_HANDLE, (HANDLE) _get_osfhandle(_fileno(stdout))));
    } else CHECK(SetStdHandle(STD_OUTPUT_HANDLE, INVALID_HANDLE_VALUE));
#else
    if (buffered) {
        int input = open("/dev/null", O_RDONLY);
        CHECK(input >= 0 && dup2(input, STDOUT_FILENO) >= 0 && close(input) == 0);
    } else CHECK(close(STDOUT_FILENO) == 0);
#endif
}

static void prepare_output(const char *kind) {
    bool buffered = !strcmp(kind, "flush") || !strcmp(kind, "pipe-flush");
    bool pipe = !strcmp(kind, "pipe") || !strcmp(kind, "pipe-flush");
    static char buffer[128];
    CHECK(setvbuf(stdout, buffer, _IOFBF, sizeof(buffer)) == 0);
    if (buffered) CHECK(fputs("pending host prefix", stdout) >= 0);
    if (!pipe) disable_output(buffered);
}

static void check_print_location(XrRbcProgram *program, const char *path, bool known, bool point) {
    XrtLocationOwner *owner = xr_rbc_program_locations(program);
    if (!known) {
        CHECK(!xrt_locations_count(owner));
        return;
    }
    for (uint32_t id = 1; id <= xrt_locations_count(owner); ++id) {
        const XrtSourceLocation *location = xrt_locations_get(owner, id);
        if (path) {
            if (location->line != 7 || location->column != 9) continue;
            CHECK(location->path_length == strlen(path) && !memcmp(location->path, path, strlen(path)));
            CHECK(location->end_line == (point ? 7u : 8u) && location->end_column == (point ? 9u : 11u));
        } else {
            if (location->line != 2 || location->column != 1) continue;
            CHECK(location->path && location->path_length && location->end_line == 2);
        }
        return;
    }
    CHECK(false);
}

static void check_arithmetic_site(const XrRbcProgram *program, uint32_t code, const char *path) {
    const XrRbcFunction *body = &xr_rbc_program_view(program)->functions[0];
    bool found = false;
    for (size_t pc = 0; pc < body->source_id_count; ++pc) {
        uint32_t op = xr_rbc_word_op(body->code[pc]);
        if (op != (uint32_t)(code == 420 ? XR_RBC_DIV : XR_RBC_REM) && !(code == 421 && op == XR_RBC_REMI)) continue;
        CHECK(body->source_ids[pc] == 3);
        found = true;
    }
    CHECK(found);
    const XrtSourceLocation *source = xrt_locations_get(xr_rbc_program_locations(program), 3);
    CHECK(source && source->path_length == strlen(path));
    CHECK(!memcmp(source->path, path, source->path_length));
    CHECK(source->line == 7 && source->column == 9 && source->end_line == 8 && source->end_column == 11);
}

static int report_panic(const char *path, uint32_t code, bool bad_sink, bool program_first) {
    XrRbcProgram *program = from_lir(path, true, false, code, false);
    check_arithmetic_site(program, code, path);
    XrRbcExecution *execution = prepare(program);
    if (program_first) xr_rbc_program_destroy(program);
    if (bad_sink) {
#if defined(XR_OS_WINDOWS)
        CHECK(SetStdHandle(STD_ERROR_HANDLE, INVALID_HANDLE_VALUE));
#else
        CHECK(close(STDERR_FILENO) == 0);
#endif
    }
    (void)xr_rbc_execution_run(execution);
    return 2;
}

typedef struct Nested {
    XrRbcExecution *execution;
    bool outer_panic;
} Nested;

static void nested_root(void *data) {
    Nested *nested = data;
    XrRbcOutcome *outcome = xr_rbc_execution_run(nested->execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    xr_rbc_outcome_free(&outcome);
    if (nested->outer_panic) xrt_fatal_typed(xrt_exec_current(), 421, 1);
    xrt_print_line(&(XrtPrintPiece){"555", 3}, 1, 1);
    exit(2);
}

static void nested_execution(const char *path, bool string_output, unsigned kind) {
    XrtSourceLocation source = {"outer.xr", 8, 33, 2, 0, 0};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(&source, 1, &owner) == XRT_LOCATION_OK);
    disable_output(false);
    CHECK(kind < 6);
    {
        unsigned inner = kind % 3;
        XrRbcProgram *program = inner == 0 ? from_source("") :
            from_lir(path, true, false, inner == 1 ? 420u : 0u, string_output);
        if (inner == 1) check_arithmetic_site(program, 420, path);
        if (inner == 2) check_print_location(program, path, true, false);
        CHECK(xrt_locations_get(owner, 1)->line == 33);
        Nested nested = {.execution=prepare(program), .outer_panic=kind >= 3};
        XrtExecutionFailure failure = {0};
        (void)xrt_run_embedded(owner, &failure, nested_root, &nested);
        exit(2);
    }
}

static void cancel_body(void *context) {
    (void)context;
    CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
}

/* Exercise both places an embedded execution can park a cancellation.
 * A successful print leaves that cancellation available to the host. */
static void cleanup_print(void *context) {
    bool pending = *(bool *)context;
    XrtExec *exec = xrt_exec_current();
    if (pending) {
        CHECK(!xrt_native_pipe_call_checked(cancel_body, NULL, 1));
    } else {
        cancel_body(NULL);
        CHECK(xrt_unwind_begin(exec));
    }
    xrt_print_line(&(XrtPrintPiece){"cleanup", 7}, 1, 2);
    if (pending) CHECK(xrt_native_exec_pipe_cleanup_finish() == XRT_STATUS_CANCEL);
    else xrt_unwind_end(exec);
}

static int embedded_cleanup(const char *kind, bool pending) {
    const XrtSourceLocation sites[] = {{"cancel.xr", 9, 1, 1, 0, 0}, {"cleanup.xr", 10, 3, 5, 0, 0}};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(sites, 2, &owner) == XRT_LOCATION_OK);
    if (strcmp(kind, "ok")) prepare_output(kind);
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(owner, &failure, cleanup_print, &pending) == XRT_EXECUTION_FAILURE);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    xrt_execution_failure_drop(&failure);
    xrt_locations_release(owner);
    return 0;
}

int main(int argc, char **argv) {
    CHECK(argc >= 2);
    const char *mode = argv[1];
    if (!strncmp(mode, "host-", 5)) {
        CHECK(argc == 3 && (!strcmp(argv[2], "unwind") || !strcmp(argv[2], "pending")));
        return embedded_cleanup(mode + 5, !strcmp(argv[2], "pending"));
    }
    if (!strcmp(mode, "literal-repeat") || !strcmp(mode, "string-repeat")) {
        XrRbcProgram *program = from_source(!strcmp(mode,"string-repeat") ?
            "print(\"A\\0\xc3\xa9\")\nprint(7)\nprint(\"\")\n" : "const n=7\nprint(n)\nprint(99)\n");
        for (unsigned i = 0; i < 2; ++i) {
            XrRbcOutcome *outcome = invoke(program);
            uint64_t bits = UINT64_MAX;
            CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK);
            CHECK(xr_rbc_outcome_bits(outcome, &bits) && !bits);
            xr_rbc_outcome_free(&outcome);
        }
        xr_rbc_program_destroy(program);
        return 0;
    }
    if (!strcmp(mode, "offset-source")) {
        XrRbcProgram *program = from_source("import time\n"
            "fn offsets(){\n"
            "print(time.localOffsetAt(0))\n"
            "print(time.localOffsetAt(1700000000))\n"
            "print(time.localOffsetAt(1719792000))\n"
            "const before=time.now()/1000\n"
            "const actual=time.localOffset()\n"
            "const after=time.now()/1000\n"
            "print(before)\n"
            "print(actual)\n"
            "print(after)\n"
            "}\n"
            "offsets()\n");
        for (unsigned i=0;i<2;++i) {
            XrRbcOutcome *outcome=invoke(program);CHECK(xr_rbc_outcome_status(outcome)==XR_RBC_OK);
            xr_rbc_outcome_free(&outcome);
        }
        xr_rbc_program_destroy(program);return 0;
    }
    if (!strcmp(mode, "clock-source")) {
        XrRbcProgram *program = from_source("import time\nfn check()->i64{\n"
            "const a=time.nanos()\nconst b=time.nanos()\n"
            "if(a>0 && b>=a && time.clock()>=0 && time.now()>0){return 1}\n"
            "return 0}\nprint(check())\n");
        for (unsigned i=0; i<2; ++i) {
            XrRbcOutcome *outcome = invoke(program);
            CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK);
            xr_rbc_outcome_free(&outcome);
        }
        xr_rbc_program_destroy(program);
        return 0;
    }
    if (!strcmp(mode, "source")) {
        XrRbcProgram *program = from_source(
            "fn sum(a:i64,b:i64,c:i64,d:i64)->i64{return a+b+c+d}\n"
            "fn work(n:i64)->i64{var a=1\nvar b=2\nvar i=0\n"
            "while(i<n){const t=a\na=b\nb=t\ni=i+1}\n"
            "print(sum(a,b,3,4))\nreturn a*10+b}\nprint(work(3))\n");
        XrRbcOutcome *outcome = invoke(program);
        xr_rbc_program_destroy(program);
        CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK);
        xr_rbc_outcome_free(&outcome);
        return 0;
    }
    char path[401];
    memset(path, 'p', sizeof(path));
    memcpy(path + sizeof(path) - 9, "\xc3\xa9\n\"\\.xr", 8);
    path[sizeof(path) - 1] = 0;
    if (!strcmp(mode, "panic-div") || !strcmp(mode, "panic-rem") || !strcmp(mode, "panic-bad-sink"))
        return report_panic(path, !strcmp(mode, "panic-rem") ? 421u : 420u,
            !strcmp(mode, "panic-bad-sink"), argc == 2 || strcmp(argv[2], "outcome-first") != 0);
    if (!strcmp(mode, "nested") || !strcmp(mode,"nested-string"))
        nested_execution(path,!strcmp(mode,"nested-string"), argc == 3 ? (unsigned)strtoul(argv[2],NULL,10) : 0);
    else {
        bool string_output = !strncmp(mode,"string-",7);
        const char *kind = string_output ? mode+7 : mode;
        bool literal = !strcmp(kind, "literal-failure");
        bool source_case = literal || !strcmp(kind, "source-failure");
        bool point = !strcmp(kind, "point"), known = strcmp(kind, "unknown") != 0;
        XrRbcProgram *program = source_case ?
            from_source(literal ? "const n=7\nprint(n)\nprint(99)\n" : string_output ?
                "fn fail()->i64{\nprint(\"A\\0\xc3\xa9\")\nreturn 1}\nprint(fail())\n" :
                "fn fail()->i64{\nprint(42)\nreturn 1}\nprint(fail())\n") :
            from_lir(path, known, point, false, string_output);
        check_print_location(program, source_case ? NULL : path, known, point);
        XrRbcExecution *execution = prepare(program);
        prepare_output(kind);
        if (argc == 2 || strcmp(argv[2], "outcome-first")) xr_rbc_program_destroy(program);
        (void)xr_rbc_execution_run(execution);
    }
    return 2;
}
