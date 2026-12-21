/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_win_command_line.h - Windows command lines read and written as text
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

/* Windows starts a .bat or .cmd file through its command interpreter, which
 * reads the arguments again by rules of its own. No quoting protects them, so
 * such a file cannot be started as a program. A path may end in dots and
 * spaces that the system ignores. */
static inline bool xr_win_batch_file(const uint16_t *path, size_t length) {
    while (length && (path[length - 1] == '.' || path[length - 1] == ' ')) --length;
    if (length < 4 || path[length - 4] != '.') return false;
    char tail[3];
    for (size_t i = 0; i < 3; ++i) {
        const uint16_t unit = path[length - 3 + i];
        tail[i] = unit < 128 ? (char)(unit >= 'A' && unit <= 'Z' ? unit + ('a' - 'A') : unit) : 0;
    }
    return (tail[0] == 'b' && tail[1] == 'a' && tail[2] == 't') ||
        (tail[0] == 'c' && tail[1] == 'm' && tail[2] == 'd');
}
#endif // XR_WIN_COMMAND_LINE_H
