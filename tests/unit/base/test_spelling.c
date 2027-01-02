/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_spelling.c - Which of several names a misspelled one stands for
 */
#include "../test_framework.h"
#include "base/xspelling.h"
#include <string.h>

/* The number of the name that ASKED stands for, counted from one. */
static uint32_t meant(const char *asked, const char *const *names, size_t count) {
    XrSpelling spelling = {0};
    for (size_t i = 0; i < count; ++i)
        xr_spelling_try(&spelling, asked, strlen(asked), names[i], strlen(names[i]), (uint32_t) i + 1);
    return xr_spelling_meant(&spelling);
}
static bool stands_for(const char *asked, const char *name) {
    return meant(asked, &name, 1) == 1;
}

TEST(one_mistake_is_found_in_a_short_name) {
    ASSERT(stands_for("countr", "counter"));
    ASSERT(stands_for("countter", "counter"));
    ASSERT(stands_for("vakue", "value"));
    ASSERT(stands_for("pritn", "print"));
    ASSERT(stands_for("rnu", "run"));
    ASSERT(stands_for("toUppercase", "toUpperCase"));
    ASSERT(stands_for("rAray", "Array"));
}

TEST(two_mistakes_need_a_long_name) {
    ASSERT(!stands_for("absent", "assert"));
    ASSERT(!stands_for("request", "requestMs"));
    ASSERT(stands_for("loadU32LE", "readU32LE"));
    ASSERT(!stands_for("Countable", "Copyable"));
    ASSERT(!stands_for("isUpgradeRequest", "parseUpgradeRequest"));
}

TEST(another_word_is_no_mistake) {
    ASSERT(!stands_for("get", "set"));
    ASSERT(!stands_for("run", "rune"));
    ASSERT(!stands_for("run", "brun"));
    ASSERT(!stands_for("b", "a"));
    ASSERT(!stands_for("no", "on"));
    ASSERT(!stands_for("item3", "item1"));
    ASSERT(!stands_for("item12", "item21"));
    ASSERT(!stands_for("Local", "local"));
    ASSERT(!stands_for("Countr", "counter"));
    ASSERT(!stands_for("math", "Path"));
    ASSERT(!stands_for("", "a"));
}

TEST(the_nearest_name_wins_and_two_equal_ones_give_nothing) {
    static const char *const methods[] = {"readU32BE", "loadU32LE", "readU32LE"};
    static const char *const equal[] = {"parse", "purse", "index"};
    ASSERT_EQ_INT(meant("readU32Le", methods, 3), 3);
    ASSERT_EQ_INT(meant("prse", equal, 3), 0);
    ASSERT_EQ_INT(meant("idnex", equal, 3), 3);
}

TEST(one_name_can_be_offered_again) {
    XrSpelling spelling = {0};
    xr_spelling_try(&spelling, "totl", 4, "total", 5, 7);
    xr_spelling_try(&spelling, "totl", 4, "total", 5, 7);
    ASSERT_EQ_INT(xr_spelling_meant(&spelling), 7);
}

TEST(characters_are_compared_and_not_bytes) {
    ASSERT(stands_for("größen", "größe"));
    ASSERT(stands_for("gröse", "größe"));
    ASSERT(!stands_for("数量", "数据"));
}

TEST(a_very_long_name_is_not_compared) {
    char asked[70], name[70];
    memset(asked, 'a', sizeof(asked));
    memset(name, 'a', sizeof(name));
    name[30] = 'b';
    XrSpelling spelling = {0};
    xr_spelling_try(&spelling, asked, 65, name, 65, 1);
    ASSERT_EQ_INT(xr_spelling_meant(&spelling), 0);
    xr_spelling_try(&spelling, asked, 64, name, 64, 1);
    ASSERT_EQ_INT(xr_spelling_meant(&spelling), 1);
}

TEST_MAIN_BEGIN()
RUN_TEST(one_mistake_is_found_in_a_short_name);
RUN_TEST(two_mistakes_need_a_long_name);
RUN_TEST(another_word_is_no_mistake);
RUN_TEST(the_nearest_name_wins_and_two_equal_ones_give_nothing);
RUN_TEST(one_name_can_be_offered_again);
RUN_TEST(characters_are_compared_and_not_bytes);
RUN_TEST(a_very_long_name_is_not_compared);
TEST_MAIN_END()
