/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * cgroup_cpu.inc.c - Linux cgroup CPU bandwidth limit from procfs text.
 *
 * Pure interpretation of /proc/self/cgroup, /proc/self/mountinfo and the
 * cgroup limit files, kept apart from the reads so every host can test it.
 * The includer supplies <stdbool.h>, <stddef.h>, <stdint.h>, <string.h>,
 * <limits.h> and the check macros.
 *
 * Only an upper bound counts (cpu.max, or cfs_quota_us over cfs_period_us).
 * Shares and weights do not limit how many CPUs the process may keep busy.
 */

typedef enum XrCgroupVersion { XR_CGROUP_NONE, XR_CGROUP_V1, XR_CGROUP_V2 } XrCgroupVersion;

/* Returns the start of the next line; *end is this line's end without '\n'. */
static size_t cgroup_line(const char *text, size_t length, size_t start, size_t *end) {
    XR_DCHECK(start <= length, "a line starts inside the text");
    const char *newline = start < length ? memchr(text + start, '\n', length - start) : NULL;
    *end = newline ? (size_t)(newline - text) : length;
    return newline ? *end + 1 : length;
}

/* True when a comma-separated controller or option list names "cpu" itself,
 * not "cpuset" or "cpuacct". */
static bool cgroup_list_has_cpu(const char *list, size_t length) {
    size_t start = 0;
    while (start <= length) {
        const char *comma = start < length ? memchr(list + start, ',', length - start) : NULL;
        size_t end = comma ? (size_t)(comma - list) : length;
        if (end - start == 3 && memcmp(list + start, "cpu", 3) == 0) return true;
        if (!comma) return false;
        start = end + 1;
    }
    return false;
}

/* The CPU controller's cgroup path from /proc/self/cgroup. Each line is
 * "hierarchy-id:controllers:path". A v1 hierarchy carrying "cpu" wins over
 * the v2 line ("0::path"), because a controller is bound to one of them. */
static XrCgroupVersion cgroup_cpu_path(const char *text, size_t length, const char **path, size_t *path_length) {
    XR_DCHECK(text != NULL || length == 0, "cgroup text is required");
    XrCgroupVersion found = XR_CGROUP_NONE;
    for (size_t at = 0, end = 0, next = 0; at < length; at = next) {
        next = cgroup_line(text, length, at, &end);
        const char *line = text + at;
        size_t size = end - at;
        const char *first = memchr(line, ':', size);
        const char *second = first ? memchr(first + 1, ':', size - (size_t)(first + 1 - line)) : NULL;
        if (!second || second + 1 >= line + size || second[1] != '/') continue;
        const char *value = second + 1;
        size_t value_length = size - (size_t)(value - line);
        if (first - line == 1 && line[0] == '0' && second == first + 1) {
            *path = value; *path_length = value_length; found = XR_CGROUP_V2;
        } else if (cgroup_list_has_cpu(first + 1, (size_t)(second - first - 1))) {
            *path = value; *path_length = value_length;
            return XR_CGROUP_V1;
        }
    }
    return found;
}

/* mountinfo escapes space, tab, newline and backslash as three octal digits. */
static bool cgroup_unescape(const char *in, size_t length, char *out, size_t capacity, size_t *out_length) {
    size_t n = 0;
    for (size_t i = 0; i < length; ++n) {
        if (n + 1 >= capacity) return false;
        if (in[i] == '\\' && i + 3 < length &&
            in[i + 1] >= '0' && in[i + 1] <= '3' && in[i + 2] >= '0' && in[i + 2] <= '7' &&
            in[i + 3] >= '0' && in[i + 3] <= '7') {
            out[n] = (char)((in[i + 1] - '0') * 64 + (in[i + 2] - '0') * 8 + (in[i + 3] - '0'));
            i += 4;
        } else {
            out[n] = in[i++];
        }
    }
    out[n] = '\0';
    *out_length = n;
    return true;
}

/* Prefix on a path component boundary; "/" prefixes every absolute path. */
static bool cgroup_path_prefix(const char *path, size_t length, const char *prefix, size_t prefix_length) {
    if (prefix_length == 1 && prefix[0] == '/') return length > 0 && path[0] == '/';
    return length >= prefix_length && memcmp(path, prefix, prefix_length) == 0 &&
        (length == prefix_length || path[prefix_length] == '/');
}

/* Advances past `count` space-separated fields; false if the line ends first. */
static bool cgroup_skip_fields(const char **line, const char *end, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        const char *space = memchr(*line, ' ', (size_t)(end - *line));
        if (!space) return false;
        *line = space + 1;
    }
    return true;
}

/* One /proc/self/mountinfo line: "id parent dev root mount options
 * [optional...] - fstype source super". When it is a cgroup mount of
 * `version` whose root contains `cgroup`, writes the directory holding that
 * cgroup's limit files to `out` and returns true. */
