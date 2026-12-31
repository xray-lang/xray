/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * program_image.c - One native executable for the C output of many programs
 *
 * Usage: program_image [--cc COMPILER] [--unoptimized] -o IMAGE LIST
 *
 * LIST names one file per line, each written by `xray build -c`. The image
 * starts the program whose line number, counted from zero, is in the
 * environment variable XRAY_TEST_PROGRAM. The compiler and the linker run
 * through the driver of `xray build`, so their flags are the same, except that
 * the C compiler does not optimize when asked not to.
 */
#include "app/cli/xcli_lir.h"
#include "base/xcompile_resources.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Text {
    char *bytes;
    size_t length, capacity;
} Text;

static void fail(const char *message, const char *subject) {
    fprintf(stderr, "program_image: %s%s%s\n", message, subject ? ": " : "", subject ? subject : "");
    exit(2);
}

static void append(Text *text, const char *bytes, size_t length) {
    if (length > text->capacity - text->length) {
        size_t capacity = text->capacity ? text->capacity : 65536;
        while (capacity - text->length < length)
            capacity *= 2;
        char *grown = realloc(text->bytes, capacity);
        if (!grown) fail("out of memory", NULL);
        text->bytes = grown;
        text->capacity = capacity;
    }
    if (length) memcpy(text->bytes + text->length, bytes, length);
    text->length += length;
}

static void append_text(Text *text, const char *string) {
    append(text, string, strlen(string));
}

static Text read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) fail("cannot open", path);
    Text text = {0};
    char block[16384];
    size_t count;
    while ((count = fread(block, 1, sizeof(block), file)) > 0)
        append(&text, block, count);
    if (ferror(file)) fail("cannot read", path);
    fclose(file);
    append(&text, "", 1);
    --text.length;
    return text;
}

static bool is_word(char c) {
    return isalnum((unsigned char) c) || c == '_';
}

static bool names(const char *word, size_t length, const char *name) {
    return length == strlen(name) && !memcmp(word, name, length);
}

/* Whether each program defines this name for itself. */
static bool own_name(const char *word, size_t length) {
    return (length > 4 && (!memcmp(word, "xrl_", 4) || !memcmp(word, "XRL_", 4))) ||
        (length > 3 && !memcmp(word, "Xrl", 3)) ||
        names(word, length, "xray_lir_entry") || names(word, length, "xrt_standalone_source_map");
}

/* Copy one program with a suffix on each name of its own. Returns whether its
 * entry takes the arguments of the process. */
static bool append_program(Text *image, const Text *program, unsigned number) {
    char suffix[24];
    (void) snprintf(suffix, sizeof(suffix), "_p%u", number);
    const char *at = program->bytes, *end = at + program->length;
    bool entry = false, arguments = false;
    while (at < end) {
        const char *start = at;
        if (*at == '"' || *at == '\'') {
            char quote = *at++;
            while (at < end && *at != quote)
                at += *at == '\\' && at + 1 < end ? 2 : 1;
            if (at < end) ++at;
            append(image, start, (size_t) (at - start));
        } else if (*at == '/' && at[1] == '*') {
            const char *close = strstr(at + 2, "*/");
            at = close ? close + 2 : end;
            append(image, start, (size_t) (at - start));
        } else if (is_word(*at)) {
            while (at < end && is_word(*at))
                ++at;
            size_t length = (size_t) (at - start);
            if (!entry && names(start, length, "main") && *at == '(') {
                entry = true;
                arguments = !strncmp(at, "(int ", 5);
                append_text(image, "xray_test_program");
                append_text(image, suffix);
            } else {
                append(image, start, length);
                if (own_name(start, length)) append_text(image, suffix);
            }
        } else {
            append(image, at++, 1);
        }
    }
    if (!entry) fail("a file has no program entry", NULL);
    append_text(image, "\n");
    return arguments;
}

int main(int argc, char **argv) {
    const char *compiler = NULL, *output = NULL, *list = NULL;
    bool unoptimized = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--cc") && i + 1 < argc) compiler = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) output = argv[++i];
        else if (!strcmp(argv[i], "--unoptimized")) unoptimized = true;
        else list = argv[i];
    }
    if (!output || !list) fail("usage: program_image [--cc COMPILER] [--unoptimized] -o IMAGE LIST", NULL);
    Text image = {0}, start = {0}, paths = read_file(list);
    append_text(&start, "\n#include <stdlib.h>\nint main(int argc, char **argv) {\n"
        "    const char *program = getenv(\"XRAY_TEST_PROGRAM\");\n"
        "    (void)argc;\n    (void)argv;\n    switch (program ? atoi(program) : -1) {\n");
    unsigned count = 0;
    for (char *path = strtok(paths.bytes, "\r\n"); path; path = strtok(NULL, "\r\n"), ++count) {
        Text program = read_file(path);
        bool arguments = append_program(&image, &program, count);
        char line[96];
        (void) snprintf(line, sizeof(line), "    case %u: return xray_test_program_p%u(%s);\n", count, count,
            arguments ? "argc, argv" : "");
        append_text(&start, line);
        free(program.bytes);
    }
    if (!count) fail("the list names no program", list);
    append_text(&start, "    default: return 125;\n    }\n}\n");
    append(&image, start.bytes, start.length);
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrCompileResources *resources = NULL;
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK) fail("no compile resources", NULL);
    XrCliNativeOptions options = {.compiler = compiler, .unoptimized = unoptimized};
    int result = xr_cli_lir_native(resources, &options, image.bytes, image.length, output);
    xr_compile_resources_release(resources);
    free(paths.bytes);
    free(start.bytes);
    free(image.bytes);
    return result;
}
