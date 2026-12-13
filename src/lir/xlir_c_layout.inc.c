/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_layout.inc.c - The order and shape of a function's blocks in C
 *
 * Blocks are emitted in ID order, which the home and location cursors
 * follow. Afterwards their finished texts are placed in a layout that a C
 * compiler keeping source order, as MSVC largely does, turns into straight
 * line code, and each loop's test is repeated at its back edge.
 */
/* The order a function's blocks appear in the C output: reverse postorder
 * from the entry, visiting each terminator's edges last to first so that
 * the first edge's target, the taken side of a branch and so the body of a
 * loop, directly follows its block; unreachable blocks follow in ID order.
 * A C compiler that keeps source order, as MSVC largely does, then takes one
 * jump per iteration of a loop, its back edge, instead of one per block.
 * The result holds block ordinals, followed by working storage. */
static uint32_t *c_block_layout(LirC *c) {
    const XrLirModule *m = c->request->module;
    uint32_t n = c->view.block_count;
    void *storage = NULL;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)n * 4, sizeof(uint32_t), &storage))) {
        xr_compile_resources_free(storage);
        return NULL;
    }
    uint32_t *order = storage, *stack = order + n, *next = stack + n, *seen = next + n;
    uint32_t count = 0, depth = 0;
    stack[depth++] = c->view.entry - 1;
    /* Record the unique reachable predecessor while visiting each edge.
     * Use the block's own ID for the entry and joins. These aren't earlier
     * predecessors, so they cannot pass on a frame fact in emission order. */
    seen[c->view.entry - 1] = c->view.entry;
    while (depth) {
        uint32_t b = stack[depth - 1];
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(m, c->function, b, &block);
        xr_lir_block_view(m, block, &view);
        XrLirInstructionView term;
        xr_lir_instruction_view(m, block, view.instruction_count - 1, &term);
        if (next[b] < term.edge_count) {
            uint32_t target = term.edges[term.edge_count - 1 - next[b]++].target - 1;
            if (!seen[target]) { seen[target] = block.id; stack[depth++] = target; }
            else seen[target] = target + 1;
            continue;
        }
        --depth;
        order[count++] = b;
    }
    for (uint32_t i = 0; i < count / 2; ++i) {
        uint32_t swap = order[i]; order[i] = order[count - 1 - i]; order[count - 1 - i] = swap;
    }
    for (uint32_t b = 0; b < n; ++b)
        if (!seen[b]) order[count++] = b;
    return order;
}

/* The largest loop test repeated at a back edge. */
#define C_ROTATED_TEST_LIMIT 1024u

/* Whether an opening parenthesis in a test groups or casts rather than
 * calls: a call or macro follows a name directly, and the only ones a test
 * may hold are the integer constant macros. */
static bool c_test_parenthesis(const char *text, size_t at) {
    if (at >= 7 && (memcmp(text + at - 7, "INT64_C", 7) == 0 || memcmp(text + at - 7, "INT32_C", 7) == 0))
        return true;
    char before = at ? text[at - 1] : ' ';
    return before != '_' && !(before >= 'a' && before <= 'z') && !(before >= 'A' && before <= 'Z') &&
        !(before >= '0' && before <= '9');
}

/* The length of a value's bits copied into another local, the one call a
 * test may hold, `memcpy(&vA, &vB, sizeof(vA))`, at text; otherwise zero. */
static size_t c_value_copy(const char *text) {
    static const char *const parts[] = {"memcpy(&v", ", &v", ", sizeof(v", "))"};
    size_t at = 0;
    for (size_t p = 0; p < sizeof(parts) / sizeof(parts[0]); ++p) {
        size_t length = strlen(parts[p]);
        if (strncmp(text + at, parts[p], length) != 0) return 0;
        at += length;
        if (p + 1 == sizeof(parts) / sizeof(parts[0])) break;
        size_t digits = at;
        while (text[at] >= '0' && text[at] <= '9') ++at;
        if (at == digits) return 0;
    }
    return at;
}

/* Whether a block's text only tests: a label, assignments and reads
 * without calls, helper state or labels, and one two-way branch at its end
 * whose arms copy values and jump. Its text after the label can then stand
 * in for a jump to it. */
