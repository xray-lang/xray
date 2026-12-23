/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_release_flow_cases.h - A release or a take ends one owner once, on every path
 */
#ifndef XIR_RELEASE_FLOW_CASES_H
#define XIR_RELEASE_FLOW_CASES_H
typedef struct ReleaseFlowCase {
    const char *name;
    XrXirStatus status;
    uint32_t blocks;
    XrXirBlock block[4];
    XrXirInstruction ops[8];
} ReleaseFlowCase;

/* Parameters: value 0 is a string of the caller, value 1 a flag. */
#define RELEASE_JOIN(value) {XR_XIR_CONCAT_STRING,XR_XIR_STRING,{value,0},{0},0,{0}}
#define RELEASE_END(value) {XR_XIR_RELEASE,XR_XIR_UNIT,{value,0},{0},0,{0}}
#define RELEASE_PERHAPS(value,perhaps) {XR_XIR_RELEASE,XR_XIR_UNIT,{value,0},{0},perhaps,{0}}
#define RELEASE_TAKE(value) {XR_XIR_VALUE_TAKE,XR_XIR_STRING,{value,0},{0},0,{0}}
#define RELEASE_JUMP(target) {XR_XIR_JUMP,XR_XIR_UNIT,{0},{target,0},0,{0}}
#define RELEASE_SPLIT(yes,no) {XR_XIR_BRANCH,XR_XIR_UNIT,{1,0},{yes,no},0,{0}}
#define RELEASE_RETURN(value) {XR_XIR_RETURN,XR_XIR_UNIT,{value,0},{0},0,{0}}
static const ReleaseFlowCase release_flow_table[] = {
    {"after the last use", XR_XIR_OK, 1, {{.count=4}},
        {RELEASE_JOIN(0), RELEASE_JOIN(2), RELEASE_END(2), RELEASE_RETURN(3)}},
    {"in both arms", XR_XIR_OK, 4, {{.count=2}, {.first=2,.count=2}, {.first=4,.count=2}, {.first=6,.count=1}},
        {RELEASE_JOIN(0), RELEASE_SPLIT(1,2), RELEASE_END(2), RELEASE_JUMP(3), RELEASE_END(2), RELEASE_JUMP(3), RELEASE_RETURN(0)}},
    {"a new value in each turn", XR_XIR_OK, 4, {{.count=1}, {.first=1,.count=1}, {.first=2,.count=3}, {.first=5,.count=1}},
        {RELEASE_JUMP(1), RELEASE_SPLIT(2,3), RELEASE_JOIN(0), RELEASE_END(4), RELEASE_JUMP(1), RELEASE_RETURN(0)}},
    {"before a use", XR_XIR_BAD_VALUE, 1, {{.count=4}},
        {RELEASE_JOIN(0), RELEASE_END(2), RELEASE_JOIN(2), RELEASE_RETURN(4)}},
    {"twice", XR_XIR_BAD_VALUE, 1, {{.count=4}},
        {RELEASE_JOIN(0), RELEASE_END(2), RELEASE_END(2), RELEASE_RETURN(0)}},
    {"in one arm before a use behind both", XR_XIR_BAD_VALUE, 4,
        {{.count=2}, {.first=2,.count=2}, {.first=4,.count=1}, {.first=5,.count=1}},
        {RELEASE_JOIN(0), RELEASE_SPLIT(1,2), RELEASE_END(2), RELEASE_JUMP(3), RELEASE_JUMP(3), RELEASE_RETURN(2)}},
    {"again in each turn", XR_XIR_BAD_VALUE, 4, {{.count=2}, {.first=2,.count=1}, {.first=3,.count=2}, {.first=5,.count=1}},
        {RELEASE_JOIN(0), RELEASE_JUMP(1), RELEASE_SPLIT(2,3), RELEASE_END(2), RELEASE_JUMP(1), RELEASE_RETURN(0)}},
    {"by the take of a value made in the same block", XR_XIR_OK, 4,
        {{.count=1}, {.first=1,.count=1}, {.first=2,.count=4}, {.first=6,.count=1}},
        {RELEASE_JUMP(1), RELEASE_SPLIT(2,3), RELEASE_JOIN(0), RELEASE_TAKE(4), RELEASE_END(5), RELEASE_JUMP(1), RELEASE_RETURN(0)}},
    {"by a take in each turn", XR_XIR_BAD_VALUE, 4, {{.count=2}, {.first=2,.count=1}, {.first=3,.count=3}, {.first=6,.count=1}},
        {RELEASE_JOIN(0), RELEASE_JUMP(1), RELEASE_SPLIT(2,3), RELEASE_TAKE(2), RELEASE_END(5), RELEASE_JUMP(1), RELEASE_RETURN(0)}},
    {"after its take", XR_XIR_BAD_VALUE, 1, {{.count=4}},
        {RELEASE_JOIN(0), RELEASE_TAKE(2), RELEASE_END(2), RELEASE_RETURN(3)}},
    {"behind a take in one arm", XR_XIR_BAD_VALUE, 4,
        {{.count=2}, {.first=2,.count=3}, {.first=5,.count=1}, {.first=6,.count=2}},
        {RELEASE_JOIN(0), RELEASE_SPLIT(1,2), RELEASE_TAKE(2), RELEASE_END(4), RELEASE_JUMP(3), RELEASE_JUMP(3),
            RELEASE_END(2), RELEASE_RETURN(0)}},
    {"of what is perhaps held behind a take in one arm", XR_XIR_OK, 4,
        {{.count=2}, {.first=2,.count=3}, {.first=5,.count=1}, {.first=6,.count=2}},
        {RELEASE_JOIN(0), RELEASE_SPLIT(1,2), RELEASE_TAKE(2), RELEASE_END(4), RELEASE_JUMP(3), RELEASE_JUMP(3),
            RELEASE_PERHAPS(2,1), RELEASE_RETURN(0)}},
    {"of what is perhaps held before a use", XR_XIR_BAD_VALUE, 1, {{.count=4}},
        {RELEASE_JOIN(0), RELEASE_PERHAPS(2,1), RELEASE_JOIN(2), RELEASE_RETURN(4)}},
    {"in a form that does not exist", XR_XIR_BAD_STRUCTURE, 1, {{.count=3}},
        {RELEASE_JOIN(0), RELEASE_PERHAPS(2,2), RELEASE_RETURN(0)}},
    {"perhaps behind a way that made nothing", XR_XIR_OK, 4,
        {{.count=1}, {.first=1,.count=2}, {.first=3,.count=1}, {.first=4,.count=2}},
        {RELEASE_SPLIT(1,2), RELEASE_JOIN(0), RELEASE_JUMP(3), RELEASE_JUMP(3), RELEASE_PERHAPS(3,1), RELEASE_RETURN(0)}},
    {"for sure behind a way that made nothing", XR_XIR_BAD_DOMINANCE, 4,
        {{.count=1}, {.first=1,.count=2}, {.first=3,.count=1}, {.first=4,.count=2}},
        {RELEASE_SPLIT(1,2), RELEASE_JOIN(0), RELEASE_JUMP(3), RELEASE_JUMP(3), RELEASE_END(3), RELEASE_RETURN(0)}},
    {"what the caller keeps", XR_XIR_BAD_TYPE, 1, {{.count=2}}, {RELEASE_END(0), RELEASE_RETURN(0)}},
    {"what owns nothing", XR_XIR_BAD_TYPE, 1, {{.count=2}}, {RELEASE_END(1), RELEASE_RETURN(0)}},
};

