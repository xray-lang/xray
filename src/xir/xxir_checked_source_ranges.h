/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Private Source coordinates for the top-level Checked Library owner.
 */
#ifndef XXIR_CHECKED_SOURCE_RANGES_H
#define XXIR_CHECKED_SOURCE_RANGES_H
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct XirCheckedSourceRange {
    uint32_t function, point;
    uint32_t line, column, end_line, end_column;
} XirCheckedSourceRange;

typedef struct XirCheckedSourceRanges {
    XirCheckedSourceRange *rows;
    uint32_t count;
} XirCheckedSourceRanges;

/* Point zero denotes the declaration. Other points index final instructions plus one. */
static inline bool xir_checked_source_range_valid(const XirCheckedSourceRange *row) {
    if (!row->line || !row->column || row->line > (uint32_t)INT_MAX ||
        row->column > (uint32_t)INT_MAX)
        return false;
    if (!row->end_line)
        return !row->end_column;
    return row->end_line <= (uint32_t)INT_MAX && row->end_column <= (uint32_t)INT_MAX &&
        row->end_column && (row->end_line > row->line ||
            (row->end_line == row->line && row->end_column >= row->column));
}

/* Return the first row for this function, or its insertion index. */
static inline uint32_t xir_checked_source_range_begin(const XirCheckedSourceRanges *ranges,
    uint32_t function) {
    uint32_t begin = 0, end = ranges->count;
    while (begin < end) {
        uint32_t middle = begin + (end - begin) / 2;
        if (ranges->rows[middle].function < function)
            begin = middle + 1;
        else
            end = middle;
    }
    return begin;
}
#endif // XXIR_CHECKED_SOURCE_RANGES_H
