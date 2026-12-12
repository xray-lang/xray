/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * fuzz_lexer.c - Fuzzing harness for the lexer
 *
 * Build the fuzz_lexer target with ENABLE_FUZZING.
 *
 * Run:
 *   ./fuzz_lexer corpus/ -max_len=4096
 */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "base/xmalloc.h"
#include "../unit/frontend/lexer_fixture_owner.h"

/*
 * libFuzzer entry point
 * Called repeatedly with mutated input data
 */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    /* Skip empty input */
    if (size == 0 || size == SIZE_MAX) {
        return 0;
    }

    /* Create null-terminated string from fuzzer input */
    char *input = xr_malloc(size + 1);
    if (!input) {
        return 0;
    }
    memcpy(input, data, size);
    input[size] = '\0';

    /* Initialize scanner */
    lexer_fixture_open();
    Scanner scanner;
    lexer_scanner_open(&scanner, input, false);

    /* Scan all tokens until EOF or error */
    Token token;
    int token_count = 0;
    const int max_tokens = 100000; /* Prevent infinite loops */

    do {
        token = xr_scanner_scan(&scanner);
        token_count++;

        /* Safety: prevent runaway scanning */
        if (token_count > max_tokens) {
            break;
        }
    } while (token.type != TK_EOF && token.type != TK_ERROR);

    lexer_fixture_close();
    xr_free(input);
    return 0;
}

#ifdef FUZZ_STANDALONE
/*
 * Standalone mode for testing without libFuzzer
 * Usage: ./fuzz_lexer_standalone < input.txt
 */
#include <stdio.h>

int main(int argc, char **argv) {
    /* Read from stdin or file */
    FILE *f = stdin;
    if (argc > 1) {
        f = fopen(argv[1], "rb");
        if (!f) {
            perror("fopen");
            return 1;
        }
    }

    /* Read entire input */
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    uint8_t *data = malloc(size);
    if (!data) {
        fclose(f);
        return 1;
    }
    fread(data, 1, size, f);

    if (f != stdin) {
        fclose(f);
    }

    /* Run fuzzer */
    int result = LLVMFuzzerTestOneInput(data, size);

    free(data);
    printf("Lexer processed %ld bytes successfully\n", size);
    return result;
}
#endif
