/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xsemver.c - Validation of version text
 */
#include "xsemver.h"
#include "../base/xio_policy.inc.h"
#include <ctype.h>
#include <limits.h>

typedef struct SemVer {
    int major;
    int minor;
    int patch;
    char *prerelease;  // alpha, beta.1
    char *build;       // build.123
} SemVer;

static unsigned char character(XrIoContext *io, const char *text) {
    return ((io)->status == XR_OS_IO_OK) ? (unsigned char)*text : 0;
}
static const char *skip_whitespace(XrIoContext *io, const char *text) {
    unsigned char c;
    while ((c = character(io, text)) != 0 && isspace(c)) ++text;
    return text;
}
static bool parse_number(XrIoContext *io, const char **text, int *output) {
    const char *p = *text; unsigned char c = character(io, p);
    if (!isdigit(c)) return false;
    if (c == '0' && isdigit(character(io, p + 1))) return false;
    uint32_t value = 0;
    while (isdigit(c)) {
        unsigned digit = c - '0';
        if (value > ((uint32_t)INT32_MAX - digit) / 10) return false;
        value = value * 10 + digit; c = character(io, ++p);
    }
    *text = p; *output = (int)value; return io->status == XR_OS_IO_OK;
}
static char *parse_identifier(XrIoContext *io, const char **text) {
    const char *start = *text; unsigned char c;
    while ((c = character(io, *text)) != 0 && c != '+' && (isalnum(c) || c == '.' || c == '-')) ++*text;
    if (*text == start || io->status != XR_OS_IO_OK) return NULL;
    size_t length = (size_t)(*text - start);
    if (length == SIZE_MAX) { io_status(io, XR_OS_IO_OVERFLOW); return NULL; }
    char *result = io_alloc(io, length + 1);
    if (result && io_copy(io, result, start, length) && ((io)->status == XR_OS_IO_OK)) result[length] = 0;
    if (io->status != XR_OS_IO_OK) { io_free(io, result); return NULL; }
    return result;
}
/* The existing accepted grammar includes v/V, abbreviated numeric versions,
 * optional suffixes, and whitespace. */
static bool parse_version(XrIoContext *io, const char *text, SemVer *version) {
    if (!io_clear(io, version, sizeof(*version))) return false;
    const char *p = skip_whitespace(io, text); unsigned char c = character(io, p);
    if (c == 'v' || c == 'V') ++p;
    if (!parse_number(io, &p, &version->major)) return false;
    if (character(io, p) != '.') return io->status == XR_OS_IO_OK;
    ++p;
    if (!parse_number(io, &p, &version->minor)) return false;
    if (character(io, p) == '.') {
        ++p;
        if (!parse_number(io, &p, &version->patch)) return false;
    }
    if (character(io, p) == '-') { ++p; version->prerelease = parse_identifier(io, &p); }
    if (character(io, p) == '+') { ++p; version->build = parse_identifier(io, &p); }
    p = skip_whitespace(io, p);
    return character(io, p) == 0 && io->status == XR_OS_IO_OK;
}
XR_FUNC XrOsIoStatus xr_semver_is_valid_owned(const XrOsIoPolicy *policy, const char *text, bool *output) {
    if (!io_policy_valid(policy) || !text || !output) return XR_OS_IO_BAD_ARGUMENT;
    XrIoContext io = {policy, XR_OS_IO_OK}; SemVer pending = {0};
    bool valid = parse_version(&io, text, &pending);
    io_free(&io, pending.prerelease); io_free(&io, pending.build);
    if ((&io)->status == XR_OS_IO_OK) *output = valid;
    return io.status;
}