static bool c_block_test_only(const char *text, size_t length) {
    if (length > C_ROTATED_TEST_LIMIT) return false;
    char copy[C_ROTATED_TEST_LIMIT + 1];
    memcpy(copy, text, length);
    copy[length] = '\0';
    char *body = strchr(copy, '\n');
    if (!body) return false;
    ++body;
    if (strstr(body, ": ;") || strstr(body, "xrl_") || strstr(body, "return") || strstr(body, "static")) return false;
    size_t size = strlen(body);
    if (size < 6 || strcmp(body + size - 6, "    }\n") != 0) return false;
    /* The text ends in a newline, so every line does. */
    uint32_t branches = 0;
    for (const char *line = body; *line; line = strchr(line, '\n') + 1)
        if (strncmp(line, "    if (", 8) == 0) ++branches;
    if (branches != 1 || (strncmp(body, "    v", 5) != 0 && strncmp(body, "    if (", 8) != 0)) return false;
    for (size_t at = 0; body[at]; ++at) {
        at += c_value_copy(body + at);
        if (!body[at]) break;
        if (body[at] == '(' && !c_test_parenthesis(body, at)) return false;
    }
    return true;
}

/* Whether a block's text ends in an unconditional jump to a block, where
 * the jump's line starts, and whether only the brace of the edge's own
 * block follows it. */
static bool c_block_jump(const char *text, size_t length, uint32_t *target, size_t *cut, bool *closes) {
    size_t end = length;
    *closes = end >= 7 && memcmp(text + end - 6, "    }\n", 6) == 0;
    if (*closes) end -= 6;
    if (end < 2 || text[end - 1] != '\n') return false;
    size_t start = end - 1;
    while (start && text[start - 1] != '\n') --start;
    size_t at = start;
    while (at < end && text[at] == ' ') ++at;
    if (end - at < 10 || memcmp(text + at, "goto bb", 7) != 0) return false;
    uint64_t id = 0;
    at += 7;
    if (text[at] < '0' || text[at] > '9') return false;
    while (text[at] >= '0' && text[at] <= '9' && id <= UINT32_MAX) id = id * 10 + (uint64_t)(text[at++] - '0');
    if (id == 0 || id > UINT32_MAX || text[at] != ';' || at + 2 != end) return false;
    *target = (uint32_t)id;
    *cut = start;
    return true;
}

/* The text block k contributes to the layout: its own, or with a back
 * edge to a test-only header replaced by the header's test. Without an
 * output buffer, only the length. */
static size_t c_block_rotated(LirC *c, const uint32_t *order, const uint32_t *position, const size_t *starts,
    uint32_t k, char *out) {
    const char *text = c->text + starts[order[k]];
    size_t length = starts[order[k] + 1] - starts[order[k]];
    uint32_t target = 0;
    size_t cut = 0;
    bool closes = false;
    if (c_block_jump(text, length, &target, &cut, &closes) && target <= c->view.block_count &&
        target - 1 != order[k] && position[target - 1] <= k) {
        const char *header = c->text + starts[target - 1];
        size_t header_length = starts[target] - starts[target - 1];
        if (c_block_test_only(header, header_length)) {
            const char *test = (const char *)memchr(header, '\n', header_length) + 1;
            size_t test_length = header_length - (size_t)(test - header);
            if (out) {
                memcpy(out, text, cut);
                if (closes) memcpy(out + cut, "    }\n", 6);
                memcpy(out + cut + (closes ? 6 : 0), test, test_length);
            }
            return cut + (closes ? 6 : 0) + test_length;
        }
    }
    if (out) memcpy(out, text, length);
    return length;
}

/* Between two jump targets the ladder is straight-line code. Two
 * runs leading to the same exit can share a prefix even when their last
 * drops differ. Keep the order of every drop: enter the longer run with
 * a stop at the shorter run's last instruction, then take the common exit.
 * No jumps into the interior are allowed, including from another landing. */
