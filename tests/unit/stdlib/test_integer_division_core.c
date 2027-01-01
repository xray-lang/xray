/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_integer_division_core.c - Division and remainder at every integer width
 */

#include "../test_framework.h"
#include "shared/xr_integer_division_core.h"
#include <stdint.h>

TEST(integer_divmod_preserves_exact_width_and_signedness) {
    static const struct {
        uint8_t width;
        bool is_signed;
        uint64_t left, right, quotient, remainder;
    } cases[] = {
        {8u, true, UINT64_C(0x80), UINT64_MAX, UINT64_C(0xffffffffffffff80), 0u},
        {16u, true, UINT64_C(0x8000), UINT64_MAX, UINT64_C(0xffffffffffff8000), 0u},
        {32u, true, UINT64_C(0x80000000), UINT64_MAX, UINT64_C(0xffffffff80000000), 0u},
        {64u, true, UINT64_C(0x8000000000000000), UINT64_MAX,
         UINT64_C(0x8000000000000000), 0u},
        {8u, false, 255u, 3u, 85u, 0u},
        {16u, false, 65535u, 3u, 21845u, 0u},
        {32u, false, UINT64_C(4294967295), 3u, UINT64_C(1431655765), 0u},
        {64u, false, UINT64_MAX, 3u, UINT64_C(6148914691236517205), 0u},
        {64u, false, UINT64_MAX, 1u, UINT64_MAX, 0u},
        {64u, false, UINT64_C(9223372036854775809), 3u, UINT64_C(3074457345618258603), 0u},
        {64u, false, UINT64_MAX, 10u, UINT64_C(1844674407370955161), 5u},
        {64u, false, UINT64_C(9223372036854775808), UINT64_MAX,
         0u, UINT64_C(9223372036854775808)},
        {8u, true, UINT64_C(0xf9), 3u, UINT64_C(0xfffffffffffffffe), UINT64_MAX},
        {16u, true, 7u, UINT64_C(0xfffd), UINT64_C(0xfffffffffffffffe), 1u},
        {32u, true, UINT64_C(0xfffffff9), UINT64_C(0xfffffffd), 2u, UINT64_MAX},
        {64u, true, UINT64_C(0xfffffffffffffff9), 3u,
         UINT64_C(0xfffffffffffffffe), UINT64_MAX},
    };
    for (unsigned index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        for (unsigned remainder = 0u; remainder < 2u; ++remainder) {
            XrIntegerDivModResult result = xr_integer_divmod_eval(
                cases[index].left, cases[index].right, cases[index].width,
                cases[index].is_signed, remainder != 0u);
            ASSERT_FALSE(result.divisor_is_zero);
            ASSERT_EQ_UINT(result.bits, remainder ? cases[index].remainder : cases[index].quotient);
            XrIntegerDivModResult zero = xr_integer_divmod_eval(
                cases[index].left, 0u, cases[index].width, cases[index].is_signed, remainder != 0u);
            ASSERT_TRUE(zero.divisor_is_zero);
            ASSERT_EQ_UINT(zero.bits, 0u);
        }
    }
    /* The full-width carrier may contain discarded high bits. */
    ASSERT_TRUE(xr_integer_divmod_eval(255u, 256u, 8u, false, false).divisor_is_zero);
    ASSERT_TRUE(xr_integer_divmod_eval(255u, 256u, 8u, true, true).divisor_is_zero);
}

TEST_MAIN_BEGIN()

RUN_TEST_SUITE("Integer division");
RUN_TEST(integer_divmod_preserves_exact_width_and_signedness);

TEST_MAIN_END()