static void release_flow_cases(void) {
    static const XrXirType parameters[] = {XR_XIR_STRING, XR_XIR_BOOL};
    for (size_t c = 0; c < sizeof(release_flow_table) / sizeof(*release_flow_table); ++c) {
        const ReleaseFlowCase *test = &release_flow_table[c];
        const XrXirBlock *last = &test->block[test->blocks - 1];
        const XrXirFunction function = {"release", 7, parameters, 2, XR_XIR_STRING, test->block, test->blocks,
            test->ops, last->first + last->count, NULL, 0, .error_type=XR_XIR_NEVER};
        const XrXirModule module = {XR_XIR_BUILT, &function, 1, NULL, NULL, NULL, NULL, XR_XIR_PROGRAM, NULL};
        XrXirArtifact *checked = NULL;
        XrXirStatus status = xir_fixture_check(suite_context, &module, &checked, NULL);
        if (status != test->status) fprintf(stderr, "release %s: status %d\n", test->name, (int) status);
        CHECK(status == test->status && !checked == (status != XR_XIR_OK));
        xr_xir_compile_artifact_free(checked);
    }
}
#undef RELEASE_JOIN
#undef RELEASE_END
#undef RELEASE_PERHAPS
#undef RELEASE_TAKE
#undef RELEASE_JUMP
#undef RELEASE_SPLIT
#undef RELEASE_RETURN
#endif // XIR_RELEASE_FLOW_CASES_H
