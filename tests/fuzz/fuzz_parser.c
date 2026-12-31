/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * fuzz_parser.c - Fuzzing harness for the lexer and the parser
 *
 * KEY CONCEPT:
 *   The parser recovers from mistakes, so it reads every token of an input.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "base/xarena.h"
#include "base/xmalloc.h"
#include "frontend/parser/xparse.h"
#include "frontend/parser/xast_api.h"
#include "toolchain/xcompiler_arena_backing.h"
#include "toolchain/xcompiler_session.h"

static void parse_input(XrCompilerSession *session, const char *input) {
    XrArenaBacking backing = {0};
    XrCompileState *state = xr_compile_session_compile_state(session);
    if (xr_compiler_arena_state_backing(state, &backing) != XR_ARENA_OK)
        return;

    XrArena arena = {0};
    Parser parser = {0};
    if (xr_arena_open(&arena, XR_ARENA_SEGMENT_SIZE, &backing) == XR_ARENA_OK &&
        xr_compile_parser_open(&parser, session, input, "<fuzz>", &arena) == XR_PARSE_OK) {
        AstNode *program = NULL;
        XrParseStatus status = xr_compile_parse_recoverable(&parser, &program);
        if ((status == XR_PARSE_OK || status == XR_PARSE_RECOVERED) != (program != NULL))
            abort();
        xr_program_destroy(program);
    }
    xr_arena_destroy(&arena);
}

/*
 * libFuzzer entry point
 * Called repeatedly with mutated input data
 */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    /* Skip empty input */
    if (size == 0) {
        return 0;
    }

    /* Limit input size to prevent memory exhaustion */
    if (size > 65536) {
        return 0;
    }

    /* Create null-terminated string from fuzzer input */
    char *input = xr_malloc(size + 1);
    if (!input) {
        return 0;
    }
    memcpy(input, data, size);
    input[size] = '\0';

    const XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrCompileResources *resources = NULL;
    if (xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK) {
        XrCompilerSession *session = NULL;
        if (xr_compile_session_new(resources, &session) == XR_COMPILE_RESOURCE_OK) {
            parse_input(session, input);
            xr_compile_session_free(session);
        }
        xr_compile_resources_release(resources);
    }
    xr_free(input);
    return 0;
}
