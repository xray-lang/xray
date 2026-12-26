/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_fmt_comment_guard.c - A refused result leaves the file alone
 *
 * The formatter has no known program that it would refuse, so the refusal is
 * put in here. The command has to name the file and the line, keep the file as
 * it is, report failure and still format the other files.
 */
#include "frontend/format/xfmt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int refused_line;
static XrFmtStatus refusal;
static XrFmtStatus format_or_refuse(XrCompileState *state, AstNode *ast, const XrFmtConfig *config,
    XrFmtOutput *output) {
    if (!refused_line) return xr_compile_format_ast(state, ast, config, output);
    output->refused_line = refused_line;
    refused_line = 0;    /* the next file formats */
    return refusal;
}
#define xr_compile_format_ast format_or_refuse
#include "app/cli/xcmd_fmt.c"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

static void write_file(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    CHECK(file && fwrite(text, 1, strlen(text), file) == strlen(text));
    CHECK(!fclose(file));
}
static void check_file(const char *path, const char *text) {
    char bytes[256];
    FILE *file = fopen(path, "rb");
    CHECK(file);
    size_t length = fread(bytes, 1, sizeof(bytes), file);
    CHECK(!fclose(file));
    CHECK(length == strlen(text) && !memcmp(bytes, text, length));
}
static int format_files(const char **paths, int count) {
    XrCliInvocation invocation = {0};
    invocation.positionals = paths;
    invocation.positional_count = count;
    return cmd_fmt(&invocation);
}

int main(void) {
    static const char first[] = "print( 1 ) // one\n", second[] = "print( 2 ) // two\n";
    const char *paths[] = {"comment_guard_first.xr", "comment_guard_second.xr"};
    static const XrFmtStatus refusals[] = {XR_FMT_COMMENTS_DIFFER, XR_FMT_CODE_DIFFERS};
    for (int i = 0; i < 2; ++i) {
        write_file(paths[0], first);
        write_file(paths[1], second);
        refused_line = 1;
        refusal = refusals[i];
        CHECK(format_files(paths, 2) == XR_CLI_EXIT_FAIL);
        check_file(paths[0], first);
        check_file(paths[1], "print(2)  // two\n");
    }
    CHECK(format_files(paths, 2) == XR_CLI_EXIT_OK);
    check_file(paths[0], "print(1)  // one\n");
    CHECK(!remove(paths[0]) && !remove(paths[1]));
    puts("a refused file keeps its text and the others are formatted PASS");
    return 0;
}
