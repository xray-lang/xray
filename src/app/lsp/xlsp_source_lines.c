/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_lines.c - The start of every line of a text
 */
#include "xlsp_source_lines.h"
#include "../../base/xchecks.h"
#include "../../shared/xr_utf8_core.h"
#include <limits.h>

/* One line of the protocol. Several of them form one line of the compiler when
 * lone carriage returns divide it. */
typedef struct LineStart {
    uint32_t offset;
    uint32_t source_line;   // Of the compiler, counted from zero
    uint32_t source_offset; // Where that line starts
} LineStart;
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4200) /* C11 flexible array member */
#endif
struct XlspSourceLines {
    const char *text;
    size_t length, count;
    LineStart starts[];
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

/* The length of the line break here, or zero. CRLF is one break. */
static size_t line_break(const char *text, size_t length, size_t offset) {
    if (offset == length) return 0;
    if (text[offset] == '\n') return 1;
    if (text[offset] != '\r') return 0;
    return offset + 1 < length && text[offset + 1] == '\n' ? 2 : 1;
}
static size_t line_count(const char *text, size_t length) {
    size_t count = 1;
    for (size_t i = 0; i < length;) {
        size_t width = line_break(text, length, i);
        count += width != 0;
        i += width ? width : 1;
    }
    return count;
}
XR_FUNC XrCompileResourceStatus xlsp_source_lines_new(XrCompileResources *resources, const char *text, size_t length, XlspSourceLines **output) {
    XR_DCHECK(resources && text && output && !*output, "a line table needs a text");
    if (length > INT_MAX) return XR_COMPILE_RESOURCE_OVERFLOW;
    size_t count = line_count(text, length);
    XlspSourceLines *lines = NULL;
    XrCompileResourceStatus status = xr_compile_resources_alloc(resources,
        sizeof(*lines) + count * sizeof(lines->starts[0]), (void **)&lines);
    if (status != XR_COMPILE_RESOURCE_OK) return status;
    *lines = (XlspSourceLines){.text = text, .length = length, .count = count};
    LineStart start = {0};
    size_t at = 0;
    lines->starts[at++] = start;
    for (size_t i = 0; i < length;) {
        size_t width = line_break(text, length, i);
        i += width ? width : 1;
        if (!width) continue;
        start.offset = (uint32_t)i;
        if (text[i - 1] == '\n') {
            ++start.source_line;
            start.source_offset = (uint32_t)i;
        }
        lines->starts[at++] = start;
    }
    XR_DCHECK(at == count, "both passes see the same lines");
    *output = lines;
    return XR_COMPILE_RESOURCE_OK;
}
XR_FUNC void xlsp_source_lines_free(XlspSourceLines *lines) {
    xr_compile_resources_free(lines);
}

/* The first protocol line that belongs to the line of the compiler. */
static const LineStart *line_find(const XlspSourceLines *lines, int line) {
    size_t low = 0, high = lines->count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (lines->starts[middle].source_line < (uint32_t)(line - 1)) low = middle + 1;
        else high = middle;
    }
    return low < lines->count && lines->starts[low].source_line == (uint32_t)(line - 1) ? &lines->starts[low] : NULL;
}
static bool line_step(const XlspSourceLines *lines, size_t offset, XrUtf8Step *step) {
    *step = xr_utf8_core_decode_step((const uint8_t *)lines->text + offset, lines->length - offset);
    return step->error == XR_UTF8_OK;
}
static uint32_t line_units(uint32_t scalar) {
    return scalar > UINT32_C(0xffff) ? 2 : 1;
}
/* The offset of a place together with its protocol line. */
static XrXirStatus line_locate(const XlspSourceLines *lines, int line, int column, const LineStart **start, size_t *offset) {
    if (!lines || line <= 0 || column <= 0) return XR_XIR_BAD_STRUCTURE;
    const LineStart *found = line_find(lines, line), *end = lines->starts + lines->count;
    if (!found || (size_t)(column - 1) > lines->length - found->source_offset) return XR_XIR_BAD_STRUCTURE;
    size_t target = found->source_offset + (size_t)(column - 1);
    while (found + 1 < end && found[1].offset <= target) {
        if (found[1].source_line != found->source_line) return XR_XIR_BAD_STRUCTURE;
        ++found;
    }
    *start = found;
    *offset = target;
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xlsp_source_lines_position(const XlspSourceLines *lines, int line, int column, XrLspPosition *output) {
    const LineStart *start = NULL;
    size_t target = 0;
    XrXirStatus status = line_locate(lines, line, column, &start, &target);
    if (status != XR_XIR_OK) return status;
    uint32_t units = 0;
    for (size_t i = start->offset; i < target;) {
        XrUtf8Step step;
        if (line_break(lines->text, lines->length, i) || !line_step(lines, i, &step) || step.consumed > target - i)
            return XR_XIR_BAD_STRUCTURE;
        units += line_units(step.scalar);
        i += step.consumed;
    }
    *output = (XrLspPosition){(uint32_t)(start - lines->starts), units};
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xlsp_source_lines_offset(const XlspSourceLines *lines, int line, int column, size_t *output) {
    const LineStart *start = NULL;
    return line_locate(lines, line, column, &start, output);
}
XR_FUNC XrXirStatus xlsp_source_lines_cursor(const XlspSourceLines *lines, XrLspPosition position, XlspSourceCursor *output) {
    if (!lines) return XR_XIR_BAD_STRUCTURE;
    bool behind = position.line >= lines->count;
    const LineStart *start = &lines->starts[behind ? lines->count - 1 : position.line];
    size_t i = start->offset;
    for (uint32_t units = 0; behind || units < position.character;) {
        if (i == lines->length || line_break(lines->text, lines->length, i)) break;
        XrUtf8Step step;
        if (!line_step(lines, i, &step)) return XR_XIR_BAD_STRUCTURE;
        units += line_units(step.scalar);
        if (!behind && units > position.character) return XR_XIR_BAD_STRUCTURE;
        i += step.consumed;
    }
    *output = (XlspSourceCursor){(int)start->source_line + 1, (int)(i - start->source_offset) + 1, i};
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xlsp_source_lines_name(const XlspSourceLines *lines, XrLspPosition position, XlspSourceCursor *output) {
    XlspSourceCursor cursor;
    XrXirStatus status = xlsp_source_lines_cursor(lines, position, &cursor);
    if (status != XR_XIR_OK) return status;
    bool before = cursor.column > 1 && xlsp_source_name_byte(lines->text[cursor.offset - 1]);
    bool here = cursor.offset < lines->length && xlsp_source_name_byte(lines->text[cursor.offset]);
    if (before && !here) {
        --cursor.column;
        --cursor.offset;
    }
    *output = cursor;
    return XR_XIR_OK;
}
