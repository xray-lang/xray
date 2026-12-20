/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#include "shared/xr_win_command_line.h"
#include "shared/xr_wtf8_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr,"%d: %s\n",__LINE__,#test); exit(1); } } while (0)

static size_t widen(const char *text, uint16_t *output) {
    size_t count = strlen(text);
    for (size_t i = 0; i < count; ++i) output[i] = (unsigned char)text[i];
    return count;
}

/* EXPECTED lists the arguments, each ended by a vertical bar. */
static void check_split(const char *line, const char *expected) {
    uint16_t input[128], output[129];
    size_t count = widen(line, input);
    size_t used = xr_win_command_line_split(input, count, output);
    char text[129];
    CHECK(used <= count + 1);
    for (size_t i = 0; i < used; ++i) text[i] = output[i] ? (char)output[i] : '|';
    text[used] = 0;
    if (strcmp(text, expected)) fprintf(stderr, "%s -> %s, expected %s\n", line, text, expected);
    CHECK(!strcmp(text, expected));
}

static void command_lines(void) {
    check_split("", "");
    check_split("program", "");
    check_split("program   ", "");
    check_split("\"C:\\a b\\program.exe\" one\ttwo  three", "one|two|three|");
    check_split("p \"\"", "|");
    check_split("p \"a b\" \"\" c", "a b||c|");
    check_split("p a\"b c\"d", "ab cd|");
    check_split("p \"a", "a|");
    /* Backslashes are ordinary unless a quote follows their run. */
    check_split("p C:\\dir\\file \\\\server\\x", "C:\\dir\\file|\\\\server\\x|");
    check_split("p a\\\"b", "a\"b|");
    check_split("p \"dir\\\\\" x", "dir\\|x|");
    check_split("p a\\\\\\\"b c", "a\\\"b|c|");
    /* Two quotes inside a quoted part stand for one. */
    check_split("p \"a\"\"b\" c", "a\"b|c|");
}

static bool batch(const char *path) {
    uint16_t units[64];
    return xr_win_batch_file(units, widen(path, units));
}

static void batch_files(void) {
    CHECK(batch("run.bat") && batch("C:\\x\\RUN.Cmd") && batch("run.bat. . ") && batch(".cmd"));
    CHECK(!batch("run.exe") && !batch("bat") && !batch("runbat") && !batch("run.bat.exe") && !batch("") && !batch("run.bats"));
    const uint16_t wide[] = {'x', '.', 'b' + 0x100, 'a', 't'};
    CHECK(!xr_win_batch_file(wide, 5));
}

static void check_wtf8(const uint16_t *units, size_t count, const char *expected, size_t length) {
    char output[16];
    CHECK(length <= sizeof(output) && xr_wtf8_from_utf16(units, count, NULL) == length);
    CHECK(xr_wtf8_from_utf16(units, count, output) == length && !memcmp(output, expected, length));
}

static void host_units(void) {
    const uint16_t plain[] = {'a', 0, 0x7F, 0x80, 0x7FF, 0x800, 0xFFFF};
    check_wtf8(plain, 7, "a\0\x7F\xC2\x80\xDF\xBF\xE0\xA0\x80\xEF\xBF\xBF", 13);
    const uint16_t pair[] = {0xD800, 0xDC00, 0xDBFF, 0xDFFF};
    check_wtf8(pair, 4, "\xF0\x90\x80\x80\xF4\x8F\xBF\xBF", 8);
    /* A half without its other half keeps a form that no UTF-8 text has. */
    const uint16_t halves[] = {0xDC00, 0xD800, 'x', 0xD800};
    check_wtf8(halves, 4, "\xED\xB0\x80\xED\xA0\x80x\xED\xA0\x80", 10);
    check_wtf8(halves, 0, "", 0);
}

int main(void) {
    command_lines();
    batch_files();
    host_units();
    return 0;
}
