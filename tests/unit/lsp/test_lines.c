/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * test_lines.c - Places of the compiler and of the protocol name the same character
 */
#include "app/lsp/xlsp_source_lines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#include "xir_sdk_resource_test.h"

static XrCompileResources *resources;
static XlspSourceLines *table(const char *text) {
    XlspSourceLines *lines = NULL;
    CHECK(xlsp_source_lines_new(resources, text, strlen(text), &lines) == XR_COMPILE_RESOURCE_OK);
    return lines;
}
static void both_ways(const XlspSourceLines *lines, uint32_t row, uint32_t unit, int line, int column, size_t offset) {
    XlspSourceCursor cursor = {0};
    CHECK(xlsp_source_lines_cursor(lines, (XrLspPosition){row, unit}, &cursor) == XR_XIR_OK);
    if (cursor.line != line || cursor.column != column || cursor.offset != offset)
        fprintf(stderr, "%u:%u is %d:%d at %zu\n", row, unit, cursor.line, cursor.column, cursor.offset);
    CHECK(cursor.line == line && cursor.column == column && cursor.offset == offset);
    XrLspPosition position = {99, 99};
    CHECK(xlsp_source_lines_position(lines, line, column, &position) == XR_XIR_OK);
    CHECK(position.line == row && position.character == unit);
    size_t found = 0;
    CHECK(xlsp_source_lines_offset(lines, line, column, &found) == XR_XIR_OK && found == offset);
}
/* An emoji has four bytes and two units, a Chinese character three bytes and one. */
static void units(void) {
    XlspSourceLines *lines = table("a\xf0\x9f\x98\x80\xc3\xa9\r\n\xe4\xb8\xad\rB\n");
    both_ways(lines, 0, 0, 1, 1, 0);
    both_ways(lines, 0, 1, 1, 2, 1);
    both_ways(lines, 0, 3, 1, 6, 5);
    both_ways(lines, 0, 4, 1, 8, 7);
    both_ways(lines, 1, 0, 2, 1, 9);
    both_ways(lines, 1, 1, 2, 4, 12);
    /* A lone carriage return ends a line for the editor only. */
    both_ways(lines, 2, 0, 2, 5, 13);
    both_ways(lines, 2, 1, 2, 6, 14);
    both_ways(lines, 3, 0, 3, 1, 15);
    xlsp_source_lines_free(lines);
}
/* The protocol lets a client name a place behind the end, which means the end. */
static void behind_the_end(void) {
    XlspSourceLines *lines = table("ab\r\ncd");
    XlspSourceCursor cursor = {0};
    const struct { XrLspPosition position; int line, column; } places[] = {
        {{0, 2}, 1, 3}, {{0, 9}, 1, 3}, {{0, UINT32_MAX}, 1, 3}, {{1, 7}, 2, 3}, {{2, 0}, 2, 3}, {{UINT32_MAX, UINT32_MAX}, 2, 3}};
    for (size_t i = 0; i < sizeof(places) / sizeof(*places); ++i) {
        CHECK(xlsp_source_lines_cursor(lines, places[i].position, &cursor) == XR_XIR_OK);
        CHECK(cursor.line == places[i].line && cursor.column == places[i].column);
    }
    xlsp_source_lines_free(lines);
}
static void names(void) {
    const char *text = "add(x_1)";
    XlspSourceLines *lines = table(text);
    const struct { uint32_t unit; size_t offset; } carets[] = {{0, 0}, {2, 2}, {3, 2}, {4, 4}, {7, 6}, {8, 8}};
    for (size_t i = 0; i < sizeof(carets) / sizeof(*carets); ++i) {
        XlspSourceCursor cursor = {0};
        CHECK(xlsp_source_lines_name(lines, (XrLspPosition){0, carets[i].unit}, &cursor) == XR_XIR_OK);
        CHECK(cursor.offset == carets[i].offset && cursor.column == (int)carets[i].offset + 1);
    }
    xlsp_source_lines_free(lines);
}
static void no_such_place(void) {
    XlspSourceLines *lines = table("\xf0\x9f\x98\x80\nb");
    const XlspSourceCursor untouched = {7, 7, 7};
    XlspSourceCursor cursor = untouched;
    CHECK(xlsp_source_lines_cursor(lines, (XrLspPosition){0, 1}, &cursor) == XR_XIR_BAD_STRUCTURE);
    CHECK(!memcmp(&cursor, &untouched, sizeof(cursor)));
    const int places[][2] = {{0, 1}, {1, 0}, {3, 1}, {1, 3}, {1, 7}, {2, 3}};
    for (size_t i = 0; i < sizeof(places) / sizeof(*places); ++i) {
        XrLspPosition position = {5, 5};
        CHECK(xlsp_source_lines_position(lines, places[i][0], places[i][1], &position) == XR_XIR_BAD_STRUCTURE);
        CHECK(position.line == 5 && position.character == 5);
    }
    xlsp_source_lines_free(lines);
    lines = table("");
    both_ways(lines, 0, 0, 1, 1, 0);
    xlsp_source_lines_free(lines);
    CHECK(xlsp_source_lines_cursor(NULL, (XrLspPosition){0, 0}, &cursor) == XR_XIR_BAD_STRUCTURE);
}
static void refused_allocation(void) {
    XlspSourceLines *lines = NULL;
    runtime_fail_at = runtime_attempts;
    CHECK(xlsp_source_lines_new(resources, "a\nb", 3, &lines) == XR_COMPILE_RESOURCE_OUT_OF_MEMORY && !lines);
    runtime_fail_at = SIZE_MAX;
}
int main(void) {
    (void)sdk_fixture_malloc; (void)sdk_fixture_free; (void)sdk_stats;
    resources = sdk_ledger(&sdk_unlimited);
    units();
    behind_the_end();
    names();
    no_such_place();
    refused_allocation();
    xr_compile_resources_release(resources);
    CHECK(!runtime_live && !runtime_bytes);
    return 0;
}
