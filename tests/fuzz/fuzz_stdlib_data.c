/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * fuzz_stdlib_data.c - Fuzzing harness for pure-Xray data parsers
 *
 * KEY CONCEPT:
 *   One program per parser is compiled once and reads its text from a file, so
 *   an iteration costs a parse and not a compilation of the library.
 *
 * The first input byte selects the stdlib parser:
 *   0: csv.parseReport
 *   1: toml.parseReport
 *   2: xml.parseReport
 *   3: yaml.parseReport
 */

#include "lir/xlir_source.h"
#include "vm/register/xrbc_lir.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define XR_STDLIB_DATA_FUZZ_MAX_INPUT 4096
#define XR_STDLIB_DATA_FUZZ_PARSERS 4

/* More records than bytes in the largest input, so the limit never ends a run. */
static const char *const parser_sources[XR_STDLIB_DATA_FUZZ_PARSERS] = {
    "import csv\nimport io\nimport path\nconst result = try! csv.parseReport(try! io.readFile(path.Path(\"%s\")), maxRecords: 8192)\n",
    "import io\nimport path\nimport toml\nconst result = toml.parseReport(try! io.readFile(path.Path(\"%s\")))\n",
    "import io\nimport path\nimport xml\nconst result = xml.parseReport(try! io.readFile(path.Path(\"%s\")))\n",
    "import io\nimport path\nimport yaml\nconst result = yaml.parseReport(try! io.readFile(path.Path(\"%s\")))\n",
};

static XrRbcProgram *programs[XR_STDLIB_DATA_FUZZ_PARSERS];
static char directory[] = "/tmp/xray-stdlib-fuzz-XXXXXX";
static char text_path[sizeof(directory) + 16];
static char source_path[sizeof(directory) + 16];

static _Noreturn void setup_failed(const char *what) {
    fprintf(stderr, "fuzz_stdlib_data: %s\n", what);
    exit(2);
}

static void write_file(const char *path, const char *data, size_t size) {
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(data, 1, size, file) != size || fclose(file) != 0)
        setup_failed("cannot write a temporary file");
}

static void retire(void) {
    for (unsigned i = 0; i < XR_STDLIB_DATA_FUZZ_PARSERS; ++i) xr_rbc_program_destroy(programs[i]);
    (void) remove(text_path);
    (void) remove(source_path);
    (void) rmdir(directory);
}

static void prepare_directory(void) {
    if (text_path[0]) return;
    if (!mkdtemp(directory)) setup_failed("cannot create a temporary directory");
    snprintf(text_path, sizeof(text_path), "%s/input", directory);
    snprintf(source_path, sizeof(source_path), "%s/parse.xr", directory);
    if (atexit(retire) != 0) setup_failed("cannot register the cleanup");
}

static XrRbcProgram *compile_parser(unsigned parser) {
    char source[512];
    const int length = snprintf(source, sizeof(source), parser_sources[parser], text_path);
    if (length < 0 || (size_t) length >= sizeof(source)) setup_failed("the temporary path is too long");
    write_file(source_path, source, (size_t) length);

    const XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK)
        setup_failed("cannot prepare the compiler");
    const XrLirSourceRequest request = {
        .resources = resources,
        .entry_path = source_path,
        .stdlib_path = XRAY_FUZZ_STDLIB,
        .target = XR_XIR_HOST_TARGET,
        .overflow_checks = XR_OVERFLOW_CHECKS_OFF,
    };
    XrLirLowered lowered = {0};
    XrLirSourceFailure failure = {0};
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    const XrLirSourceStatus status = xr_lir_compile_source(&request, &lowered, &failure);
    if (status != XR_LIR_SOURCE_OK) {
        fprintf(stderr, "%s", source);
        fprintf(stderr, "%d:%d: %s\n", failure.source.line, failure.source.column,
            status == XR_LIR_SOURCE_LOWER_FAILED ? failure.lower.diagnostic.message : failure.source.message);
        setup_failed("cannot compile the program that calls the parser");
    }
    if (xr_rbc_compile(lowered.entry.module, lowered.entry, &program, &diagnostic) != XR_RBC_COMPILE_OK) {
        fprintf(stderr, "%s%s\n", source, diagnostic.message);
        setup_failed("cannot load the program that calls the parser");
    }
    xr_lir_source_failure_free(&failure);
    xr_lir_lowered_free(&lowered);
    xr_compile_resources_release(resources);
    return program;
}

/* Text that a string can hold: bytes outside ASCII become printable ones. */
static size_t project_text(const uint8_t *data, size_t size, char *text) {
    for (size_t i = 0; i < size; ++i) {
        const uint8_t byte = data[i];
        const bool kept = byte == '\n' || byte == '\r' || byte == '\t' || (byte >= 0x20 && byte <= 0x7e);
        text[i] = (char) (kept ? byte : 0x20 + byte % 0x5f);
    }
    return size;
}

static bool run_parser(XrRbcProgram *program) {
    XrRbcExecution *execution = NULL;
    if (xr_rbc_program_prepare(program, NULL, 0, &execution) != XR_RBC_OK) return false;
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    const XrRbcStatus status = xr_rbc_outcome_status(outcome);
    const bool retired = xr_rbc_execution_free(&execution) == XR_OS_IO_OK;
    xr_rbc_outcome_free(&outcome);
    return retired && status == XR_RBC_OK;
}

/* A report collects every mistake of the text, so an error that leaves the
 * parser is a finding just like a crash. libFuzzer's own time limit covers a
 * parse that does not end. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size <= 1 || size > XR_STDLIB_DATA_FUZZ_MAX_INPUT)
        return 0;

    const unsigned parser = data[0] % XR_STDLIB_DATA_FUZZ_PARSERS;
    prepare_directory();
    if (!programs[parser]) programs[parser] = compile_parser(parser);

    static char text[XR_STDLIB_DATA_FUZZ_MAX_INPUT];
    write_file(text_path, text, project_text(data + 1, size - 1, text));

    if (!run_parser(programs[parser])) {
#ifdef FUZZ_STANDALONE
        return 1;
#else
        abort();
#endif
    }
    return 0;
}

#ifdef FUZZ_STANDALONE
static uint8_t *read_all(FILE *f, size_t *out_size) {
    size_t cap = 4096;
    size_t len = 0;
    uint8_t *data = (uint8_t *) malloc(cap);
    if (!data)
        return NULL;

    for (;;) {
        if (len == cap) {
            if (cap > SIZE_MAX / 2) {
                free(data);
                return NULL;
            }
            cap *= 2;
            uint8_t *grown = (uint8_t *) realloc(data, cap);
            if (!grown) {
                free(data);
                return NULL;
            }
            data = grown;
        }
        size_t n = fread(data + len, 1, cap - len, f);
        len += n;
        if (n == 0)
            break;
    }

    *out_size = len;
    return data;
}

int main(int argc, char **argv) {
    FILE *f = stdin;
    if (argc > 1) {
        f = fopen(argv[1], "rb");
        if (!f) {
            perror("fopen");
            return 1;
        }
    }

    size_t size = 0;
    uint8_t *data = read_all(f, &size);
    if (f != stdin)
        fclose(f);
    if (!data)
        return 1;

    int result = LLVMFuzzerTestOneInput(data, size);
    free(data);
    if (result == 0)
        printf("Stdlib data parser processed %zu bytes successfully\n", size);
    return result;
}
#endif