static bool cgroup_mount_line(const char *line, size_t length, XrCgroupVersion version,
    const char *cgroup, size_t cgroup_length, char *out, size_t capacity) {
    XR_DCHECK(version == XR_CGROUP_V1 || version == XR_CGROUP_V2, "a cgroup version is required");
    XR_DCHECK(out != NULL && capacity > 1, "the directory needs an output buffer");
    const char *stop = line + length;
    if (!cgroup_skip_fields(&line, stop, 3)) return false;
    const char *root = line;
    if (!cgroup_skip_fields(&line, stop, 1)) return false;
    size_t root_length = (size_t)(line - root - 1);
    const char *mount = line;
    if (!cgroup_skip_fields(&line, stop, 1)) return false;
    size_t mount_length = (size_t)(line - mount - 1);
    const char *type = NULL;
    for (const char *p = line; p + 2 < stop; ++p)
        if (p[0] == '-' && p[1] == ' ' && p[-1] == ' ') { type = p + 2; break; }
    const char *type_end = type ? memchr(type, ' ', (size_t)(stop - type)) : NULL;
    if (!type_end) return false;
    size_t type_length = (size_t)(type_end - type);
    if (version == XR_CGROUP_V2) {
        if (type_length != 7 || memcmp(type, "cgroup2", 7) != 0) return false;
    } else {
        const char *super = type_end + 1;
        if (type_length != 6 || memcmp(type, "cgroup", 6) != 0 || !cgroup_skip_fields(&super, stop, 1) ||
            !cgroup_list_has_cpu(super, (size_t)(stop - super))) return false;
    }
    char root_path[4096];
    size_t root_size = 0;
    if (!cgroup_unescape(root, root_length, root_path, sizeof root_path, &root_size) || !root_size ||
        root_path[0] != '/' || !cgroup_path_prefix(cgroup, cgroup_length, root_path, root_size)) return false;
    const char *relative = root_size == 1 ? cgroup : cgroup + root_size;
    size_t relative_length = root_size == 1 ? cgroup_length : cgroup_length - root_size;
    /* Outside this cgroup namespace's view; this mount cannot reach it. */
    if (relative_length >= 3 && memcmp(relative, "/..", 3) == 0) return false;
    size_t written = 0;
    if (!cgroup_unescape(mount, mount_length, out, capacity, &written) ||
        written + relative_length + 1 > capacity) return false;
    memcpy(out + written, relative, relative_length);
    out[written + relative_length] = '\0';
    return true;
}

/* A decimal number at *at, at most 19 digits; advances *at past it. */
static bool cgroup_number(const char *text, size_t length, size_t *at, uint64_t *value) {
    size_t start = *at;
    uint64_t result = 0;
    while (*at < length && text[*at] >= '0' && text[*at] <= '9' && *at - start < 19)
        result = result * 10u + (uint64_t)(text[(*at)++] - '0');
    if (*at == start || (*at < length && text[*at] >= '0' && text[*at] <= '9')) return false;
    *value = result;
    return true;
}

static bool cgroup_rest_is_blank(const char *text, size_t length, size_t at) {
    for (; at < length; ++at) if (text[at] != '\n' && text[at] != ' ') return false;
    return true;
}

/* CPUs needed to spend `quota` per `period`, rounded up; 0 for a bad period. */
static unsigned cgroup_ceil_cpus(uint64_t quota, uint64_t period) {
    if (!period || !quota) return 0;
    uint64_t cpus = quota / period + (quota % period != 0);
    return cpus > UINT_MAX ? UINT_MAX : (unsigned)cpus;
}

/* cpu.max: "max <period>" (no limit, *cpus = 0) or "<quota> <period>". */
static bool cgroup_v2_cpus(const char *text, size_t length, unsigned *cpus) {
    size_t at = 0;
    uint64_t quota = 0, period = 0;
    bool unlimited = length >= 3 && memcmp(text, "max", 3) == 0;
    if (unlimited) at = 3;
    else if (!cgroup_number(text, length, &at, &quota)) return false;
    if (at >= length || text[at++] != ' ' || !cgroup_number(text, length, &at, &period) ||
        !cgroup_rest_is_blank(text, length, at) || !period) return false;
    *cpus = unlimited ? 0u : cgroup_ceil_cpus(quota, period);
    return unlimited || *cpus != 0;
}

/* cpu.cfs_quota_us (-1 means no limit, *cpus = 0) and cpu.cfs_period_us. */
static bool cgroup_v1_cpus(const char *quota_text, size_t quota_length,
    const char *period_text, size_t period_length, unsigned *cpus) {
    size_t at = 0;
    uint64_t quota = 0, period = 0;
    if (quota_length >= 2 && quota_text[0] == '-' && quota_text[1] == '1' &&
        cgroup_rest_is_blank(quota_text, quota_length, 2)) {
        *cpus = 0;
        return true;
    }
    if (!cgroup_number(quota_text, quota_length, &at, &quota) ||
        !cgroup_rest_is_blank(quota_text, quota_length, at)) return false;
    at = 0;
    if (!cgroup_number(period_text, period_length, &at, &period) ||
        !cgroup_rest_is_blank(period_text, period_length, at)) return false;
    *cpus = cgroup_ceil_cpus(quota, period);
    return *cpus != 0;
}
