/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_win_command_line.h - Program arguments of a Windows command line
 *
 * KEY CONCEPT:
 *   Windows hands a process one line of text. A program whose C entry point
 *   receives narrow arguments has already lost what its code page cannot hold,
 *   so the arguments are split here from the original UTF-16 line, by the
 *   same rules as the C runtime.
 */
#ifndef XR_WIN_COMMAND_LINE_H
#define XR_WIN_COMMAND_LINE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Writes every argument after the program name to OUTPUT, each followed by a
 * NUL, and returns the units written. OUTPUT holds COUNT + 1 units and does
 * not overlap LINE. A backslash escapes only in a run that ends at a quote. */
static inline size_t xr_win_command_line_split(const uint16_t *line, size_t count, uint16_t *output) {
    size_t at = 0, used = 0;
    bool quoted = false;
    for (; at < count && (quoted || (line[at] != ' ' && line[at] != '\t')); ++at)
        if (line[at] == '"') quoted = !quoted;
    for (;;) {
        while (at < count && (line[at] == ' ' || line[at] == '\t')) ++at;
        if (at == count) return used;
        quoted = false;
        for (; at < count && (quoted || (line[at] != ' ' && line[at] != '\t'));) {
            size_t slashes = 0;
            while (at < count && line[at] == '\\') { ++at; ++slashes; }
            const bool quote = at < count && line[at] == '"';
            for (size_t i = quote ? slashes / 2 : slashes; i; --i) output[used++] = '\\';
            if (!quote) {
                if (!slashes) output[used++] = line[at++];
                continue;
            }
            ++at;
            if (slashes & 1) output[used++] = '"';
            else if (quoted && at < count && line[at] == '"') { output[used++] = '"'; ++at; }
            else quoted = !quoted;
        }
        output[used++] = 0;
    }
}
#endif // XR_WIN_COMMAND_LINE_H