static size_t c_ladder_prefixes(LirC *c, LirCRung *rungs, uint32_t count) {
    size_t shared = 0;
    for (uint32_t end = 1; end < count; ++end) {
        uint32_t first = rungs[end].child;
        if (!rungs[end].referenced || !first || !rungs[first].sibling) continue;
        for (uint32_t r = first; r; r = rungs[r].sibling) {
            if (rungs[r].referenced || rungs[r].tail < C_LADDER_MIN_TAIL) continue;
            uint32_t head = r;
            for (;;) {
                uint32_t prev = rungs[head].child;
                if (!prev || rungs[prev].sibling || rungs[prev].referenced) break;
                head = prev;
            }
            rungs[r].head = head;
        }
        for (uint32_t r = first; r; r = rungs[r].sibling) {
            uint32_t head = rungs[r].head;
            /* Share at least two releases. A shorter spelling for a
             * local owner does not make its drop cheaper at run time. */
            if (!head || rungs[head].next == end) continue;
            if (!c_request_poll(c)) return 0;
            uint32_t best = head, stop = 0;
            for (uint32_t other = first; other; other = rungs[other].sibling) {
                uint32_t candidate = rungs[other].head;
                if (!candidate || rungs[candidate].tail <= rungs[best].tail) continue;
                uint32_t i = head, j = candidate, last = 0;
                while (i != end && j != end && rungs[i].length == rungs[j].length &&
                    !memcmp(c->text + rungs[i].at, c->text + rungs[j].at, rungs[i].length)) {
                    last = j;
                    i = rungs[i].next;
                    j = rungs[j].next;
                }
                if (i == end && j != end) { best = candidate; stop = last; }
            }
            if (!stop) continue;
            /* A longest match cannot itself be shortened. A run with
             * two different continuations always has a label at the fork. */
            rungs[head].share = best;
            rungs[head].stop = stop;
            rungs[best].entry = true;
            rungs[stop].exit = end;
            ++shared;
        }
    }
    return shared;
}

enum { C_PREFIX_BYTES = 80 };
static void c_prefix_text(char *copy, size_t *at, const char *format, uint32_t id, uint32_t target) {
    int written = snprintf(copy + *at, C_PREFIX_BYTES, format, id, target);
    XR_DCHECK(written > 0 && written < C_PREFIX_BYTES, "a release prefix branch fits its reserved bytes");
    *at += (size_t)written;
}

/* Each block's text is self-contained: a label, its statements and its
 * terminator. Rearranging the finished texts changes only their position,
 * and a test-only header's text after its label executes as a jump to it
 * does, so it may replace that jump. Repeating a loop's test at its back
 * edge rotates the loop: a compiler that keeps source order then tests at
 * the bottom instead of jumping back to a test at the top. MARKS holds, for
 * a landing in LANDING_MARK, where each of its instructions starts; its tail
 * is laid on the function's release ladder. A landing ends by leaving the
 * function, so it is never a rotated back edge. */
static void c_block_reorder(LirC *c, uint32_t *order, const size_t *starts, const size_t *marks,
    const uint32_t *landing_mark, uint32_t mark_count) {
    uint32_t n = c->view.block_count;
    if (starts[n] == starts[0]) return;
    /* The layout's working storage follows its order. */
    uint32_t *position = order + n;
    for (uint32_t k = 0; k < n; ++k) position[order[k]] = k;
    uint32_t landings = 0;
    for (uint32_t b = 0; b < n; ++b) {
        uint32_t first = landing_mark[b];
        if (first == UINT32_MAX) continue;
        uint32_t count = c_ladder_count(c, b);
        if (first >= mark_count || count >= mark_count - first ||
            marks[first] < starts[b] || marks[first + count] != starts[b + 1]) {
            c_error(c, XR_LIR_C_INVALID_LIR, "release marks fall outside their block");
            return;
        }
        ++landings;
    }
    size_t total = 0;
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t b = order[k];
        size_t length = landing_mark[b] == UINT32_MAX ? c_block_rotated(c, order, position, starts, k, NULL) :
            starts[b + 1] - starts[b];
        if (length > SIZE_MAX - total) {
            c_error(c, XR_LIR_C_OVERFLOW, "C text exceeds machine capacity");
            return;
        }
        total += length;
    }
    void *rung_storage = NULL, *path_storage = NULL, *storage = NULL;
    uint64_t path_count = (uint64_t)n * 2u + mark_count + 1;
    if (landings && path_count > SIZE_MAX) {
        c_error(c, XR_LIR_C_OVERFLOW, "release ladder exceeds machine capacity");
        return;
    }
    if (landings && (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)mark_count + 1,
            sizeof(LirCRung), &rung_storage)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)path_count,
            sizeof(uint32_t), &path_storage)))) {
        xr_compile_resources_free(rung_storage); xr_compile_resources_free(path_storage);
        return;
    }
    LirCRung *rungs = rung_storage;
    uint32_t *jump = path_storage, *inline_count = jump ? jump + n : NULL, *path = jump ? jump + (size_t)2 * n : NULL;
    uint32_t rung_count = 1;
    /* The first pass lays every landing's tail on the ladder, in output
     * order, and decides where each landing jumps. */
    for (uint32_t k = 0; landings && k < n; ++k) {
        uint32_t b = order[k], first = landing_mark[b];
        if (first == UINT32_MAX) continue;
        uint32_t count = c_ladder_count(c, b);
        uint32_t node = 0;
        for (uint32_t i = count; i-- > 0;)
            path[i] = node = c_ladder_rung(c, rungs, &rung_count, node, marks[first + i],
                marks[first + i + 1] - marks[first + i]);
        uint32_t i = 0;
        while (i < count && !rungs[path[i]].emitted) rungs[path[i++]].emitted = true;
        jump[b] = 0;
        inline_count[b] = count;
        if (i < count && rungs[path[i]].tail >= C_LADDER_MIN_TAIL) {
            jump[b] = path[i];
            inline_count[b] = i;
            rungs[path[i]].referenced = true;
        }
    }
    size_t shared = c_ladder_prefixes(c, rungs, rung_count);
    if (c->status != XR_LIR_C_OK) {
        xr_compile_resources_free(rung_storage); xr_compile_resources_free(path_storage);
        return;
    }
    /* One label per mark, one jump per landing. A shared run needs at
     * most an entry, a jump and a stop test, plus one local per function. */
    uint64_t reserve = ((uint64_t)landings + mark_count) * 32u +
        (shared ? (uint64_t)shared * 3u * C_PREFIX_BYTES + 32u : 0u);
    if (total == SIZE_MAX || reserve > SIZE_MAX - total - 1) {
        c_error(c, XR_LIR_C_OVERFLOW, "C text exceeds machine capacity");
        xr_compile_resources_free(rung_storage); xr_compile_resources_free(path_storage);
        return;
    }
    if (!c_resource(c, xr_compile_resources_alloc(c->request->resources, total + (size_t)reserve + 1, &storage))) {
        xr_compile_resources_free(rung_storage); xr_compile_resources_free(path_storage);
        return;
    }
    char *copy = storage;
    size_t at = 0;
    if (shared) {
        static const char local[] = "    uint32_t xrl_stop;\n";
        c_ladder_copy(copy, &at, local, sizeof(local) - 1);
    }
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t b = order[k], first = landing_mark[b];
        if (first == UINT32_MAX) {
            at += c_block_rotated(c, order, position, starts, k, copy + at);
            continue;
        }
        c_ladder_copy(copy, &at, c->text + starts[b], marks[first] - starts[b]);
        uint32_t count = c_ladder_count(c, b);
        uint32_t node = 0;
        for (uint32_t i = count; i-- > 0;)
            path[i] = node = c_ladder_rung(c, rungs, &rung_count, node, marks[first + i],
                marks[first + i + 1] - marks[first + i]);
        for (uint32_t i = 0; i < inline_count[b]; ++i) {
            LirCRung *rung = &rungs[path[i]];
            if (!rung->placed && rung->referenced) c_ladder_label(copy, &at, "xrl_rung%" PRIu32 ": ;\n", path[i]);
            rung->placed = true;
            if (rung->share) {
                c_prefix_text(copy, &at, "    xrl_stop = %" PRIu32 "u; goto xrl_prefix%" PRIu32 ";\n",
                    rung->stop, rung->share);
                uint32_t end = rungs[rung->stop].exit;
                while (i + 1 < inline_count[b] && path[i + 1] != end) ++i;
                if (i + 1 == inline_count[b]) {
                    XR_DCHECK(jump[b] == end, "a shared release prefix ends at the same landing tail");
                    jump[b] = 0;
                }
                continue;
            }
            if (rung->entry)
                c_prefix_text(copy, &at, "    xrl_stop = %" PRIu32 "u;\nxrl_prefix%" PRIu32 ": ;\n", 0, path[i]);
            c_ladder_copy(copy, &at, c->text + rung->at, rung->length);
            if (rung->exit)
                c_prefix_text(copy, &at, "    if (xrl_stop == %" PRIu32 "u) goto xrl_rung%" PRIu32 ";\n",
                    path[i], rung->exit);
        }
        if (jump[b]) c_ladder_label(copy, &at, "    goto xrl_rung%" PRIu32 ";\n", jump[b]);
    }
    XR_DCHECK(at <= total + reserve, "the layout places every block once within its reserve");
    xr_compile_resources_free(rung_storage); xr_compile_resources_free(path_storage);
    c->length = starts[0];
    c->text[c->length] = '\0';
    c_bytes(c, copy, at);
    xr_compile_resources_free(copy);
}
